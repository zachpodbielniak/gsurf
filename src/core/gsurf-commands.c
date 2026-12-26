/*
 * gsurf-commands.c - The core commands of keymap profiles and M-x
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "core/gsurf-commands.h"

#include "config/gsurf-config.h"
#include "config/gsurf-keymap.h"
#include "boxed/gsurf-keybind-help.h"
#include "core/gsurf-view.h"
#include "module/gsurf-module-manager.h"
#include "core/gsurf-application.h"
#include "core/gsurf-container-registry.h"
#include "core/gsurf-edit-field.h"
#include "core/gsurf-prompt.h"
#include "core/gsurf-remote.h"
#include "core/gsurf-spell-check.h"
#include "core/gsurf-site-commands.h"
#include "gsurf-enums.h"
#include "window/gsurf-window.h"
#include "window/gsurf-window-layout.h"
#include "util/gsurf-keyseq.h"
#include "util/gsurf-runtime-dir.h"

#include <gio/gio.h>
#include <string.h>

/* Every command but layout-command needs a view to act on. */
static gboolean
need_view(GsurfView *view, const gchar *command, GError **error)
{
	if (view != NULL)
		return TRUE;
	g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "%s: there is no view", command);
	return FALSE;
}

/* @input through the URI handler modules (a search for plain words). */
static gchar *
rewrite(const gchar *input)
{
	gchar *rewritten = gsurf_module_manager_dispatch_rewrite_uri(
		gsurf_module_manager_get_default(), input);

	return rewritten != NULL ? rewritten : g_strdup(input);
}

/* open URL: load in this view. */
static gboolean
cmd_open(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
         GError **error)
{
	g_autofree gchar *uri = NULL;

	(void)window;
	(void)data;
	if (!need_view(view, "open", error))
		return FALSE;
	uri = rewrite(args);
	if (!gsurf_remote_check_uri(view, uri, error))
		return FALSE;
	gsurf_view_load_uri(view, uri);
	return TRUE;
}

/* tab-open URL: a new tab, opened by whoever hosts new views. */
static gboolean
cmd_tab_open(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
             GError **error)
{
	g_autofree gchar *uri = NULL;

	(void)window;
	(void)data;
	if (!need_view(view, "tab-open", error))
		return FALSE;
	if (!gsurf_view_has_new_view_handler(view)) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"tab-open: this host opens no new views");
		return FALSE;
	}
	uri = rewrite(args);
	if (!gsurf_view_request_new_view(view, uri, FALSE)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "tab-open: '%s' was not opened", uri);
		return FALSE;
	}
	return TRUE;
}

/* layout-command CMD: the window layout's command language (wmux). */
static gboolean
cmd_layout_command(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	GsurfWindowLayout *layout;

	(void)view;
	(void)data;
	layout = window != NULL ? gsurf_window_get_layout(window) : NULL;
	if (layout == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"layout-command: no window layout (wmux) is active");
		return FALSE;
	}
	return gsurf_window_layout_run_command(layout, window, args, error);
}

/* keymap-profile NAME */
static gboolean
cmd_keymap_profile(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	(void)window;
	(void)view;
	(void)data;
	return gsurf_keymap_manager_set_profile(gsurf_keymap_manager_get_default(), args, error);
}

/* js CODE: fire and forget, in the page's world. */
static gboolean
cmd_js(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data, GError **error)
{
	(void)window;
	(void)data;
	if (!need_view(view, "js", error))
		return FALSE;
	gsurf_view_run_javascript_async(view, args, NULL, NULL, NULL);
	return TRUE;
}

/* inspector: the web inspector of this view. */
static gboolean
cmd_inspector(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
              GError **error)
{
	(void)window;
	(void)args;
	(void)data;
	if (!need_view(view, "inspector", error))
		return FALSE;
	gsurf_view_show_inspector(view);
	return TRUE;
}

/* The boolean web engine settings toggle-setting flips, by config name. */
static gboolean *
setting_field(GsurfSettings *s, const gchar *name)
{
	static const struct { const gchar *name; gsize offset; } fields[] = {
		{ "javascript",       G_STRUCT_OFFSET(GsurfSettings, javascript) },
		{ "images",           G_STRUCT_OFFSET(GsurfSettings, images) },
		{ "webgl",            G_STRUCT_OFFSET(GsurfSettings, webgl) },
		{ "webaudio",         G_STRUCT_OFFSET(GsurfSettings, webaudio) },
		{ "media_stream",     G_STRUCT_OFFSET(GsurfSettings, media_stream) },
		{ "webrtc",           G_STRUCT_OFFSET(GsurfSettings, webrtc) },
		{ "plugins",          G_STRUCT_OFFSET(GsurfSettings, plugins) },
		{ "smooth_scrolling", G_STRUCT_OFFSET(GsurfSettings, smooth_scrolling) },
		{ "caret_browsing",   G_STRUCT_OFFSET(GsurfSettings, caret_browsing) },
		{ "site_quirks",      G_STRUCT_OFFSET(GsurfSettings, site_quirks) },
		{ "developer_extras", G_STRUCT_OFFSET(GsurfSettings, developer_extras) },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(fields); i++)
		if (g_strcmp0(name, fields[i].name) == 0)
			return &G_STRUCT_MEMBER(gboolean, s, fields[i].offset);
	return NULL;
}

/* toggle-setting NAME: flip a boolean web engine setting for this view,
 * as the toggles module's keys do. */
static gboolean
cmd_toggle_setting(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	GsurfConfig *config = gsurf_config_get_default();
	gboolean *field;

	(void)window;
	(void)data;
	if (!need_view(view, "toggle-setting", error))
		return FALSE;
	if (config == NULL || config->settings == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"toggle-setting: there is no configuration");
		return FALSE;
	}
	field = setting_field(config->settings, args);
	if (field == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"toggle-setting: '%s' is not a setting (javascript, images, webgl, webaudio, "
			"media_stream, webrtc, plugins, smooth_scrolling, caret_browsing, site_quirks, "
			"developer_extras)", args);
		return FALSE;
	}
	*field = !*field;
	/* The page's rules and per-site settings stay in force over it. */
	gsurf_view_reapply_settings(view);
	return TRUE;
}

