/*
 * gsurf-userscripts-module.c - Greasemonkey-style user scripts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The module surf's script.js grew into (docs/userscripts.org):
 *   - scripts: config `global`, every script in the scripts directory
 *     (`dir`, else $XDG_CONFIG_HOME/gsurf/scripts) and the config `rules`
 *     (URL pattern -> file). A script with a `// ==UserScript==` block is
 *     a user script: its @match/@include/@exclude rules, @run-at,
 *     @noframes, @require/@resource and @grant apply. A script without
 *     one is injected as is on every page (the behaviour before 0.11.0);
 *   - worlds: `@grant none` (and `@inject-into page`) runs in the page's
 *     own world, as Greasemonkey does; any real grant runs the script in
 *     an isolated WebKit script world of its own, the only world its GM
 *     message handler is registered in, so neither the page nor another
 *     script can call the GM API in its name;
 *   - the GM API's UI side: every message from a script world is
 *     untrusted input, bounded and checked against the script's grants
 *     here (values, clipboard, tabs, notifications, menu commands) or in
 *     gsurf-userscripts-net.c (GM_xmlhttpRequest, @connect);
 *   - per-tab state: which scripts are applied (tagged user scripts, so a
 *     toggle, an edit or an install takes them back), handlers, run
 *     counts and menu commands of the current document;
 *   - a GFileMonitor on the scripts directory: edits apply from the next
 *     page load;
 *   - commands (`userscripts`, `userscript-install`, `userscripts-update`,
 *     `userscript-new`, `userscripts-reload`, `userscript-menu`) and the
 *     control methods `userscripts.list`, `userscripts.set`,
 *     `userscripts.install`, `userscripts.reload`.
 * Its options are config->modules.userscripts (#GsurfUserscriptsConfig).
 */

#include "gsurf-userscripts-private.h"

#include <control/gsurf-control.h>
#include <gmodule.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "gsurf-userscripts-runtime-js.h"

/* Debounce of the file monitor (an editor writes a file in steps) and of
 * value saves. */
#define RELOAD_DELAY_MS 250
#define SAVE_DELAY_MS   500

/* Bounds on page messages: their JSON size beyond the larger of the value
 * and request caps, and each field. */
#define MESSAGE_SLACK       (64 * 1024)
#define TEXT_MAX            (1024 * 1024)
#define URL_MAX             (8 * 1024)
#define CAPTION_MAX         200
#define NOTIFY_MAX          1000
#define MENU_MAX            64
#define OPEN_MAX            20

/* x must be pressed twice within this to delete a script. */
#define DELETE_CONFIRM_US   (5 * G_USEC_PER_SEC)

static void gsurf_userscripts_injector_init(GsurfScriptInjectorInterface *iface);
static void gsurf_userscripts_nav_init(GsurfNavigationHookInterface *iface);
static void gsurf_userscripts_control_init(GsurfControlProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfUserscriptsModule, gsurf_userscripts_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_userscripts_injector_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_NAVIGATION_HOOK, gsurf_userscripts_nav_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_CONTROL_PROVIDER, gsurf_userscripts_control_init))

/* ================================================================== */
/* Helpers                                                             */
/* ================================================================== */

GsurfWindow *
gsurf_us_window_for_view(GsurfView *view)
{
	GsurfApplication *app = gsurf_module_manager_get_application(
		gsurf_module_manager_get_default());
	GPtrArray *windows;
	guint i, j;

	if (app == NULL || view == NULL)
		return NULL;
	windows = gsurf_application_get_windows(app);
	for (i = 0; windows != NULL && i < windows->len; i++) {
		GsurfWindow *window = g_ptr_array_index(windows, i);
		GPtrArray *views = gsurf_window_get_views(window);

		for (j = 0; views != NULL && j < views->len; j++)
			if (g_ptr_array_index(views, j) == view)
				return window;
	}
	return NULL;
}

void
gsurf_us_message(GsurfView *view, const gchar *format, ...)
{
	g_autofree gchar *text = NULL;
	va_list args;

	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	g_message("%s", text);
	gsurf_prompt_message(gsurf_us_window_for_view(view), text);
}

/* The active view of the application, for commands and control calls
 * that name none. */
static GsurfView *
active_view(void)
{
	GsurfApplication *app = gsurf_module_manager_get_application(
		gsurf_module_manager_get_default());
	GsurfWindow *window = app != NULL ? gsurf_application_get_active_window(app) : NULL;

	return window != NULL ? gsurf_window_get_active_view(window) : NULL;
}

gchar *
gsurf_us_script_data_dir(GsurfUserscriptsModule *self, const gchar *id)
{
	return g_build_filename(self->data_dir, id, NULL);
}

gchar *
gsurf_us_stored_name(const gchar *written)
{
	g_autofree gchar *bare = NULL;
	g_autofree gchar *digest = NULL;
	const gchar *hash = strchr(written, '#');

	/* Keyed by the URL as written, without its integrity fragment. */
	bare = hash != NULL ? g_strndup(written, hash - written) : g_strdup(written);
	digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, bare, -1);
	return g_strndup(digest, 16);
}

/* ================================================================== */
/* Scripts                                                             */
/* ================================================================== */

static void
resource_free(gpointer data)
{
	UsResource *r = data;

	g_free(r->name);
	g_free(r->mime);
	g_clear_pointer(&r->data, g_bytes_unref);
	g_free(r);
}

static void
script_free(gpointer data)
{
	UsScript *s = data;

	g_free(s->id);
	g_free(s->path);
	g_free(s->source);
	gsurf_userscript_meta_free(s->meta);
	g_free(s->legacy_allow);
	g_clear_pointer(&s->requires, g_ptr_array_unref);
	g_clear_pointer(&s->resources, g_ptr_array_unref);
	g_free(s->problem);
	g_free(s->world);
	g_free(s->handler);
	g_free(s->delivery);
	g_free(s->tag);
	g_free(s);
}

UsScript *
gsurf_us_find_script(GsurfUserscriptsModule *self, const gchar *id)
{
	guint i;

	for (i = 0; id != NULL && i < self->scripts->len; i++) {
		UsScript *s = g_ptr_array_index(self->scripts, i);

		if (strcmp(s->id, id) == 0)
			return s;
	}
	return NULL;
}

static gboolean
script_enabled(GsurfUserscriptsModule *self, UsScript *s)
{
	return !s->managed || gsurf_userscript_state_get_enabled(self->state, s->id);
}

/* A local @require/@resource (relative, or file:) as a path inside the
 * scripts directory, or NULL: a script may not read files outside it. */
gchar *
gsurf_us_confined_path(GsurfUserscriptsModule *self, const gchar *written)
{
	g_autofree gchar *path = NULL;
	g_autofree gchar *real = NULL;
	g_autofree gchar *real_dir = NULL;
	g_autofree gchar *bare = NULL;
	const gchar *hash = strchr(written, '#');

	bare = hash != NULL ? g_strndup(written, hash - written) : g_strdup(written);
	if (g_str_has_prefix(bare, "file:"))
		path = g_filename_from_uri(bare, NULL, NULL);
	else if (strstr(bare, "://") == NULL)
		path = g_canonicalize_filename(bare, self->dir);
	if (path == NULL)
		return NULL;
	real = realpath(path, NULL);
	real_dir = realpath(self->dir, NULL);
	if (real == NULL || real_dir == NULL)
		return NULL;
	if (!g_str_has_prefix(real, real_dir) || real[strlen(real_dir)] != '/')
		return NULL;
	return g_steal_pointer(&real);
}

/* The bytes of one @require/@resource: the copy downloaded at install
 * time, else (a local one) the file in the scripts directory. NULL with
 * @problem set when neither exists. */
static GBytes *
load_dependency(GsurfUserscriptsModule *self, UsScript *s, const gchar *kind,
                const gchar *written, gchar **problem)
{
	g_autofree gchar *data_dir = gsurf_us_script_data_dir(self, s->id);
	g_autofree gchar *name = gsurf_us_stored_name(written);
	g_autofree gchar *stored = g_build_filename(data_dir, kind, name, NULL);
	g_autofree gchar *local = NULL;
	g_autoptr(GError) error = NULL;
	gchar *contents = NULL;
	gsize length = 0;

	if (g_file_get_contents(stored, &contents, &length, NULL))
		return g_bytes_new_take(contents, length);
	local = gsurf_us_confined_path(self, written);
	if (local != NULL && g_file_get_contents(local, &contents, &length, &error)) {
		if (length > US_SCRIPT_MAX) {
			g_free(contents);
			*problem = g_strdup_printf("@%s %s is larger than %d bytes", kind, written,
				US_SCRIPT_MAX);
			return NULL;
		}
		return g_bytes_new_take(contents, length);
	}
	if (strstr(written, "://") != NULL && !g_str_has_prefix(written, "file:"))
		*problem = g_strdup_printf("@%s %s was never downloaded (run userscripts-update)",
			kind, written);
	else
		*problem = g_strdup_printf("@%s %s is not a file in %s", kind, written, self->dir);
	return NULL;
}

/* Reads every @require and @resource; the first missing one disables the
 * script (s->problem). */
