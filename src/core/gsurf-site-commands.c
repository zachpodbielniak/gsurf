/*
 * gsurf-site-commands.c - The per-site settings commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The minibuffer face of #GsurfSiteSettings (docs/site-settings.org):
 *
 *   site-settings           a list of every setting of the current tab's
 *                           site: RET cycles the value, d resets it
 *   site-settings-reset     forget every choice for the site (asks first)
 *   site-toggle-javascript  JavaScript on/off for the site, kept
 *   site-toggle-images      images on/off for the site, kept
 *   site-settings-list      every site with choices: RET opens its
 *                           settings, d marks, x forgets the marked sites
 *
 * A tab in a temporary container keeps its choices for the session only.
 * Changes apply at once: a setting the page only sees when it loads
 * again reloads the site's tabs, and the echo area says so.
 */

#include "core/gsurf-site-commands.h"

#include "core/gsurf-site-settings.h"
#include "core/gsurf-container-registry.h"
#include "core/gsurf-prompt.h"
#include "core/gsurf-view.h"
#include "config/gsurf-config.h"
#include "module/gsurf-module.h"
#include "module/gsurf-module-manager.h"
#include "window/gsurf-window.h"

#include <gio/gio.h>
#include <string.h>

/* The zoom levels RET steps through (then back to the default). */
static const gdouble zoom_steps[] = { 0.5, 0.67, 0.75, 0.8, 0.9, 1.1, 1.25, 1.5, 1.75, 2.0 };

/* The widest value shown in a row before it is cut. */
#define VALUE_WIDTH 17

/* What a site-settings list acts on: its window (weak), the tab it was
 * opened from (a ref; may be NULL for a site from site-settings-list),
 * the site and whether choices are for the session only. */
typedef struct {
	GsurfWindow *window;
	GsurfView   *view;
	gchar       *host;
	gboolean     temporary;
} SiteCtx;

static SiteCtx *
site_ctx_new(GsurfWindow *window, GsurfView *view, const gchar *host, gboolean temporary)
{
	SiteCtx *ctx = g_new0(SiteCtx, 1);

	ctx->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&ctx->window);
	ctx->view = view != NULL ? g_object_ref(view) : NULL;
	ctx->host = g_strdup(host);
	ctx->temporary = temporary;
	return ctx;
}

static void
site_ctx_free(gpointer data, GClosure *closure)
{
	SiteCtx *ctx = data;

	(void)closure;
	if (ctx->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(ctx->window), (gpointer *)&ctx->window);
	g_clear_object(&ctx->view);
	g_free(ctx->host);
	g_free(ctx);
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* The default store, or NULL with @error set. */
static GsurfSiteSettings *
need_store(const gchar *command, GError **error)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();

	if (store == NULL)
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"%s: this host keeps no site settings", command);
	return store;
}

/* Whether @view is in a temporary container (its choices are then kept
 * in memory only). */
static gboolean
view_is_temporary(GsurfView *view)
{
	const gchar *id = view != NULL ? gsurf_view_get_container_id(view) : NULL;
	GsurfContainer *container = id != NULL
		? gsurf_container_registry_lookup(gsurf_container_registry_get_default(), id) : NULL;

	return container != NULL && gsurf_container_get_temporary(container);
}

/*
 * site_of:
 * @command: the command's name, for messages
 * @view: (nullable): the tab
 * @args: (nullable): a host given as the argument
 * @error: return location for a #GError
 *
 * The site a command acts on: @args when given, else the tab's.
 *
 * Returns: (transfer full) (nullable): the site
 */
static gchar *
site_of(const gchar *command, GsurfView *view, const gchar *args, GError **error)
{
	gchar *host;

	if (args != NULL && *args != '\0') {
		host = gsurf_site_settings_normalize_pattern(args);
		if (host == NULL)
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"%s: '%s' is not a host or *.domain", command, args);
		return host;
	}
	if (view == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "%s: there is no view", command);
		return NULL;
	}
	host = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));
	if (host == NULL)
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"%s: this page has no site (about:, file: and data: pages have none)", command);
	return host;
}