/* ================================================================== */
/* Media and spelling (since 0.9.0; docs/media.org)                     */
/* ================================================================== */

/* tab-mute-toggle: mute or unmute this view's page (#GsurfView:muted),
 * and say which in the echo area. */
static gboolean
cmd_tab_mute_toggle(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                    GError **error)
{
	gboolean muted;

	(void)args;
	(void)data;
	if (!need_view(view, "tab-mute-toggle", error))
		return FALSE;
	muted = gsurf_view_toggle_muted(view);
	gsurf_prompt_message(window, muted ? "Muted" : "Unmuted");
	return TRUE;
}

/* spell-check-toggle: spell checking on or off for every web context at
 * once (browser.spell_check), and say which. */
static gboolean
cmd_spell_check_toggle(GsurfWindow *window, GsurfView *view, const gchar *args,
                       gpointer data, GError **error)
{
	(void)view;
	(void)args;
	(void)data;
	if (gsurf_config_get_default() == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"spell-check-toggle: there is no configuration");
		return FALSE;
	}
	gsurf_prompt_message(window, gsurf_spell_check_toggle()
		? "Spell checking on" : "Spell checking off");
	return TRUE;
}

/* ================================================================== */
/* The minibuffer actions (since 0.7.0; docs/minibuffer.org)           */
/* ================================================================== */

/* What a pending prompt acts on: the view it was asked from (a ref, so it
 * outlives a closed tab safely) and its window (weak). */
typedef struct {
	GsurfWindow *window;
	GsurfView   *view;
	gint         action;
	gchar       *path;     /* the file an export writes */
} Ctx;

static Ctx *
ctx_new(GsurfWindow *window, GsurfView *view, gint action)
{
	Ctx *ctx = g_new0(Ctx, 1);

	ctx->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&ctx->window);
	ctx->view = view != NULL ? g_object_ref(view) : NULL;
	ctx->action = action;
	return ctx;
}

static void
ctx_free(gpointer data)
{
	Ctx *ctx = data;

	if (ctx->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(ctx->window), (gpointer *)&ctx->window);
	g_clear_object(&ctx->view);
	g_free(ctx->path);
	g_free(ctx);
}

/* ctx_free() as a signal handler's data destroy. */
static void
ctx_closure_free(gpointer data, GClosure *closure)
{
	(void)closure;
	ctx_free(data);
}

/* Show @text in @ctx's echo area. */
static void
say(Ctx *ctx, const gchar *text)
{
	gsurf_prompt_message(ctx->window, text);
}

/* --- Paths --- */

gboolean
gsurf_commands_is_path(const gchar *input)
{
	if (input == NULL)
		return FALSE;
	return input[0] == '/' || input[0] == '~' || g_str_has_prefix(input, "./") ||
	       g_str_has_prefix(input, "../") || g_str_has_prefix(input, "file://");
}

/* @input with "~" and "file://" resolved to an absolute file name (a
 * relative one from the directory gsurf was launched in, as everywhere:
 * the process itself works in its runtime directory). NULL for a file://
 * address that names no local file ("file://", another host). */
static gchar *
expand_path(const gchar *input)
{
	if (g_str_has_prefix(input, "file://")) {
		g_autofree gchar *host = NULL;
		g_autofree gchar *file = g_filename_from_uri(input, &host, NULL);

		if (host != NULL && g_ascii_strcasecmp(host, "localhost") != 0)
			return NULL;
		return g_steal_pointer(&file);
	}
	return gsurf_resolve_path(input);
}

/* The partial name of a file:// address, decoded. Completion may have
 * ended the input inside an escape or a character ("caf%C3"): that part
 * is left out. */
static gchar *
decode_partial(const gchar *escaped)
{
	g_autofree gchar *raw = g_strdup(escaped);
	gchar *name = g_uri_unescape_string(raw, NULL);
	const gchar *end = NULL;

	if (name == NULL && strrchr(raw, '%') != NULL) {
		*strrchr(raw, '%') = '\0';
		name = g_uri_unescape_string(raw, NULL);
	}
	if (name == NULL)
		return g_strdup(escaped);
	if (!g_utf8_validate(name, -1, &end))
		name[end - name] = '\0';
	return name;
}

/* A directory entry and how well it matched the partial name. */
typedef struct {
	GsurfPromptCandidate *candidate;
	gint                  score;
} ScoredEntry;

/* Best score first; then directories before files, then by name. */
static gint
compare_entries(gconstpointer a, gconstpointer b)
{
	const ScoredEntry *ea = a;
	const ScoredEntry *eb = b;
	gboolean da = g_str_has_suffix(ea->candidate->value, "/");
	gboolean db = g_str_has_suffix(eb->candidate->value, "/");

	if (ea->score != eb->score)
		return ea->score > eb->score ? -1 : 1;
	if (da != db)
		return da ? -1 : 1;
	return g_utf8_collate(ea->candidate->label, eb->candidate->label);
}