static void
load_dependencies(GsurfUserscriptsModule *self, UsScript *s)
{
	guint i;

	for (i = 0; s->problem == NULL && i < s->meta->require->len; i++) {
		const gchar *written = g_ptr_array_index(s->meta->require, i);
		g_autoptr(GBytes) bytes = load_dependency(self, s, "require", written, &s->problem);
		gsize size = 0;
		const gchar *data;

		if (bytes == NULL)
			break;
		data = g_bytes_get_data(bytes, &size);
		g_ptr_array_add(s->requires, g_utf8_make_valid(data != NULL ? data : "",
			(gssize)size));
	}
	for (i = 0; s->problem == NULL && i < s->meta->resource->len; i++) {
		GsurfUserscriptResource *r = g_ptr_array_index(s->meta->resource, i);
		g_autoptr(GBytes) bytes = load_dependency(self, s, "resource", r->url, &s->problem);
		UsResource *res;
		gsize size = 0;
		const guchar *data;
		g_autofree gchar *type = NULL;

		if (bytes == NULL)
			break;
		data = g_bytes_get_data(bytes, &size);
		type = g_content_type_guess(r->url, data, size, NULL);
		res = g_new0(UsResource, 1);
		res->name = g_strdup(r->name);
		res->mime = g_content_type_get_mime_type(type);
		res->data = g_bytes_ref(bytes);
		g_ptr_array_add(s->resources, res);
	}
	if (s->problem != NULL)
		g_warning("userscripts: %s is disabled: %s", s->id, s->problem);
}

static UsScript *
script_new(const gchar *path, gchar *source)
{
	UsScript *s = g_new0(UsScript, 1);

	s->path = g_strdup(path);
	s->source = source;
	s->requires = g_ptr_array_new_with_free_func(g_free);
	s->resources = g_ptr_array_new_with_free_func(resource_free);
	return s;
}

/* Names the script's world, handler and delivery after its id's hash. */
static void
name_world(GsurfUserscriptsModule *self, UsScript *s)
{
	g_autofree gchar *digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, s->id, -1);
	gboolean granted = gsurf_userscript_meta_is_granted(s->meta);
	GsurfUserscriptInjectInto into = s->meta->inject_into;

	/* @grant none (or @inject-into page, or no GM API at all): the page's
	 * world. A real grant, or @inject-into content: a world of its own,
	 * with the GM handler only when the API is granted and on. */
	if (into == GSURF_USERSCRIPT_INJECT_PAGE ||
	    (into == GSURF_USERSCRIPT_INJECT_AUTO && (!granted || !self->gm_api)))
		return;
	s->world = g_strdup_printf("gsurf-us-%.16s", digest);
	if (granted && self->gm_api) {
		s->handler = g_strdup_printf("gsurfUS%.16s", digest);
		s->delivery = g_strdup_printf("__gsurfUS_%.16s", digest);
	}
}

/* A config script (`global` or a rule): injected as is. */
static void
add_config_script(GsurfUserscriptsModule *self, const gchar *id, const gchar *file,
                  const gchar *allow)
{
	g_autofree gchar *path = gsurf_resolve_path(file);
	gchar *source = NULL;
	UsScript *s;

	if (path == NULL || !g_file_get_contents(path, &source, NULL, NULL))
		return;
	s = script_new(path, source);
	s->id = g_strdup(id);
	s->meta = gsurf_userscript_meta_parse(NULL, 0);
	s->legacy = TRUE;
	s->legacy_allow = g_strdup(allow);
	s->tag = g_strdup_printf("userscripts:%s", id);
	g_ptr_array_add(self->scripts, s);
}

/* One file of the scripts directory. */
static void
add_dir_script(GsurfUserscriptsModule *self, const gchar *path)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *base = g_path_get_basename(path);
	gchar *source = NULL;
	gsize length = 0;
	UsScript *s;

	if (!g_file_get_contents(path, &source, &length, &error)) {
		g_warning("userscripts: cannot read %s: %s", path, error->message);
		return;
	}
	if (length > US_SCRIPT_MAX || !g_utf8_validate(source, (gssize)length, NULL)) {
		g_warning("userscripts: %s is not UTF-8 text of at most %d bytes; skipped", path,
			US_SCRIPT_MAX);
		g_free(source);
		return;
	}
	s = script_new(path, source);
	s->managed = TRUE;
	s->meta = gsurf_userscript_meta_parse(source, (gssize)length);

	/* 1. With a block: a user script, known by namespace + name. Without
	 *    one: as is, but only from a configured `dir` (the implicit
	 *    default directory holds installed scripts only). */
	if (s->meta->has_block && s->meta->name != NULL) {
		s->id = gsurf_userscript_id_for(s->meta->namespace_, s->meta->name);
	} else if (self->dir_configured) {
		s->legacy = TRUE;
		s->id = gsurf_userscript_id_for("file", base);
	} else {
		g_debug("userscripts: %s has no metadata block with @name; skipped", path);
		script_free(s);
		return;
	}
	if (gsurf_us_find_script(self, s->id) != NULL) {
		g_warning("userscripts: %s is the same script as another one (%s); skipped", path,
			s->id);
		script_free(s);
		return;
	}
	s->tag = g_strdup_printf("userscripts:%s", s->id);

	/* 2. Its world, then what it needs. */
	if (!s->legacy) {
		name_world(self, s);
		load_dependencies(self, s);
		if (s->handler != NULL)
			g_hash_table_insert(self->by_handler, s->handler, s);
	}
	g_ptr_array_add(self->scripts, s);
}

static gint
compare_paths(gconstpointer a, gconstpointer b)
{
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/* Every *.js file of the scripts directory, sorted (the injection order). */
static void
load_dir(GsurfUserscriptsModule *self)
{
	g_autoptr(GDir) dir = g_dir_open(self->dir, 0, NULL);
	g_autoptr(GPtrArray) paths = g_ptr_array_new_with_free_func(g_free);
	const gchar *name;
	guint i;

	if (dir == NULL)
		return;
	while ((name = g_dir_read_name(dir)) != NULL)
		if (g_str_has_suffix(name, ".js") && name[0] != '.')
			g_ptr_array_add(paths, g_build_filename(self->dir, name, NULL));
	g_ptr_array_sort(paths, compare_paths);
	for (i = 0; i < paths->len; i++)
		add_dir_script(self, g_ptr_array_index(paths, i));
}

/* The values store of a granted script, loaded on first use and kept
 * across reloads (keyed by id), so a pending save survives an edit of
 * the script. */
static GsurfUserscriptValues *
values_for(GsurfUserscriptsModule *self, UsScript *s)
{
	GsurfUserscriptValues *values = g_hash_table_lookup(self->values, s->id);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;

	if (values != NULL)
		return values;
	dir = gsurf_us_script_data_dir(self, s->id);
	path = g_build_filename(dir, "values.json", NULL);
	values = gsurf_userscript_values_new(path, self->values_max_bytes);
	if (!gsurf_userscript_values_load(values, &error))
		g_warning("userscripts: %s: stored values not read: %s", s->id, error->message);
	g_hash_table_insert(self->values, g_strdup(s->id), values);
	return values;
}

/* Writes every changed values store. */
static void
save_values(GsurfUserscriptsModule *self)
{
	GHashTableIter iter;
	gpointer key, value;

	g_hash_table_iter_init(&iter, self->values);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		g_autoptr(GError) error = NULL;

		if (gsurf_userscript_values_is_dirty(value) &&
		    !gsurf_userscript_values_save(value, &error))
			g_warning("userscripts: %s: values not saved: %s", (const gchar *)key,
				error->message);
	}
}

static gboolean
on_save_timeout(gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;

	self->save_id = 0;
	save_values(self);
	return G_SOURCE_REMOVE;
}

/* A value changed: written once the script stops writing for a while. */
static void
schedule_save(GsurfUserscriptsModule *self)
{
	if (self->save_id == 0)
		self->save_id = g_timeout_add(SAVE_DELAY_MS, on_save_timeout, self);
}

static void
cancel_save(GsurfUserscriptsModule *self)
{
	g_clear_handle_id(&self->save_id, g_source_remove);
}

/* ================================================================== */
/* Tabs                                                                */
/* ================================================================== */

static void apply_view(GsurfUserscriptsModule *self, UsViewState *vs);

static void
menu_entry_free(gpointer data)
{
	UsMenuEntry *m = data;

	g_free(m->script_id);
	g_free(m->cid);
	g_free(m->caption);
	g_free(m);
}

static void
view_state_free(gpointer data)
{
	UsViewState *vs = data;

	g_ptr_array_unref(vs->tags);
	g_hash_table_unref(vs->handlers);
	g_hash_table_unref(vs->runs);
	g_ptr_array_unref(vs->menu);
	g_free(vs);
}

/* The view went away: forget it (its requests were cancelled by
 * the weak notify's caller below). */
static void
on_view_gone(gpointer data, GObject *where)
{
	UsViewState *vs = data;
	GsurfUserscriptsModule *self = vs->self;

	gsurf_us_xhr_cancel_view(self, (GsurfView *)where);
	g_hash_table_remove(self->views, where);
}

static void on_script_message(GsurfView *view, const gchar *name, const gchar *json,
                              gpointer user_data);