/* The host the store looks @pattern's values up for: the domain itself
 * for "*.domain". */
static const gchar *
lookup_host(const gchar *pattern)
{
	return g_str_has_prefix(pattern, "*.") ? pattern + 2 : pattern;
}

/* A value as the list shows it: on/off for booleans, the engine's own
 * user agent for "", the active theme for none. */
static gchar *
display_value(const gchar *key, const gchar *value)
{
	if (value == NULL)
		return g_strdup(g_strcmp0(key, "reader_theme") == 0 ? "(module's)" : "(unknown)");
	if (gsurf_site_settings_key_is_boolean(key))
		return g_strdup(strcmp(value, "true") == 0 ? "on" : "off");
	if (*value == '\0')
		return g_strdup("(engine default)");
	if (g_utf8_strlen(value, -1) > VALUE_WIDTH) {
		g_autofree gchar *cut = g_utf8_substring(value, 0, VALUE_WIDTH - 1);

		return g_strconcat(cut, "…", NULL);
	}
	return g_strdup(value);
}

/* The rows of @host's site-settings list: one per key, its effective
 * value and where it comes from. */
static GPtrArray *
settings_candidates(GsurfSiteSettings *store, const gchar *host)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	const gchar *const *keys = gsurf_site_settings_list_keys();
	guint i;

	for (i = 0; keys[i] != NULL; i++) {
		GsurfSiteSettingSource source;
		g_autofree gchar *value = gsurf_site_settings_describe(store, lookup_host(host),
			keys[i], &source);
		g_autofree gchar *shown = display_value(keys[i], value);
		g_autofree gchar *detail = g_strdup_printf("%-*s  %-9s%s", VALUE_WIDTH, shown,
			gsurf_site_setting_source_to_string(source),
			gsurf_site_settings_key_needs_reload(keys[i]) ? " reload" : "");

		g_ptr_array_add(out, gsurf_prompt_candidate_new(keys[i], detail, keys[i], NULL));
	}
	return out;
}

/* The values RET steps through for @key, in order (the default is
 * implied after the last). NULL when there is nothing to step through
 * (no presets, no themes). */
static GPtrArray *
cycle_values(const gchar *key)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	const gchar *const *choices = gsurf_site_settings_key_get_choices(key);
	guint i;

	/* 1. Booleans and enumerations: their choices. */
	if (choices != NULL) {
		for (i = 0; choices[i] != NULL; i++)
			g_ptr_array_add(out, g_strdup(choices[i]));
		return out;
	}

	/* 2. zoom: the steps. */
	if (strcmp(key, "zoom") == 0) {
		for (i = 0; i < G_N_ELEMENTS(zoom_steps); i++) {
			gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

			g_ptr_array_add(out, g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f",
				zoom_steps[i])));
		}
		return out;
	}

	/* 3. user_agent: the useragent module's presets, by name. */
	if (strcmp(key, "user_agent") == 0) {
		GsurfConfig *config = gsurf_config_get_default();
		GHashTable *presets = config != NULL ? config->modules.useragent.presets : NULL;
		GHashTableIter iter;
		gpointer name;

		if (presets != NULL) {
			g_hash_table_iter_init(&iter, presets);
			while (g_hash_table_iter_next(&iter, &name, NULL))
				g_ptr_array_add(out, g_strdup(name));
		}
		g_ptr_array_sort_values(out, (GCompareFunc)g_strcmp0);
		return out;
	}

	/* 4. reader_theme: the reader module's themes. */
	if (strcmp(key, "reader_theme") == 0) {
		GsurfModule *reader = gsurf_module_manager_get_module(
			gsurf_module_manager_get_default(), "reader");
		g_auto(GStrv) names = NULL;

		if (reader != NULL && g_object_class_find_property(G_OBJECT_GET_CLASS(reader),
				"theme-names") != NULL)
			g_object_get(reader, "theme-names", &names, NULL);
		for (i = 0; names != NULL && names[i] != NULL; i++)
			g_ptr_array_add(out, g_strdup(names[i]));
		return out;
	}
	return out;
}