GPtrArray *
gsurf_commands_complete_file(const gchar *input)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	g_autofree gchar *typed_dir = NULL;    /* the directory as typed, with its "/" */
	g_autofree gchar *base = NULL;         /* the partial name after it */
	g_autofree gchar *dir_path = NULL;
	g_autoptr(GArray) found = g_array_new(FALSE, FALSE, sizeof(ScoredEntry));
	gboolean uri;
	const gchar *slash;
	guint i;
	const gchar *name;
	GDir *dir;

	if (input == NULL || !gsurf_commands_is_path(input))
		return out;

	/* 1. Split "~/Down" into "~/" and "Down"; "~" alone is "~/". */
	if (g_strcmp0(input, "~") == 0) {
		typed_dir = g_strdup("~/");
		base = g_strdup("");
	} else {
		/* "~name" with no slash yet (a user's home, not supported)
		 * has no directory part to list */
		slash = strrchr(input, '/');
		if (slash == NULL)
			return out;
		typed_dir = g_strndup(input, (gsize)(slash - input) + 1);
		base = g_strdup(slash + 1);
	}
	dir_path = expand_path(typed_dir);
	if (dir_path == NULL)
		return out;     /* "file://", or a file of another host */
	/* A file:// address stays one: its names are percent-encoded. */
	uri = g_str_has_prefix(input, "file://");
	if (uri) {
		g_autofree gchar *escaped = g_steal_pointer(&base);

		base = decode_partial(escaped);
	}

	/* 2. The entries the partial name matches fuzzily ("dl" finds
	 * Downloads); hidden ones only, once it starts with ".". */
	dir = g_dir_open(dir_path, 0, NULL);
	if (dir == NULL)
		return out;
	while ((name = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *full = NULL;
		g_autofree gchar *label = NULL;
		g_autofree gchar *value = NULL;
		gboolean is_dir;
		ScoredEntry entry;

		/* a leading "." means hidden entries, and only those */
		if ((name[0] == '.') != (base[0] == '.'))
			continue;
		entry.score = gsurf_prompt_fuzzy_match(name, base, NULL);
		if (entry.score < 0)
			continue;
		full = g_build_filename(dir_path, name, NULL);
		is_dir = g_file_test(full, G_FILE_TEST_IS_DIR);
		label = is_dir ? g_strconcat(name, "/", NULL) : g_strdup(name);
		if (uri) {
			g_autofree gchar *escaped = g_uri_escape_string(label,
				G_URI_RESERVED_CHARS_ALLOWED_IN_PATH, FALSE);

			value = g_strconcat(typed_dir, escaped, NULL);
		} else {
			value = g_strconcat(typed_dir, label, NULL);
		}
		entry.candidate = gsurf_prompt_candidate_new(label, NULL, value,
			is_dir ? "#89b4fa" : NULL);
		g_array_append_val(found, entry);
	}
	g_dir_close(dir);

	/* 3. Best match first (with no partial name every score is 0:
	 * directories, then files, by name). */
	g_array_sort(found, compare_entries);
	for (i = 0; i < found->len; i++)
		g_ptr_array_add(out, g_array_index(found, ScoredEntry, i).candidate);
	return out;
}

/* --- History --- */

gboolean
gsurf_commands_parse_history_line(const gchar *line, gssize length, gchar **uri,
                                  gchar **title, gint64 *epoch)
{
	const gchar *fields[3];
	gsize lengths[3];
	const gchar *p, *end;
	guint64 seconds = 0;
	guint n = 0;

	if (uri != NULL)
		*uri = NULL;
	if (title != NULL)
		*title = NULL;
	if (epoch != NULL)
		*epoch = 0;
	if (line == NULL)
		return FALSE;

	/* 1. The bytes of the record: without a CRLF file's carriage return;
	 *    a nul byte or invalid UTF-8 (a torn or foreign write) is corrupt. */
	end = line + (length < 0 ? (gssize)strlen(line) : length);
	if (end > line && end[-1] == '\r')
		end--;
	if (end == line || memchr(line, '\0', (gsize)(end - line)) != NULL ||
	    !g_utf8_validate(line, end - line, NULL))
		return FALSE;

	/* 2. Split on tabs: the writer percent-encodes tabs in URIs and turns
	 *    them into spaces in titles, so every tab is a separator; a fourth
	 *    field means the line is not one of ours. */
	p = line;
	for (;;) {
		const gchar *tab = memchr(p, '\t', (gsize)(end - p));

		if (n == G_N_ELEMENTS(fields))
			return FALSE;
		fields[n] = p;
		lengths[n] = (gsize)((tab != NULL ? tab : end) - p);
		n++;
		if (tab == NULL)
			break;
		p = tab + 1;
	}
	if (lengths[0] == 0)
		return FALSE;

	/* 3. The epoch: plain decimal seconds; anything else (an empty field
	 *    of a partial write, a sign, garbage) makes the record corrupt. */
	if (n == 3) {
		g_autofree gchar *text = g_strndup(fields[2], lengths[2]);

		if (!g_ascii_string_to_unsigned(text, 10, 0, G_MAXINT64, &seconds, NULL))
			return FALSE;
	}

	/* 4. Hand out what the caller asked for. */
	if (uri != NULL)
		*uri = g_strndup(fields[0], lengths[0]);
	if (title != NULL && n >= 2 && lengths[1] > 0)
		*title = g_strndup(fields[1], lengths[1]);
	if (epoch != NULL)
		*epoch = (gint64)seconds;
	return TRUE;
}

GPtrArray *
gsurf_commands_read_history(const gchar *path, guint limit)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	g_autofree gchar *default_path = NULL;
	g_autofree gchar *data = NULL;
	const gchar *end, *line_end;
	gsize length = 0;

	if (path == NULL)
		path = default_path = g_build_filename(g_get_user_data_dir(), "gsurf", "history", NULL);
	if (!g_file_get_contents(path, &data, &length, NULL))
		return out;

	/* The newest line last in the file comes first; one entry per URI.
	 * Walk the lines backwards by hand: a nul byte in a corrupt record
	 * must not hide the records after it. */
	line_end = data + length;
	while (line_end > data && out->len < limit) {
		g_autofree gchar *uri = NULL;
		g_autofree gchar *title = NULL;

		end = line_end;
		while (line_end > data && line_end[-1] != '\n')
			line_end--;
		/* [line_end, end) is one line; step over its newline next time. */
		if (!gsurf_commands_parse_history_line(line_end, end - line_end, &uri, &title, NULL) ||
		    g_hash_table_contains(seen, uri)) {
			if (line_end > data)
				line_end--;
			continue;
		}
		g_ptr_array_add(out, gsurf_prompt_candidate_new(title != NULL ? title : uri,
			uri, uri, NULL));
		g_hash_table_add(seen, ((GsurfPromptCandidate *)g_ptr_array_index(out,
			out->len - 1))->value);
		if (line_end > data)
			line_end--;
	}
	return out;
}