static UsViewState *
ensure_view(GsurfUserscriptsModule *self, GsurfView *view)
{
	UsViewState *vs = g_hash_table_lookup(self->views, view);

	if (vs != NULL)
		return vs;
	vs = g_new0(UsViewState, 1);
	vs->self = self;
	vs->view = view;
	vs->tags = g_ptr_array_new_with_free_func(g_free);
	vs->handlers = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	vs->runs = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	vs->menu = g_ptr_array_new_with_free_func(menu_entry_free);
	vs->generation = G_MAXUINT;
	g_hash_table_insert(self->views, view, vs);
	g_object_weak_ref(G_OBJECT(view), on_view_gone, vs);
	vs->message_id = g_signal_connect(view, "script-message",
		G_CALLBACK(on_script_message), self);
	return vs;
}

/* Forget every tab (deactivate, finalize): their scripts are taken back. */
static void
drop_views(GsurfUserscriptsModule *self)
{
	GHashTableIter iter;
	gpointer key, value;

	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		UsViewState *vs = value;
		guint i;

		for (i = 0; i < vs->tags->len; i++)
			gsurf_view_remove_tagged_user_scripts(vs->view, g_ptr_array_index(vs->tags, i));
		g_clear_signal_handler(&vs->message_id, vs->view);
		g_object_weak_unref(G_OBJECT(vs->view), on_view_gone, vs);
		g_hash_table_iter_remove(&iter);
	}
}

/* The page-side source of @s (legacy: its text; otherwise the wrapper
 * with its current values). @now: run at once (context-menu). */
static gchar *
script_page_source(GsurfUserscriptsModule *self, UsScript *s, gboolean now)
{
	GsurfUserscriptWrapInput in = { 0 };
	g_autoptr(GPtrArray) resources = NULL;
	g_autofree gchar *values = NULL;
	guint i;

	if (s->legacy)
		return g_strdup(s->source);
	resources = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; i < s->resources->len; i++) {
		UsResource *r = g_ptr_array_index(s->resources, i);
		GsurfUserscriptWrapResource *w = g_new0(GsurfUserscriptWrapResource, 1);

		w->name = r->name;
		w->mime = r->mime;
		w->data = r->data;
		g_ptr_array_add(resources, w);
	}
	if (s->handler != NULL)
		values = gsurf_userscript_values_to_json(values_for(self, s));
	in.meta = s->meta;
	in.id = s->id;
	in.source = s->source;
	in.requires = s->requires;
	in.resources = resources;
	in.values_json = values;
	in.handler = s->handler;
	in.delivery = s->delivery;
	in.runtime_js = gsurf_userscripts_runtime_js;
	in.version = GSURF_VERSION_STRING;
	in.now = now;
	return gsurf_userscript_wrap(&in);
}

/*
 * apply_view:
 *
 * Takes back every script this module applied to the tab and applies the
 * current set (from its next document on): each enabled script that
 * can run, at its @run-at, in its world, limited by its WebKit pre-filter;
 * and registers the message handler of each granted script's world.
 */
static void
apply_view(GsurfUserscriptsModule *self, UsViewState *vs)
{
	guint i;

	/* 1. The old set out. */
	for (i = 0; i < vs->tags->len; i++)
		gsurf_view_remove_tagged_user_scripts(vs->view, g_ptr_array_index(vs->tags, i));
	g_ptr_array_set_size(vs->tags, 0);

	/* 2. The new one in. */
	for (i = 0; i < self->scripts->len; i++) {
		UsScript *s = g_ptr_array_index(self->scripts, i);
		GsurfUserScriptFlags flags = GSURF_USER_SCRIPT_NONE;
		g_auto(GStrv) allow = NULL;
		g_autofree gchar *source = NULL;

		if (!script_enabled(self, s) || s->problem != NULL)
			continue;
		/* The handler first, so a script never posts to nothing. */
		if (s->handler != NULL && !g_hash_table_contains(vs->handlers, s->handler)) {
			gsurf_view_register_script_message(vs->view, s->handler, s->world);
			g_hash_table_add(vs->handlers, g_strdup(s->handler));
		}
		if (s->legacy) {
			if (self->at_end)
				flags |= GSURF_USER_SCRIPT_AT_END;
			if (s->legacy_allow != NULL) {
				allow = g_new0(gchar *, 2);
				allow[0] = g_strdup(s->legacy_allow);
			}
		} else {
			if (s->meta->run_at == GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU)
				continue;
			if (s->meta->run_at != GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START)
				flags |= GSURF_USER_SCRIPT_AT_END;
			if (s->meta->noframes)
				flags |= GSURF_USER_SCRIPT_TOP_FRAME;
			allow = gsurf_userscript_meta_webkit_allow(s->meta);
		}
		source = script_page_source(self, s, FALSE);
		gsurf_view_add_tagged_user_script(vs->view, s->tag, source, flags,
			(const gchar * const *)allow, NULL, s->world);
		g_ptr_array_add(vs->tags, g_strdup(s->tag));
	}
	vs->generation = self->generation;
}

/* Something changed: every tab gets the new set (for its next page). */
static void
apply_all(GsurfUserscriptsModule *self)
{
	GHashTableIter iter;
	gpointer value;

	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, NULL, &value))
		apply_view(self, value);
}

/* ================================================================== */
/* Loading                                                             */
/* ================================================================== */

static void refresh_list(GsurfUserscriptsModule *self);

/*
 * gsurf_us_reload:
 *
 * Reads every script again (config ones, the scripts directory, the
 * state file) and applies the new set to every tab, from its next page.
 */
void
gsurf_us_reload(GsurfUserscriptsModule *self)
{
	g_autoptr(GError) error = NULL;
	guint i;

	/* 1. Pending value writes first: they belong to the old scripts. */
	cancel_save(self);
	save_values(self);

	/* 2. Every script again. */
	g_hash_table_remove_all(self->by_handler);
	g_ptr_array_set_size(self->scripts, 0);
	if (!gsurf_userscript_state_load(self->state, &error))
		g_warning("userscripts: the state file is not read: %s", error->message);
	if (self->global != NULL && *self->global != '\0')
		add_config_script(self, "config-global", self->global, NULL);
	load_dir(self);
	for (i = 0; self->config_rules != NULL && i < self->config_rules->len; i++) {
		const GsurfUserscriptsConfigRule *rule = g_ptr_array_index(self->config_rules, i);
		g_autofree gchar *id = NULL;

		if (rule->match == NULL || *rule->match == '\0') {
			g_warning("gsurf: userscripts: rules[%u]: no URL pattern; skipped", i);
			continue;
		}
		if (rule->file == NULL || *rule->file == '\0')
			continue;
		id = g_strdup_printf("config-rule-%u", i);
		add_config_script(self, id, rule->file, rule->match);
	}

	/* 3. Every tab, and an open list. */
	self->generation++;
	apply_all(self);
	refresh_list(self);
}

/* ------------------------------------------------------------------ */
/* The file monitor                                                    */
/* ------------------------------------------------------------------ */

static gboolean
on_reload_timeout(gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;

	self->reload_id = 0;
	gsurf_us_reload(self);
	return G_SOURCE_REMOVE;
}

/* Whether @file is a *.js file (NULL: no). */
static gboolean
is_js(GFile *file)
{
	g_autofree gchar *name = file != NULL ? g_file_get_basename(file) : NULL;

	return name != NULL && g_str_has_suffix(name, ".js");
}

/* A file of the scripts directory changed: reload once it settles. An
 * editor (or g_file_set_contents()) writes a temporary file and renames
 * it over the script: the rename's destination is the .js file. */
static void
on_dir_changed(GFileMonitor *monitor, GFile *file, GFile *other, GFileMonitorEvent event,
               gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;

	(void)monitor;
	if (event == G_FILE_MONITOR_EVENT_ATTRIBUTE_CHANGED ||
	    event == G_FILE_MONITOR_EVENT_PRE_UNMOUNT)
		return;
	if (!is_js(file) && !is_js(other))
		return;
	g_clear_handle_id(&self->reload_id, g_source_remove);
	self->reload_id = g_timeout_add(RELOAD_DELAY_MS, on_reload_timeout, self);
}

static void
watch_dir(GsurfUserscriptsModule *self)
{
	g_autoptr(GFile) dir = NULL;
	g_autoptr(GError) error = NULL;

	if (self->monitor != NULL) {
		g_signal_handlers_disconnect_by_data(self->monitor, self);
		g_file_monitor_cancel(self->monitor);
		g_clear_object(&self->monitor);
	}
	if (self->dir == NULL)
		return;
	/* Watched even before it exists? GIO needs the directory: make the
	 * default one (installs go there anyway). */
	if (!self->dir_configured)
		(void)g_mkdir_with_parents(self->dir, 0700);
	dir = g_file_new_for_path(self->dir);
	self->monitor = g_file_monitor_directory(dir, G_FILE_MONITOR_WATCH_MOVES, NULL, &error);
	if (self->monitor == NULL) {
		g_debug("userscripts: %s is not watched: %s", self->dir, error->message);
		return;
	}
	g_signal_connect(self->monitor, "changed", G_CALLBACK(on_dir_changed), self);
}

/* ================================================================== */
/* Page messages (the GM API's UI side)                                */
/* ================================================================== */

void
gsurf_us_deliver(GsurfUserscriptsModule *self, GsurfView *view, UsScript *script,
                 const gchar *json)
{
	g_autofree gchar *js = NULL;

	(void)self;
	if (view == NULL || script == NULL || script->delivery == NULL)
		return;
	/* The delivery name is ours (hex); @json is ours too (json-glib). */
	js = g_strdup_printf("(function(m){var f=window['%s'];if(typeof f==='function')f(m);})(%s)",
		script->delivery, json);
	gsurf_view_run_javascript_in_world_async(view, js, script->world, NULL, NULL, NULL);
}