/*
 * next_value:
 * @store: the store
 * @host: the site
 * @key: the key
 *
 * What RET makes of @key: the value after the user's current choice in
 * cycle_values(), the default after the last one. From the default the
 * values the site already has are skipped, so the first RET always
 * changes something (on a site where JavaScript runs, RET turns it off).
 * zoom moves to the first step above the current level.
 *
 * Returns: (transfer full) (nullable): the next value, or %NULL for the
 *   default; *@stuck is set when there is nothing to step through
 */
static gchar *
next_value(GsurfSiteSettings *store, const gchar *host, const gchar *key, gboolean *stuck)
{
	g_autoptr(GPtrArray) values = cycle_values(key);
	g_autoptr(GHashTable) choices = gsurf_site_settings_dup_choices(store, host);
	const gchar *choice = g_hash_table_lookup(choices, key);
	g_autofree gchar *effective = gsurf_site_settings_describe(store, lookup_host(host), key,
		NULL);
	guint i;

	*stuck = values->len == 0;
	if (*stuck)
		return NULL;

	/* zoom: the next step above the level the page has. */
	if (strcmp(key, "zoom") == 0) {
		gdouble now = effective != NULL ? g_ascii_strtod(effective, NULL) : 1.0;

		for (i = 0; i < values->len; i++)
			if (g_ascii_strtod(g_ptr_array_index(values, i), NULL) > now + 0.001)
				return g_strdup(g_ptr_array_index(values, i));
		return NULL;
	}

	/* A choice: the value after it, or the default after the last. */
	if (choice != NULL) {
		for (i = 0; i < values->len; i++)
			if (g_strcmp0(g_ptr_array_index(values, i), choice) == 0)
				return i + 1 < values->len ? g_strdup(g_ptr_array_index(values, i + 1))
				                           : NULL;
		return g_strdup(g_ptr_array_index(values, 0));
	}

	/* The default: the first value that differs from what the site gets. */
	for (i = 0; i < values->len; i++)
		if (g_strcmp0(g_ptr_array_index(values, i), effective) != 0)
			return g_strdup(g_ptr_array_index(values, i));
	return NULL;
}

/*
 * change:
 * @store: the store
 * @window: (nullable): where to say what happened
 * @host: the site
 * @key: the key
 * @value: (nullable): the new value, %NULL for the default
 * @temporary: keep it for the session only
 *
 * Sets @key, brings the open tabs of @host up to date and says so:
 * "javascript off for example.com (2 tabs reloaded)".
 */
static void
change(GsurfSiteSettings *store, GsurfWindow *window, const gchar *host, const gchar *key,
       const gchar *value, gboolean temporary)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *now = NULL;
	g_autofree gchar *shown = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *reloaded_text = NULL;
	GsurfSiteSettingSource source;
	guint reloaded;

	if (!gsurf_site_settings_set_full(store, host, key, value, temporary, &error)) {
		/* Refused (no zoom store, a bad value): nothing changed. Any
		 * other error is the file's: the choice holds in memory. */
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT) ||
		    g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
			gsurf_prompt_message(window, error->message);
			return;
		}
		g_warning("gsurf: site settings: %s", error->message);
	}

	reloaded = gsurf_site_settings_apply_live(store, host, key);
	now = gsurf_site_settings_describe(store, lookup_host(host), key, &source);
	shown = display_value(key, now);
	if (reloaded > 0)
		reloaded_text = g_strdup_printf(" (%u tab%s reloaded)", reloaded,
			reloaded == 1 ? "" : "s");
	text = g_strdup_printf("%s %s for %s%s%s%s", key, shown, host,
		value == NULL ? " (default)" : "",
		temporary && value != NULL ? " (this session)" : "",
		reloaded_text != NULL ? reloaded_text : "");
	gsurf_prompt_message(window, text);
}