/* The history file the history module writes to (its `file`,
 * config->modules.history.file), or NULL for the default; "" (logging
 * off) also gives the default, the file a previous run may have left. */
static gchar *
history_path(void)
{
	GsurfConfig *config = gsurf_config_get_default();
	const gchar *file = config != NULL ? config->modules.history.file : NULL;

	if (file != NULL && *file != '\0')
		return expand_path(file);
	return NULL;
}

/* --- find-file --- */

#define HISTORY_LIMIT 2000
#define MATCH_LIMIT   200

/* find-file's candidates: a path completes as file names; anything else
 * offers itself first (what RET opens), then the history matching it. */
static GPtrArray *
find_file_complete(const gchar *input, gpointer user_data)
{
	GPtrArray *history = user_data;
	GPtrArray *out;
	g_autoptr(GArray) hits = NULL;
	guint i;

	if (gsurf_commands_is_path(input))
		return gsurf_commands_complete_file(input);

	out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	if (input != NULL && *input != '\0') {
		gboolean url = strchr(input, ' ') == NULL &&
			(strchr(input, '.') != NULL || strchr(input, ':') != NULL);

		g_ptr_array_add(out, gsurf_prompt_candidate_new(input,
			url ? "open" : "search", input, "#a6e3a1"));
	}
	hits = gsurf_prompt_filter(history, input);
	for (i = 0; i < hits->len && i < MATCH_LIMIT; i++)
		g_ptr_array_add(out, gsurf_prompt_candidate_copy(
			g_ptr_array_index(history, g_array_index(hits, guint, i))));
	return out;
}

static void
on_find_file(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;
	g_autofree gchar *uri = NULL;

	(void)request;
	if (value == NULL || *value == '\0' || ctx->view == NULL)
		return;
	/* A file by its path; anything else, file:// addresses with their
	 * query and fragment too, as the address bar reads it. */
	if (gsurf_commands_is_path(value) && !g_str_has_prefix(value, "file://")) {
		g_autofree gchar *file = expand_path(value);

		uri = g_filename_to_uri(file, NULL, NULL);
	} else {
		uri = rewrite(value);
	}
	if (uri == NULL)
		return;
	if (ctx->action == GSURF_ACTION_FIND_FILE_NEW_TAB) {
		if (!gsurf_view_request_new_view(ctx->view, uri, FALSE))
			say(ctx, "find-file: this host opens no new tabs");
		return;
	}
	gsurf_view_load_uri(ctx->view, uri);
}

static void
find_file(GsurfWindow *window, GsurfView *view, gint action)
{
	g_autoptr(GsurfPromptRequest) req = gsurf_prompt_request_new(
		action == GSURF_ACTION_FIND_FILE_NEW_TAB ? "Find file in new tab: " : "Find file: ",
		GSURF_PROMPT_CATEGORY_URL);
	g_autofree gchar *path = history_path();

	gsurf_prompt_request_set_completer(req, find_file_complete,
		gsurf_commands_read_history(path, HISTORY_LIMIT), (GDestroyNotify)g_ptr_array_unref);
	g_signal_connect_data(req, "finished", G_CALLBACK(on_find_file),
		ctx_new(window, view, action), ctx_closure_free, 0);
	gsurf_prompt_read(window, req);
}

/* --- Buffers --- */

/* Where a view is: its window, and with a layout its group (wmux window)
 * index, -1 for none. */
typedef struct {
	GsurfWindow *window;
	gint         group;
	gchar       *group_name;
} Place;

static void
find_place(GsurfView *view, Place *place)
{
	GsurfApplication *app = gsurf_module_manager_get_application(gsurf_module_manager_get_default());
	GPtrArray *windows = app != NULL ? gsurf_application_get_windows(app) : NULL;
	guint64 id = gsurf_view_get_id(view);
	guint w, v, g;

	place->window = NULL;
	place->group = -1;
	place->group_name = NULL;
	for (w = 0; windows != NULL && w < windows->len && place->window == NULL; w++) {
		GsurfWindow *window = g_ptr_array_index(windows, w);

		for (v = 0; v < gsurf_window_get_n_views(window); v++)
			if (gsurf_window_get_nth_view(window, v) == view)
				place->window = window;
	}
	if (place->window != NULL && gsurf_window_get_layout(place->window) != NULL) {
		g_autoptr(GPtrArray) groups = gsurf_window_layout_list_groups(
			gsurf_window_get_layout(place->window), place->window);

		for (g = 0; groups != NULL && g < groups->len; g++) {
			GsurfLayoutGroup *group = g_ptr_array_index(groups, g);
			guint n = 0, i;
			const guint64 *ids = gsurf_layout_group_get_view_ids(group, &n);

			for (i = 0; i < n; i++) {
				if (ids[i] == id) {
					place->group = (gint)gsurf_layout_group_get_index(group);
					place->group_name = g_strdup(gsurf_layout_group_get_name(group));
				}
			}
		}
	}
}

/* Every view of every window, as buffer candidates (value: the view id).
 * @current goes last unless @current_first, so the default (the first)
 * is "another buffer", as Emacs's switch-to-buffer. */