/* A string member of at most @max bytes, or NULL. */
static const gchar *
string_member(JsonObject *o, const gchar *name, gsize max)
{
	JsonNode *n = json_object_get_member(o, name);
	const gchar *s;

	if (n == NULL || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_STRING)
		return NULL;
	s = json_node_get_string(n);
	return s != NULL && strlen(s) <= max ? s : NULL;
}

static gboolean
bool_member(JsonObject *o, const gchar *name)
{
	JsonNode *n = json_object_get_member(o, name);

	return n != NULL && JSON_NODE_HOLDS_VALUE(n) &&
		json_node_get_value_type(n) == G_TYPE_BOOLEAN && json_node_get_boolean(n);
}

/* Tells the other tabs running @s that a value changed. */
static void
broadcast_value(GsurfUserscriptsModule *self, GsurfView *from, UsScript *s, const gchar *key,
                const gchar *value_json)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *json = NULL;
	GHashTableIter iter;
	gpointer view;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "t");
	json_builder_add_string_value(b, "value");
	json_builder_set_member_name(b, "key");
	json_builder_add_string_value(b, key);
	json_builder_set_member_name(b, "deleted");
	json_builder_add_boolean_value(b, value_json == NULL);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	json = json_to_string(root, FALSE);
	/* The value is JSON already: spliced in as "value". */
	if (value_json != NULL) {
		g_autofree gchar *with = g_strdup_printf("{\"value\":%s,%s", value_json, json + 1);

		g_free(json);
		json = g_steal_pointer(&with);
	}
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &view, NULL))
		if (view != from)
			gsurf_us_deliver(self, view, s, json);
}

/* set / delete: the script's own store, then the other tabs. Every page
 * from now on gets the new values (the generation moves). */
static void
op_value(GsurfUserscriptsModule *self, GsurfView *view, UsScript *s, JsonObject *o,
         gboolean set)
{
	GsurfUserscriptValues *values = values_for(self, s);
	const gchar *key = string_member(o, "key", GSURF_USERSCRIPT_KEY_MAX);
	const gchar *value = set ? string_member(o, "value", self->values_max_bytes) : NULL;
	g_autoptr(GError) error = NULL;

	if (key == NULL || (set && value == NULL)) {
		g_debug("userscripts: %s: a malformed value message; dropped", s->id);
		return;
	}
	if (set) {
		if (!gsurf_userscript_values_set(values, key, value, &error)) {
			g_message("userscripts: %s: GM_setValue('%s') refused: %s", s->id, key,
				error->message);
			return;
		}
		broadcast_value(self, view, s, key, gsurf_userscript_values_get(values, key));
	} else {
		if (!gsurf_userscript_values_delete(values, key))
			return;
		broadcast_value(self, view, s, key, NULL);
	}
	self->generation++;
	schedule_save(self);
}

/* menu / unmenu: the tab's menu commands of this document. */
static void
op_menu(GsurfUserscriptsModule *self, UsViewState *vs, UsScript *s, JsonObject *o,
        gboolean add)
{
	const gchar *cid = string_member(o, "cid", 64);
	const gchar *caption = add ? string_member(o, "caption", 4 * CAPTION_MAX) : NULL;
	guint i;

	(void)self;
	if (cid == NULL || (add && caption == NULL))
		return;
	for (i = 0; i < vs->menu->len; i++) {
		UsMenuEntry *m = g_ptr_array_index(vs->menu, i);

		if (strcmp(m->script_id, s->id) == 0 && strcmp(m->cid, cid) == 0) {
			g_ptr_array_remove_index(vs->menu, i);
			break;
		}
	}
	if (add && vs->menu->len < MENU_MAX) {
		UsMenuEntry *m = g_new0(UsMenuEntry, 1);
		g_autofree gchar *valid = g_utf8_make_valid(caption, -1);

		m->script_id = g_strdup(s->id);
		m->cid = g_strdup(cid);
		m->caption = g_utf8_substring(valid, 0, MIN(g_utf8_strlen(valid, -1), CAPTION_MAX));
		g_ptr_array_add(vs->menu, m);
	}
}

/* open: a new tab for an http(s) URL, a bounded number per document. */
static void
op_open(UsViewState *vs, UsScript *s, JsonObject *o)
{
	const gchar *url = string_member(o, "url", URL_MAX);
	g_autoptr(GUri) uri = NULL;
	const gchar *scheme;

	if (url == NULL)
		return;
	uri = g_uri_parse(url, G_URI_FLAGS_ENCODED, NULL);
	scheme = uri != NULL ? g_uri_get_scheme(uri) : NULL;
	if (scheme == NULL || (g_ascii_strcasecmp(scheme, "http") != 0 &&
	                       g_ascii_strcasecmp(scheme, "https") != 0)) {
		g_message("userscripts: %s: GM_openInTab(%s) refused: only http(s) URLs", s->id, url);
		return;
	}
	if (vs->opened >= OPEN_MAX) {
		g_message("userscripts: %s: GM_openInTab refused: %d tabs from one page already",
			s->id, OPEN_MAX);
		return;
	}
	vs->opened++;
	gsurf_view_request_new_view(vs->view, url, bool_member(o, "background"));
}

/* notify: the echo area ("Name: title: text"). */
static void
op_notify(UsViewState *vs, UsScript *s, JsonObject *o)
{
	const gchar *text = string_member(o, "text", 4 * NOTIFY_MAX);
	const gchar *title = string_member(o, "title", 4 * NOTIFY_MAX);
	g_autofree gchar *t = NULL;
	g_autofree gchar *line = NULL;

	if (text == NULL)
		return;
	line = g_strdup_printf("%s: %s%s%s", s->meta->name, title != NULL && *title != '\0' ? title
		: "", title != NULL && *title != '\0' ? ": " : "", text);
	t = g_utf8_make_valid(line, -1);
	if (g_utf8_strlen(t, -1) > NOTIFY_MAX) {
		gchar *cut = g_utf8_substring(t, 0, NOTIFY_MAX);

		g_free(t);
		t = cut;
	}
	gsurf_prompt_message(gsurf_us_window_for_view(vs->view), t);
}

/*
 * on_script_message:
 *
 * A post to a GM handler. Only the script's own isolated world can post
 * there, but the script itself is not trusted with more than its grants:
 * the message is bounded, parsed, and each operation checked against
 * the grants of the script the handler belongs to.
 */
static void
on_script_message(GsurfView *view, const gchar *name, const gchar *json, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	g_autoptr(JsonNode) node = NULL;
	UsViewState *vs;
	UsScript *s;
	JsonObject *o;
	const gchar *op;
	gsize cap;

	/* 1. One of ours, from a script that may run. */
	if (name == NULL || !g_str_has_prefix(name, "gsurfUS") || json == NULL)
		return;
	s = g_hash_table_lookup(self->by_handler, name);
	vs = g_hash_table_lookup(self->views, view);
	if (s == NULL || vs == NULL || !script_enabled(self, s) || s->problem != NULL)
		return;

	/* 2. Bounded, then an object with an "op". */
	cap = MAX(self->values_max_bytes, self->xhr_max_bytes / 3 * 4 + 4) + MESSAGE_SLACK;
	if (strlen(json) > cap) {
		g_message("userscripts: %s: a %" G_GSIZE_FORMAT "-byte message; dropped", s->id,
			strlen(json));
		return;
	}
	node = json_from_string(json, NULL);
	if (node == NULL || !JSON_NODE_HOLDS_OBJECT(node))
		return;
	o = json_node_get_object(node);
	op = string_member(o, "op", 32);
	if (op == NULL)
		return;

	/* 3. Each operation needs its grant. */
#define GRANTED(api) gsurf_userscript_meta_has_grant(s->meta, api)
	if (strcmp(op, "ran") == 0) {
		guint n = GPOINTER_TO_UINT(g_hash_table_lookup(vs->runs, s->id));

		g_hash_table_replace(vs->runs, g_strdup(s->id), GUINT_TO_POINTER(n + 1));
	} else if (strcmp(op, "set") == 0 && GRANTED("GM_setValue")) {
		op_value(self, view, s, o, TRUE);
	} else if (strcmp(op, "delete") == 0 && GRANTED("GM_deleteValue")) {
		op_value(self, view, s, o, FALSE);
	} else if (strcmp(op, "clipboard") == 0 && GRANTED("GM_setClipboard")) {
		const gchar *text = string_member(o, "text", TEXT_MAX);

		if (text != NULL)
			gsurf_view_copy_text(view, text);
	} else if (strcmp(op, "open") == 0 && GRANTED("GM_openInTab")) {
		op_open(vs, s, o);
	} else if (strcmp(op, "notify") == 0 && GRANTED("GM_notification")) {
		op_notify(vs, s, o);
	} else if (strcmp(op, "menu") == 0 && GRANTED("GM_registerMenuCommand")) {
		op_menu(self, vs, s, o, TRUE);
	} else if (strcmp(op, "unmenu") == 0 && GRANTED("GM_unregisterMenuCommand")) {
		op_menu(self, vs, s, o, FALSE);
	} else if (strcmp(op, "xhr") == 0 &&
	           (GRANTED("GM_xmlhttpRequest") || GRANTED("GM.xmlHttpRequest"))) {
		gsurf_us_xhr_start(self, view, s, o);
	} else if (strcmp(op, "xhr-abort") == 0) {
		const gchar *rid = string_member(o, "rid", 128);

		if (rid != NULL)
			gsurf_us_xhr_abort(self, view, s, rid);
	} else {
		g_debug("userscripts: %s: '%s' is not granted or not known; dropped", s->id, op);
	}
#undef GRANTED
}