/* ------------------------------------------------------------------ */
/* site-settings                                                       */
/* ------------------------------------------------------------------ */

/* RET (cycle) and d (reset) on a row of the list. */
static void
on_settings_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
                   gpointer user_data)
{
	SiteCtx *ctx = user_data;
	GsurfSiteSettings *store = gsurf_site_settings_get_default();
	g_autoptr(GPtrArray) rows = NULL;
	const gchar *key = values != NULL ? values[0] : NULL;

	if (store == NULL || key == NULL || !gsurf_site_settings_key_is_valid(key))
		return;

	if (g_strcmp0(action, "cycle") == 0) {
		gboolean stuck = FALSE;
		g_autofree gchar *next = next_value(store, ctx->host, key, &stuck);

		if (stuck) {
			g_autofree gchar *text = g_strdup_printf(
				"%s: nothing to choose from here; set it with gsurfctl site %s %s VALUE",
				key, ctx->host, key);

			gsurf_prompt_message(ctx->window, text);
			return;
		}
		change(store, ctx->window, ctx->host, key, next, ctx->temporary);
	} else if (g_strcmp0(action, "reset") == 0 || g_strcmp0(action, "kill") == 0) {
		change(store, ctx->window, ctx->host, key, NULL, ctx->temporary);
	} else {
		return;
	}

	/* The list follows (the selection stays on the row). */
	rows = settings_candidates(store, ctx->host);
	gsurf_prompt_request_set_candidates(request, rows);
}

/* Show @host's site-settings list in @window. */
static void
show_settings(GsurfWindow *window, GsurfView *view, const gchar *host, gboolean temporary)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	g_autofree gchar *prompt = NULL;
	guint i;

	prompt = g_strdup_printf("Site settings: %s%s%s  (RET change, d default, q quit)", host,
		temporary ? " [this session]" : "",
		gsurf_site_settings_get_path(store) == NULL ? " [not saved]" : "");
	req = gsurf_prompt_request_new(prompt, GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_set_require_match(req, TRUE);
	gsurf_prompt_request_set_list_marks(req, FALSE);
	gsurf_prompt_request_add_list_key(req, "RET", "cycle", "cycle");
	gsurf_prompt_request_add_list_key(req, "SPC", "cycle", "cycle");
	gsurf_prompt_request_add_list_key(req, "d", "reset", "reset");
	g_signal_connect_data(req, "action", G_CALLBACK(on_settings_action),
		site_ctx_new(window, view, host, temporary), site_ctx_free, 0);

	rows = settings_candidates(store, host);
	for (i = 0; i < rows->len; i++)
		gsurf_prompt_request_add_candidate(req,
			gsurf_prompt_candidate_copy(g_ptr_array_index(rows, i)));
	gsurf_prompt_request_set_selected(req, 0);
	gsurf_prompt_read(window, req);
}