static GPtrArray *
buffer_candidates(GsurfView *current, gboolean current_first, guint *current_index)
{
	GsurfApplication *app = gsurf_module_manager_get_application(gsurf_module_manager_get_default());
	GPtrArray *windows = app != NULL ? gsurf_application_get_windows(app) : NULL;
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	g_autoptr(GPtrArray) views = g_ptr_array_new();
	guint w, v, start = 0, i;

	for (w = 0; windows != NULL && w < windows->len; w++) {
		GsurfWindow *window = g_ptr_array_index(windows, w);

		for (v = 0; v < gsurf_window_get_n_views(window); v++)
			g_ptr_array_add(views, gsurf_window_get_nth_view(window, v));
	}
	/* Rotate: the views after the current one come first. */
	for (i = 0; i < views->len; i++)
		if (g_ptr_array_index(views, i) == current)
			start = current_first ? i : i + 1;
	for (i = 0; i < views->len; i++) {
		GsurfView *view = g_ptr_array_index(views, (start + i) % views->len);
		const gchar *title = gsurf_view_get_title(view);
		const gchar *uri = gsurf_view_get_uri(view);
		const gchar *container_id = gsurf_view_get_container_id(view);
		GsurfContainer *container = container_id != NULL
			? gsurf_container_registry_lookup(gsurf_container_registry_get_default(),
				container_id) : NULL;
		g_autofree gchar *value = g_strdup_printf("%" G_GUINT64_FORMAT, gsurf_view_get_id(view));
		g_autofree gchar *detail = NULL;
		Place place;

		find_place(view, &place);
		detail = place.group >= 0
			? g_strdup_printf("%s  [%d:%s]", uri != NULL ? uri : "", place.group,
				place.group_name != NULL ? place.group_name : "")
			: g_strdup(uri != NULL ? uri : "");
		g_free(place.group_name);
		if (view == current && current_index != NULL)
			*current_index = out->len;
		g_ptr_array_add(out, gsurf_prompt_candidate_new(
			title != NULL && *title != '\0' ? title : (uri != NULL ? uri : "(untitled)"),
			detail, value, container != NULL ? gsurf_container_get_color(container) : NULL));
	}
	return out;
}

/* Make @view the visible one: its window, its wmux window, the view. */
static void
switch_to_view(GsurfView *view)
{
	Place place;
	GsurfWindowLayout *layout;

	find_place(view, &place);
	g_free(place.group_name);
	if (place.window == NULL)
		return;
	layout = gsurf_window_get_layout(place.window);
	if (layout != NULL && place.group >= 0)
		gsurf_window_layout_select_group(layout, place.window, (guint)place.group);
	gsurf_window_set_active_view(place.window, view);
	gsurf_window_present(place.window);
}

/* The view a buffer candidate's value names, or NULL. */
static GsurfView *
view_of(const gchar *value)
{
	guint64 id = 0;

	if (value == NULL || !g_ascii_string_to_unsigned(value, 10, 1, G_MAXUINT64, &id, NULL))
		return NULL;
	return gsurf_view_lookup(id);
}

/* Close @view in its window; never a window's last view. */
static gboolean
kill_view(GsurfView *view, gchar **error_text)
{
	Place place;

	find_place(view, &place);
	g_free(place.group_name);
	if (place.window == NULL)
		return FALSE;
	if (gsurf_window_get_n_views(place.window) < 2) {
		*error_text = g_strdup("Cannot kill the last tab of a window");
		return FALSE;
	}
	gsurf_window_remove_view(place.window, view);
	return TRUE;
}

static void
on_switch_buffer(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	GsurfView *view = view_of(value);

	(void)request;
	(void)user_data;
	if (view != NULL)
		switch_to_view(view);
}

static void
on_kill_buffer(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;
	GsurfView *view = view_of(value);
	g_autofree gchar *error_text = NULL;

	(void)request;
	if (view != NULL && !kill_view(view, &error_text) && error_text != NULL)
		say(ctx, error_text);
}

/* The buffer list's x: kill the marked tabs, then list what is left. */
static void
on_list_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
               gpointer user_data)
{
	Ctx *ctx = user_data;
	g_autoptr(GPtrArray) left = NULL;
	guint i, killed = 0;

	if (g_strcmp0(action, "kill") != 0)
		return;
	for (i = 0; values != NULL && values[i] != NULL; i++) {
		GsurfView *view = view_of(values[i]);
		g_autofree gchar *error_text = NULL;

		if (view == NULL)
			continue;
		if (kill_view(view, &error_text))
			killed++;
		else if (error_text != NULL)
			say(ctx, error_text);
	}
	left = buffer_candidates(ctx->view, TRUE, NULL);
	gsurf_prompt_request_set_candidates(request, left);
	if (killed > 0) {
		g_autofree gchar *text = g_strdup_printf("Killed %u tab%s", killed,
			killed == 1 ? "" : "s");

		say(ctx, text);
	}
}

static void
buffers(GsurfWindow *window, GsurfView *view, gint action)
{
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) candidates = NULL;
	guint current = 0;
	guint i;

	switch (action) {
	case GSURF_ACTION_SWITCH_BUFFER:
		req = gsurf_prompt_request_new("Switch to buffer: ", GSURF_PROMPT_CATEGORY_BUFFER);
		candidates = buffer_candidates(view, FALSE, NULL);
		gsurf_prompt_request_set_require_match(req, TRUE);
		g_signal_connect(req, "finished", G_CALLBACK(on_switch_buffer), NULL);
		break;
	case GSURF_ACTION_KILL_BUFFER:
		req = gsurf_prompt_request_new("Kill buffer: ", GSURF_PROMPT_CATEGORY_BUFFER);
		candidates = buffer_candidates(view, TRUE, &current);
		gsurf_prompt_request_set_require_match(req, TRUE);
		g_signal_connect_data(req, "finished", G_CALLBACK(on_kill_buffer),
			ctx_new(window, view, action), ctx_closure_free, 0);
		break;
	case GSURF_ACTION_LIST_BUFFERS:
	default:
		req = gsurf_prompt_request_new("Buffers", GSURF_PROMPT_CATEGORY_BUFFER);
		candidates = buffer_candidates(view, TRUE, &current);
		gsurf_prompt_request_set_list_mode(req, TRUE);
		gsurf_prompt_request_set_require_match(req, TRUE);
		g_signal_connect(req, "finished", G_CALLBACK(on_switch_buffer), NULL);
		g_signal_connect_data(req, "action", G_CALLBACK(on_list_action),
			ctx_new(window, view, action), ctx_closure_free, 0);
		break;
	}
	for (i = 0; i < candidates->len; i++)
		gsurf_prompt_request_add_candidate(req,
			gsurf_prompt_candidate_copy(g_ptr_array_index(candidates, i)));
	gsurf_prompt_request_set_selected(req, current);
	gsurf_prompt_read(window, req);
}