/* ================================================================== */
/* GsurfScriptInjector and GsurfNavigationHook                         */
/* ================================================================== */

static void
gsurf_userscripts_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(injector);
	UsViewState *vs;

	(void)uri;
	if (view == NULL)
		return;
	vs = ensure_view(self, view);
	if (vs->generation != self->generation)
		apply_view(self, vs);
}

static void
gsurf_userscripts_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_userscripts_inject;
}

/* Before a navigation: a tab whose set is stale (values changed, scripts
 * changed) gets the current one first. */
static GsurfPolicyDecision
gsurf_userscripts_before_navigate(GsurfNavigationHook *hook, GsurfView *view, const gchar *uri)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(hook);
	UsViewState *vs = g_hash_table_lookup(self->views, view);

	(void)uri;
	if (vs != NULL && vs->generation != self->generation)
		apply_view(self, vs);
	return GSURF_POLICY_USE;
}

/* A new document: its run counts, menu commands and requests start over. */
static void
gsurf_userscripts_load_changed(GsurfNavigationHook *hook, GsurfView *view, GsurfLoadEvent event)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(hook);
	UsViewState *vs = g_hash_table_lookup(self->views, view);

	if (vs == NULL || event != GSURF_LOAD_COMMITTED)
		return;
	g_hash_table_remove_all(vs->runs);
	g_ptr_array_set_size(vs->menu, 0);
	vs->opened = 0;
	gsurf_us_xhr_cancel_view(self, view);
}

typedef struct {
	GsurfUserscriptsModule *self;
	GsurfView              *view;
	gchar                  *uri;
} InstallLater;

static gboolean
on_install_idle(gpointer data)
{
	InstallLater *later = data;

	if (later->self->active)
		gsurf_us_install(later->self, gsurf_us_window_for_view(later->view), later->uri, TRUE,
			NULL);
	g_object_unref(later->self);
	g_clear_object(&later->view);
	g_free(later->uri);
	g_free(later);
	return G_SOURCE_REMOVE;
}

/* A top-level navigation to a *.user.js: not shown, offered to install. */
static GsurfPolicyDecision
gsurf_userscripts_decide_main_response(GsurfNavigationHook *hook, GsurfView *view,
                                       const gchar *uri)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(hook);
	InstallLater *later;

	if (!self->install_from_links || !gsurf_us_install_is_user_js(uri))
		return GSURF_POLICY_USE;
	later = g_new0(InstallLater, 1);
	later->self = g_object_ref(self);
	later->view = view != NULL ? g_object_ref(view) : NULL;
	later->uri = g_strdup(uri);
	g_idle_add(on_install_idle, later);
	return GSURF_POLICY_IGNORE;
}

static void
gsurf_userscripts_nav_init(GsurfNavigationHookInterface *iface)
{
	iface->before_navigate = gsurf_userscripts_before_navigate;
	iface->load_changed = gsurf_userscripts_load_changed;
	iface->decide_main_response = gsurf_userscripts_decide_main_response;
}

/* ================================================================== */
/* The `userscripts` list                                              */
/* ================================================================== */

/* "matches" / "ran 2" / "" for @s on @view's page. */
static gchar *
page_status(GsurfUserscriptsModule *self, UsScript *s, GsurfView *view)
{
	UsViewState *vs = view != NULL ? g_hash_table_lookup(self->views, view) : NULL;
	guint runs = vs != NULL ? GPOINTER_TO_UINT(g_hash_table_lookup(vs->runs, s->id)) : 0;
	const gchar *uri = view != NULL ? gsurf_view_get_uri(view) : NULL;
	gboolean matches = s->legacy ? TRUE : gsurf_userscript_meta_matches(s->meta, uri);

	if (runs > 0)
		return g_strdup_printf("ran %u", runs);
	return g_strdup(matches ? "matches" : "");
}

static GPtrArray *
list_candidates(GsurfUserscriptsModule *self, GsurfView *view)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	guint i;

	for (i = 0; i < self->scripts->len; i++) {
		UsScript *s = g_ptr_array_index(self->scripts, i);
		gboolean on = script_enabled(self, s);
		g_autofree gchar *status = NULL;
		g_autofree gchar *label = NULL;
		g_autofree gchar *detail = NULL;
		g_autofree gchar *base = NULL;

		if (!s->managed)
			continue;
		base = g_path_get_basename(s->path);
		status = page_status(self, s, view);
		label = s->meta->name != NULL
			? g_strdup_printf("%s %s", s->meta->name,
				s->meta->version != NULL ? s->meta->version : "")
			: g_strdup(base);
		g_strstrip(label);
		detail = g_strdup_printf("%-8s %-10s %s%s%s", on ? "enabled" : "disabled", status,
			s->problem != NULL ? s->problem : s->legacy ? "no metadata" :
			s->world != NULL ? "isolated" : "page world",
			s->problem == NULL ? "  " : "", s->problem == NULL ? base : "");
		g_ptr_array_add(out, gsurf_prompt_candidate_new(label, detail, s->id,
			on && s->problem == NULL ? NULL : "#6c7086"));
	}
	return out;
}

static void
refresh_list(GsurfUserscriptsModule *self)
{
	g_autoptr(GPtrArray) candidates = NULL;

	if (self->list_request == NULL)
		return;
	candidates = list_candidates(self, active_view());
	gsurf_prompt_request_set_candidates(self->list_request, candidates);
}

/* Takes the switches another gsurf process wrote to the state file since
 * it was read, so writing it does not put theirs back. A file that is not
 * read leaves what this process knows. */
static void
refresh_state(GsurfUserscriptsModule *self)
{
	g_autofree gchar *path = g_build_filename(self->data_dir, "state.yaml", NULL);
	GsurfUserscriptState *now = gsurf_userscript_state_new(path);

	if (gsurf_userscript_state_load(now, NULL)) {
		gsurf_userscript_state_free(self->state);
		self->state = now;
	} else {
		gsurf_userscript_state_free(now);
	}
}

/* Switches one script and keeps it in the state file. */
static gboolean
set_enabled(GsurfUserscriptsModule *self, UsScript *s, gboolean enabled, GError **error)
{
	if (!s->managed) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"%s comes from the configuration and is always on", s->id);
		return FALSE;
	}
	if (gsurf_userscript_state_get_enabled(self->state, s->id) == !!enabled)
		return TRUE;
	refresh_state(self);
	/* (another gsurf may have switched it already) */
	if (gsurf_userscript_state_set_enabled(self->state, s->id, enabled) &&
	    !gsurf_userscript_state_save(self->state, error))
		return FALSE;
	self->generation++;
	apply_all(self);
	return TRUE;
}

/* Moves a script file to <data>/trash/ (never unlinks it). */
static gboolean
trash_script(GsurfUserscriptsModule *self, UsScript *s, GError **error)
{
	g_autofree gchar *trash = g_build_filename(self->data_dir, "trash", NULL);
	g_autofree gchar *base = g_path_get_basename(s->path);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree gchar *stamp = g_date_time_format(now, "%Y%m%d-%H%M%S");
	g_autofree gchar *dest_path = g_strdup_printf("%s/%s-%s", trash, stamp, base);
	g_autoptr(GFile) src = g_file_new_for_path(s->path);
	g_autoptr(GFile) dest = g_file_new_for_path(dest_path);

	if (g_mkdir_with_parents(trash, 0700) != 0) {
		g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
			"cannot create %s: %s", trash, g_strerror(errno));
		return FALSE;
	}
	if (!g_file_move(src, dest, G_FILE_COPY_NOFOLLOW_SYMLINKS, NULL, NULL, NULL, error))
		return FALSE;
	refresh_state(self);
	gsurf_userscript_state_forget(self->state, s->id);
	(void)gsurf_userscript_state_save(self->state, NULL);
	return TRUE;
}

static void
on_edit_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	g_autoptr(GError) error = NULL;

	(void)source;
	if (!gsurf_editor_open_file_finish(result, &error))
		gsurf_us_message(NULL, "Editor: %s", error->message);
	/* The monitor reloads on writes; reload once more for editors that
	 * replace the file in ways it may miss. */
	if (self->active)
		gsurf_us_reload(self);
	g_object_unref(self);
}

static void
edit_script(GsurfUserscriptsModule *self, const gchar *path)
{
	GsurfConfig *config = gsurf_module_manager_get_config(gsurf_module_manager_get_default());

	gsurf_editor_open_file_async(config, path, NULL, on_edit_done, g_object_ref(self));
}