/* site-settings [HOST] */
static gboolean
cmd_site_settings(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                  GError **error)
{
	GsurfSiteSettings *store = need_store("site-settings", error);
	g_autofree gchar *host = NULL;

	(void)data;
	if (store == NULL)
		return FALSE;
	host = site_of("site-settings", view, args, error);
	if (host == NULL)
		return FALSE;
	show_settings(window, view, host, (args == NULL || *args == '\0') && view_is_temporary(view));
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* site-settings-reset                                                 */
/* ------------------------------------------------------------------ */

static void
on_reset_answer(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	SiteCtx *ctx = user_data;
	GsurfSiteSettings *store = gsurf_site_settings_get_default();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	guint reloaded;

	(void)request;
	if (store == NULL || g_strcmp0(value, "yes") != 0)
		return;
	if (!gsurf_site_settings_reset_site(store, ctx->host, &error))
		g_warning("gsurf: site settings: %s", error->message);
	reloaded = gsurf_site_settings_apply_live(store, ctx->host, NULL);
	text = reloaded > 0
		? g_strdup_printf("Forgot the settings of %s (%u tab%s reloaded)", ctx->host, reloaded,
			reloaded == 1 ? "" : "s")
		: g_strdup_printf("Forgot the settings of %s", ctx->host);
	gsurf_prompt_message(ctx->window, text);
}

/* site-settings-reset [HOST]: asks, then forgets every choice. */
static gboolean
cmd_site_settings_reset(GsurfWindow *window, GsurfView *view, const gchar *args,
                        gpointer data, GError **error)
{
	GsurfSiteSettings *store = need_store("site-settings-reset", error);
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autofree gchar *host = NULL;
	g_autofree gchar *prompt = NULL;

	(void)data;
	if (store == NULL)
		return FALSE;
	host = site_of("site-settings-reset", view, args, error);
	if (host == NULL)
		return FALSE;

	prompt = g_strdup_printf("Forget every setting for %s? ", host);
	req = gsurf_prompt_request_new(prompt, GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_require_match(req, TRUE);
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("no",
		"keep them", "no", NULL));
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("yes",
		"back to the config and the defaults", "yes", NULL));
	g_signal_connect_data(req, "finished", G_CALLBACK(on_reset_answer),
		site_ctx_new(window, view, host, FALSE), site_ctx_free, 0);
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* site-toggle-javascript, site-toggle-images                          */
/* ------------------------------------------------------------------ */

/* Flip @key (a boolean) for the tab's site and keep the choice. */
static gboolean
toggle(GsurfWindow *window, GsurfView *view, const gchar *args, const gchar *command,
       const gchar *key, const gchar *label, GError **error)
{
	GsurfSiteSettings *store = need_store(command, error);
	g_autofree gchar *host = NULL;
	g_autofree gchar *now = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GError) set_error = NULL;
	gboolean temporary, on;
	guint reloaded;

	if (store == NULL)
		return FALSE;
	host = site_of(command, view, args, error);
	if (host == NULL)
		return FALSE;
	temporary = (args == NULL || *args == '\0') && view_is_temporary(view);

	/* The opposite of what the site gets now, kept as the user's choice. */
	now = gsurf_site_settings_describe(store, lookup_host(host), key, NULL);
	on = g_strcmp0(now, "true") != 0;
	if (!gsurf_site_settings_set_full(store, host, key, on ? "true" : "false", temporary,
	                                  &set_error))
		g_warning("gsurf: site settings: %s", set_error->message);
	reloaded = gsurf_site_settings_apply_live(store, host, key);
	text = g_strdup_printf("%s %s for %s%s%s", label, on ? "on" : "off", host,
		temporary ? " (this session)" : "", reloaded > 0 ? " (reloaded)" : "");
	gsurf_prompt_message(window, text);
	return TRUE;
}

static gboolean
cmd_site_toggle_javascript(GsurfWindow *window, GsurfView *view, const gchar *args,
                           gpointer data, GError **error)
{
	(void)data;
	return toggle(window, view, args, "site-toggle-javascript", "javascript", "JavaScript",
		error);
}

static gboolean
cmd_site_toggle_images(GsurfWindow *window, GsurfView *view, const gchar *args,
                       gpointer data, GError **error)
{
	(void)data;
	return toggle(window, view, args, "site-toggle-images", "images", "Images", error);
}

/* ------------------------------------------------------------------ */
/* site-settings-list                                                  */
/* ------------------------------------------------------------------ */

/* Every site with choices: the site, and its choices in one line. */
static GPtrArray *
sites_candidates(GsurfSiteSettings *store)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	g_autoptr(GPtrArray) sites = gsurf_site_settings_list_sites(store);
	guint i;

	for (i = 0; i < sites->len; i++) {
		const gchar *site = g_ptr_array_index(sites, i);
		g_autoptr(GHashTable) choices = gsurf_site_settings_dup_choices(store, site);
		g_autoptr(GString) detail = g_string_new(NULL);
		const gchar *const *keys = gsurf_site_settings_list_keys();
		guint k;

		for (k = 0; keys[k] != NULL; k++) {
			const gchar *value = g_hash_table_lookup(choices, keys[k]);
			g_autofree gchar *shown = NULL;

			if (value == NULL)
				continue;
			shown = display_value(keys[k], value);
			g_string_append_printf(detail, "%s%s=%s", detail->len > 0 ? ", " : "", keys[k],
				shown);
		}
		g_ptr_array_add(out, gsurf_prompt_candidate_new(site, detail->str, site, NULL));
	}
	return out;
}