/* --- Saving and printing --- */

static void
on_exported(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Ctx *ctx = user_data;
	g_autoptr(GError) error = NULL;
	const gchar *path = ctx->path;

	if (gsurf_view_export_finish(GSURF_VIEW(source), result, &error)) {
		g_autofree gchar *text = ctx->action == GSURF_ACTION_PRINT
			? g_strdup("Printed")
			: g_strdup_printf("Wrote %s", path != NULL ? path : "the file");

		say(ctx, text);
	} else if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		g_autofree gchar *text = g_strdup_printf("%s failed: %s",
			ctx->action == GSURF_ACTION_SAVE_PAGE ? "Saving" : "Printing", error->message);

		say(ctx, text);
	}
	ctx_free(ctx);
}

/* Writes the view to @path (an absolute file name; NULL: the printer),
 * shown to the user as @shown. */
static void
export_to(Ctx *ctx, GsurfViewExport kind, const gchar *path, const gchar *shown)
{
	Ctx *copy = ctx_new(ctx->window, ctx->view, ctx->action);

	copy->path = g_strdup(shown);
	gsurf_view_export_async(ctx->view, kind, path, NULL, on_exported, copy);
}

static void
export_file(Ctx *ctx, const gchar *path, const gchar *shown)
{
	export_to(ctx, ctx->action == GSURF_ACTION_SAVE_PAGE ? GSURF_VIEW_EXPORT_MHTML
	                                                     : GSURF_VIEW_EXPORT_PDF,
		path, shown);
}

/* The answer to "overwrite?": the file's name is on the request. */
static void
on_overwrite(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;

	if (ctx->view == NULL)
		return;
	if (g_strcmp0(value, "yes") == 0)
		export_file(ctx, g_object_get_data(G_OBJECT(request), "gsurf-path"), ctx->path);
	else
		say(ctx, "Not written");
}

/* Asks before the existing @path (shown as @shown) is replaced. Nothing
 * waits: like the file name, the answer arrives whenever it is given. */
static void
confirm_overwrite(Ctx *ctx, const gchar *path, const gchar *shown)
{
	g_autofree gchar *prompt = g_strdup_printf("%s exists; overwrite it? ", shown);
	g_autoptr(GsurfPromptRequest) req = gsurf_prompt_request_new(prompt,
		GSURF_PROMPT_CATEGORY_TEXT);
	Ctx *copy = ctx_new(ctx->window, ctx->view, ctx->action);

	copy->path = g_strdup(shown);
	g_object_set_data_full(G_OBJECT(req), "gsurf-path", g_strdup(path), g_free);
	/* "no" is what a bare RET answers. */
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("no", NULL, NULL, NULL));
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("yes", NULL, NULL, NULL));
	gsurf_prompt_request_set_require_match(req, TRUE);
	g_signal_connect_data(req, "finished", G_CALLBACK(on_overwrite), copy,
		ctx_closure_free, 0);
	gsurf_prompt_read(ctx->window, req);
}

static void
on_export_file(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;
	g_autofree gchar *path = NULL;

	(void)request;
	if (value == NULL || *value == '\0' || ctx->view == NULL)
		return;
	path = expand_path(value);
	if (path == NULL || g_file_test(path, G_FILE_TEST_IS_DIR)) {
		g_autofree gchar *text = g_strdup_printf("%s is %s; not written", value,
			path == NULL ? "no local file" : "a directory");

		say(ctx, text);
	} else if (g_file_test(path, G_FILE_TEST_EXISTS)) {
		confirm_overwrite(ctx, path, value);
	} else {
		export_file(ctx, path, value);
	}
}

static GPtrArray *
file_complete(const gchar *input, gpointer user_data)
{
	(void)user_data;
	return gsurf_commands_complete_file(input);
}

/* "~/Downloads/<title>.EXT", the title made safe for a file name. */
static gchar *
default_file(GsurfView *view, const gchar *extension)
{
	return gsurf_commands_default_file(gsurf_view_get_title(view), extension);
}

gchar *
gsurf_commands_default_file(const gchar *title, const gchar *extension)
{
	const gchar *downloads = g_get_user_special_dir(G_USER_DIRECTORY_DOWNLOAD);
	const gchar *home = g_get_home_dir();
	g_autofree gchar *name = g_utf8_make_valid(
		title != NULL && *title != '\0' ? title : "page", -1);
	g_autofree gchar *dir = NULL;
	const gchar *end = NULL;

	g_strdelimit(name, "/\\:*?\"<>|\n\r\t", '_');
	/* at most 80 bytes, cut at a character boundary: a cut inside a
	 * multi-byte character left an invalid file name */
	if (strlen(name) > 80) {
		g_utf8_validate(name, 80, &end);
		name[end - name] = '\0';
	}
	dir = g_strdup(downloads != NULL ? downloads : home);
	if (g_str_has_prefix(dir, home))
		return g_strdup_printf("~%s/%s.%s", dir + strlen(home), name, extension);
	return g_strdup_printf("%s/%s.%s", dir, name, extension);
}