/* The list's own keys (RET toggles, e edits, x deletes, u updates). */
static void
on_list_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
               gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	g_autoptr(GError) error = NULL;
	UsScript *s = values != NULL && values[0] != NULL ? gsurf_us_find_script(self, values[0])
		: NULL;
	guint i;

	(void)request;
	if (s == NULL)
		return;
	if (strcmp(action, "toggle") == 0) {
		for (i = 0; values[i] != NULL; i++) {
			UsScript *t = gsurf_us_find_script(self, values[i]);

			if (t != NULL && !set_enabled(self, t, !script_enabled(self, t), &error)) {
				gsurf_us_message(NULL, "%s", error->message);
				return;
			}
		}
		if (values[1] != NULL)
			gsurf_us_message(NULL, "Toggled %u scripts (from the next page load)",
				g_strv_length(values));
		else
			gsurf_us_message(NULL, "%s %s (from the next page load)",
				script_enabled(self, s) ? "Enabled" : "Disabled",
				s->meta->name != NULL ? s->meta->name : s->id);
	} else if (strcmp(action, "edit") == 0) {
		edit_script(self, s->path);
	} else if (strcmp(action, "update") == 0) {
		gsurf_us_update(self, NULL, s->id, TRUE);
	} else if (strcmp(action, "delete") == 0) {
		gint64 now = g_get_monotonic_time();

		/* x twice on the same script: the confirmation. */
		if (g_strcmp0(self->delete_armed, s->id) != 0 ||
		    now - self->delete_armed_at > DELETE_CONFIRM_US) {
			g_free(self->delete_armed);
			self->delete_armed = g_strdup(s->id);
			self->delete_armed_at = now;
			gsurf_us_message(NULL, "Press x again to delete %s (moved to the trash)",
				s->meta->name != NULL ? s->meta->name : s->id);
			return;
		}
		g_clear_pointer(&self->delete_armed, g_free);
		if (!trash_script(self, s, &error)) {
			gsurf_us_message(NULL, "Cannot delete %s: %s", s->id, error->message);
			return;
		}
		gsurf_us_message(NULL, "Deleted %s", s->meta->name != NULL ? s->meta->name : s->id);
		gsurf_us_reload(self);
	}
	refresh_list(self);
}

static void
on_list_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;

	(void)value;
	if (self->list_request == request)
		g_clear_object(&self->list_request);
}

static gboolean
cmd_userscripts(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
                GError **error)
{
	GsurfUserscriptsModule *self = user_data;
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) candidates = NULL;
	guint i;

	(void)args;
	(void)error;
	candidates = list_candidates(self, view != NULL ? view : active_view());
	if (candidates->len == 0) {
		gsurf_prompt_message(window, "No user scripts (userscript-new makes one; "
			"a *.user.js link installs one)");
		return TRUE;
	}
	if (self->list_request != NULL) {
		GsurfPromptRequest *old = g_steal_pointer(&self->list_request);

		gsurf_prompt_request_cancel(old);
		g_object_unref(old);
	}
	req = gsurf_prompt_request_new("User scripts", GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_set_require_match(req, TRUE);
	for (i = 0; i < candidates->len; i++)
		gsurf_prompt_request_add_candidate(req,
			gsurf_prompt_candidate_copy(g_ptr_array_index(candidates, i)));
	gsurf_prompt_request_add_list_key(req, "RET", "toggle", "toggle");
	gsurf_prompt_request_add_list_key(req, "e", "edit", "edit");
	gsurf_prompt_request_add_list_key(req, "x", "delete", "delete");
	gsurf_prompt_request_add_list_key(req, "u", "update", "update");
	g_signal_connect(req, "action", G_CALLBACK(on_list_action), self);
	g_signal_connect(req, "finished", G_CALLBACK(on_list_finished), self);
	self->list_request = g_object_ref(req);
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* ================================================================== */
/* Other commands                                                      */
/* ================================================================== */

static gboolean
cmd_install(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
            GError **error)
{
	GsurfUserscriptsModule *self = user_data;

	(void)view;
	if (args == NULL || *args == '\0') {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"userscript-install needs a URL or a file");
		return FALSE;
	}
	gsurf_us_install(self, window, args, TRUE, NULL);
	return TRUE;
}

static gboolean
cmd_update(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
           GError **error)
{
	GsurfUserscriptsModule *self = user_data;

	(void)view;
	(void)error;
	gsurf_us_update(self, window, args != NULL && *args != '\0' ? args : NULL, TRUE);
	return TRUE;
}

static gboolean
cmd_reload(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
           GError **error)
{
	GsurfUserscriptsModule *self = user_data;
	g_autofree gchar *text = NULL;

	(void)view;
	(void)args;
	(void)error;
	gsurf_us_reload(self);
	text = g_strdup_printf("Reloaded %u user script%s (from the next page load)",
		self->scripts->len, self->scripts->len == 1 ? "" : "s");
	gsurf_prompt_message(window, text);
	return TRUE;
}

/* The template of userscript-new. */
static const gchar new_template[] =
	"// ==UserScript==\n"
	"// @name        %s\n"
	"// @namespace   gsurf\n"
	"// @version     0.1\n"
	"// @description \n"
	"// @match       %s\n"
	"// @grant       none\n"
	"// ==/UserScript==\n"
	"\n"
	"(function () {\n"
	"\t'use strict';\n"
	"\n"
	"})();\n";

static gboolean
cmd_new(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
        GError **error)
{
	GsurfUserscriptsModule *self = user_data;
	const gchar *uri = view != NULL ? gsurf_view_get_uri(view) : NULL;
	g_autoptr(GUri) parsed = uri != NULL ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
	const gchar *host = parsed != NULL ? g_uri_get_host(parsed) : NULL;
	const gchar *scheme = parsed != NULL ? g_uri_get_scheme(parsed) : NULL;
	g_autofree gchar *match = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *slug = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *text = NULL;
	guint n;

	(void)args;
	/* 1. @match the current site (https, or http for an http page). */
	if (host != NULL && *host != '\0' && (g_strcmp0(scheme, "http") == 0 ||
	                                      g_strcmp0(scheme, "https") == 0)) {
		match = g_strdup_printf("%s://%s/*", scheme, host);
		name = g_strdup_printf("%s tweaks", host);
	} else {
		match = g_strdup("https://example.org/*");
		name = g_strdup("New script");
	}

	/* 2. A file name that is not taken. */
	slug = gsurf_userscript_id_for(NULL, host != NULL ? host : "new");
	*strrchr(slug, '-') = '\0';
	if (g_mkdir_with_parents(self->dir, 0700) != 0) {
		g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno), "cannot create %s: %s",
			self->dir, g_strerror(errno));
		return FALSE;
	}
	for (n = 1; n < 1000; n++) {
		g_free(path);
		path = n == 1 ? g_strdup_printf("%s/%s.user.js", self->dir, slug)
		              : g_strdup_printf("%s/%s-%u.user.js", self->dir, slug, n);
		if (!g_file_test(path, G_FILE_TEST_EXISTS))
			break;
	}
	if (n > 1) {
		gchar *numbered = g_strdup_printf("%s %u", name, n);

		g_free(name);
		name = numbered;
	}

	/* 3. Written, loaded, opened in the editor. */
	text = g_strdup_printf(new_template, name, match);
	if (!g_file_set_contents_full(path, text, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0644, error))
		return FALSE;
	gsurf_us_reload(self);
	edit_script(self, path);
	{
		g_autofree gchar *msg = g_strdup_printf("New script %s", path);

		gsurf_prompt_message(window, msg);
	}
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* userscript-menu                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfUserscriptsModule *self;
	GsurfView              *view;
} MenuOpen;

static void
menu_open_free(gpointer data)
{
	MenuOpen *m = data;

	g_object_unref(m->self);
	g_clear_object(&m->view);
	g_free(m);
}

static void
on_menu_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	MenuOpen *m = user_data;
	GsurfUserscriptsModule *self = m->self;
	g_auto(GStrv) parts = NULL;
	UsScript *s;

	(void)request;
	if (value == NULL || m->view == NULL)
		return;
	/* the menu may be older than a secret hold */
	if (!gsurf_remote_check_command(m->view, "userscript-menu", NULL))
		return;
	parts = g_strsplit(value, "\x1f", 3);
	if (g_strv_length(parts) < 2 || (s = gsurf_us_find_script(self, parts[1])) == NULL)
		return;

	/* "m": a GM_registerMenuCommand entry; "r": a context-menu script. */
	if (strcmp(parts[0], "m") == 0 && parts[2] != NULL) {
		g_autoptr(JsonBuilder) b = json_builder_new();
		g_autoptr(JsonNode) root = NULL;
		g_autofree gchar *json = NULL;

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "t");
		json_builder_add_string_value(b, "menu");
		json_builder_set_member_name(b, "cid");
		json_builder_add_string_value(b, parts[2]);
		json_builder_end_object(b);
		root = json_builder_get_root(b);
		json = json_to_string(root, FALSE);
		gsurf_us_deliver(self, m->view, s, json);
	} else if (strcmp(parts[0], "r") == 0) {
		g_autofree gchar *source = script_page_source(self, s, TRUE);

		if (s->world != NULL)
			gsurf_view_run_javascript_in_world_async(m->view, source, s->world, NULL, NULL,
				NULL);
		else
			gsurf_view_run_javascript_async(m->view, source, NULL, NULL, NULL);
	}
}