/* RET: that site's settings. */
static void
on_sites_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	SiteCtx *ctx = user_data;

	(void)request;
	if (value == NULL || gsurf_site_settings_get_default() == NULL)
		return;
	show_settings(ctx->window, NULL, value, FALSE);
}

/* x: forget the marked sites. */
static void
on_sites_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
                gpointer user_data)
{
	SiteCtx *ctx = user_data;
	GsurfSiteSettings *store = gsurf_site_settings_get_default();
	g_autoptr(GPtrArray) rows = NULL;
	g_autofree gchar *text = NULL;
	guint i, n = 0;

	if (store == NULL || g_strcmp0(action, "kill") != 0)
		return;
	for (i = 0; values != NULL && values[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;

		if (!gsurf_site_settings_reset_site(store, values[i], &error))
			g_warning("gsurf: site settings: %s", error->message);
		gsurf_site_settings_apply_live(store, values[i], NULL);
		n++;
	}
	rows = sites_candidates(store);
	gsurf_prompt_request_set_candidates(request, rows);
	text = g_strdup_printf("Forgot the settings of %u site%s", n, n == 1 ? "" : "s");
	gsurf_prompt_message(ctx->window, text);
}

/* site-settings-list */
static gboolean
cmd_site_settings_list(GsurfWindow *window, GsurfView *view, const gchar *args,
                       gpointer data, GError **error)
{
	GsurfSiteSettings *store = need_store("site-settings-list", error);
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	guint i;

	(void)args;
	(void)data;
	if (store == NULL)
		return FALSE;
	rows = sites_candidates(store);
	if (rows->len == 0) {
		gsurf_prompt_message(window, "No site settings yet (site-settings sets them)");
		return TRUE;
	}
	req = gsurf_prompt_request_new("Sites with settings  (RET open, d mark, x forget)",
		GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_set_require_match(req, TRUE);
	g_signal_connect_data(req, "finished", G_CALLBACK(on_sites_finished),
		site_ctx_new(window, view, NULL, FALSE), site_ctx_free, 0);
	g_signal_connect_data(req, "action", G_CALLBACK(on_sites_action),
		site_ctx_new(window, view, NULL, FALSE), site_ctx_free, 0);
	for (i = 0; i < rows->len; i++)
		gsurf_prompt_request_add_candidate(req,
			gsurf_prompt_candidate_copy(g_ptr_array_index(rows, i)));
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

void
gsurf_site_commands_register(GsurfModuleManager *manager)
{
	gsurf_module_manager_register_command(manager, "site-settings",
		"Show and change this site's settings (JavaScript, images, zoom, dark mode, ...)",
		GSURF_COMMAND_NONE, cmd_site_settings, NULL, NULL);
	gsurf_module_manager_register_command(manager, "site-settings-reset",
		"Forget every setting chosen for this site",
		GSURF_COMMAND_NONE, cmd_site_settings_reset, NULL, NULL);
	gsurf_module_manager_register_command(manager, "site-toggle-javascript",
		"Turn JavaScript on or off for this site (kept)",
		GSURF_COMMAND_NONE, cmd_site_toggle_javascript, NULL, NULL);
	gsurf_module_manager_register_command(manager, "site-toggle-images",
		"Turn images on or off for this site (kept)",
		GSURF_COMMAND_NONE, cmd_site_toggle_images, NULL, NULL);
	gsurf_module_manager_register_command(manager, "site-settings-list",
		"List every site with settings of its own",
		GSURF_COMMAND_NONE, cmd_site_settings_list, NULL, NULL);
}