static void
export_page(GsurfWindow *window, GsurfView *view, gint action)
{
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autofree gchar *initial = NULL;

	if (action == GSURF_ACTION_PRINT) {
		Ctx *ctx = ctx_new(window, view, action);

		export_to(ctx, GSURF_VIEW_EXPORT_PRINT, NULL, NULL);
		ctx_free(ctx);
		return;
	}
	req = gsurf_prompt_request_new(action == GSURF_ACTION_SAVE_PAGE ? "Save page to: "
	                                                                : "Print to PDF: ",
		GSURF_PROMPT_CATEGORY_FILE);
	initial = default_file(view, action == GSURF_ACTION_SAVE_PAGE ? "mhtml" : "pdf");
	gsurf_prompt_request_set_initial(req, initial);
	gsurf_prompt_request_set_completer(req, file_complete, NULL, NULL);
	/* The name as written: a match is another, existing file. */
	gsurf_prompt_request_set_prefer_input(req, TRUE);
	g_signal_connect_data(req, "finished", G_CALLBACK(on_export_file),
		ctx_new(window, view, action), ctx_closure_free, 0);
	gsurf_prompt_read(window, req);
}

/* --- M-x --- */

static void
run_and_report(Ctx *ctx, const gchar *line)
{
	g_autoptr(GError) error = NULL;

	if (!gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
	                                          ctx->window, ctx->view, line, &error))
		say(ctx, error->message);
}

static void
on_command_args(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;
	const gchar *name = g_object_get_data(G_OBJECT(request), "gsurf-command");
	g_autofree gchar *line = NULL;

	if (value == NULL || *value == '\0')
		return;
	line = g_strdup_printf("%s %s", name, value);
	run_and_report(ctx, line);
}

static void
on_command(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GPtrArray) commands = NULL;
	guint i;

	(void)request;
	if (value == NULL || *value == '\0')
		return;

	/* A command that needs arguments asks for them next. */
	if (strchr(value, ' ') == NULL) {
		commands = gsurf_module_manager_list_commands(mgr);
		for (i = 0; i < commands->len; i++) {
			GsurfKeybindHelp *row = g_ptr_array_index(commands, i);

			if (g_strcmp0(row->key, value) == 0 && g_strcmp0(row->source, "takes-args") == 0) {
				g_autofree gchar *prompt = g_strdup_printf("%s: ", value);
				g_autoptr(GsurfPromptRequest) args = gsurf_prompt_request_new(prompt,
					GSURF_PROMPT_CATEGORY_TEXT);

				g_object_set_data_full(G_OBJECT(args), "gsurf-command", g_strdup(value),
					g_free);
				/* Profiles for keymap-profile; anything for the rest. */
				if (g_strcmp0(value, "keymap-profile") == 0) {
					g_auto(GStrv) names = gsurf_keymap_manager_list_profiles(
						gsurf_keymap_manager_get_default());
					guint n;

					for (n = 0; names[n] != NULL; n++)
						gsurf_prompt_request_add_candidate(args, gsurf_prompt_candidate_new(
							names[n], gsurf_keymap_manager_get_profile_description(
								gsurf_keymap_manager_get_default(), names[n]),
							names[n], NULL));
				}
				g_signal_connect_data(args, "finished", G_CALLBACK(on_command_args),
					ctx_new(ctx->window, ctx->view, ctx->action), ctx_closure_free, 0);
				gsurf_prompt_read(ctx->window, args);
				return;
			}
		}
	}
	run_and_report(ctx, value);
}

static void
execute_command_prompt(GsurfWindow *window, GsurfView *view, gint action)
{
	g_autoptr(GsurfPromptRequest) req = gsurf_prompt_request_new("M-x ",
		GSURF_PROMPT_CATEGORY_COMMAND);
	g_autoptr(GPtrArray) commands = gsurf_module_manager_list_commands(
		gsurf_module_manager_get_default());
	guint i;

	for (i = 0; i < commands->len; i++) {
		GsurfKeybindHelp *row = g_ptr_array_index(commands, i);

		gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(row->key,
			row->description, row->key,
			g_strcmp0(row->action, "command") == 0 ? "#cba6f7" : NULL));
	}
	g_signal_connect_data(req, "finished", G_CALLBACK(on_command),
		ctx_new(window, view, action), ctx_closure_free, 0);
	gsurf_prompt_read(window, req);
}

gboolean
gsurf_commands_perform_action(GsurfWindow *window, GsurfView *view, gint action)
{
	g_autoptr(GError) held = NULL;

	/* The host's own key handler comes here without the module manager:
	 * a synthetic key is refused what a program is refused. */
	if (!gsurf_remote_check_command(view, gsurf_action_to_string((GsurfAction)action), &held)) {
		gsurf_keymap_manager_show_message(gsurf_keymap_manager_get_default(), window,
			held->message);
		return TRUE;
	}
	switch (action) {
	case GSURF_ACTION_FIND_FILE:
	case GSURF_ACTION_FIND_FILE_NEW_TAB:
		find_file(window, view, action);
		return TRUE;
	case GSURF_ACTION_SWITCH_BUFFER:
	case GSURF_ACTION_KILL_BUFFER:
	case GSURF_ACTION_LIST_BUFFERS:
		buffers(window, view, action);
		return TRUE;
	case GSURF_ACTION_SAVE_PAGE:
	case GSURF_ACTION_PRINT_PDF:
	case GSURF_ACTION_PRINT:
		if (view == NULL)
			return FALSE;
		export_page(window, view, action);
		return TRUE;
	case GSURF_ACTION_EXECUTE_COMMAND:
		execute_command_prompt(window, view, action);
		return TRUE;
	default:
		return FALSE;
	}
}

/* --- describe-bindings --- */

/* RET on a binding: run what it is bound to, as pressing its keys would
 * (an action name or a command line). A binding without a command (a
 * module key reported only for help) says so instead. */
static void
on_describe_binding(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;
	g_autoptr(GError) error = NULL;

	(void)request;
	if (value == NULL)
		return;
	if (*value == '\0') {
		say(ctx, "That key runs no command of its own (a module handles it)");
		return;
	}
	if (!gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
			ctx->window, ctx->view, value, &error)) {
		g_autofree gchar *text = g_strdup_printf("%s: %s", value,
			error != NULL ? error->message : "failed");

		say(ctx, text);
	}
}