static gboolean
cmd_menu(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
         GError **error)
{
	GsurfUserscriptsModule *self = user_data;
	g_autoptr(GsurfPromptRequest) req = NULL;
	UsViewState *vs;
	MenuOpen *m;
	const gchar *uri;
	guint i, n = 0;

	(void)args;
	(void)error;
	if (view == NULL)
		view = active_view();
	vs = view != NULL ? g_hash_table_lookup(self->views, view) : NULL;
	uri = view != NULL ? gsurf_view_get_uri(view) : NULL;
	req = gsurf_prompt_request_new("Script command: ", GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_require_match(req, TRUE);

	/* 1. The commands the page's scripts registered. */
	for (i = 0; vs != NULL && i < vs->menu->len; i++) {
		UsMenuEntry *e = g_ptr_array_index(vs->menu, i);
		UsScript *s = gsurf_us_find_script(self, e->script_id);
		g_autofree gchar *value = g_strdup_printf("m\x1f%s\x1f%s", e->script_id, e->cid);

		if (s == NULL)
			continue;
		gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(e->caption,
			s->meta->name, value, NULL));
		n++;
	}

	/* 2. The context-menu scripts that match the page. */
	for (i = 0; i < self->scripts->len; i++) {
		UsScript *s = g_ptr_array_index(self->scripts, i);
		g_autofree gchar *value = NULL;
		g_autofree gchar *label = NULL;

		if (s->legacy || s->meta->run_at != GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU ||
		    !script_enabled(self, s) || s->problem != NULL ||
		    !gsurf_userscript_meta_matches(s->meta, uri))
			continue;
		value = g_strdup_printf("r\x1f%s", s->id);
		label = g_strdup_printf("Run %s", s->meta->name);
		gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(label,
			"context-menu script", value, NULL));
		n++;
	}
	if (n == 0) {
		gsurf_prompt_message(window, "No user script commands on this page");
		return TRUE;
	}
	m = g_new0(MenuOpen, 1);
	m->self = g_object_ref(self);
	m->view = view != NULL ? g_object_ref(view) : NULL;
	g_signal_connect_data(req, "finished", G_CALLBACK(on_menu_finished), m,
		(GClosureNotify)(void (*)(void))menu_open_free, 0);
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* ================================================================== */
/* The control socket                                                  */
/* ================================================================== */

static void
add_strings(JsonBuilder *b, const gchar *member, GPtrArray *list)
{
	guint i;

	json_builder_set_member_name(b, member);
	json_builder_begin_array(b);
	for (i = 0; list != NULL && i < list->len; i++)
		json_builder_add_string_value(b, g_ptr_array_index(list, i));
	json_builder_end_array(b);
}

static void
add_nullable(JsonBuilder *b, const gchar *member, const gchar *value)
{
	json_builder_set_member_name(b, member);
	if (value != NULL)
		json_builder_add_string_value(b, value);
	else
		json_builder_add_null_value(b);
}

JsonNode *
gsurf_us_script_json(GsurfUserscriptsModule *self, UsScript *s, GsurfView *view)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	UsViewState *vs = view != NULL ? g_hash_table_lookup(self->views, view) : NULL;
	const gchar *uri = view != NULL ? gsurf_view_get_uri(view) : NULL;

	g_autofree gchar *base = g_path_get_basename(s->path);

	/* A script without metadata is named by its file. */
	json_builder_begin_object(b);
	add_nullable(b, "id", s->id);
	add_nullable(b, "name", s->meta->name != NULL ? s->meta->name : base);
	add_nullable(b, "namespace", s->meta->namespace_);
	add_nullable(b, "version", s->meta->version);
	add_nullable(b, "description", s->meta->description);
	add_nullable(b, "file", s->path);
	json_builder_set_member_name(b, "enabled");
	json_builder_add_boolean_value(b, script_enabled(self, s));
	json_builder_set_member_name(b, "metadata");
	json_builder_add_boolean_value(b, !s->legacy);
	json_builder_set_member_name(b, "world");
	json_builder_add_string_value(b, s->world != NULL ? "isolated" : "page");
	add_nullable(b, "problem", s->problem);
	add_strings(b, "matches", s->meta->match);
	add_strings(b, "includes", s->meta->include);
	add_strings(b, "grants", s->meta->grant);
	add_strings(b, "connects", s->meta->connect);
	add_strings(b, "requires", s->meta->require);
	json_builder_set_member_name(b, "run_at");
	json_builder_add_string_value(b,
		s->meta->run_at == GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START ? "document-start" :
		s->meta->run_at == GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE ? "document-idle" :
		s->meta->run_at == GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU ? "context-menu"
		: "document-end");
	json_builder_set_member_name(b, "matches_page");
	json_builder_add_boolean_value(b, s->legacy || gsurf_userscript_meta_matches(s->meta, uri));
	json_builder_set_member_name(b, "runs");
	json_builder_add_int_value(b,
		vs != NULL ? (gint64)GPOINTER_TO_UINT(g_hash_table_lookup(vs->runs, s->id)) : 0);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* The view a call names ({view: id}), else the active one. */
static GsurfView *
param_view(JsonObject *params)
{
	GsurfApplication *app = gsurf_module_manager_get_application(
		gsurf_module_manager_get_default());
	JsonNode *member = params != NULL ? json_object_get_member(params, "view") : NULL;
	GPtrArray *windows;
	guint i, j;
	gint64 id;

	if (member == NULL || !JSON_NODE_HOLDS_VALUE(member) ||
	    json_node_get_value_type(member) != G_TYPE_INT64 || app == NULL)
		return active_view();
	id = json_node_get_int(member);
	windows = gsurf_application_get_windows(app);
	for (i = 0; windows != NULL && i < windows->len; i++) {
		GPtrArray *views = gsurf_window_get_views(g_ptr_array_index(windows, i));

		for (j = 0; views != NULL && j < views->len; j++)
			if ((gint64)gsurf_view_get_id(g_ptr_array_index(views, j)) == id)
				return g_ptr_array_index(views, j);
	}
	return active_view();
}

/* userscripts.list {view?}: every managed script. */
static void
method_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	GsurfView *view = param_view(gsurf_control_invocation_get_params(inv));
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	(void)server;
	for (i = 0; i < self->scripts->len; i++) {
		UsScript *s = g_ptr_array_index(self->scripts, i);

		if (s->managed)
			json_array_add_element(array, gsurf_us_script_json(self, s, view));
	}
	json_node_take_array(node, array);
	gsurf_control_invocation_return_value(inv, node);
}

/* userscripts.set {id, enabled}: switch one; returns it. */
static void
method_set(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	const gchar *id = params != NULL ? string_member(params, "id", 256) : NULL;
	JsonNode *enabled = params != NULL ? json_object_get_member(params, "enabled") : NULL;
	g_autoptr(GError) error = NULL;
	UsScript *s;

	(void)server;
	if (id == NULL || enabled == NULL || !JSON_NODE_HOLDS_VALUE(enabled) ||
	    json_node_get_value_type(enabled) != G_TYPE_BOOLEAN) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"needs {id: string, enabled: bool}");
		return;
	}
	s = gsurf_us_find_script(self, id);
	if (s == NULL || !s->managed) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no user script '%s'", id);
		return;
	}
	if (!set_enabled(self, s, json_node_get_boolean(enabled), &error)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED, "%s",
			error->message);
		return;
	}
	gsurf_control_invocation_return_value(inv, gsurf_us_script_json(self, s, active_view()));
}

/* userscripts.install {url | path}: install without asking (the socket
 * is the user's own; see docs/userscripts.org). Answers once done. */
static void
method_install(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	const gchar *url = params != NULL ? string_member(params, "url", URL_MAX) : NULL;
	const gchar *path = params != NULL ? string_member(params, "path", URL_MAX) : NULL;

	(void)server;
	if ((url == NULL) == (path == NULL)) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"needs {url: string} or {path: string}");
		return;
	}
	gsurf_us_install(self, NULL, url != NULL ? url : path, FALSE, inv);
}

/* userscripts.reload: read the scripts again. */
static void
method_reload(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer user_data)
{
	GsurfUserscriptsModule *self = user_data;
	JsonNode *node = json_node_new(JSON_NODE_VALUE);

	(void)server;
	gsurf_us_reload(self);
	json_node_set_int(node, self->scripts->len);
	gsurf_control_invocation_return_value(inv, node);
}

static void
gsurf_userscripts_register_methods(GsurfControlProvider *provider, GsurfControlServer *server)
{
	gsurf_control_server_add_method(server, "userscripts.list",
		"The user scripts of the scripts directory: id, name, namespace, version, "
		"description, file, enabled, metadata, world (page|isolated), problem, matches, "
		"includes, grants, connects, requires, run_at, matches_page and runs (on VIEW, "
		"default the active one)", "{view?: int}", method_list, provider, NULL);
	gsurf_control_server_add_method(server, "userscripts.set",
		"Switch a user script on or off (kept in state.yaml; from the next page load); "
		"returns it", "{id: string, enabled: bool}", method_set, provider, NULL);
	gsurf_control_server_add_method(server, "userscripts.install",
		"Install (or update) a user script from a URL or a file, with its @require and "
		"@resource downloads, WITHOUT asking (the socket is the user's own); returns it",
		"{url: string} | {path: string}", method_install, provider, NULL);
	gsurf_control_server_add_method(server, "userscripts.reload",
		"Read every user script again; returns how many there are", "{}", method_reload,
		provider, NULL);
}

static void
gsurf_userscripts_control_init(GsurfControlProviderInterface *iface)
{
	iface->register_methods = gsurf_userscripts_register_methods;
}

/* ================================================================== */
/* The module                                                          */
/* ================================================================== */

static const gchar *
gsurf_userscripts_get_name(GsurfModule *m)
{
	(void)m;
	return "userscripts";
}

static const gchar *
gsurf_userscripts_get_description(GsurfModule *m)
{
	(void)m;
	return "Greasemonkey-style user scripts: metadata, GM API, install, global and "
		"per-site scripts";
}

static void
copy_rules(GsurfUserscriptsModule *self, GPtrArray *rules)
{
	guint i;

	g_ptr_array_set_size(self->config_rules, 0);
	for (i = 0; rules != NULL && i < rules->len; i++) {
		const GsurfUserscriptsConfigRule *r = g_ptr_array_index(rules, i);

		g_ptr_array_add(self->config_rules, gsurf_userscripts_config_rule_new(r->match,
			r->file));
	}
}

/**
 * gsurf_userscripts_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Reads config->modules.userscripts (#GsurfUserscriptsConfig): `global`,
 * `dir` (else $XDG_CONFIG_HOME/gsurf/scripts), `inject_time`, `rules`,
 * `gm_api`, `install_from_links`, `xhr_max_bytes`, `xhr_timeout` and
 * `values_max_bytes`; out-of-range numbers are reported and defaulted.
 * The scripts are read again when the module is active.
 */
static void
gsurf_userscripts_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfUserscriptsConfig *opts = (config != NULL) ? &config->modules.userscripts : NULL;

	/* 1. Defaults. */
	self->at_end = TRUE;
	g_clear_pointer(&self->global, g_free);
	g_ptr_array_set_size(self->config_rules, 0);
	g_clear_pointer(&self->dir, g_free);
	self->dir_configured = FALSE;
	self->gm_api = TRUE;
	self->install_from_links = TRUE;
	self->xhr_max_bytes = 10 * 1024 * 1024;
	self->xhr_timeout = 30;
	self->values_max_bytes = GSURF_USERSCRIPT_VALUES_MAX;

	/* 2. The options. */
	if (opts != NULL) {
		if (g_strcmp0(opts->inject_time, "start") == 0)
			self->at_end = FALSE;
		else if (opts->inject_time != NULL && g_strcmp0(opts->inject_time, "end") != 0)
			g_warning("gsurf: userscripts: inject_time '%s' is not start or end; using end",
				opts->inject_time);
		self->global = g_strdup(opts->global);
		copy_rules(self, opts->rules);
		if (opts->dir != NULL && *opts->dir != '\0') {
			self->dir = gsurf_resolve_path(opts->dir);
			self->dir_configured = TRUE;
		}
		self->gm_api = opts->gm_api;
		self->install_from_links = opts->install_from_links;
		if (opts->xhr_max_bytes >= 1024)
			self->xhr_max_bytes = (gsize)opts->xhr_max_bytes;
		else
			g_warning("gsurf: userscripts: xhr_max_bytes must be at least 1024 (got %d)",
				opts->xhr_max_bytes);
		if (opts->xhr_timeout >= 1)
			self->xhr_timeout = (guint)opts->xhr_timeout;
		else
			g_warning("gsurf: userscripts: xhr_timeout must be at least 1 (got %d)",
				opts->xhr_timeout);
		if (opts->values_max_bytes >= 1024)
			self->values_max_bytes = (gsize)opts->values_max_bytes;
		else
			g_warning("gsurf: userscripts: values_max_bytes must be at least 1024 (got %d)",
				opts->values_max_bytes);
	}
	if (self->dir == NULL)
		self->dir = g_build_filename(g_get_user_config_dir(), "gsurf", "scripts", NULL);

	/* 3. Applied at once when running. */
	if (self->active) {
		watch_dir(self);
		gsurf_us_reload(self);
	}
}

static gboolean
gsurf_userscripts_activate(GsurfModule *m)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(m);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	self->active = TRUE;
	watch_dir(self);
	gsurf_us_reload(self);

	gsurf_module_manager_register_command(mgr, "userscripts",
		"List the user scripts: RET toggles, e edits in $EDITOR, x x deletes (to the "
		"trash), u updates, d marks",
		GSURF_COMMAND_NONE, cmd_userscripts, self, NULL);
	gsurf_module_manager_register_command(mgr, "userscript-install",
		"Install a user script from a URL or a file (shows what it asks for, then y/n)",
		GSURF_COMMAND_TAKES_ARGS, cmd_install, self, NULL);
	gsurf_module_manager_register_command(mgr, "userscripts-update",
		"Update the user scripts from their @downloadURL/@updateURL (an ID: that one); "
		"asks when an update wants more grants, hosts or sites",
		GSURF_COMMAND_NONE, cmd_update, self, NULL);
	gsurf_module_manager_register_command(mgr, "userscript-new",
		"Create a user script for the current site (@match https://host/*, @grant none) "
		"and open it in $EDITOR",
		GSURF_COMMAND_NONE, cmd_new, self, NULL);
	gsurf_module_manager_register_command(mgr, "userscripts-reload",
		"Read the user scripts again (they apply from the next page load)",
		GSURF_COMMAND_NONE, cmd_reload, self, NULL);
	gsurf_module_manager_register_command(mgr, "userscript-menu",
		"The current page's user script commands (GM_registerMenuCommand) and "
		"context-menu scripts: RET runs one",
		GSURF_COMMAND_NONE, cmd_menu, self, NULL);
	return TRUE;
}

static void
gsurf_userscripts_deactivate(GsurfModule *m)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(m);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_module_manager_unregister_command(mgr, "userscripts");
	gsurf_module_manager_unregister_command(mgr, "userscript-install");
	gsurf_module_manager_unregister_command(mgr, "userscripts-update");
	gsurf_module_manager_unregister_command(mgr, "userscript-new");
	gsurf_module_manager_unregister_command(mgr, "userscripts-reload");
	gsurf_module_manager_unregister_command(mgr, "userscript-menu");
	self->active = FALSE;
	/* no update run outlives the module, nor an install */
	gsurf_us_update_stop(self);
	gsurf_us_install_cancel(self);
	if (self->list_request != NULL) {
		GsurfPromptRequest *old = g_steal_pointer(&self->list_request);

		gsurf_prompt_request_cancel(old);
		g_object_unref(old);
	}
	g_clear_handle_id(&self->reload_id, g_source_remove);
	if (self->monitor != NULL) {
		g_signal_handlers_disconnect_by_data(self->monitor, self);
		g_file_monitor_cancel(self->monitor);
		g_clear_object(&self->monitor);
	}
	gsurf_us_xhr_cancel_all(self);
	cancel_save(self);
	save_values(self);
	drop_views(self);
}

static void
gsurf_userscripts_module_dispose(GObject *object)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(object);

	if (self->active)
		gsurf_userscripts_deactivate(GSURF_MODULE(self));
	G_OBJECT_CLASS(gsurf_userscripts_module_parent_class)->dispose(object);
}

static void
gsurf_userscripts_module_finalize(GObject *object)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(object);

	g_clear_handle_id(&self->reload_id, g_source_remove);
	drop_views(self);
	g_clear_pointer(&self->views, g_hash_table_unref);
	g_clear_pointer(&self->by_handler, g_hash_table_unref);
	g_clear_pointer(&self->scripts, g_ptr_array_unref);
	g_clear_pointer(&self->config_rules, g_ptr_array_unref);
	g_clear_pointer(&self->state, gsurf_userscript_state_free);
	g_clear_pointer(&self->values, g_hash_table_unref);
	g_clear_pointer(&self->sessions, g_hash_table_unref);
	g_clear_pointer(&self->xhrs, g_ptr_array_unref);
	g_free(self->global);
	g_free(self->dir);
	g_free(self->data_dir);
	g_free(self->delete_armed);
	G_OBJECT_CLASS(gsurf_userscripts_module_parent_class)->finalize(object);
}

static void
gsurf_userscripts_module_class_init(GsurfUserscriptsModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->dispose = gsurf_userscripts_module_dispose;
	object_class->finalize = gsurf_userscripts_module_finalize;
	module_class->activate = gsurf_userscripts_activate;
	module_class->deactivate = gsurf_userscripts_deactivate;
	module_class->get_name = gsurf_userscripts_get_name;
	module_class->get_description = gsurf_userscripts_get_description;
	module_class->configure = gsurf_userscripts_configure;
}

static void
gsurf_userscripts_module_init(GsurfUserscriptsModule *self)
{
	g_autofree gchar *state = NULL;

	self->at_end = TRUE;
	self->gm_api = TRUE;
	self->install_from_links = TRUE;
	self->xhr_max_bytes = 10 * 1024 * 1024;
	self->xhr_timeout = 30;
	self->values_max_bytes = GSURF_USERSCRIPT_VALUES_MAX;
	self->dir = g_build_filename(g_get_user_config_dir(), "gsurf", "scripts", NULL);
	self->data_dir = g_build_filename(g_get_user_data_dir(), "gsurf", "userscripts", NULL);
	state = g_build_filename(self->data_dir, "state.yaml", NULL);
	self->state = gsurf_userscript_state_new(state);
	self->scripts = g_ptr_array_new_with_free_func(script_free);
	self->by_handler = g_hash_table_new(g_str_hash, g_str_equal);
	self->values = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)gsurf_userscript_values_free);
	self->config_rules = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_userscripts_config_rule_free);
	self->views = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, view_state_free);
	self->sessions = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_object_unref);
	self->xhrs = g_ptr_array_new();
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_USERSCRIPTS_MODULE;
}