/*
 * describe-bindings: every key binding in effect, searchable, as Emacs's
 * describe-bindings with embark: the active keymap profile's sequences
 * (leader ones included: "SPC b b"), the config's keybinds: table and
 * each active module's keys (gsurf_module_manager_collect_keybinds()).
 * A candidate's name is the key, its detail what it does, the command
 * and where the binding comes from, so the input matches any of them
 * ("buffer", "C-x", "wmux"). RET runs the binding's command.
 */
static gboolean
cmd_describe_bindings(GsurfWindow *window, GsurfView *view, const gchar *args,
                      gpointer data, GError **error)
{
	g_autoptr(GPtrArray) rows = NULL;
	g_autoptr(GsurfPromptRequest) req = NULL;
	guint i;

	(void)args;
	(void)data;
	(void)error;
	rows = gsurf_module_manager_collect_keybinds(gsurf_module_manager_get_default());
	req = gsurf_prompt_request_new("Describe bindings: ", GSURF_PROMPT_CATEGORY_COMMAND);
	gsurf_prompt_request_set_require_match(req, TRUE);
	for (i = 0; i < rows->len; i++) {
		GsurfKeybindHelp *row = g_ptr_array_index(rows, i);
		const gchar *description = gsurf_keybind_help_get_description(row);
		const gchar *command = gsurf_keybind_help_get_action(row);
		const gchar *source = gsurf_keybind_help_get_source(row);
		g_autofree gchar *detail = NULL;
		g_autofree gchar *key = NULL;

		/* Every key in one notation, Emacs's ("C-r", not "Ctrl+r"), so
		 * "C-r" finds the core key as it finds the profile's chords; a
		 * key that does not parse (a module's own help text) stays. */
		key = g_strstr_len(gsurf_keybind_help_get_key(row), -1, " ") == NULL
			? gsurf_keyseq_normalize_key(gsurf_keybind_help_get_key(row), NULL) : NULL;
		if (key == NULL)
			key = g_strdup(gsurf_keybind_help_get_key(row));

		/* "Switch buffer  switch-buffer  [keymap:doom]": the command
		 * only when the description does not already say it. */
		detail = g_strdup_printf("%s%s%s  [%s]",
			description != NULL ? description : "",
			command != NULL && g_strcmp0(command, description) != 0 ? "  " : "",
			command != NULL && g_strcmp0(command, description) != 0 ? command : "",
			source != NULL ? source : "core");
		gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(
			key, detail, command != NULL ? command : "", NULL));
	}
	g_signal_connect_data(req, "finished", G_CALLBACK(on_describe_binding),
		ctx_new(window, view, GSURF_ACTION_NONE), ctx_closure_free, 0);
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* --- edit-in-editor (since 0.10.0, docs/edit-in-editor.org) --- */

/* edit-in-editor: the focused text field in $EDITOR. Asynchronous: the
 * outcome (written back, on the clipboard, or why not) goes to the echo
 * area, so the command itself only needs a view. */
static gboolean
cmd_edit_in_editor(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	(void)args;
	(void)data;
	if (!need_view(view, "edit-in-editor", error))
		return FALSE;
	gsurf_edit_field_in_editor_async(view, window, NULL, NULL, NULL);
	return TRUE;
}

void
gsurf_commands_register_core(GsurfModuleManager *manager)
{
	gsurf_module_manager_register_command(manager, "inspector",
		"Show the web inspector of this view",
		GSURF_COMMAND_NONE, cmd_inspector, NULL, NULL);
	gsurf_module_manager_register_command(manager, "toggle-setting",
		"Flip a web engine setting for this view (javascript, images, webgl, ...)",
		GSURF_COMMAND_TAKES_ARGS, cmd_toggle_setting, NULL, NULL);
	gsurf_module_manager_register_command(manager, "open",
		"Load a URL (or search for the words) in this view",
		GSURF_COMMAND_TAKES_ARGS, cmd_open, NULL, NULL);
	gsurf_module_manager_register_command(manager, "tab-open",
		"Open a URL (or search for the words) in a new tab",
		GSURF_COMMAND_TAKES_ARGS, cmd_tab_open, NULL, NULL);
	gsurf_module_manager_register_command(manager, "layout-command",
		"Run a window layout command (wmux: split-window -h, select-pane -L, ...)",
		GSURF_COMMAND_TAKES_ARGS, cmd_layout_command, NULL, NULL);
	gsurf_module_manager_register_command(manager, "keymap-profile",
		"Switch keymap profiles (default, vim, doom, emacs, ...)",
		GSURF_COMMAND_TAKES_ARGS, cmd_keymap_profile, NULL, NULL);
	gsurf_module_manager_register_command(manager, "js",
		"Run JavaScript in the page",
		GSURF_COMMAND_TAKES_ARGS, cmd_js, NULL, NULL);
	gsurf_module_manager_register_command(manager, "describe-bindings",
		"Search every key binding in effect (profile, core and modules) and run one",
		GSURF_COMMAND_NONE, cmd_describe_bindings, NULL, NULL);
	/* Media and spelling (since 0.9.0). */
	gsurf_module_manager_register_command(manager, "tab-mute-toggle",
		"Mute or unmute this tab's audio",
		GSURF_COMMAND_NONE, cmd_tab_mute_toggle, NULL, NULL);
	gsurf_module_manager_register_command(manager, "spell-check-toggle",
		"Turn spell checking of page fields on or off (every tab)",
		GSURF_COMMAND_NONE, cmd_spell_check_toggle, NULL, NULL);
	/* External editor (since 0.10.0). */
	gsurf_module_manager_register_command(manager, "edit-in-editor",
		"Edit the focused text field in $EDITOR",
		GSURF_COMMAND_NONE, cmd_edit_in_editor, NULL, NULL);
	/* Per-site settings (since 0.11.0, docs/site-settings.org). */
	gsurf_site_commands_register(manager);
}
