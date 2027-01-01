/*
 * gsurf-control-methods.c - The core methods of the control socket
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every method goes through public core API only: the application's
 * active window and its views (stable ids, gsurf_view_lookup()), the
 * GsurfWindowLayout vfuncs (wmux needs no code of its own here), the
 * active GsurfTabTreeProvider (the tabs module), the container registry,
 * the module manager (mode, actions through the host's executor, module
 * activation) and the config. Kiosk mode refuses here what it refuses on
 * the keyboard: opening, reopening and navigating views, page.eval,
 * module toggles, and the actions gsurf_kiosk_allows_action() forbids.
 *
 * Views are addressed by "view" (the stable id gsurf_view_get_id()) or,
 * where it says so, "index" (a position in the window); without either
 * a method acts on the active view.
 */

#include "control/gsurf-control-private.h"
#include "config/gsurf-module-configs-private.h"

#include <math.h>
#include <string.h>
#include <unistd.h>

#include <glib/gstdio.h>

#include <yaml-glib.h>
#include "core/gsurf-remote.h"
#include "core/gsurf-site-settings.h"

#ifdef GSURF_HAVE_LRG_BACKEND
#include "backend/lrg/gsurf-lrg-window.h"
#endif
#ifdef GSURF_HAVE_LRG_3D
#include "backend/lrg/gsurf-lrg-scene.h"
#endif

/* ------------------------------------------------------------------ */
/* Parameters                                                          */
/* ------------------------------------------------------------------ */

/* The member @name of @params when present and not null. */
static JsonNode *
member(JsonObject *params, const gchar *name)
{
	JsonNode *node;

	if (params == NULL || !json_object_has_member(params, name))
		return NULL;
	node = json_object_get_member(params, name);
	return (node == NULL || JSON_NODE_HOLDS_NULL(node)) ? NULL : node;
}

static gboolean
arg_has(JsonObject *params, const gchar *name)
{
	return member(params, name) != NULL;
}

/* A string member, or NULL; @error set when it has another type. */
static gboolean
arg_string(JsonObject *params, const gchar *name, const gchar **out, GError **error)
{
	JsonNode *node = member(params, name);

	*out = NULL;
	if (node == NULL)
		return TRUE;
	if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'%s' must be a string", name);
		return FALSE;
	}
	*out = json_node_get_string(node);
	return TRUE;
}

/* An integer member: a JSON integer, an integral number or a string of
 * digits. @out keeps its value when absent. */
static gboolean
arg_int(JsonObject *params, const gchar *name, gint64 *out, GError **error)
{
	JsonNode *node = member(params, name);
	GType type;

	if (node == NULL)
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)) {
		type = json_node_get_value_type(node);
		if (type == G_TYPE_INT64) {
			*out = json_node_get_int(node);
			return TRUE;
		}
		if (type == G_TYPE_DOUBLE) {
			gdouble d = json_node_get_double(node);

			/* in range before the cast: converting a double outside
			 * gint64 (1e300, NaN) is undefined behaviour */
			if (isfinite(d) && d >= -9223372036854775808.0 && d < 9223372036854775808.0 &&
			    d == (gdouble)(gint64)d) {
				*out = (gint64)d;
				return TRUE;
			}
		}
		if (type == G_TYPE_STRING) {
			const gchar *text = json_node_get_string(node);
			gchar *end = NULL;
			gint64 v;

			if (text != NULL && *text != '\0') {
				v = g_ascii_strtoll(text, &end, 10);
				if (end != NULL && *end == '\0') {
					*out = v;
					return TRUE;
				}
			}
		}
	}
	g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
		"'%s' must be an integer", name);
	return FALSE;
}

/* An optional finite number parameter; FALSE (with INVALID_PARAMS) if it is
 * present but not a number. */
static gboolean
arg_double(JsonObject *params, const gchar *name, gdouble *out, GError **error)
{
	JsonNode *node = member(params, name);

	if (node == NULL)
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)
	    && (json_node_get_value_type(node) == G_TYPE_DOUBLE
	        || json_node_get_value_type(node) == G_TYPE_INT64)) {
		*out = json_node_get_double(node);
		if (isfinite(*out))
			return TRUE;
	}
	g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
		"'%s' must be a number", name);
	return FALSE;
}

/* A boolean member: a JSON boolean, or true/false/on/off/yes/no/1/0.
 * @out keeps its value when absent. */
static gboolean
arg_bool(JsonObject *params, const gchar *name, gboolean *out, GError **error)
{
	static const gchar *const yes[] = { "true", "1", "on", "yes", NULL };
	static const gchar *const no[] = { "false", "0", "off", "no", NULL };
	JsonNode *node = member(params, name);
	GType type;

	if (node == NULL)
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)) {
		type = json_node_get_value_type(node);
		if (type == G_TYPE_BOOLEAN) {
			*out = json_node_get_boolean(node);
			return TRUE;
		}
		if (type == G_TYPE_INT64) {
			*out = json_node_get_int(node) != 0;
			return TRUE;
		}
		if (type == G_TYPE_STRING) {
			const gchar *text = json_node_get_string(node);

			if (g_strv_contains(yes, text)) {
				*out = TRUE;
				return TRUE;
			}
			if (g_strv_contains(no, text)) {
				*out = FALSE;
				return TRUE;
			}
		}
	}
	g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
		"'%s' must be a boolean", name);
	return FALSE;
}

/* ------------------------------------------------------------------ */
/* Windows and views                                                   */
/* ------------------------------------------------------------------ */

static GsurfWindow *
get_window(GsurfControlServer *server, GError **error)
{
	GsurfWindow *window = gsurf_control_server_get_window(server);

	if (window == NULL)
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no window");
	return window;
}

/* Whether @window is still one of the application's (it may have closed). */
static gboolean
window_is_open(GsurfControlServer *server, GsurfWindow *window)
{
	GsurfApplication *app = gsurf_control_server_get_application(server);

	return app != NULL &&
		g_ptr_array_find(gsurf_application_get_windows(app), window, NULL);
}

static GsurfView *
view_by_id(GsurfWindow *window, gint64 id, GError **error)
{
	GsurfView *view = id > 0 ? gsurf_view_lookup((guint64)id) : NULL;

	if (view == NULL || gsurf_window_get_view_index(window, view) < 0) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"unknown view %" G_GINT64_FORMAT " (views.list gives the ids)", id);
		return NULL;
	}
	return view;
}

/*
 * resolve_view:
 * @id_name: the id parameter ("view", "parent", ...)
 * @allow_index: also accept "index" (a window position)
 * @default_active: without either, the active view
 *
 * Returns: (nullable): the view, or NULL with @error set
 */
static GsurfView *
resolve_view(GsurfWindow *window, JsonObject *params, const gchar *id_name,
             gboolean allow_index, gboolean default_active, GError **error)
{
	gint64 value = 0;
	guint n;

	if (arg_has(params, id_name)) {
		if (!arg_int(params, id_name, &value, error))
			return NULL;
		return view_by_id(window, value, error);
	}
	if (allow_index && arg_has(params, "index")) {
		if (!arg_int(params, "index", &value, error))
			return NULL;
		n = gsurf_window_get_n_views(window);
		if (value < 0 || value >= (gint64)n) {
			g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
				"index %" G_GINT64_FORMAT " out of range (the window has %u views)",
				value, n);
			return NULL;
		}
		return gsurf_window_get_nth_view(window, (guint)value);
	}
	if (default_active && gsurf_window_get_active_view(window) != NULL)
		return gsurf_window_get_active_view(window);
	if (default_active)
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no active view");
	else
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing '%s'%s", id_name, allow_index ? " (or 'index')" : "");
	return NULL;
}

/* The window and the view a page method addresses ("view"/"index"). */
static GsurfView *
target_view(GsurfControlServer *server, JsonObject *params, GsurfWindow **window_out,
            GError **error)
{
	GsurfWindow *window = get_window(server, error);

	if (window_out != NULL)
		*window_out = window;
	if (window == NULL)
		return NULL;
	return resolve_view(window, params, "view", TRUE, TRUE, error);
}

/* --- Tab memory: a page command wakes a discarded view (since 0.10.0) ---
 *
 * A discarded view (gsurf_view_discard(), the tab_discard module) shows
 * a blank page; a page command (page.text, page.eval, page.click, ...)
 * on it would read or act on nothing. Such a command restores the view
 * first and runs once the page has loaded again (or after
 * WAKE_TIMEOUT_SEC, whatever the page did), as if it had been sent then.
 * page.uri, page.title and views.list answer from the saved values and
 * do not wake anything. */

#define WAKE_TIMEOUT_SEC (30)

typedef void (*WakeMethod) (GsurfControlServer *server, GsurfControlInvocation *inv,
                            gpointer data);

typedef struct {
	GsurfControlServer     *server;   /* strong */
	GsurfControlInvocation *inv;      /* strong */
	gpointer                data;
	WakeMethod              method;
	GsurfView              *view;     /* strong */
	gulong                  load_id;
	guint                   timeout_id;
} Wake;

/* Run the waiting command now, once, and forget the wait. */
static void
wake_run(Wake *wake)
{
	if (wake->load_id != 0)
		g_signal_handler_disconnect(wake->view, wake->load_id);
	if (wake->timeout_id != 0)
		g_source_remove(wake->timeout_id);
	/* still the program's call, as in the server's handle_call() */
	gsurf_remote_enter();
	wake->method(wake->server, wake->inv, wake->data);
	gsurf_remote_leave();
	g_object_unref(wake->view);
	g_object_unref(wake->inv);
	g_object_unref(wake->server);
	g_free(wake);
}

static void
on_wake_load_changed(GsurfView *view, GsurfLoadEvent event, gpointer user_data)
{
	(void)view;
	if (event == GSURF_LOAD_FINISHED)
		wake_run(user_data);
}

static gboolean
on_wake_timeout(gpointer user_data)
{
	Wake *wake = user_data;

	wake->timeout_id = 0;
	wake_run(wake);
	return G_SOURCE_REMOVE;
}

/*
 * wake_then:
 * @server: the server
 * @inv: the page command
 * @data: its handler data
 * @method: its handler, run again once the page is back
 *
 * Returns: %TRUE when the addressed view was discarded: it is loading
 *   again and @method runs later; %FALSE to go on now (not discarded,
 *   or no such view: the handler reports that itself)
 */
static gboolean
wake_then(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data,
          WakeMethod method)
{
	GsurfView *view = target_view(server, gsurf_control_invocation_get_params(inv), NULL, NULL);
	Wake *wake;

	if (view == NULL || !gsurf_view_get_discarded(view))
		return FALSE;
	wake = g_new0(Wake, 1);
	wake->server = g_object_ref(server);
	wake->inv = g_object_ref(inv);
	wake->data = data;
	wake->method = method;
	wake->view = g_object_ref(view);
	wake->load_id = g_signal_connect(view, "load-changed",
		G_CALLBACK(on_wake_load_changed), wake);
	wake->timeout_id = g_timeout_add_seconds(WAKE_TIMEOUT_SEC, on_wake_timeout, wake);
	gsurf_view_undiscard(view);
	return TRUE;
}

/* Kiosk mode refuses @what. */
static gboolean
kiosk_refuses(const gchar *what, GError **error)
{
	if (!gsurf_kiosk_is_enabled())
		return FALSE;
	g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_PERMISSION_DENIED,
		"kiosk mode: %s is not allowed", what);
	return TRUE;
}

/*
 * A secret hold on @view refuses @what (screenshots, scripts), as the
 * control protocol's permission error.  Fail closed: a NULL view is held.
 */
static gboolean
hold_refuses(GsurfView *view, const gchar *what, GError **error)
{
	g_autoptr(GError) held = NULL;

	if (gsurf_view_check_secret_hold(view, what, &held))
		return FALSE;
	g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_PERMISSION_DENIED,
		held->message);
	return TRUE;
}

/* The same for the page's visible text, which shows a secret only when it
 * was typed into the page itself (contenteditable), not into a field. */
static gboolean
text_hold_refuses(GsurfView *view, const gchar *what, GError **error)
{
	g_autoptr(GError) held = NULL;

	if (gsurf_view_check_secret_hold_text(view, what, &held))
		return FALSE;
	g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_PERMISSION_DENIED,
		held->message);
	return TRUE;
}

/*
 * A secret hold on @view refuses the action or command line @name when it
 * reads the page back (js, print-pdf, ...: gsurf_view_check_secret_hold_run()).
 */
static gboolean
run_hold_refuses(GsurfView *view, const gchar *name, GError **error)
{
	g_autoptr(GError) held = NULL;

	if (gsurf_view_check_secret_hold_run(view, name, &held))
		return FALSE;
	g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_PERMISSION_DENIED,
		held->message);
	return TRUE;
}

static GsurfWindowLayout *
get_layout(GsurfWindow *window, GError **error)
{
	GsurfWindowLayout *layout = gsurf_window_get_layout(window);

	if (layout == NULL && gsurf_kiosk_is_enabled())
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_PERMISSION_DENIED,
			"kiosk mode shows a single view: wmux stays inactive");
	else if (layout == NULL)
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_UNSUPPORTED,
			"no window layout is installed: enable the wmux module "
			"(modules.wmux.enabled: true) to get panes and windows");
	return layout;
}

static GsurfTabTreeProvider *
tree_provider(void)
{
	GPtrArray *modules = gsurf_module_manager_get_modules(gsurf_module_manager_get_default());
	guint i;

	for (i = 0; modules != NULL && i < modules->len; i++) {
		GsurfModule *module = g_ptr_array_index(modules, i);

		if (gsurf_module_is_active(module) && GSURF_IS_TAB_TREE_PROVIDER(module))
			return GSURF_TAB_TREE_PROVIDER(module);
	}
	return NULL;
}

/* The tree parent of @view: the provider's, else the opener tree's
 * (docs/tabs.org, "Where the tree comes from"). */
static guint64
tree_parent(GsurfWindow *window, GsurfView *view)
{
	GsurfTabTreeProvider *provider = tree_provider();
	g_autoptr(GArray) stack = NULL;
	guint n;
	guint i;

	if (provider != NULL)
		return gsurf_tab_tree_provider_get_parent(provider, window, view);
	stack = g_array_new(FALSE, FALSE, sizeof(guint64));
	n = gsurf_window_get_n_views(window);
	for (i = 0; i < n; i++) {
		GsurfView *v = gsurf_window_get_nth_view(window, i);
		guint64 id = gsurf_view_get_id(v);
		guint64 opener = gsurf_view_get_opener_id(v);
		guint64 parent = 0;
		gint j;

		for (j = (gint)stack->len - 1; opener != 0 && j >= 0; j--) {
			if (g_array_index(stack, guint64, j) == opener) {
				parent = opener;
				break;
			}
		}
		if (parent != 0)
			g_array_set_size(stack, (guint)j + 1);
		else
			g_array_set_size(stack, 0);
		g_array_append_val(stack, id);
		if (v == view)
			return parent;
	}
	return 0;
}

/* The group (wmux window) and pane showing @view, when one does. */
static gboolean
find_pane(GsurfWindow *window, GsurfView *view, guint *group, guint *pane)
{
	GsurfWindowLayout *layout = gsurf_window_get_layout(window);
	g_autoptr(GPtrArray) groups = NULL;
	guint64 id = gsurf_view_get_id(view);
	guint n_groups;
	guint g;
	guint i;

	if (layout == NULL)
		return FALSE;
	groups = gsurf_window_layout_list_groups(layout, window);
	n_groups = groups != NULL ? groups->len : 1;
	for (g = 0; g < n_groups; g++) {
		guint index = groups != NULL
			? gsurf_layout_group_get_index(g_ptr_array_index(groups, g)) : 0;
		g_autoptr(GPtrArray) panes = gsurf_window_layout_list_panes(layout, window, index);

		for (i = 0; panes != NULL && i < panes->len; i++) {
			GsurfLayoutPane *p = g_ptr_array_index(panes, i);

			if (gsurf_layout_pane_get_view_id(p) == id) {
				if (group != NULL)
					*group = index;
				if (pane != NULL)
					*pane = gsurf_layout_pane_get_index(p);
				return TRUE;
			}
		}
	}
	return FALSE;
}

static void
add_string_or_null(JsonBuilder *b, const gchar *name, const gchar *value)
{
	json_builder_set_member_name(b, name);
	if (value != NULL)
		json_builder_add_string_value(b, value);
	else
		json_builder_add_null_value(b);
}

/* The members describing @view (at @index in @window): index, id, uri,
 * title, active, visible, secret_hold, muted, playing_audio, discarded, opener_id,
 * parent_id, container (+ name, color, temporary), pane. */
static void
add_view_members(JsonBuilder *b, GsurfWindow *window, GsurfView *view, guint index)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	const gchar *container_id = gsurf_view_get_container_id(view);
	GsurfContainer *container = NULL;
	const gchar *uri = gsurf_view_get_uri(view);
	const gchar *title = gsurf_view_get_title(view);
	guint group;
	guint pane;

	/* 1. Identity and page. */
	json_builder_set_member_name(b, "index");
	json_builder_add_int_value(b, index);
	json_builder_set_member_name(b, "id");
	json_builder_add_int_value(b, (gint64)gsurf_view_get_id(view));
	json_builder_set_member_name(b, "uri");
	json_builder_add_string_value(b, uri != NULL ? uri : "");
	json_builder_set_member_name(b, "title");
	json_builder_add_string_value(b, title != NULL ? title : "");

	/* 2. Focus and visibility. */
	json_builder_set_member_name(b, "active");
	json_builder_add_boolean_value(b, view == gsurf_window_get_active_view(window));
	json_builder_set_member_name(b, "visible");
	json_builder_add_boolean_value(b, gsurf_window_get_view_visible(window, view));
	json_builder_set_member_name(b, "secret_hold");
	json_builder_add_boolean_value(b, gsurf_view_get_secret_hold(view));
	/* Audio (since 0.9.0): the tab's mute flag and whether it sounds. */
	json_builder_set_member_name(b, "muted");
	json_builder_add_boolean_value(b, gsurf_view_get_muted(view));
	json_builder_set_member_name(b, "playing_audio");
	json_builder_add_boolean_value(b, gsurf_view_get_playing_audio(view));
	/* Tab memory (since 0.10.0): the page is unloaded (tab_discard). */
	json_builder_set_member_name(b, "discarded");
	json_builder_add_boolean_value(b, gsurf_view_get_discarded(view));

	/* 3. Tree: the opener (fixed) and the tree parent. */
	json_builder_set_member_name(b, "opener_id");
	json_builder_add_int_value(b, (gint64)gsurf_view_get_opener_id(view));
	json_builder_set_member_name(b, "parent_id");
	json_builder_add_int_value(b, (gint64)tree_parent(window, view));

	/* 4. Container (null = default). */
	if (container_id != NULL && registry != NULL)
		container = gsurf_container_registry_lookup(registry, container_id);
	add_string_or_null(b, "container", container_id);
	add_string_or_null(b, "container_name",
		container != NULL ? gsurf_container_get_name(container) : NULL);
	add_string_or_null(b, "container_color",
		container != NULL ? gsurf_container_get_color(container) : NULL);
	json_builder_set_member_name(b, "container_temporary");
	json_builder_add_boolean_value(b, container != NULL &&
		gsurf_container_get_temporary(container));

	/* 5. Pane: which wmux window and pane show it. */
	json_builder_set_member_name(b, "pane");
	if (find_pane(window, view, &group, &pane)) {
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "window");
		json_builder_add_int_value(b, group);
		json_builder_set_member_name(b, "index");
		json_builder_add_int_value(b, pane);
		json_builder_end_object(b);
	} else {
		json_builder_add_null_value(b);
	}
}

static JsonNode *
view_node(GsurfWindow *window, GsurfView *view)
{
	g_autoptr(JsonBuilder) b = json_builder_new();

	json_builder_begin_object(b);
	add_view_members(b, window, view, (guint)MAX(gsurf_window_get_view_index(window, view), 0));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static JsonNode *
string_node(const gchar *text)
{
	JsonNode *node = json_node_new(JSON_NODE_VALUE);

	json_node_set_string(node, text != NULL ? text : "");
	return node;
}

/* Answers @inv with @error (consumed). */
static void
fail(GsurfControlInvocation *inv, GError *error)
{
	gsurf_control_invocation_return_gerror(inv, error);
	g_error_free(error);
}

/* ----- Frames ----- */

/*
 * The optional 'frame' parameter of the page methods: a frame id (from
 * page.frames) or the frame's site ("js.stripe.com", matched on the host).  @out
 * is NULL when it is absent: the main frame.
 */
static gboolean
arg_frame(JsonObject *params, gchar **out, GError **error)
{
	JsonNode *node = member(params, "frame");

	*out = NULL;
	if (node == NULL)
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)) {
		GType type = json_node_get_value_type(node);

		if (type == G_TYPE_INT64 && json_node_get_int(node) > 0) {
			*out = g_strdup_printf("%" G_GINT64_FORMAT, json_node_get_int(node));
			return TRUE;
		}
		if (type == G_TYPE_STRING && *json_node_get_string(node) != '\0') {
			*out = g_strdup(json_node_get_string(node));
			return TRUE;
		}
	}
	g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
		"'frame' must be a frame id (page.frames gives them) or a site: host, "
			"host:port or *.host");
	return FALSE;
}

/* The control code for an error from gsurf_view_run_javascript_in_frame_*
 * and gsurf_view_list_frames_*: no such frame, no frames module, or the
 * script itself. */
static GsurfControlError
frame_error_code(const GError *error)
{
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND))
		return GSURF_CONTROL_ERROR_NOT_FOUND;
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
		return GSURF_CONTROL_ERROR_UNSUPPORTED;
	return GSURF_CONTROL_ERROR_FAILED;
}

/* Answers @inv with a script's @error: "javascript failed: ..." unless
 * the frame was not there or cannot be reached. */
static void
fail_script(GsurfControlInvocation *inv, const GError *error)
{
	GsurfControlError code = error != NULL ? frame_error_code(error)
	                                       : GSURF_CONTROL_ERROR_FAILED;

	if (code != GSURF_CONTROL_ERROR_FAILED)
		gsurf_control_invocation_return_error_literal(inv, code, error->message);
	else
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"javascript failed: %s", error != NULL ? error->message : "no result");
}

/* Loads @input in @view, letting URI-handler modules (search engines)
 * rewrite it first, as the gsurf binary does for typed input. */
static void
load_rewritten(GsurfView *view, const gchar *input)
{
	g_autofree gchar *rewritten = gsurf_module_manager_dispatch_rewrite_uri(
		gsurf_module_manager_get_default(), input);

	gsurf_view_load_uri(view, rewritten != NULL ? rewritten : input);
}

/* A container argument: an id from the registry, "temporary" or
 * "default". */
static gboolean
check_container(const gchar *container, GError **error)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();

	if (g_strcmp0(container, GSURF_CONTAINER_TEMPORARY) == 0 ||
	    g_strcmp0(container, GSURF_CONTAINER_DEFAULT) == 0)
		return TRUE;
	if (container != NULL && registry != NULL &&
	    gsurf_container_registry_lookup(registry, container) != NULL)
		return TRUE;
	g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
		"unknown container '%s' (containers.list gives the ids; \"temporary\" and "
		"\"default\" are always accepted)", container != NULL ? container : "");
	return FALSE;
}

/* ----- For gsurf-control-automation.c (gsurf-control-private.h) ----- */

gboolean
gsurf_control_arg_string(JsonObject *params, const gchar *name, const gchar **out,
                         GError **error)
{
	return arg_string(params, name, out, error);
}

gboolean
gsurf_control_arg_bool(JsonObject *params, const gchar *name, gboolean *out, GError **error)
{
	return arg_bool(params, name, out, error);
}

gboolean
gsurf_control_arg_double(JsonObject *params, const gchar *name, gdouble *out, GError **error)
{
	return arg_double(params, name, out, error);
}

GsurfView *
gsurf_control_page(GsurfControlServer *server, JsonObject *params, gchar **frame,
                   const gchar *driving, GError **error)
{
	if (driving != NULL && kiosk_refuses(driving, error))
		return NULL;
	if (frame != NULL && !arg_frame(params, frame, error))
		return NULL;
	return target_view(server, params, NULL, error);
}

gboolean
gsurf_control_wake_then(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data,
                        GsurfControlHandler method)
{
	return wake_then(server, inv, data, method);
}

gboolean
gsurf_control_hold_refuses(GsurfView *view, const gchar *what, GError **error)
{
	return hold_refuses(view, what, error);
}

void
gsurf_control_fail_script(GsurfControlInvocation *inv, const GError *error)
{
	fail_script(inv, error);
}

/* ------------------------------------------------------------------ */
/* instance.info                                                       */
/* ------------------------------------------------------------------ */

static void
m_instance_info(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GsurfApplication *app = gsurf_control_server_get_application(server);
	GsurfWindow *window = gsurf_control_server_get_window(server);
	GsurfView *view = window != NULL ? gsurf_window_get_active_view(window) : NULL;
	GPtrArray *windows = app != NULL ? gsurf_application_get_windows(app) : NULL;
	g_autoptr(JsonBuilder) b = json_builder_new();
	guint n_views = 0;
	guint i;

	(void)data;
	for (i = 0; windows != NULL && i < windows->len; i++)
		n_views += gsurf_window_get_n_views(g_ptr_array_index(windows, i));

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "pid");
	json_builder_add_int_value(b, (gint64)getpid());
	json_builder_set_member_name(b, "version");
	json_builder_add_string_value(b, gsurf_get_version_string());
	json_builder_set_member_name(b, "backend");
	json_builder_add_string_value(b, gsurf_backend_get_name());
	add_string_or_null(b, "name", gsurf_control_server_get_name(server));
	add_string_or_null(b, "socket", gsurf_control_server_get_socket_path(server));
	json_builder_set_member_name(b, "kiosk");
	json_builder_add_boolean_value(b, gsurf_kiosk_is_enabled());
	json_builder_set_member_name(b, "windows");
	json_builder_add_int_value(b, windows != NULL ? windows->len : 0);
	json_builder_set_member_name(b, "views");
	json_builder_add_int_value(b, n_views);
	json_builder_set_member_name(b, "active_view");
	if (view != NULL)
		json_builder_add_int_value(b, (gint64)gsurf_view_get_id(view));
	else
		json_builder_add_null_value(b);
	add_string_or_null(b, "uri", view != NULL ? gsurf_view_get_uri(view) : NULL);
	add_string_or_null(b, "title", view != NULL ? gsurf_view_get_title(view) : NULL);
	json_builder_set_member_name(b, "focused_at");
	json_builder_add_int_value(b, gsurf_control_server_get_focused_at(server));
	json_builder_set_member_name(b, "now");
	json_builder_add_int_value(b, g_get_monotonic_time());
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* Opening and navigating                                              */
/* ------------------------------------------------------------------ */

static void
m_open(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfConfig *config = gsurf_config_get_default();
	GError *error = NULL;
	GsurfWindow *window;
	GsurfView *opener = NULL;
	g_autoptr(GsurfView) view = NULL;
	const gchar *uri = NULL;
	const gchar *container = NULL;
	gboolean background = FALSE;

	(void)data;
	window = kiosk_refuses("opening views", &error) ? NULL : get_window(server, &error);
	if (window == NULL ||
	    !arg_string(params, "uri", &uri, &error) ||
	    !arg_string(params, "container", &container, &error) ||
	    !arg_bool(params, "background", &background, &error)) {
		fail(inv, error);
		return;
	}

	/* 1. The tree parent and the container. */
	if (arg_has(params, "parent")) {
		opener = resolve_view(window, params, "parent", FALSE, FALSE, &error);
		if (opener == NULL) {
			fail(inv, error);
			return;
		}
	}
	if (container != NULL && !check_container(container, &error)) {
		fail(inv, error);
		return;
	}
	if (uri == NULL || *uri == '\0')
		uri = (config != NULL && config->new_view_uri != NULL) ? config->new_view_uri
			: "about:blank";

	/* 2. A view like the host's own tabs: settings applied, added (the
	 *    host and the tabs module wire it up on view-added), activated
	 *    unless it is a background tab, loaded. */
	view = gsurf_view_new_full(opener, container, uri, FALSE);
	if (view == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_FAILED,
			"could not create a view");
		return;
	}
	if (config != NULL && config->settings != NULL)
		gsurf_view_apply_settings(view, config->settings);
	gsurf_window_add_view(window, view);
	if (!background)
		gsurf_window_set_active_view(window, view);
	load_rewritten(view, uri);
	gsurf_control_invocation_return_value(inv, view_node(window, view));
}

static void
m_navigate(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window;
	GsurfView *view;
	const gchar *uri = NULL;

	(void)data;
	if (!arg_string(params, "uri", &uri, &error) || kiosk_refuses("navigating", &error)) {
		fail(inv, error);
		return;
	}
	if (uri == NULL || *uri == '\0') {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'uri'");
		return;
	}
	view = target_view(server, params, &window, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	if (!gsurf_remote_check_uri(view, uri, &error)) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_PERMISSION_DENIED, error->message);
		g_error_free(error);
		return;
	}
	load_rewritten(view, uri);
	gsurf_control_invocation_return_value(inv, view_node(window, view));
}

typedef enum {
	NAV_BACK,
	NAV_FORWARD,
	NAV_RELOAD,
	NAV_STOP
} NavOp;

static void
m_nav(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window;
	GsurfView *view;
	gboolean hard = FALSE;
	gboolean ignore_cors = FALSE;

	view = target_view(server, params, &window, &error);
	if (view == NULL || !arg_bool(params, "hard", &hard, &error) ||
	    !arg_bool(params, "ignore_cors", &ignore_cors, &error) ||
	    (ignore_cors && kiosk_refuses("switching CORS off", &error))) {
		fail(inv, error);
		return;
	}
	if (ignore_cors && GPOINTER_TO_INT(data) == NAV_RELOAD) {
		/* Scripts of that page could read what the hold protects. */
		if (hold_refuses(view, "reload without CORS", &error)) {
			fail(inv, error);
			return;
		}
		if (!gsurf_view_reload_ignoring_cors(view, hard)) {
			gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_FAILED,
				"there is no page to reload without CORS");
			return;
		}
		gsurf_control_invocation_return_value(inv, view_node(window, view));
		return;
	}
	switch ((NavOp)GPOINTER_TO_INT(data)) {
	case NAV_BACK:    gsurf_view_go_back(view); break;
	case NAV_FORWARD: gsurf_view_go_forward(view); break;
	case NAV_RELOAD:  gsurf_view_reload(view, hard); break;
	case NAV_STOP:    gsurf_view_stop_loading(view); break;
	default:          break;
	}
	gsurf_control_invocation_return_value(inv, view_node(window, view));
}

/* ------------------------------------------------------------------ */
/* views.*                                                             */
/* ------------------------------------------------------------------ */

static void
m_views_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfWindow *window = get_window(server, &error);
	g_autoptr(JsonBuilder) b = NULL;
	guint i;

	(void)data;
	if (window == NULL) {
		fail(inv, error);
		return;
	}
	b = json_builder_new();
	json_builder_begin_array(b);
	for (i = 0; i < gsurf_window_get_n_views(window); i++) {
		json_builder_begin_object(b);
		add_view_members(b, window, gsurf_window_get_nth_view(window, i), i);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_views_activate(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window = get_window(server, &error);
	GsurfView *view = window != NULL
		? resolve_view(window, params, "view", TRUE, FALSE, &error) : NULL;

	(void)data;
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_window_set_active_view(window, view);
	gsurf_control_invocation_return_value(inv, view_node(window, view));
}

static void
m_views_close(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window = get_window(server, &error);
	GsurfView *view = window != NULL
		? resolve_view(window, params, "view", TRUE, TRUE, &error) : NULL;
	g_autoptr(JsonBuilder) b = NULL;
	guint64 id;

	(void)data;
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	if (gsurf_window_get_n_views(window) <= 1) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_FAILED,
			"cannot close the last view");
		return;
	}
	id = gsurf_view_get_id(view);
	gsurf_window_remove_view(window, view);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "closed");
	json_builder_add_int_value(b, (gint64)id);
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* page.*                                                              */
/* ------------------------------------------------------------------ */

static void
m_page_uri(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfView *view = target_view(server, gsurf_control_invocation_get_params(inv), NULL,
		&error);

	(void)data;
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, string_node(gsurf_view_get_uri(view)));
}

static void
m_page_title(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfView *view = target_view(server, gsurf_control_invocation_get_params(inv), NULL,
		&error);

	(void)data;
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, string_node(gsurf_view_get_title(view)));
}

/* A script run for page.text / page.eval; holds the invocation until
 * the page answers. */
typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;     /* ref */
	gchar                  *frame;    /* NULL: the main frame */
	gchar                  *script;   /* the raw script, for the CSP fallback */
	gboolean                eval;     /* page.eval: any hold refuses it */
	gboolean                args;     /* ... with 'args', which need eval() */
	gboolean                json;     /* the result is JSON text */
	gboolean                retried;
} JsRun;

static void
js_run_free(JsRun *run)
{
	g_clear_object(&run->inv);
	g_clear_object(&run->view);
	g_free(run->frame);
	g_free(run->script);
	g_free(run);
}

static void js_done(GObject *source, GAsyncResult *result, gpointer user_data);

static void
js_start(JsRun *run, const gchar *script)
{
	gsurf_view_run_javascript_in_frame_async(run->view, run->frame, NULL, script, NULL,
		js_done, run);
}

static void
js_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	JsRun *run = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	GError *held = NULL;

	(void)source;
	text = gsurf_view_run_javascript_in_frame_finish(run->view, result, NULL, NULL, NULL, &error);

	/* A secret typed while the page was answering: the answer may have it. */
	if (run->eval ? hold_refuses(run->view, "page.eval", &held)
	              : text_hold_refuses(run->view, "page.text", &held)) {
		fail(run->inv, held);
		js_run_free(run);
		return;
	}

	/* 1. A page whose CSP forbids eval(): run the script as it is, and
	 *    answer its value as text. */
	if (text == NULL && run->json && !run->retried && error != NULL &&
	    (strstr(error->message, "EvalError") != NULL ||
	     strstr(error->message, "unsafe-eval") != NULL)) {
		if (run->args) {
			gsurf_control_invocation_return_error_literal(run->inv,
				GSURF_CONTROL_ERROR_FAILED, "this page's content security policy "
				"forbids eval(), which 'args' need here: add 'await'");
			js_run_free(run);
			return;
		}
		run->retried = TRUE;
		run->json = FALSE;
		js_start(run, run->script);
		return;
	}
	if (text == NULL) {
		fail_script(run->inv, error);
		js_run_free(run);
		return;
	}

	/* 2. The value: parsed JSON for page.eval, text otherwise. */
	if (run->json) {
		g_autoptr(JsonParser) parser = json_parser_new();

		if (json_parser_load_from_data(parser, text, -1, NULL) &&
		    json_parser_get_root(parser) != NULL) {
			gsurf_control_invocation_return_value(run->inv,
				json_node_copy(json_parser_get_root(parser)));
			js_run_free(run);
			return;
		}
	}
	gsurf_control_invocation_return_value(run->inv, string_node(text));
	js_run_free(run);
}

static void
m_page_text(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	g_autofree gchar *frame = NULL;
	GsurfView *view;
	JsRun *run;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_text))
		return;

	(void)data;
	if (!arg_frame(params, &frame, &error) ||
	    (view = target_view(server, params, NULL, &error)) == NULL ||
	    text_hold_refuses(view, "page.text", &error)) {
		fail(inv, error);
		return;
	}
	run = g_new0(JsRun, 1);
	run->inv = g_object_ref(inv);
	run->view = g_object_ref(view);
	run->frame = g_steal_pointer(&frame);
	js_start(run, "document.body ? document.body.innerText : ''");
}

static void
m_page_eval(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *script = NULL;
	g_autoptr(JsonNode) literal = NULL;
	g_autofree gchar *quoted = NULL;
	g_autofree gchar *parameters = NULL;
	g_autofree gchar *wrapped = NULL;
	g_autofree gchar *frame = NULL;
	gboolean await = FALSE;
	JsonNode *args;
	JsRun *run;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_eval))
		return;

	(void)data;
	if (!arg_string(params, "script", &script, &error) ||
	    !arg_frame(params, &frame, &error) ||
	    !arg_bool(params, "await", &await, &error) ||
	    kiosk_refuses("running scripts", &error)) {
		fail(inv, error);
		return;
	}
	if (script == NULL || *script == '\0') {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'script'");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL || hold_refuses(view, "page.eval", &error)) {
		fail(inv, error);
		return;
	}

	args = member(params, "args");
	if (args != NULL && !JSON_NODE_HOLDS_OBJECT(args)) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "'args' must be an object");
		return;
	}
	if (await) {
		gsurf_control_eval_await(inv, view, frame, script,
			args != NULL ? json_node_get_object(args) : NULL);
		return;
	}

	/* The script runs through eval() so statements work and its last
	 * value comes back; JSON.stringify makes that value exact (a DOM
	 * node or a cycle falls back to its string form). */
	literal = string_node(script);
	quoted = json_to_string(literal, FALSE);
	/* With 'args' the eval() is a direct one, which sees them. */
	parameters = args != NULL ? json_to_string(args, FALSE) : NULL;
	wrapped = g_strdup_printf(
		"(function(args){var r=%s(%s);var s;"
		"try{s=JSON.stringify(r===undefined?null:r);}catch(e){s=JSON.stringify(String(r));}"
		"return s===undefined?'null':s;})(%s)", args != NULL ? "eval" : "(0,eval)", quoted,
		parameters != NULL ? parameters : "");
	run = g_new0(JsRun, 1);
	run->inv = g_object_ref(inv);
	run->view = g_object_ref(view);
	run->frame = g_steal_pointer(&frame);
	run->script = g_strdup(script);
	run->args = args != NULL;
	run->eval = TRUE;
	run->json = TRUE;
	js_start(run, wrapped);
}

/* page.frames: the frame list, as JSON from the frames extension. */
static void
frames_listed(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GsurfControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();

	json = gsurf_view_list_frames_finish(GSURF_VIEW(source), result, &error);
	if (json == NULL) {
		gsurf_control_invocation_return_error_literal(inv, frame_error_code(error),
			error->message);
		return;
	}
	if (!json_parser_load_from_data(parser, json, -1, &error) ||
	    json_parser_get_root(parser) == NULL) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"unreadable frame list: %s", error != NULL ? error->message : "empty");
		return;
	}
	gsurf_control_invocation_return_value(inv, json_node_copy(json_parser_get_root(parser)));
}

static void
m_page_frames(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfView *view = target_view(server, gsurf_control_invocation_get_params(inv), NULL,
		&error);

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_frames))
		return;

	(void)data;
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_view_list_frames_async(view, NULL, frames_listed, g_object_ref(inv));
}

typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;
	gchar                  *path;    /* NULL: inline only */
	gboolean                inline_png;
} Shot;

static void
shot_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Shot *shot = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) bytes = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	GError *held = NULL;
	gconstpointer png;
	gsize size = 0;

	(void)source;
	bytes = gsurf_view_get_snapshot_finish(shot->view, result, &error);
	/* a secret typed while the picture was taken may be on it */
	if (hold_refuses(shot->view, "page.screenshot", &held)) {
		fail(shot->inv, held);
		goto out;
	}
	if (bytes == NULL) {
		gsurf_control_invocation_return_error(shot->inv, GSURF_CONTROL_ERROR_FAILED,
			"snapshot failed: %s", error != NULL ? error->message : "no image");
		goto out;
	}
	png = g_bytes_get_data(bytes, &size);
	if (shot->path != NULL &&
	    !g_file_set_contents_full(shot->path, png, (gssize)size,
			G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
		gsurf_control_invocation_return_error(shot->inv, GSURF_CONTROL_ERROR_FAILED,
			"cannot write %s: %s", shot->path, error->message);
		goto out;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	if (shot->path != NULL) {
		json_builder_set_member_name(b, "path");
		json_builder_add_string_value(b, shot->path);
	}
	json_builder_set_member_name(b, "bytes");
	json_builder_add_int_value(b, (gint64)size);
	/*
	 * The image itself, for a caller on another machine or in another
	 * mount namespace than gsurf's -- a path it cannot open is no
	 * screenshot at all.
	 */
	if (shot->inline_png) {
		g_autofree gchar *encoded = g_base64_encode(png, size);

		json_builder_set_member_name(b, "png_base64");
		json_builder_add_string_value(b, encoded);
	}
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(shot->inv, json_builder_get_root(b));
out:
	g_object_unref(shot->inv);
	g_object_unref(shot->view);
	g_free(shot->path);
	g_free(shot);
}

static void
m_page_screenshot(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *path = NULL;
	gboolean inline_png = FALSE;
	Shot *shot;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_screenshot))
		return;

	(void)data;
	if (!arg_string(params, "path", &path, &error) ||
	    !arg_bool(params, "inline", &inline_png, &error)) {
		fail(inv, error);
		return;
	}
	if ((path == NULL || *path == '\0') && !inline_png) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'path' (the PNG file to write), or 'inline': true");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL || hold_refuses(view, "page.screenshot", &error)) {
		fail(inv, error);
		return;
	}
	shot = g_new0(Shot, 1);
	shot->inv = g_object_ref(inv);
	shot->view = g_object_ref(view);
	shot->inline_png = inline_png;
	/* Relative paths resolve against the directory gsurf started in. */
	shot->path = (path != NULL && *path != '\0') ? gsurf_resolve_path(path) : NULL;
	gsurf_view_get_snapshot_async(view, NULL, shot_done, shot);
}

/*
 * window.screenshot: the whole window as the user sees it -- the page
 * and everything gsurf draws around it (tabs, address bar, minibuffer,
 * which-key, panes). page.screenshot shows only the page.  A secret
 * hold on any of the window's views refuses it, as page.screenshot does
 * for its view: the panes of a split show several pages at once.
 */
static void
m_window_screenshot(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	g_autoptr(GError) shot_error = NULL;
	g_autoptr(GBytes) bytes = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	g_autofree gchar *resolved = NULL;
	GsurfWindow *window;
	const gchar *path = NULL;
	gboolean inline_png = FALSE;
	gconstpointer png;
	gsize size = 0;
	guint i, n;

	(void)data;
	if (!arg_string(params, "path", &path, &error) ||
	    !arg_bool(params, "inline", &inline_png, &error)) {
		fail(inv, error);
		return;
	}
	if ((path == NULL || *path == '\0') && !inline_png) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'path' (the PNG file to write), or 'inline': true");
		return;
	}
	window = get_window(server, &error);
	if (window == NULL) {
		fail(inv, error);
		return;
	}

	/* Every view of the window may be on screen (wmux panes). */
	n = gsurf_window_get_n_views(window);
	for (i = 0; i < n; i++) {
		if (hold_refuses(gsurf_window_get_nth_view(window, i), "window.screenshot", &error)) {
			fail(inv, error);
			return;
		}
	}

	bytes = gsurf_window_snapshot_png(window, &shot_error);
	if (bytes == NULL) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"screenshot failed: %s", shot_error->message);
		return;
	}

	/* Write the file (relative paths: gsurf's launch directory). */
	png = g_bytes_get_data(bytes, &size);
	if (path != NULL && *path != '\0') {
		resolved = gsurf_resolve_path(path);
		if (!g_file_set_contents_full(resolved, png, (gssize)size,
				G_FILE_SET_CONTENTS_CONSISTENT, 0600, &shot_error)) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
				"cannot write %s: %s", resolved, shot_error->message);
			return;
		}
	}

	/* {path?, bytes, png_base64?}, as page.screenshot answers. */
	b = json_builder_new();
	json_builder_begin_object(b);
	if (resolved != NULL) {
		json_builder_set_member_name(b, "path");
		json_builder_add_string_value(b, resolved);
	}
	json_builder_set_member_name(b, "bytes");
	json_builder_add_int_value(b, (gint64)size);
	if (inline_png) {
		g_autofree gchar *encoded = g_base64_encode(png, size);

		json_builder_set_member_name(b, "png_base64");
		json_builder_add_string_value(b, encoded);
	}
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* ------------------------------------------------------------------ */
/* Actions and modes                                                   */
/* ------------------------------------------------------------------ */

static void
m_actions_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	gboolean kiosk = gsurf_kiosk_is_enabled();
	gint a;

	(void)server;
	(void)data;
	json_builder_begin_array(b);
	for (a = GSURF_ACTION_NONE + 1; a < GSURF_ACTION_LAST; a++) {
		const gchar *nick = gsurf_action_to_string((GsurfAction)a);

		if (nick == NULL)
			continue;
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, nick);
		json_builder_set_member_name(b, "allowed");
		json_builder_add_boolean_value(b, !kiosk || gsurf_kiosk_allows_action((GsurfAction)a));
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_action_run(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	GsurfWindow *window;
	GsurfView *view;
	GsurfAction action;
	const gchar *name = NULL;

	(void)data;
	if (!arg_string(params, "name", &name, &error)) {
		fail(inv, error);
		return;
	}
	if (name == NULL) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'name' (actions.list gives them)");
		return;
	}
	action = gsurf_action_from_string(name);
	if (action == GSURF_ACTION_NONE) {
		/* A command line ("open https://...", "layout-command ...") runs as
		 * a keymap profile binding does (since 0.7.0). */
		g_auto(GStrv) words = g_strsplit(name, " ", 2);

		if (!gsurf_module_manager_has_command(gsurf_module_manager_get_default(), words[0])) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
				"unknown action or command '%s' (actions.list gives the actions)", name);
			return;
		}
		view = target_view(server, params, &window, &error);
		if (view != NULL && run_hold_refuses(view, name, &error)) {
			fail(inv, error);
			return;
		}
		if (view == NULL ||
		    !gsurf_module_manager_execute_command(gsurf_module_manager_get_default(), window,
				view, name, &error)) {
			fail(inv, error);
			return;
		}
		b = json_builder_new();
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "action");
		json_builder_add_string_value(b, name);
		json_builder_set_member_name(b, "performed");
		json_builder_add_boolean_value(b, TRUE);
		json_builder_end_object(b);
		gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
		return;
	}
	view = target_view(server, params, &window, &error);
	if (view != NULL && run_hold_refuses(view, gsurf_action_to_string(action), &error)) {
		fail(inv, error);
		return;
	}
	if (view == NULL ||
	    !gsurf_module_manager_execute_action(gsurf_module_manager_get_default(), window, view,
			action, &error)) {
		fail(inv, error);
		return;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "action");
	json_builder_add_string_value(b, gsurf_action_to_string(action));
	json_builder_set_member_name(b, "performed");
	json_builder_add_boolean_value(b, TRUE);
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static gboolean
modal_active(void)
{
	GsurfModule *modal = gsurf_module_manager_get_module(gsurf_module_manager_get_default(),
		"modal");

	return modal != NULL && gsurf_module_is_active(modal);
}

/* Whether the active window is typing: a focused field in its active
 * view's page, or a focused chrome entry (why NORMAL reads INSERT). */
static gboolean
window_typing(GsurfModuleManager *mgr)
{
	GsurfWindow *window = gsurf_module_manager_get_active_window(mgr);

	return window != NULL && gsurf_window_get_typing(window);
}

static JsonNode *
mode_node(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfModePolicy mode = gsurf_module_manager_get_mode(mgr);
	g_autoptr(JsonBuilder) b = json_builder_new();
	GEnumClass *klass = g_type_class_ref(GSURF_TYPE_MODE_POLICY);
	GEnumValue *value = g_enum_get_value(klass, mode);

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "mode");
	json_builder_add_string_value(b, value != NULL ? value->value_nick : "normal");
	json_builder_set_member_name(b, "label");
	json_builder_add_string_value(b, gsurf_mode_policy_get_label(mode));
	json_builder_set_member_name(b, "passthrough");
	json_builder_add_boolean_value(b, gsurf_module_manager_get_input_passthrough(mgr));
	/* Why NORMAL reads INSERT: the active window is typing into a page
	 * field or a chrome entry. */
	json_builder_set_member_name(b, "typing");
	json_builder_add_boolean_value(b, window_typing(mgr));
	json_builder_set_member_name(b, "modal_active");
	json_builder_add_boolean_value(b, modal_active());
	json_builder_end_object(b);
	g_type_class_unref(klass);
	return json_builder_get_root(b);
}

/* ----- Keymap profiles (since 0.7.0; docs/keymap.org) ----- */

/* {profile, profiles: [{name, description, active}], which_key_delay,
 *  pending, bindings: [{keys, state, command, description}]}: the
 * bindings of @profile (the active one when NULL); state is "global"
 * (also while typing) or "normal". */
static JsonNode *
keymap_node(const gchar *profile, GError **error)
{
	GsurfKeymapManager *km = gsurf_keymap_manager_get_default();
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(GsurfKeymap) normal = NULL;
	g_autoptr(GsurfKeymap) typing = NULL;
	g_autoptr(GPtrArray) all = NULL;
	g_auto(GStrv) names = gsurf_keymap_manager_list_profiles(km);
	g_autofree gchar *pending = gsurf_keymap_manager_get_pending_sequence(km);
	guint i;

	if (profile == NULL)
		profile = gsurf_keymap_manager_get_profile(km);
	normal = gsurf_keymap_manager_build_keymap(km, profile, TRUE, NULL, error);
	if (normal == NULL)
		return NULL;
	typing = gsurf_keymap_manager_build_keymap(km, profile, FALSE, NULL, NULL);

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "profile");
	json_builder_add_string_value(b, profile);
	json_builder_set_member_name(b, "active");
	json_builder_add_string_value(b, gsurf_keymap_manager_get_profile(km));
	json_builder_set_member_name(b, "which_key_delay");
	json_builder_add_int_value(b, gsurf_keymap_manager_get_which_key_delay(km));
	add_string_or_null(b, "pending", pending);
	json_builder_set_member_name(b, "profiles");
	json_builder_begin_array(b);
	for (i = 0; names[i] != NULL; i++) {
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, names[i]);
		add_string_or_null(b, "description",
			gsurf_keymap_manager_get_profile_description(km, names[i]));
		json_builder_set_member_name(b, "active");
		json_builder_add_boolean_value(b,
			g_strcmp0(names[i], gsurf_keymap_manager_get_profile(km)) == 0);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "bindings");
	json_builder_begin_array(b);
	all = gsurf_keymap_list(normal);
	for (i = 0; i < all->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(all, i);
		g_autofree gchar *description = gsurf_keymap_entry_describe(e);
		const gchar *command = NULL;
		gboolean global = typing != NULL &&
			gsurf_keymap_lookup_sequence(typing, e->sequence, &command) ==
				GSURF_KEYMAP_MATCH_COMMAND && g_strcmp0(command, e->command) == 0;

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "keys");
		json_builder_add_string_value(b, e->sequence);
		json_builder_set_member_name(b, "state");
		json_builder_add_string_value(b, global ? "global" : "normal");
		json_builder_set_member_name(b, "command");
		json_builder_add_string_value(b, e->command);
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, description);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static void
m_keymap_get(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	const gchar *profile = NULL;
	JsonNode *node;

	(void)server;
	(void)data;
	if (!arg_string(params, "profile", &profile, &error) ||
	    (node = keymap_node(profile, &error)) == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

static void
m_keymap_set_profile(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	const gchar *profile = NULL;
	JsonNode *node;

	(void)server;
	(void)data;
	if (kiosk_refuses("switching keymap profiles", &error) ||
	    !arg_string(params, "profile", &profile, &error)) {
		fail(inv, error);
		return;
	}
	if (profile == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'profile' (keymap.get lists them)");
		return;
	}
	if (!gsurf_keymap_manager_set_profile(gsurf_keymap_manager_get_default(), profile,
	                                      &error)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"%s (keymap.get lists the profiles)", error->message);
		g_error_free(error);
		return;
	}
	node = keymap_node(NULL, NULL);
	gsurf_control_invocation_return_value(inv, node);
}

/* keymap.bind / keymap.unbind: @command NULL unbinds. */
static void
keymap_bind(GsurfControlInvocation *inv, gboolean bind)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfKeymapManager *km = gsurf_keymap_manager_get_default();
	g_autoptr(JsonBuilder) b = NULL;
	GError *error = NULL;
	const gchar *profile = NULL, *state = NULL, *keys = NULL, *command = NULL, *site = NULL;
	gboolean ok;

	if (kiosk_refuses("changing key bindings", &error) ||
	    !arg_string(params, "profile", &profile, &error) ||
	    !arg_string(params, "state", &state, &error) ||
	    !arg_string(params, "keys", &keys, &error) ||
	    !arg_string(params, "command", &command, &error) ||
	    !arg_string(params, "site", &site, &error)) {
		fail(inv, error);
		return;
	}
	if (keys == NULL || (bind && command == NULL)) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			bind ? "missing 'keys' or 'command'" : "missing 'keys'");
		return;
	}
	if (profile == NULL)
		profile = gsurf_keymap_manager_get_profile(km);
	if (site != NULL)
		ok = gsurf_keymap_manager_bind_site(km, profile, site, keys, bind ? command : NULL,
			&error);
	else
		ok = gsurf_keymap_manager_bind(km, profile, state != NULL ? state : "global", keys,
			bind ? command : NULL, &error);
	if (!ok) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"%s", error->message);
		g_error_free(error);
		return;
	}
	/* the program's words, also when the user presses the key later */
	if (bind)
		gsurf_remote_mark_command(command);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "profile");
	json_builder_add_string_value(b, profile);
	json_builder_set_member_name(b, "keys");
	json_builder_add_string_value(b, keys);
	add_string_or_null(b, "command", bind ? command : NULL);
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_keymap_bind(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	(void)server;
	(void)data;
	keymap_bind(inv, TRUE);
}

static void
m_keymap_unbind(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	(void)server;
	(void)data;
	keymap_bind(inv, FALSE);
}

/* Indexed by GsurfKeymapFeed; "pending-pass": a passthrough prefix (C-c)
 * that also reached the page (since 0.10.0). */
static const gchar *const feed_names[] = { "none", "pending", "done", "pending-pass" };

/* keymap.press: type a key sequence into the active profile, as if from
 * the keyboard of the active window ("C-x b", "SPC b b"). */
static void
m_keymap_press(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfKeymapManager *km = gsurf_keymap_manager_get_default();
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(JsonBuilder) b = NULL;
	g_auto(GStrv) keys = NULL;
	g_autofree gchar *pending = NULL;
	GError *error = NULL;
	GsurfKeymapFeed result = GSURF_KEYMAP_FEED_NONE;
	/* kept for the whole sequence: a key may close it */
	g_autoptr(GsurfWindow) window = NULL;
	GsurfView *view;
	const gchar *text = NULL;
	gboolean typing = FALSE;
	guint i;

	(void)data;
	if (!arg_string(params, "keys", &text, &error) ||
	    !arg_bool(params, "typing", &typing, &error) ||
	    (window = get_window(server, &error)) == NULL) {
		fail(inv, error);
		return;
	}
	g_object_ref(window);
	if (text == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'keys' (\"C-x b\")");
		return;
	}
	keys = gsurf_keyseq_parse(text, &error);
	if (keys == NULL) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"%s", error->message);
		g_error_free(error);
		return;
	}
	view = gsurf_window_get_active_view(window);
	if (!arg_has(params, "typing"))
		typing = view != NULL && gsurf_module_manager_is_typing(mgr, view);
	for (i = 0; keys[i] != NULL; i++) {
		guint keyval, mods;

		/* per key: an earlier key may have closed or switched the tab */
		view = gsurf_window_get_active_view(window);
		gsurf_keyseq_key_to_event(keys[i], &keyval, &mods);
		/* As from the keyboard: an open minibuffer prompt first. */
		if (gsurf_minibuffer_handle_key(gsurf_minibuffer_get_for_window(window), keyval, mods))
			result = GSURF_KEYMAP_FEED_DONE;
		else
			result = gsurf_keymap_manager_feed_key(km, window, view, keyval, mods, typing);
		if (result == GSURF_KEYMAP_FEED_NONE)
			break;
		/* the key closed the window: nothing takes the rest */
		if (!window_is_open(server, window)) {
			i++;
			break;
		}
	}
	pending = gsurf_keymap_manager_get_pending_sequence(km);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "result");
	json_builder_add_string_value(b, feed_names[result]);
	json_builder_set_member_name(b, "consumed");
	json_builder_add_int_value(b, (gint64)i);
	add_string_or_null(b, "pending", pending);
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* minibuffer.get: the window's minibuffer and echo area. */
static void
m_minibuffer_get(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfWindow *window;
	g_autofree gchar *json = NULL;
	JsonNode *node;

	(void)data;
	window = get_window(server, &error);
	if (window == NULL) {
		fail(inv, error);
		return;
	}
	json = gsurf_minibuffer_render_json(gsurf_minibuffer_get_for_window(window));
	node = json_from_string(json, &error);
	if (node == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

static void
m_mode_get(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	(void)server;
	(void)data;
	gsurf_control_invocation_return_value(inv, mode_node());
}

static void
m_mode_set(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GError *error = NULL;
	GsurfWindow *window;
	GsurfView *view;
	GsurfModePolicy want;
	GsurfAction action;
	const gchar *mode = NULL;

	(void)data;
	if (!arg_string(params, "mode", &mode, &error)) {
		fail(inv, error);
		return;
	}
	if (g_strcmp0(mode, "normal") == 0) {
		want = GSURF_MODE_NORMAL;
		action = GSURF_ACTION_ENTER_NORMAL_MODE;
	} else if (g_strcmp0(mode, "insert") == 0) {
		want = GSURF_MODE_INSERT;
		action = GSURF_ACTION_ENTER_INSERT_MODE;
	} else {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "'mode' must be \"normal\" or \"insert\"");
		return;
	}
	if (!modal_active()) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_UNSUPPORTED,
			"input modes need the modal module (modules.modal.enabled: true)");
		return;
	}
	view = target_view(server, params, &window, &error);
	if (view == NULL || !gsurf_module_manager_execute_action(mgr, window, view, action, &error)) {
		fail(inv, error);
		return;
	}
	if (gsurf_module_manager_get_mode(mgr) != want) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"the mode did not change to %s", mode);
		return;
	}
	gsurf_control_invocation_return_value(inv, mode_node());
}

/* ------------------------------------------------------------------ */
/* tree.*                                                              */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfWindow          *window;
	GsurfTabTreeProvider *provider;
	GPtrArray            *views;    /* GsurfView*, borrowed, window order */
	GArray               *parents;  /* guint64, parallel to views */
	GHashTable           *in_pane;  /* view ids shown by a pane */
} Tree;

static void
tree_init(Tree *t, GsurfWindow *window)
{
	guint i;

	t->window = window;
	t->provider = tree_provider();
	t->views = g_ptr_array_new();
	t->parents = g_array_new(FALSE, FALSE, sizeof(guint64));
	t->in_pane = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	for (i = 0; i < gsurf_window_get_n_views(window); i++) {
		GsurfView *view = gsurf_window_get_nth_view(window, i);
		guint64 parent = tree_parent(window, view);

		g_ptr_array_add(t->views, view);
		g_array_append_val(t->parents, parent);
	}
}

static void
tree_clear(Tree *t)
{
	g_clear_pointer(&t->views, g_ptr_array_unref);
	g_clear_pointer(&t->parents, g_array_unref);
	g_clear_pointer(&t->in_pane, g_hash_table_unref);
}

static gboolean
tree_in_pane(Tree *t, guint64 id)
{
	gint64 key = (gint64)id;

	return g_hash_table_contains(t->in_pane, &key);
}

/* One node: the view's members, "collapsed" and its children. With
 * @skip_panes, children shown in a pane are left out. */
static void
tree_add_node(Tree *t, JsonBuilder *b, guint index, gboolean skip_panes, gint pane)
{
	GsurfView *view = g_ptr_array_index(t->views, index);
	guint64 id = gsurf_view_get_id(view);
	guint i;

	json_builder_begin_object(b);
	add_view_members(b, t->window, view, index);
	json_builder_set_member_name(b, "collapsed");
	json_builder_add_boolean_value(b, t->provider != NULL &&
		gsurf_tab_tree_provider_get_collapsed(t->provider, t->window, view));
	if (pane >= 0) {
		json_builder_set_member_name(b, "pane_index");
		json_builder_add_int_value(b, pane);
	}
	json_builder_set_member_name(b, "children");
	json_builder_begin_array(b);
	for (i = 0; i < t->views->len; i++) {
		if (g_array_index(t->parents, guint64, i) != id)
			continue;
		if (skip_panes && tree_in_pane(t, gsurf_view_get_id(g_ptr_array_index(t->views, i))))
			continue;
		tree_add_node(t, b, i, skip_panes, -1);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
}

static gint
tree_index(Tree *t, guint64 id)
{
	guint i;

	for (i = 0; i < t->views->len; i++)
		if (gsurf_view_get_id(g_ptr_array_index(t->views, i)) == id)
			return (gint)i;
	return -1;
}

/* The tabs module's label for the background group (modules.tabs). */
static gchar *
background_label(void)
{
	GsurfConfig *config = gsurf_config_get_default();
	const gchar *label = config != NULL ? config->modules.tabs.background_label : NULL;

	if (label != NULL && *label != '\0' && g_utf8_validate(label, -1, NULL))
		return g_strdup(label);
	return g_strdup("Background");
}

/* {"index", "name", "current", "background", "tabs": [...]} of a group. */
static void
add_group_tabs(Tree *t, JsonBuilder *b, GsurfLayoutGroup *group)
{
	guint n_ids;
	const guint64 *ids = gsurf_layout_group_get_view_ids(group, &n_ids);
	guint i;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "index");
	json_builder_add_int_value(b, gsurf_layout_group_get_index(group));
	json_builder_set_member_name(b, "name");
	json_builder_add_string_value(b, gsurf_layout_group_get_name(group));
	json_builder_set_member_name(b, "current");
	json_builder_add_boolean_value(b, gsurf_layout_group_get_current(group));
	json_builder_set_member_name(b, "background");
	json_builder_add_boolean_value(b, FALSE);
	json_builder_set_member_name(b, "tabs");
	json_builder_begin_array(b);
	for (i = 0; i < n_ids; i++) {
		gint index = tree_index(t, ids[i]);

		if (index >= 0)
			tree_add_node(t, b, (guint)index, TRUE, (gint)i);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
}

static void
m_tree_get(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfWindow *window = get_window(server, &error);
	GsurfWindowLayout *layout;
	g_autoptr(GPtrArray) groups = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	Tree t = { 0 };
	gboolean any_background = FALSE;
	guint i;
	guint g;

	(void)data;
	if (window == NULL) {
		fail(inv, error);
		return;
	}
	tree_init(&t, window);
	layout = gsurf_window_get_layout(window);
	groups = layout != NULL ? gsurf_window_layout_list_groups(layout, window) : NULL;

	/* 1. The views each group's panes show. */
	for (g = 0; groups != NULL && g < groups->len; g++) {
		guint n_ids;
		const guint64 *ids = gsurf_layout_group_get_view_ids(g_ptr_array_index(groups, g),
			&n_ids);

		for (i = 0; i < n_ids; i++) {
			gint64 *key = g_new(gint64, 1);

			*key = (gint64)ids[i];
			g_hash_table_add(t.in_pane, key);
		}
	}

	/* 2. The plain tree: the roots in window order. */
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "has_tree_provider");
	json_builder_add_boolean_value(b, t.provider != NULL);
	json_builder_set_member_name(b, "tree");
	json_builder_begin_array(b);
	for (i = 0; i < t.views->len; i++)
		if (g_array_index(t.parents, guint64, i) == 0)
			tree_add_node(&t, b, i, FALSE, -1);
	json_builder_end_array(b);

	/* 3. Grouped by wmux window, as the sidebar shows it, then the
	 *    background tabs under no pane tab. */
	json_builder_set_member_name(b, "grouped");
	json_builder_add_boolean_value(b, groups != NULL && groups->len > 0);
	json_builder_set_member_name(b, "groups");
	if (groups == NULL || groups->len == 0) {
		json_builder_add_null_value(b);
	} else {
		g_autofree gchar *label = background_label();

		json_builder_begin_array(b);
		for (g = 0; g < groups->len; g++)
			add_group_tabs(&t, b, g_ptr_array_index(groups, g));
		for (i = 0; i < t.views->len && !any_background; i++)
			if (g_array_index(t.parents, guint64, i) == 0 &&
			    !tree_in_pane(&t, gsurf_view_get_id(g_ptr_array_index(t.views, i))))
				any_background = TRUE;
		if (any_background) {
			json_builder_begin_object(b);
			json_builder_set_member_name(b, "index");
			json_builder_add_null_value(b);
			json_builder_set_member_name(b, "name");
			json_builder_add_string_value(b, label);
			json_builder_set_member_name(b, "current");
			json_builder_add_boolean_value(b, FALSE);
			json_builder_set_member_name(b, "background");
			json_builder_add_boolean_value(b, TRUE);
			json_builder_set_member_name(b, "tabs");
			json_builder_begin_array(b);
			for (i = 0; i < t.views->len; i++)
				if (g_array_index(t.parents, guint64, i) == 0 &&
				    !tree_in_pane(&t, gsurf_view_get_id(g_ptr_array_index(t.views, i))))
					tree_add_node(&t, b, i, TRUE, -1);
			json_builder_end_array(b);
			json_builder_end_object(b);
		}
		json_builder_end_array(b);
	}
	json_builder_end_object(b);
	tree_clear(&t);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_tree_move(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	static const gchar *const places[] = { "parent", "before", "after", "index" };
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfTabTreeProvider *provider = tree_provider();
	GError *error = NULL;
	GsurfWindow *window;
	GsurfView *view;
	GsurfView *target = NULL;
	const gchar *place = NULL;
	gint64 value = 0;
	guint i;

	(void)data;
	window = get_window(server, &error);
	view = window != NULL ? resolve_view(window, params, "view", FALSE, FALSE, &error) : NULL;
	if (view == NULL) {
		fail(inv, error);
		return;
	}

	/* 1. Exactly one destination. */
	for (i = 0; i < G_N_ELEMENTS(places); i++) {
		if (!arg_has(params, places[i]))
			continue;
		if (place != NULL) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"give only one of 'parent', 'before', 'after' and 'index' (got '%s' and "
				"'%s')", place, places[i]);
			return;
		}
		place = places[i];
	}
	if (place == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing destination: give 'parent', 'before', 'after' or 'index'");
		return;
	}
	if (!arg_int(params, place, &value, &error)) {
		fail(inv, error);
		return;
	}

	/* 2. A window position: a plain reorder. */
	if (g_strcmp0(place, "index") == 0) {
		if (value < 0) {
			gsurf_control_invocation_return_error_literal(inv,
				GSURF_CONTROL_ERROR_INVALID_PARAMS, "'index' must be 0 or more");
			return;
		}
		gsurf_window_move_view(window, view, (guint)value);
		gsurf_control_invocation_return_value(inv, view_node(window, view));
		return;
	}

	/* 3. Relative to another view (parent 0: a root at the end). */
	if (!(g_strcmp0(place, "parent") == 0 && value == 0)) {
		target = view_by_id(window, value, &error);
		if (target == NULL) {
			fail(inv, error);
			return;
		}
		if (target == view) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"cannot move view %" G_GUINT64_FORMAT " relative to itself",
				gsurf_view_get_id(view));
			return;
		}
	}
	if (provider != NULL) {
		GsurfTabTreePosition position = g_strcmp0(place, "before") == 0
			? GSURF_TAB_TREE_POSITION_BEFORE
			: g_strcmp0(place, "after") == 0 ? GSURF_TAB_TREE_POSITION_AFTER
			: GSURF_TAB_TREE_POSITION_CHILD;

		if (!gsurf_tab_tree_provider_move_view(provider, window, view, target, position)) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
				"cannot move view %" G_GUINT64_FORMAT " (a view cannot move into its own "
				"subtree)", gsurf_view_get_id(view));
			return;
		}
		gsurf_control_invocation_return_value(inv, view_node(window, view));
		return;
	}

	/* 4. No tree: only sibling moves, as window reorders. */
	if (g_strcmp0(place, "parent") == 0) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_UNSUPPORTED,
			"re-parenting needs a tab tree: enable the tabs module "
			"(modules.tabs.enabled: true)");
		return;
	}
	{
		gint from = gsurf_window_get_view_index(window, view);
		gint to = gsurf_window_get_view_index(window, target);

		if (g_strcmp0(place, "before") == 0)
			to = from < to ? to - 1 : to;
		else
			to = from < to ? to : to + 1;
		gsurf_window_move_view(window, view, (guint)MAX(to, 0));
	}
	gsurf_control_invocation_return_value(inv, view_node(window, view));
}

static void
m_tree_collapse(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfTabTreeProvider *provider = tree_provider();
	GError *error = NULL;
	GsurfWindow *window = get_window(server, &error);
	gboolean collapsed = TRUE;
	GsurfView *view;

	(void)data;
	view = window != NULL ? resolve_view(window, params, "view", FALSE, TRUE, &error) : NULL;
	if (view == NULL || !arg_bool(params, "collapsed", &collapsed, &error)) {
		fail(inv, error);
		return;
	}
	if (provider == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_UNSUPPORTED,
			"collapsing needs a tab tree: enable the tabs module (modules.tabs.enabled: true)");
		return;
	}
	if (!gsurf_tab_tree_provider_set_collapsed(provider, window, view, collapsed)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"view %" G_GUINT64_FORMAT " has no children to %s", gsurf_view_get_id(view),
			collapsed ? "collapse" : "expand");
		return;
	}
	gsurf_control_invocation_return_value(inv, view_node(window, view));
}

/* ------------------------------------------------------------------ */
/* containers.*                                                        */
/* ------------------------------------------------------------------ */

/* The containers module's configured entry for @container
 * (modules.containers.containers): the one with its id, or without an
 * id but with its name. */
static const GsurfContainersConfigEntry *
container_config(GsurfContainer *container)
{
	GsurfConfig *config = gsurf_config_get_default();
	GPtrArray *list = config != NULL ? config->modules.containers.containers : NULL;
	guint i;

	for (i = 0; list != NULL && i < list->len; i++) {
		const GsurfContainersConfigEntry *entry = g_ptr_array_index(list, i);
		const gchar *id = (entry->id != NULL && *entry->id != '\0') ? entry->id : NULL;

		if ((id != NULL && g_strcmp0(id, gsurf_container_get_id(container)) == 0) ||
		    (id == NULL && entry->name != NULL &&
		     g_strcmp0(entry->name, gsurf_container_get_name(container)) == 0))
			return entry;
	}
	return NULL;
}

static void
add_container(JsonBuilder *b, GsurfContainer *c, guint n_default, gboolean rules_active)
{
	const GsurfContainersConfigEntry *entry = c != NULL ? container_config(c) : NULL;
	gchar **hosts = entry != NULL ? entry->hosts : NULL;
	guint i;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "id");
	json_builder_add_string_value(b, c != NULL ? gsurf_container_get_id(c)
		: GSURF_CONTAINER_DEFAULT);
	json_builder_set_member_name(b, "name");
	json_builder_add_string_value(b, c != NULL ? gsurf_container_get_name(c) : "Default");
	add_string_or_null(b, "color", c != NULL ? gsurf_container_get_color(c) : NULL);
	json_builder_set_member_name(b, "temporary");
	json_builder_add_boolean_value(b, c != NULL && gsurf_container_get_temporary(c));
	json_builder_set_member_name(b, "default");
	json_builder_add_boolean_value(b, c == NULL);
	json_builder_set_member_name(b, "n_views");
	json_builder_add_int_value(b, c != NULL ? gsurf_container_get_n_views(c) : n_default);
	json_builder_set_member_name(b, "rules");
	json_builder_begin_array(b);
	for (i = 0; hosts != NULL && hosts[i] != NULL; i++) {
		if (*hosts[i] != '\0')
			json_builder_add_string_value(b, hosts[i]);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "rules_active");
	json_builder_add_boolean_value(b, rules_active);
	json_builder_end_object(b);
}

static void
m_containers_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	GsurfModule *policy = gsurf_module_manager_get_module(gsurf_module_manager_get_default(),
		"containers");
	gboolean rules_active = policy != NULL && gsurf_module_is_active(policy);
	GsurfWindow *window = gsurf_control_server_get_window(server);
	g_autoptr(GPtrArray) list = NULL;
	g_autoptr(JsonBuilder) b = json_builder_new();
	guint n_default = 0;
	guint i;

	(void)data;
	for (i = 0; window != NULL && i < gsurf_window_get_n_views(window); i++)
		if (gsurf_view_get_container_id(gsurf_window_get_nth_view(window, i)) == NULL)
			n_default++;
	json_builder_begin_array(b);
	add_container(b, NULL, n_default, rules_active);
	list = registry != NULL ? gsurf_container_registry_list(registry) : NULL;
	for (i = 0; list != NULL && i < list->len; i++)
		add_container(b, g_ptr_array_index(list, i), 0, rules_active);
	json_builder_end_array(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_containers_reopen(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window;
	GsurfView *view;
	GsurfView *fresh;
	const gchar *container = NULL;

	(void)data;
	if (kiosk_refuses("reopening views", &error) ||
	    !arg_string(params, "container", &container, &error)) {
		fail(inv, error);
		return;
	}
	view = target_view(server, params, &window, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	if (container == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'container' (an id, \"temporary\" or \"default\")");
		return;
	}
	if (!check_container(container, &error)) {
		fail(inv, error);
		return;
	}
	/* The new view takes the old one's place, opener, children and pane;
	 * the old view closes and its id is gone. */
	fresh = gsurf_window_reopen_view(window, view, container);
	if (fresh == NULL) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"could not reopen view %" G_GUINT64_FORMAT, gsurf_view_get_id(view));
		return;
	}
	gsurf_control_invocation_return_value(inv, view_node(window, fresh));
}

/* ------------------------------------------------------------------ */
/* layout.*                                                            */
/* ------------------------------------------------------------------ */

static GPtrArray *
get_groups(GsurfWindowLayout *layout, GsurfWindow *window)
{
	GPtrArray *groups = gsurf_window_layout_list_groups(layout, window);

	if (groups == NULL) {
		groups = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_layout_group_unref);
		g_ptr_array_add(groups, gsurf_layout_group_new(0, NULL, TRUE));
	}
	return groups;
}

static GsurfLayoutGroup *
find_group(GPtrArray *groups, guint index)
{
	guint i;

	for (i = 0; i < groups->len; i++)
		if (gsurf_layout_group_get_index(g_ptr_array_index(groups, i)) == index)
			return g_ptr_array_index(groups, i);
	return NULL;
}

static guint
current_group(GsurfWindowLayout *layout, GsurfWindow *window)
{
	g_autoptr(GPtrArray) groups = get_groups(layout, window);
	guint i;

	for (i = 0; i < groups->len; i++)
		if (gsurf_layout_group_get_current(g_ptr_array_index(groups, i)))
			return gsurf_layout_group_get_index(g_ptr_array_index(groups, i));
	return 0;
}

/* The window and its layout, or FALSE with @error set. */
static gboolean
window_layout(GsurfControlServer *server, GsurfWindow **window, GsurfWindowLayout **layout,
              GError **error)
{
	*layout = NULL;
	*window = get_window(server, error);
	if (*window == NULL)
		return FALSE;
	*layout = get_layout(*window, error);
	return *layout != NULL;
}

static void
add_pane(JsonBuilder *b, GsurfWindow *window, GsurfLayoutPane *pane, gboolean group_current,
         gboolean group_zoomed)
{
	guint64 view_id = gsurf_layout_pane_get_view_id(pane);
	GsurfView *view = view_id != 0 ? gsurf_view_lookup(view_id) : NULL;
	gint x;
	gint y;
	gint w;
	gint h;
	gdouble fx;
	gdouble fy;
	gdouble fw;
	gdouble fh;

	gsurf_layout_pane_get_rect(pane, &x, &y, &w, &h);
	gsurf_layout_pane_get_fraction(pane, &fx, &fy, &fw, &fh);
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "index");
	json_builder_add_int_value(b, gsurf_layout_pane_get_index(pane));
	json_builder_set_member_name(b, "id");
	json_builder_add_int_value(b, gsurf_layout_pane_get_id(pane));
	json_builder_set_member_name(b, "view");
	if (view_id != 0)
		json_builder_add_int_value(b, (gint64)view_id);
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "uri");
	json_builder_add_string_value(b, view != NULL && gsurf_view_get_uri(view) != NULL
		? gsurf_view_get_uri(view) : "");
	json_builder_set_member_name(b, "title");
	json_builder_add_string_value(b, view != NULL && gsurf_view_get_title(view) != NULL
		? gsurf_view_get_title(view) : "");
	json_builder_set_member_name(b, "active");
	json_builder_add_boolean_value(b, gsurf_layout_pane_get_active(pane));
	json_builder_set_member_name(b, "focused");
	json_builder_add_boolean_value(b, view != NULL && group_current &&
		gsurf_window_get_active_view(window) == view);
	json_builder_set_member_name(b, "zoomed");
	json_builder_add_boolean_value(b, gsurf_layout_pane_get_zoomed(pane));
	json_builder_set_member_name(b, "visible");
	json_builder_add_boolean_value(b, group_current &&
		(!group_zoomed || gsurf_layout_pane_get_zoomed(pane)));
	json_builder_set_member_name(b, "rect");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "x");
	json_builder_add_int_value(b, x);
	json_builder_set_member_name(b, "y");
	json_builder_add_int_value(b, y);
	json_builder_set_member_name(b, "width");
	json_builder_add_int_value(b, w);
	json_builder_set_member_name(b, "height");
	json_builder_add_int_value(b, h);
	json_builder_end_object(b);
	json_builder_set_member_name(b, "fraction");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "x");
	json_builder_add_double_value(b, fx);
	json_builder_set_member_name(b, "y");
	json_builder_add_double_value(b, fy);
	json_builder_set_member_name(b, "width");
	json_builder_add_double_value(b, fw);
	json_builder_set_member_name(b, "height");
	json_builder_add_double_value(b, fh);
	json_builder_end_object(b);
	json_builder_end_object(b);
}

/* A group object: index, name, current, last, zoomed, panes. */
static void
add_group(JsonBuilder *b, GsurfWindowLayout *layout, GsurfWindow *window,
          GsurfLayoutGroup *group)
{
	guint index = gsurf_layout_group_get_index(group);
	g_autoptr(GPtrArray) panes = gsurf_window_layout_list_panes(layout, window, index);
	guint i;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "index");
	json_builder_add_int_value(b, index);
	json_builder_set_member_name(b, "name");
	json_builder_add_string_value(b, gsurf_layout_group_get_name(group) != NULL
		? gsurf_layout_group_get_name(group) : "");
	json_builder_set_member_name(b, "current");
	json_builder_add_boolean_value(b, gsurf_layout_group_get_current(group));
	json_builder_set_member_name(b, "last");
	json_builder_add_boolean_value(b, gsurf_layout_group_get_last(group));
	json_builder_set_member_name(b, "zoomed");
	json_builder_add_boolean_value(b, gsurf_layout_group_get_zoomed(group));
	json_builder_set_member_name(b, "panes");
	json_builder_begin_array(b);
	for (i = 0; panes != NULL && i < panes->len; i++)
		add_pane(b, window, g_ptr_array_index(panes, i), gsurf_layout_group_get_current(group),
			gsurf_layout_group_get_zoomed(group));
	json_builder_end_array(b);
	json_builder_end_object(b);
}

/* The group object for @index (-1: the current group). */
static JsonNode *
group_node(GsurfWindowLayout *layout, GsurfWindow *window, gint64 index, GError **error)
{
	g_autoptr(GPtrArray) groups = get_groups(layout, window);
	g_autoptr(JsonBuilder) b = NULL;
	GsurfLayoutGroup *group;

	if (index < 0)
		index = current_group(layout, window);
	group = find_group(groups, (guint)index);
	if (group == NULL) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"unknown wmux window %" G_GINT64_FORMAT " (there are %u; layout.groups gives "
			"the indices)", index, groups->len);
		return NULL;
	}
	b = json_builder_new();
	add_group(b, layout, window, group);
	return json_builder_get_root(b);
}

static void
m_layout_describe(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GsurfModule *wmux = gsurf_module_manager_get_module(gsurf_module_manager_get_default(),
		"wmux");
	GsurfWindow *window = gsurf_control_server_get_window(server);
	GsurfWindowLayout *layout = window != NULL ? gsurf_window_get_layout(window) : NULL;
	g_autoptr(GVariant) info = NULL;
	g_autoptr(JsonBuilder) b = json_builder_new();

	(void)data;
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "loaded");
	json_builder_add_boolean_value(b, wmux != NULL);
	json_builder_set_member_name(b, "enabled");
	json_builder_add_boolean_value(b, wmux != NULL && gsurf_module_is_active(wmux));
	json_builder_set_member_name(b, "active");
	json_builder_add_boolean_value(b, layout != NULL);
	json_builder_set_member_name(b, "kiosk");
	json_builder_add_boolean_value(b, gsurf_kiosk_is_enabled());
	if (layout != NULL)
		info = gsurf_window_layout_describe(layout, window);
	if (info != NULL) {
		GVariantIter iter;
		const gchar *key;
		GVariant *value;

		g_variant_iter_init(&iter, info);
		while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
			json_builder_set_member_name(b, key);
			if (g_variant_is_of_type(value, G_VARIANT_TYPE_STRING))
				json_builder_add_string_value(b, g_variant_get_string(value, NULL));
			else if (g_variant_is_of_type(value, G_VARIANT_TYPE_BOOLEAN))
				json_builder_add_boolean_value(b, g_variant_get_boolean(value));
			else if (g_variant_is_of_type(value, G_VARIANT_TYPE_INT32))
				json_builder_add_int_value(b, g_variant_get_int32(value));
			else if (g_variant_is_of_type(value, G_VARIANT_TYPE_UINT32))
				json_builder_add_int_value(b, g_variant_get_uint32(value));
			else if (g_variant_is_of_type(value, G_VARIANT_TYPE_INT64))
				json_builder_add_int_value(b, g_variant_get_int64(value));
			else if (g_variant_is_of_type(value, G_VARIANT_TYPE_DOUBLE))
				json_builder_add_double_value(b, g_variant_get_double(value));
			else {
				g_autofree gchar *text = g_variant_print(value, FALSE);

				json_builder_add_string_value(b, text);
			}
			g_variant_unref(value);
		}
	}
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_layout_groups(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfWindowLayout *layout;
	GsurfWindow *window;
	g_autoptr(GPtrArray) groups = NULL;
	g_autoptr(JsonBuilder) b = NULL;
	guint i;

	(void)data;
	if (!window_layout(server, &window, &layout, &error)) {
		fail(inv, error);
		return;
	}
	groups = get_groups(layout, window);
	b = json_builder_new();
	json_builder_begin_array(b);
	for (i = 0; i < groups->len; i++)
		add_group(b, layout, window, g_ptr_array_index(groups, i));
	json_builder_end_array(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

static void
m_layout_panes(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindowLayout *layout;
	GsurfWindow *window;
	JsonNode *node;
	gint64 index = -1;

	(void)data;
	if (!window_layout(server, &window, &layout, &error) ||
	    !arg_int(params, "window", &index, &error)) {
		fail(inv, error);
		return;
	}
	if (arg_has(params, "window") && index < 0) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'window' must be 0 or more");
		return;
	}
	node = group_node(layout, window, index, &error);
	if (node == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

static void
m_layout_command(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	g_autoptr(GError) local = NULL;
	GsurfWindowLayout *layout;
	GsurfWindow *window;
	JsonNode *node;
	const gchar *command = NULL;

	(void)data;
	if (!window_layout(server, &window, &layout, &error) ||
	    !arg_string(params, "command", &command, &error)) {
		fail(inv, error);
		return;
	}
	if (command == NULL || *command == '\0') {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'command' (a wmux command line, e.g. \"split-window -h\")");
		return;
	}
	if (!gsurf_window_layout_run_command(layout, window, command, &local)) {
		gsurf_control_invocation_return_error(inv,
			local->domain == G_IO_ERROR && local->code == G_IO_ERROR_NOT_SUPPORTED
				? GSURF_CONTROL_ERROR_UNSUPPORTED : GSURF_CONTROL_ERROR_FAILED,
			"%s: %s", command, local->message);
		return;
	}
	/* The current window as it is now (the command may have killed the
	 * last pane of another one, or changed windows). */
	node = group_node(layout, window, -1, &error);
	if (node == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

static void
m_layout_select_group(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindowLayout *layout;
	GsurfWindow *window;
	JsonNode *node;
	gint64 index = -1;

	(void)data;
	if (!window_layout(server, &window, &layout, &error) ||
	    !arg_int(params, "window", &index, &error)) {
		fail(inv, error);
		return;
	}
	if (index < 0) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'window' (a wmux window index, layout.groups gives them)");
		return;
	}
	if (!gsurf_window_layout_select_group(layout, window, (guint)index)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"unknown wmux window %" G_GINT64_FORMAT " (layout.groups gives the indices)",
			index);
		return;
	}
	node = group_node(layout, window, index, &error);
	if (node == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

static void
m_layout_rename_group(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindowLayout *layout;
	GsurfWindow *window;
	JsonNode *node;
	const gchar *name = NULL;
	gint64 index = -1;

	(void)data;
	if (!window_layout(server, &window, &layout, &error) ||
	    !arg_int(params, "window", &index, &error) ||
	    !arg_string(params, "name", &name, &error)) {
		fail(inv, error);
		return;
	}
	if (index < 0)
		index = current_group(layout, window);
	if (!gsurf_window_layout_rename_group(layout, window, (guint)index, name)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"unknown wmux window %" G_GINT64_FORMAT " (layout.groups gives the indices)",
			index);
		return;
	}
	node = group_node(layout, window, index, &error);
	if (node == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

static void
m_layout_show_view_at(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	static const struct {
		const gchar        *name;
		GsurfLayoutDropZone zone;
	} zones[] = {
		{ "center", GSURF_LAYOUT_DROP_CENTER }, { "centre", GSURF_LAYOUT_DROP_CENTER },
		{ "left", GSURF_LAYOUT_DROP_LEFT }, { "right", GSURF_LAYOUT_DROP_RIGHT },
		{ "top", GSURF_LAYOUT_DROP_TOP }, { "bottom", GSURF_LAYOUT_DROP_BOTTOM },
	};
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	g_autoptr(GPtrArray) panes = NULL;
	GsurfLayoutDropZone zone = GSURF_LAYOUT_DROP_CENTER;
	GsurfWindowLayout *layout;
	GsurfWindow *window;
	GsurfView *view;
	GsurfView *target = NULL;
	JsonNode *node;
	const gchar *zone_name = NULL;
	gint64 pane = -1;
	gint64 win = -1;
	gboolean known;
	guint i;

	(void)data;
	if (!window_layout(server, &window, &layout, &error) ||
	    !arg_string(params, "zone", &zone_name, &error) ||
	    !arg_int(params, "pane", &pane, &error) || !arg_int(params, "window", &win, &error)) {
		fail(inv, error);
		return;
	}
	view = resolve_view(window, params, "view", FALSE, FALSE, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}

	/* 1. The zone. */
	known = zone_name == NULL;
	for (i = 0; zone_name != NULL && i < G_N_ELEMENTS(zones); i++) {
		if (g_ascii_strcasecmp(zone_name, zones[i].name) == 0) {
			zone = zones[i].zone;
			known = TRUE;
		}
	}
	if (!known) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'zone' must be center, left, right, top or bottom");
		return;
	}

	/* 2. The target: a view on screen ("target"), or a pane of the
	 *    current (or given) wmux window. */
	if (arg_has(params, "target")) {
		target = resolve_view(window, params, "target", FALSE, FALSE, &error);
		if (target == NULL) {
			fail(inv, error);
			return;
		}
	} else {
		if (pane < 0) {
			gsurf_control_invocation_return_error_literal(inv,
				GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"give 'pane' (a pane index) or 'target' (a view id on screen)");
			return;
		}
		if (win >= 0 && (guint)win != current_group(layout, window) &&
		    !gsurf_window_layout_select_group(layout, window, (guint)win)) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
				"unknown wmux window %" G_GINT64_FORMAT, win);
			return;
		}
		panes = gsurf_window_layout_list_panes(layout, window, current_group(layout, window));
		for (i = 0; panes != NULL && i < panes->len && target == NULL; i++) {
			GsurfLayoutPane *p = g_ptr_array_index(panes, i);

			if ((gint64)gsurf_layout_pane_get_index(p) == pane &&
			    gsurf_layout_pane_get_view_id(p) != 0)
				target = gsurf_view_lookup(gsurf_layout_pane_get_view_id(p));
		}
		if (target == NULL) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
				"no pane %" G_GINT64_FORMAT " in the current wmux window (layout.panes "
				"gives the indices)", pane);
			return;
		}
	}
	if (!gsurf_window_get_view_visible(window, target)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"view %" G_GUINT64_FORMAT " is not on screen", gsurf_view_get_id(target));
		return;
	}

	/* 3. The drop. */
	if (!gsurf_window_layout_show_view_at(layout, window, view, target, zone)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"could not show view %" G_GUINT64_FORMAT " at view %" G_GUINT64_FORMAT
			" (a pane's own view only accepts the center zone; a split must leave both "
			"panes above the minimum size)", gsurf_view_get_id(view),
			gsurf_view_get_id(target));
		return;
	}
	node = group_node(layout, window, -1, &error);
	if (node == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, node);
}

/* ------------------------------------------------------------------ */
/* config.get, modules.*                                               */
/* ------------------------------------------------------------------ */

/* A scalar as JSON: true/false, an integer or a number when it reads as
 * one (and was not quoted), else a string. */
static JsonNode *
scalar_to_json(YamlNode *node)
{
	const gchar *text = yaml_node_get_scalar(node);
	JsonNode *out = json_node_new(JSON_NODE_VALUE);
	gboolean quoted = yaml_node_get_scalar_style(node) == YAML_SCALAR_STYLE_SINGLE_QUOTED ||
		yaml_node_get_scalar_style(node) == YAML_SCALAR_STYLE_DOUBLE_QUOTED;
	gchar *end = NULL;
	gint64 i;
	gdouble d;

	if (text == NULL) {
		json_node_init_null(out);
		return out;
	}
	if (!quoted) {
		if (g_strcmp0(text, "true") == 0 || g_strcmp0(text, "false") == 0) {
			json_node_set_boolean(out, text[0] == 't');
			return out;
		}
		if (*text != '\0') {
			i = g_ascii_strtoll(text, &end, 10);
			if (end != NULL && *end == '\0') {
				json_node_set_int(out, i);
				return out;
			}
			d = g_ascii_strtod(text, &end);
			if (end != NULL && *end == '\0') {
				json_node_set_double(out, d);
				return out;
			}
		}
	}
	json_node_set_string(out, text);
	return out;
}

JsonNode *
gsurf_control_yaml_to_json(gpointer yaml_node)
{
	YamlNode *node = yaml_node;
	JsonNode *out;
	guint i;

	if (node == NULL)
		return json_node_new(JSON_NODE_NULL);
	switch (yaml_node_get_node_type(node)) {
	case YAML_NODE_MAPPING: {
		YamlMapping *m = yaml_node_get_mapping(node);
		JsonObject *object = json_object_new();

		for (i = 0; i < yaml_mapping_get_size(m); i++)
			json_object_set_member(object, yaml_mapping_get_key(m, i),
				gsurf_control_yaml_to_json(yaml_mapping_get_value(m, i)));
		out = json_node_new(JSON_NODE_OBJECT);
		json_node_take_object(out, object);
		return out;
	}
	case YAML_NODE_SEQUENCE: {
		YamlSequence *s = yaml_node_get_sequence(node);
		JsonArray *array = json_array_new();

		for (i = 0; i < yaml_sequence_get_length(s); i++)
			json_array_add_element(array,
				gsurf_control_yaml_to_json(yaml_sequence_get_element(s, i)));
		out = json_node_new(JSON_NODE_ARRAY);
		json_node_take_array(out, array);
		return out;
	}
	case YAML_NODE_SCALAR:
		return scalar_to_json(node);
	case YAML_NODE_NULL:
	default:
		return json_node_new(JSON_NODE_NULL);
	}
}

/* The core keys config.get knows, as one object. */
static JsonNode *
core_config(GsurfConfig *c)
{
	g_autoptr(JsonBuilder) b = json_builder_new();

	json_builder_begin_object(b);
#define ADD_STR(k, v) add_string_or_null(b, k, v)
#define ADD_INT(k, v) G_STMT_START { json_builder_set_member_name(b, k); \
	json_builder_add_int_value(b, (v)); } G_STMT_END
#define ADD_DBL(k, v) G_STMT_START { json_builder_set_member_name(b, k); \
	json_builder_add_double_value(b, (v)); } G_STMT_END
#define ADD_BOOL(k, v) G_STMT_START { json_builder_set_member_name(b, k); \
	json_builder_add_boolean_value(b, (v)); } G_STMT_END
	ADD_STR("browser.homepage", c->homepage);
	ADD_STR("browser.new_view_uri", c->new_view_uri);
	ADD_DBL("browser.default_zoom", c->default_zoom);
	ADD_BOOL("browser.remember_zoom", c->remember_zoom);
	ADD_STR("keymap.profile", gsurf_keymap_manager_get_profile(gsurf_keymap_manager_get_default()));
	ADD_INT("keymap.which_key_delay",
		gsurf_keymap_manager_get_which_key_delay(gsurf_keymap_manager_get_default()));
	ADD_BOOL("browser.smooth_scroll", c->smooth_scroll);
	ADD_BOOL("browser.fullscreen_on_start", c->fullscreen_on_start);
	ADD_BOOL("browser.sandbox", c->sandbox);
	ADD_STR("user_agent", c->user_agent);
	ADD_STR("window.title", c->window_title);
	ADD_INT("window.width", c->window_width);
	ADD_INT("window.height", c->window_height);
	ADD_STR("storage.cookie_jar", c->cookie_jar);
	ADD_STR("storage.data_dir", c->data_dir);
	ADD_STR("storage.cache_dir", c->cache_dir);
	ADD_BOOL("storage.enable_disk_cache", c->enable_disk_cache);
	ADD_STR("network.proxy.mode", c->proxy_mode);
	ADD_STR("network.proxy.uri", c->proxy_uri);
	ADD_BOOL("network.do_not_track", c->do_not_track);
	ADD_BOOL("tls.strict", c->tls_strict);
	ADD_BOOL("ephemeral", c->ephemeral);
	ADD_BOOL("kiosk", c->kiosk);
	ADD_BOOL("control.enabled", c->control_enabled);
	ADD_STR("control.name", c->control_name);
	ADD_STR("lrg.arrangement", c->lrg_arrangement);
	ADD_STR("lrg.environment", c->lrg_environment);
	ADD_DBL("lrg.background-fps", c->lrg_background_fps);
	ADD_INT("lrg.history-depth", c->lrg_history_depth);
	ADD_BOOL("lrg.reading-single-tab", c->lrg_reading_single_tab);
	ADD_STR("editor.command", c->editor_command);
	ADD_STR("editor.terminal", c->editor_terminal);
#undef ADD_STR
#undef ADD_INT
#undef ADD_DBL
#undef ADD_BOOL
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static void
m_config_get(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GsurfConfig *config = gsurf_config_get_default();
	GError *error = NULL;
	g_autoptr(JsonNode) core = NULL;
	const gchar *key = NULL;

	(void)server;
	(void)data;
	if (!arg_string(params, "key", &key, &error)) {
		fail(inv, error);
		return;
	}
	if (config == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no configuration");
		return;
	}

	/* 1. No key: the core keys. */
	core = core_config(config);
	if (key == NULL || *key == '\0') {
		gsurf_control_invocation_return_value(inv, g_steal_pointer(&core));
		return;
	}

	/* 2. A core key. */
	if (json_object_has_member(json_node_get_object(core), key)) {
		gsurf_control_invocation_return_value(inv,
			json_object_dup_member(json_node_get_object(core), key));
		return;
	}

	/* 3. modules[.<name>[.<key>...]]: the module's YAML section. */
	if (g_strcmp0(key, "modules") == 0 || g_str_has_prefix(key, "modules.")) {
		g_auto(GStrv) parts = g_strsplit(key, ".", -1);
		YamlNode *node = NULL;
		guint i;

		if (parts[1] == NULL) {
			GPtrArray *modules = gsurf_module_manager_get_modules(
				gsurf_module_manager_get_default());
			JsonObject *object = json_object_new();
			JsonNode *out = json_node_new(JSON_NODE_OBJECT);

			for (i = 0; modules != NULL && i < modules->len; i++) {
				const gchar *name = gsurf_module_get_name(g_ptr_array_index(modules, i));

				JsonNode *typed = gsurf_module_configs_to_json(&config->modules, name);

				json_object_set_member(object, name, typed != NULL ? typed
					: gsurf_control_yaml_to_json(gsurf_config_get_module_node(config, name)));
			}
			json_node_take_object(out, object);
			gsurf_control_invocation_return_value(inv, out);
			return;
		}
		/* A built-in module: its typed options (what a C config set too). */
		{
			g_autoptr(JsonNode) typed = gsurf_module_configs_to_json(&config->modules,
				parts[1]);

			for (i = 2; typed != NULL && parts[i] != NULL; i++) {
				JsonObject *object = JSON_NODE_HOLDS_OBJECT(typed)
					? json_node_get_object(typed) : NULL;
				JsonNode *member = (object != NULL && json_object_has_member(object, parts[i]))
					? json_node_copy(json_object_get_member(object, parts[i])) : NULL;

				json_node_unref(typed);
				typed = member;
			}
			if (typed != NULL) {
				gsurf_control_invocation_return_value(inv, g_steal_pointer(&typed));
				return;
			}
			if (gsurf_module_configs_lookup(parts[1]) != NULL)
				goto not_found;
		}
		node = gsurf_config_get_module_node(config, parts[1]);
		for (i = 2; node != NULL && parts[i] != NULL; i++) {
			YamlMapping *m;

			if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
				node = NULL;
				break;
			}
			m = yaml_node_get_mapping(node);
			node = yaml_mapping_has_member(m, parts[i])
				? yaml_mapping_get_member(m, parts[i]) : NULL;
		}
		if (node != NULL) {
			gsurf_control_invocation_return_value(inv, gsurf_control_yaml_to_json(node));
			return;
		}
	}
not_found:
	gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
		"unknown config key '%s' (config.get without a key lists the core keys; "
		"modules.<name>.<key> reads a module's section)", key);
}

static JsonNode *
module_node(GsurfModule *module)
{
	g_autoptr(JsonBuilder) b = json_builder_new();

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "name");
	json_builder_add_string_value(b, gsurf_module_get_name(module));
	json_builder_set_member_name(b, "description");
	json_builder_add_string_value(b, gsurf_module_get_description(module) != NULL
		? gsurf_module_get_description(module) : "");
	json_builder_set_member_name(b, "enabled");
	json_builder_add_boolean_value(b, gsurf_module_get_enabled(module));
	json_builder_set_member_name(b, "active");
	json_builder_add_boolean_value(b, gsurf_module_is_active(module));
	json_builder_set_member_name(b, "priority");
	json_builder_add_int_value(b, gsurf_module_get_priority(module));
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static void
m_modules_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GPtrArray *modules = gsurf_module_manager_get_modules(gsurf_module_manager_get_default());
	JsonArray *array = json_array_new();
	JsonNode *out = json_node_new(JSON_NODE_ARRAY);
	guint i;

	(void)server;
	(void)data;
	for (i = 0; modules != NULL && i < modules->len; i++)
		json_array_add_element(array, module_node(g_ptr_array_index(modules, i)));
	json_node_take_array(out, array);
	gsurf_control_invocation_return_value(inv, out);
}

static void
m_modules_toggle(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfModule *module;
	const gchar *name = NULL;
	gboolean enable;

	(void)data;
	if (kiosk_refuses("toggling modules", &error) ||
	    !arg_string(params, "name", &name, &error)) {
		fail(inv, error);
		return;
	}
	if (name == NULL) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'name' (modules.list gives them)");
		return;
	}
	module = gsurf_module_manager_get_module(gsurf_module_manager_get_default(), name);
	if (module == NULL) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no module '%s' is loaded (modules.list gives them)", name);
		return;
	}
	/* Without "enabled" the module flips. */
	enable = !gsurf_module_is_active(module);
	if (!arg_bool(params, "enabled", &enable, &error)) {
		fail(inv, error);
		return;
	}
	gsurf_module_set_enabled(module, enable);
	/* sorts the modules again: activate() may have set the priority */
	if (!gsurf_module_manager_set_module_active(gsurf_module_manager_get_default(), module,
			enable)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"module '%s' did not %s", name, enable ? "activate" : "deactivate");
		return;
	}
	/* Its control methods follow its state. */
	gsurf_control_server_refresh_providers(server);
	gsurf_control_invocation_return_value(inv, module_node(module));
}

/* ------------------------------------------------------------------ */
/* Table                                                               */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* The --lrg=3d scene (lrg.*)                                          */
/* ------------------------------------------------------------------ */

#ifdef GSURF_HAVE_LRG_3D
/* The 3D scene of the active window, or UNSUPPORTED outside --lrg=3d. */
static GsurfLrgScene *
lrg_scene_for(GsurfControlServer *server, GsurfWindow **window_out, GError **error)
{
	GsurfWindow *window = get_window(server, error);
	GsurfLrgScene *scene = NULL;

	if (window_out != NULL)
		*window_out = window;
	if (window == NULL)
		return NULL;
	if (GSURF_IS_LRG_WINDOW(window))
		scene = gsurf_lrg_window_get_scene(GSURF_LRG_WINDOW(window));
	if (scene == NULL)
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_UNSUPPORTED,
			"this window is not a 3D scene (start gsurf with --lrg=3d)");
	return scene;
}


/* The scene's state, the reply of lrg.state and of every lrg.* change. */
static JsonNode *
lrg_state_node(GsurfWindow *window, GsurfLrgScene *scene)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_auto(GStrv) bookmarks = gsurf_lrg_scene_list_views(scene);
	GPtrArray *views = gsurf_window_get_views(window);
	guint i;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "mode");
	json_builder_add_string_value(b, "3d");
	json_builder_set_member_name(b, "arrangement");
	json_builder_add_string_value(b, gsurf_lrg_scene_get_arrangement(scene));
	json_builder_set_member_name(b, "environment");
	json_builder_add_string_value(b, gsurf_lrg_scene_get_environment(scene));
	json_builder_set_member_name(b, "reading");
	json_builder_add_boolean_value(b, gsurf_lrg_scene_get_reading(scene));
	json_builder_set_member_name(b, "history");
	json_builder_add_boolean_value(b, gsurf_lrg_scene_get_history(scene));
	json_builder_set_member_name(b, "animating");
	json_builder_add_boolean_value(b, gsurf_lrg_scene_is_animating(scene));
	json_builder_set_member_name(b, "panels");
	json_builder_add_int_value(b, gsurf_lrg_scene_get_panel_count(scene));
	json_builder_set_member_name(b, "background_fps");
	json_builder_add_double_value(b, gsurf_lrg_scene_get_background_fps(scene));
	json_builder_set_member_name(b, "history_depth");
	json_builder_add_int_value(b, gsurf_lrg_scene_get_history_limit(scene));

	/* Pinned tabs with their placement, so an agent can save and restore
	 * a layout (lrg.pin with "placement"). */
	json_builder_set_member_name(b, "pinned");
	json_builder_begin_array(b);
	for (i = 0; views != NULL && i < views->len; i++) {
		GsurfView *v = g_ptr_array_index(views, i);
		g_autofree gchar *placement = NULL;

		if (!gsurf_lrg_scene_is_view_pinned(scene, v))
			continue;
		placement = gsurf_lrg_scene_get_view_placement(scene, v);
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "view");
		json_builder_add_int_value(b, (gint64)gsurf_view_get_id(v));
		json_builder_set_member_name(b, "placement");
		json_builder_add_string_value(b, placement != NULL ? placement : "");
		json_builder_end_object(b);
	}
	json_builder_end_array(b);

	json_builder_set_member_name(b, "bookmarks");
	json_builder_begin_array(b);
	for (i = 0; bookmarks != NULL && bookmarks[i] != NULL; i++)
		json_builder_add_string_value(b, bookmarks[i]);
	json_builder_end_array(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* Reply with the new state and announce the change as an lrg.* event. */
static void
lrg_reply(GsurfControlInvocation *inv, GsurfWindow *window, GsurfLrgScene *scene,
          const gchar *what)
{
	if (what != NULL)
		gsurf_lrg_window_notify_scene(GSURF_LRG_WINDOW(window), what);
	gsurf_control_invocation_return_value(inv, lrg_state_node(window, scene));
}

static void
m_lrg_state(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);

	(void)data;
	if (scene == NULL) {
		fail(inv, error);
		return;
	}
	lrg_reply(inv, window, scene, NULL);
}

/* lrg.arrange / lrg.environment: set by id, or step to the next one with
 * no id.  @data is 0 for the arrangement, 1 for the environment. */
static void
m_lrg_mode(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	gboolean environment = GPOINTER_TO_INT(data) == 1;
	const gchar *member_name = environment ? "environment" : "arrangement";
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);
	const gchar *id = NULL;

	if (scene == NULL || !arg_string(params, member_name, &id, &error)) {
		fail(inv, error);
		return;
	}
	if (id == NULL) {
		if (environment)
			gsurf_lrg_scene_cycle_environment(scene);
		else
			gsurf_lrg_scene_cycle_arrangement(scene);
	} else if (!(environment ? gsurf_lrg_scene_set_environment(scene, id)
	                         : gsurf_lrg_scene_set_arrangement(scene, id))) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			environment
			? "unknown environment '%s' (studio, sky, workshop, cockpit, void)"
			: "unknown arrangement '%s' (carousel, grid, free, single-panel, stack, "
			  "per-window)", id);
		return;
	}
	lrg_reply(inv, window, scene, member_name);
}

/* lrg.reading / lrg.history: "enabled" sets, no "enabled" toggles.  @data
 * is 0 for reading mode, 1 for history depth. */
static void
m_lrg_toggle(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	gboolean history = GPOINTER_TO_INT(data) == 1;
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);
	gboolean on;

	if (scene == NULL) {
		fail(inv, error);
		return;
	}
	on = history ? !gsurf_lrg_scene_get_history(scene)
	             : !gsurf_lrg_scene_get_reading(scene);
	if (!arg_bool(params, "enabled", &on, &error)) {
		fail(inv, error);
		return;
	}
	if (history)
		gsurf_lrg_scene_set_history(scene, on);
	else
		gsurf_lrg_scene_set_reading(scene, on);
	lrg_reply(inv, window, scene, history ? "history" : "reading");
}

static void
m_lrg_focus(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);
	GsurfView *view;

	(void)data;
	if (scene == NULL) {
		fail(inv, error);
		return;
	}
	view = resolve_view(window, params, "view", TRUE, TRUE, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	/* Fly first, so a view without a panel changes nothing; focusing a tab
	 * also makes it the active one, as Ctrl+click does. */
	if (!gsurf_lrg_scene_focus_view(scene, view)) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"that view has no panel yet (its first frame is still rendering)");
		return;
	}
	gsurf_window_set_active_view(window, view);
	lrg_reply(inv, window, scene, "focus");
}

/* lrg.pin: pin a view where it is, at a saved "placement", or ("enabled":
 * false) unpin it. */
static void
m_lrg_pin(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);
	const gchar *placement = NULL;
	gboolean on = TRUE;
	GsurfView *view;

	(void)data;
	if (scene == NULL || !arg_bool(params, "enabled", &on, &error)
	    || !arg_string(params, "placement", &placement, &error)) {
		fail(inv, error);
		return;
	}
	view = resolve_view(window, params, "view", TRUE, TRUE, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	if (!on) {
		gsurf_lrg_scene_unpin_view(scene, view);
	} else if (placement != NULL) {
		if (!gsurf_lrg_scene_set_view_placement(scene, view, placement)) {
			gsurf_control_invocation_return_error_literal(inv,
				GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"'placement' must be six numbers: x y z yaw width height");
			return;
		}
	} else if (!gsurf_lrg_scene_pin_view(scene, view)) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"that view has no panel yet (its first frame is still rendering)");
		return;
	}
	lrg_reply(inv, window, scene, "pin");
}

static void
m_lrg_unpin_all(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);

	(void)data;
	if (scene == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_lrg_scene_unpin_view(scene, NULL);
	lrg_reply(inv, window, scene, "pin");
}

/* lrg.camera: op = orbit {yaw, pitch} | zoom {factor} | reset | overview |
 * save {name} | restore {name}. */
static void
m_lrg_camera(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfWindow *window = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, &window, &error);
	const gchar *op = NULL;
	const gchar *name = NULL;
	gdouble yaw = 0.0, pitch = 0.0, factor = 1.0;

	(void)data;
	if (scene == NULL || !arg_string(params, "op", &op, &error)
	    || !arg_string(params, "name", &name, &error)
	    || !arg_double(params, "yaw", &yaw, &error)
	    || !arg_double(params, "pitch", &pitch, &error)
	    || !arg_double(params, "factor", &factor, &error)) {
		fail(inv, error);
		return;
	}
	if (g_strcmp0(op, "orbit") == 0) {
		gsurf_lrg_scene_orbit(scene, (gfloat)yaw, (gfloat)pitch, TRUE);
	} else if (g_strcmp0(op, "zoom") == 0) {
		if (factor <= 0.0) {
			gsurf_control_invocation_return_error_literal(inv,
				GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"'factor' must be positive (<1 closer, >1 away)");
			return;
		}
		gsurf_lrg_scene_zoom(scene, (gfloat)factor, TRUE);
	} else if (g_strcmp0(op, "reset") == 0) {
		gsurf_lrg_scene_reset_camera(scene);
	} else if (g_strcmp0(op, "overview") == 0) {
		gsurf_lrg_scene_overview(scene);
	} else if (g_strcmp0(op, "save") == 0 || g_strcmp0(op, "restore") == 0) {
		if (name == NULL || *name == '\0') {
			gsurf_control_invocation_return_error_literal(inv,
				GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'name' (the bookmark)");
			return;
		}
		if (op[0] == 's') {
			gsurf_lrg_scene_save_view(scene, name);
		} else if (!gsurf_lrg_scene_restore_view(scene, name)) {
			gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
				"no camera bookmark '%s' (lrg.state lists them)", name);
			return;
		}
	} else {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'op' must be orbit, zoom, reset, overview, save or restore");
		return;
	}
	lrg_reply(inv, window, scene, "camera");
}

/*
 * The 3D frame shows every tab at once, so one held view refuses it.
 * No window to look in is refused too (fail closed).
 */
static gboolean
any_view_held(GsurfControlServer *server, GError **error)
{
	GsurfWindow *window = get_window(server, error);
	guint i;

	if (window == NULL)
		return TRUE;
	for (i = 0; i < gsurf_window_get_n_views(window); i++) {
		if (hold_refuses(gsurf_window_get_nth_view(window, i), "lrg.screenshot", error))
			return TRUE;
	}
	return FALSE;
}

/* lrg.screenshot answers once the next frame has been written. */
static void
lrg_shot_done(GsurfLrgScene *scene, const gchar *path, gboolean ok, gpointer user_data)
{
	GsurfControlInvocation *inv = user_data;
	g_autoptr(JsonBuilder) b = NULL;
	GStatBuf st;

	(void)scene;
	if (!ok) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"could not write '%s'", path);
		g_object_unref(inv);
		return;
	}
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "path");
	json_builder_add_string_value(b, path);
	json_builder_set_member_name(b, "bytes");
	json_builder_add_int_value(b, g_stat(path, &st) == 0 ? (gint64)st.st_size : 0);
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
	g_object_unref(inv);
}

static void
m_lrg_screenshot(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfLrgScene *scene = lrg_scene_for(server, NULL, &error);
	const gchar *path = NULL;
	g_autofree gchar *resolved = NULL;

	(void)data;
	if (scene == NULL || !arg_string(params, "path", &path, &error) ||
	    any_view_held(server, &error)) {
		fail(inv, error);
		return;
	}
	if (path == NULL || *path == '\0') {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'path' (the PNG file to write)");
		return;
	}
	/* Relative paths resolve against the directory gsurf started in. */
	resolved = gsurf_resolve_path(path);
	gsurf_lrg_scene_request_screenshot(scene, resolved, lrg_shot_done,
	                                   g_object_ref(inv));
}
#else /* !GSURF_HAVE_LRG_3D */
static void
m_lrg_unsupported(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	(void)server;
	(void)data;
	gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_UNSUPPORTED,
		"this build has no 3D scene (build with LRG_BACKEND=1 LRG_3D=1)");
}
#define m_lrg_state      m_lrg_unsupported
#define m_lrg_mode       m_lrg_unsupported
#define m_lrg_toggle     m_lrg_unsupported
#define m_lrg_focus      m_lrg_unsupported
#define m_lrg_pin        m_lrg_unsupported
#define m_lrg_unpin_all  m_lrg_unsupported
#define m_lrg_camera     m_lrg_unsupported
#define m_lrg_screenshot m_lrg_unsupported
#endif /* GSURF_HAVE_LRG_3D */

/* ----- Agent input: page.click, page.type, page.key ----- */

/*
 * Modifier names ("ctrl", "shift", "alt", "super") as #GsurfKeyMod
 * flags; @error names the first one it does not know.
 */
static gboolean
arg_modifiers(JsonObject *params, guint *out, GError **error)
{
	JsonNode *node = member(params, "modifiers");
	JsonArray *list;
	guint i;

	*out = 0;
	if (node == NULL)
		return TRUE;
	if (!JSON_NODE_HOLDS_ARRAY(node)) {
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'modifiers' must be an array of names (ctrl, shift, alt, super)");
		return FALSE;
	}
	list = json_node_get_array(node);
	for (i = 0; i < json_array_get_length(list); i++) {
		const gchar *name = json_array_get_string_element(list, i);

		if (g_ascii_strcasecmp(name != NULL ? name : "", "ctrl") == 0 ||
		    g_ascii_strcasecmp(name != NULL ? name : "", "control") == 0)
			*out |= GSURF_MOD_CTRL;
		else if (g_ascii_strcasecmp(name != NULL ? name : "", "shift") == 0)
			*out |= GSURF_MOD_SHIFT;
		else if (g_ascii_strcasecmp(name != NULL ? name : "", "alt") == 0)
			*out |= GSURF_MOD_ALT;
		else if (g_ascii_strcasecmp(name != NULL ? name : "", "super") == 0 ||
		         g_ascii_strcasecmp(name != NULL ? name : "", "meta") == 0)
			*out |= GSURF_MOD_SUPER;
		else {
			g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"unknown modifier '%s' (ctrl, shift, alt, super)",
				name != NULL ? name : "");
			return FALSE;
		}
	}
	return TRUE;
}

/* A {"done": true, ...} reply with an optional point. */
static JsonNode *
input_reply(gboolean point, gdouble x, gdouble y)
{
	g_autoptr(JsonBuilder) b = json_builder_new();

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "done");
	json_builder_add_boolean_value(b, TRUE);
	if (point) {
		json_builder_set_member_name(b, "x");
		json_builder_add_double_value(b, x);
		json_builder_set_member_name(b, "y");
		json_builder_add_double_value(b, y);
	}
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/*
 * Typing settles before the reply.
 *
 * gsurf_view_send_text() hands every key to WebKit at once, and WebKit
 * delivers them to the page one at a time, each after the web process
 * has handled the last.  A script, though, goes straight through.  So a
 * reply sent when the keys were handed over let the caller's next
 * command -- a page.fill_secret focusing the next field, a click --
 * overtake the keys still queued: measured, a 24-character password
 * fill followed at once by a one-time-code fill posted "pw=hunt" and
 * "otp=er2-...925843", the rest of the password typed into the wrong
 * field.  The page counts the keyups it has seen (TYPED_ARM_SCRIPT), and
 * a typing command replies once the count has caught up.
 *
 * The count is a number in the page and never the text.  A page that
 * swallows keyup, or a field that moves focus into a frame, costs at
 * most TYPED_SETTLE_MS; a submit that navigates ends the wait at once
 * (the new document has no count).
 */
#define TYPED_ARM_SCRIPT \
	"(function(){var w=window;if(!w.__gsurfTyped){w.__gsurfTyped={n:0};" \
	"w.addEventListener('keyup',function(){w.__gsurfTyped.n++;},true);}" \
	"return String(w.__gsurfTyped.n);})()"
#define TYPED_COUNT_SCRIPT \
	"String(window.__gsurfTyped?window.__gsurfTyped.n:-1)"
#define TYPED_POLL_MS (15)
#define TYPED_SETTLE_MS (5000)

typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;      /* ref */
	gchar                  *frame;     /* where the keys go; NULL: the main frame */
	JsonNode               *reply;     /* sent once the keys are in */
	gint64                  expected;  /* the page's count when they are */
	gint64                  deadline;  /* monotonic */
} Settle;

static void
settle_free(Settle *settle)
{
	g_clear_object(&settle->inv);
	g_clear_object(&settle->view);
	g_free(settle->frame);
	g_clear_pointer(&settle->reply, json_node_unref);
	g_free(settle);
}

static gboolean settle_tick(gpointer user_data);

static void
settle_counted(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Settle *settle = user_data;
	g_autofree gchar *count = NULL;
	gint64 seen;

	(void)source;
	count = gsurf_view_run_javascript_in_frame_finish(settle->view, result, NULL, NULL, NULL, NULL);
	/* Unreadable or -1: another document, so nothing is left to type. */
	seen = count != NULL ? g_ascii_strtoll(count, NULL, 10) : -1;
	if (seen < 0 || seen >= settle->expected ||
	    g_get_monotonic_time() >= settle->deadline) {
		gsurf_control_invocation_return_value(settle->inv,
			g_steal_pointer(&settle->reply));
		settle_free(settle);
		return;
	}
	g_timeout_add(TYPED_POLL_MS, settle_tick, settle);
}

static gboolean
settle_tick(gpointer user_data)
{
	Settle *settle = user_data;

	gsurf_view_run_javascript_in_frame_async(settle->view, settle->frame, NULL,
		TYPED_COUNT_SCRIPT, NULL, settle_counted, settle);
	return G_SOURCE_REMOVE;
}

/*
 * Replies @reply (taken) once the page -- @frame of it, NULL for the
 * main frame: keyup does not cross into the parent -- has counted @keys
 * more keyups than @baseline.  A @baseline below zero (never armed)
 * replies now.
 */
static void
reply_when_typed(GsurfControlInvocation *inv, GsurfView *view, const gchar *frame,
                 JsonNode *reply, gint64 baseline, guint keys)
{
	Settle *settle;

	/* Only native input (a backend's send_input, GTK3) queues keys for
	 * the page one at a time and counts keyups. The JavaScript fallback
	 * (GTK4, LRG) inserts the text in the script itself and fires no
	 * keyup: it is in once that script ran, ahead of any later one. */
	if (baseline < 0 || keys == 0 || GSURF_VIEW_GET_CLASS(view)->send_input == NULL) {
		gsurf_control_invocation_return_value(inv, reply);
		return;
	}
	settle = g_new0(Settle, 1);
	settle->inv = g_object_ref(inv);
	settle->view = g_object_ref(view);
	settle->frame = g_strdup(frame);
	settle->reply = reply;
	settle->expected = baseline + keys;
	settle->deadline = g_get_monotonic_time() + (gint64)TYPED_SETTLE_MS * 1000;
	settle_tick(settle);
}

/* The page's keyup count from an armed script's answer, or -1. */
static gint64
typed_baseline(const gchar *answer)
{
	gchar *end = NULL;
	gint64 n;

	if (answer == NULL || *answer == '\0')
		return -1;
	n = g_ascii_strtoll(answer, &end, 10);
	return end != answer && *end == '\0' && n >= 0 ? n : -1;
}

/*
 * One "at a selector" input waiting on the page to say where the
 * element is (gsurf_view_locate_script(), which also scrolls it into
 * view and focuses it).
 */
typedef enum { AT_CLICK, AT_TYPE } AtKind;

typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;      /* ref */
	gchar                  *frame;     /* NULL: the main frame */
	AtKind                  kind;
	guint                   button;
	guint                   modifiers;
	gchar                  *text;      /* AT_TYPE */
	gchar                  *selector;  /* for the error */
	gint64                  baseline;  /* AT_TYPE: the page's keyup count before */
} AtRun;

static void
at_run_free(AtRun *run)
{
	g_clear_object(&run->inv);
	g_clear_object(&run->view);
	g_free(run->frame);
	g_free(run->text);
	g_free(run->selector);
	g_free(run);
}

/* Typing into a frame: the keys are in once the field took the focus. */
static void
at_typed(GObject *source, GAsyncResult *result, gpointer user_data)
{
	AtRun *run = user_data;
	g_autoptr(GError) error = NULL;

	(void)source;
	if (!gsurf_view_type_in_frame_finish(run->view, result, &error))
		gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_FAILED, "%s",
			error->message);
	else
		reply_when_typed(run->inv, run->view, run->frame, input_reply(FALSE, 0, 0),
			run->baseline, (guint)g_utf8_strlen(run->text, -1));
	at_run_free(run);
}

static void
at_located(GObject *source, GAsyncResult *result, gpointer user_data)
{
	AtRun *run = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *where = NULL;
	GsurfViewLocated located;
	gdouble x = 0;
	gdouble y = 0;
	gdouble frame_x = 0;
	gdouble frame_y = 0;
	guint64 frame_id = 0;

	(void)source;
	where = gsurf_view_run_javascript_in_frame_finish(run->view, result, &frame_x, &frame_y,
		&frame_id, &error);
	if (where == NULL) {
		fail_script(run->inv, error);
		goto out;
	}

	/* A JSON [x, y], or null when nothing matched */
	located = gsurf_view_parse_located(where, &x, &y);
	if (located == GSURF_VIEW_LOCATED_NO_POSITION) {
		gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_FAILED,
			"'%s' matches, but it has no position on the page (not laid out)",
			run->selector);
		goto out;
	}
	if (located != GSURF_VIEW_LOCATED_POINT) {
		if (run->frame != NULL)
			gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_NOT_FOUND,
				"nothing in frame '%s' matches '%s'", run->frame, run->selector);
		else
			gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_NOT_FOUND,
				"nothing on the page matches '%s'", run->selector);
		goto out;
	}
	/* the frame's point, moved to the view's; from here on the frame is
	 * the one found, by id */
	x += frame_x;
	y += frame_y;
	if (run->frame != NULL && frame_id != 0) {
		g_free(run->frame);
		run->frame = g_strdup_printf("%" G_GUINT64_FORMAT, frame_id);
	}

	if (run->kind == AT_TYPE && run->frame != NULL) {
		gsurf_view_type_in_frame_async(run->view, run->frame, run->selector, x, y, frame_x,
			frame_y, run->text, NULL, at_typed, run);
		return;
	}
	if (run->kind == AT_CLICK
	        ? !gsurf_view_send_click_in_frame(run->view, run->frame, x, y, frame_x, frame_y,
	                                          run->button, run->modifiers, &error)
	        : !gsurf_view_send_text(run->view, run->text, &error)) {
		gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_FAILED,
			"%s", error->message);
		goto out;
	}
	if (run->kind == AT_TYPE)
		reply_when_typed(run->inv, run->view, run->frame, input_reply(FALSE, 0, 0),
			run->baseline, (guint)g_utf8_strlen(run->text, -1));
	else
		gsurf_control_invocation_return_value(run->inv, input_reply(TRUE, x, y));
out:
	at_run_free(run);
}

/* @frame: NULL for the main frame; among frames on that site, the one
 * holding @selector is chosen. */
static void
at_selector(GsurfControlInvocation *inv, GsurfView *view, const gchar *frame, AtKind kind,
            const gchar *selector, guint button, guint modifiers, const gchar *text,
            gint64 baseline)
{
	AtRun *run = g_new0(AtRun, 1);
	g_autofree gchar *script = gsurf_view_locate_script(selector);

	run->inv = g_object_ref(inv);
	run->view = g_object_ref(view);
	run->frame = g_strdup(frame);
	run->kind = kind;
	run->button = button;
	run->modifiers = modifiers;
	run->text = g_strdup(text);
	run->selector = g_strdup(selector);
	run->baseline = baseline;
	gsurf_view_run_javascript_in_frame_async(view, frame, selector, script, NULL, at_located,
		run);
}

static void
m_page_click(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *selector = NULL;
	gdouble x = -1;
	gdouble y = -1;
	gint64 button = 1;
	guint mods = 0;
	g_autofree gchar *frame = NULL;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_click))
		return;

	(void)data;
	if (!arg_string(params, "selector", &selector, &error) ||
	    !arg_frame(params, &frame, &error) ||
	    !arg_double(params, "x", &x, &error) || !arg_double(params, "y", &y, &error) ||
	    !arg_int(params, "button", &button, &error) || !arg_modifiers(params, &mods, &error) ||
	    kiosk_refuses("driving the page", &error)) {
		fail(inv, error);
		return;
	}
	if ((selector == NULL || *selector == '\0') && (!arg_has(params, "x") || !arg_has(params, "y"))) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "give a 'selector', or 'x' and 'y'");
		return;
	}
	if (frame != NULL && (selector == NULL || *selector == '\0')) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"with 'frame', give a 'selector' ('x' and 'y' are the view's; page.frames "
			"says where each frame is)");
		return;
	}
	if (button < 1 || button > 3) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "'button' is 1 (left), 2 (middle) or 3 (right)");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}

	if (selector != NULL && *selector != '\0') {
		at_selector(inv, view, frame, AT_CLICK, selector, (guint)button, mods, NULL, -1);
		return;
	}
	if (!gsurf_view_send_click(view, x, y, (guint)button, mods, &error)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED, "%s",
			error->message);
		g_error_free(error);
		return;
	}
	gsurf_control_invocation_return_value(inv, input_reply(TRUE, x, y));
}

/* page.type, waiting on the page's keyup count (TYPED_ARM_SCRIPT). */
typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;      /* ref */
	gchar                  *frame;     /* NULL: the main frame */
	gchar                  *selector;  /* NULL: the focused element */
	gchar                  *text;
} TypeRun;

/*
 * page.type with 'clear' (since 0.12.0): the field is emptied first, in
 * the script that arms the count. The value goes through the element
 * class's own setter, which a framework that watches its fields (React)
 * replaces on the element, so that the "input" event finds a change.
 */
#define TYPE_CLEAR_SCRIPT \
	"(function(s){var e=s?document.querySelector(s):document.activeElement;if(!e)return;" \
	"if(e.isContentEditable)e.textContent='';else if('value' in e){" \
	"var d=Object.getOwnPropertyDescriptor(Object.getPrototypeOf(e),'value');" \
	"if(d&&d.set)d.set.call(e,'');else e.value='';}else return;" \
	"e.dispatchEvent(new Event('input',{bubbles:true,composed:true}));})(%s),"

static void
type_run_free(TypeRun *run)
{
	g_clear_object(&run->inv);
	g_clear_object(&run->view);
	g_free(run->frame);
	g_free(run->selector);
	g_free(run->text);
	g_free(run);
}

static void
type_armed(GObject *source, GAsyncResult *result, gpointer user_data)
{
	TypeRun *run = user_data;
	g_autofree gchar *answer = NULL;
	g_autoptr(GError) armed = NULL;
	g_autoptr(GError) error = NULL;
	gint64 baseline;

	(void)source;
	/* A page that will not run the script still gets the keys; the reply
	 * just does not wait for them (baseline -1).  A frame that is not
	 * there, though, is the answer. */
	answer = gsurf_view_run_javascript_in_frame_finish(run->view, result, NULL, NULL, NULL, &armed);
	baseline = typed_baseline(answer);

	if (armed != NULL && run->frame != NULL &&
	    frame_error_code(armed) != GSURF_CONTROL_ERROR_FAILED) {
		fail_script(run->inv, armed);
	} else if (run->selector != NULL) {
		at_selector(run->inv, run->view, run->frame, AT_TYPE, run->selector, 0, 0, run->text,
			baseline);
	} else if (!gsurf_view_send_text(run->view, run->text, &error)) {
		gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_FAILED, "%s",
			error->message);
	} else {
		reply_when_typed(run->inv, run->view, run->frame, input_reply(FALSE, 0, 0), baseline,
			(guint)g_utf8_strlen(run->text, -1));
	}
	type_run_free(run);
}

static void
m_page_type(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *selector = NULL;
	const gchar *text = NULL;
	g_autofree gchar *frame = NULL;
	g_autofree gchar *arm = NULL;
	gboolean clear = FALSE;
	TypeRun *run;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_type))
		return;

	(void)data;
	if (!arg_string(params, "selector", &selector, &error) ||
	    !arg_string(params, "text", &text, &error) ||
	    !arg_bool(params, "clear", &clear, &error) ||
	    !arg_frame(params, &frame, &error) ||
	    kiosk_refuses("driving the page", &error)) {
		fail(inv, error);
		return;
	}
	if (text == NULL) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'text'");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}

	run = g_new0(TypeRun, 1);
	run->inv = g_object_ref(inv);
	run->view = g_object_ref(view);
	run->frame = g_steal_pointer(&frame);
	run->selector = selector != NULL && *selector != '\0' ? g_strdup(selector) : NULL;
	run->text = g_strdup(text);
	if (clear) {
		g_autoptr(JsonNode) where = run->selector != NULL ? string_node(run->selector)
		                                                  : json_node_new(JSON_NODE_NULL);
		g_autofree gchar *quoted = json_to_string(where, FALSE);

		arm = g_strdup_printf(TYPE_CLEAR_SCRIPT "%s", quoted, TYPED_ARM_SCRIPT);
	}
	/* among frames on that site, arm the one holding the field */
	gsurf_view_run_javascript_in_frame_async(view, run->frame, run->selector,
		arm != NULL ? arm : TYPED_ARM_SCRIPT, NULL, type_armed, run);
}

static void
m_page_key(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *key = NULL;
	guint mods = 0;
	guint keyval;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_key))
		return;

	(void)data;
	if (!arg_string(params, "key", &key, &error) || !arg_modifiers(params, &mods, &error) ||
	    kiosk_refuses("driving the page", &error)) {
		fail(inv, error);
		return;
	}
	keyval = gsurf_view_keyval_from_name(key);
	if (keyval == 0) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'%s' is not a key: name one (Enter, Tab, Escape, Backspace, Delete, "
			"ArrowUp, Home, PageDown, space, ...) or give one character",
			key != NULL ? key : "");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	if (!gsurf_view_send_key(view, keyval, mods, &error)) {
		gsurf_control_invocation_return_error(inv,
			g_error_matches(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED)
				? GSURF_CONTROL_ERROR_PERMISSION_DENIED : GSURF_CONTROL_ERROR_FAILED, "%s",
			error->message);
		g_error_free(error);
		return;
	}
	gsurf_control_invocation_return_value(inv, input_reply(FALSE, 0, 0));
}

/* ----- Secrets: page.fill_secret, page.secret_hold ----- */

/*
 * page.fill_secret: the secret waiting on the page to focus and select
 * the field.  The text is wiped before it is freed, and no reply or
 * error ever carries it.
 */
typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;      /* ref */
	gchar                  *text;      /* the secret: wiped on free */
	gchar                  *selector;  /* for the error */
	gchar                  *host;      /* the page must still be here; NULL: anywhere */
	gboolean                submit;
} SecretRun;

static void
secret_run_free(SecretRun *run)
{
	g_clear_object(&run->inv);
	g_clear_object(&run->view);
	if (run->text != NULL)
		memset(run->text, 0, strlen(run->text));
	g_free(run->text);
	g_free(run->selector);
	g_free(run->host);
	g_free(run);
}

/*
 * Whether @view's page is on @host (case-insensitive), read at the moment
 * of typing: a caller that checked the address before asking cannot see a
 * page that moved in between -- a redirect, a script, a click it did not
 * make -- and a secret must not follow it there.
 */
static gboolean
view_on_host(GsurfView *view, const gchar *host)
{
	const gchar *uri = gsurf_view_get_uri(view);
	g_autoptr(GUri) parsed = uri != NULL ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
	const gchar *actual = parsed != NULL ? g_uri_get_host(parsed) : NULL;

	return actual != NULL && g_ascii_strcasecmp(actual, host) == 0;
}

/*
 * The field script: the first element matching the selector, scrolled
 * into view, focused, and its contents selected so the typed secret
 * replaces them.  Evaluates to "ok:<keyups>" (the page's keyup count,
 * armed in the same step so nothing can move the focus in between),
 * "ed:<keyups>" when the field is part of the page's own text
 * (contenteditable),
 * "readonly" (not something a person could type into), "unfocused" or
 * null (nothing matches).  It never sets a value.
 */
static gchar *
secret_field_script(const gchar *selector)
{
	g_autoptr(JsonNode) literal = string_node(selector);
	g_autofree gchar *quoted = json_to_string(literal, FALSE);

	return g_strdup_printf(
		"(function(){var e=document.querySelector(%s);if(!e)return null;"
		"var t=e.tagName;var ok=e.isContentEditable||t==='TEXTAREA'||"
		"(t==='INPUT'&&!/^(button|checkbox|color|file|hidden|image|radio|range|reset|submit)$/i"
		".test(e.type||''));"
		"if(!ok||e.disabled||e.readOnly)return 'readonly';"
		"if(e.scrollIntoView)e.scrollIntoView({block:'center',inline:'center'});"
		"e.focus({preventScroll:true});"
		"try{if(e.select)e.select();else{var r=document.createRange();"
		"r.selectNodeContents(e);var s=getSelection();s.removeAllRanges();s.addRange(r);}}"
		"catch(x){}"
		"if(document.activeElement!==e)return 'unfocused';"
		"return (e.isContentEditable&&t!=='TEXTAREA'&&t!=='INPUT'?'ed:':'ok:')+%s;})()",
		quoted, TYPED_ARM_SCRIPT);
}

static JsonNode *
secret_reply(void)
{
	g_autoptr(JsonBuilder) b = json_builder_new();

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "done");
	json_builder_add_boolean_value(b, TRUE);
	json_builder_set_member_name(b, "secret_hold");
	json_builder_add_boolean_value(b, TRUE);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

static void
secret_located(GObject *source, GAsyncResult *result, gpointer user_data)
{
	SecretRun *run = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *state = NULL;

	(void)source;
	state = gsurf_view_run_javascript_finish(run->view, result, &error);

	/* 1. The field: found, typeable, focused. */
	if (state == NULL) {
		gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_FAILED,
			"javascript failed: %s", error != NULL ? error->message : "no result");
		goto out;
	}
	if (!g_str_has_prefix(state, "ok:") && !g_str_has_prefix(state, "ed:")) {
		gsurf_control_invocation_return_error(run->inv,
			g_strcmp0(state, "readonly") == 0 || g_strcmp0(state, "unfocused") == 0
				? GSURF_CONTROL_ERROR_FAILED : GSURF_CONTROL_ERROR_NOT_FOUND,
			g_strcmp0(state, "readonly") == 0
				? "'%s' is not a field a secret can be typed into"
				: g_strcmp0(state, "unfocused") == 0
					? "'%s' would not take the focus"
					: "nothing on the page matches '%s'",
			run->selector);
		goto out;
	}

	/* 2. Still on the host the caller checked, now that the field is found. */
	if (run->host != NULL && !view_on_host(run->view, run->host)) {
		gsurf_control_invocation_return_error(run->inv,
			GSURF_CONTROL_ERROR_PERMISSION_DENIED,
			"the page is no longer on %s; nothing was typed", run->host);
		goto out;
	}

	/* 3. The secret, typed over the selection as key input; then Enter
	 *    when asked to submit.  The hold is already on; in contenteditable
	 *    the secret becomes text of the page, so page.text is held too. */
	if (g_str_has_prefix(state, "ed:"))
		gsurf_view_set_secret_hold_text(run->view);
	if (!gsurf_view_send_text(run->view, run->text, &error) ||
	    (run->submit &&
	     !gsurf_view_send_key(run->view, gsurf_view_keyval_from_name("Enter"), 0, &error))) {
		gsurf_control_invocation_return_error(run->inv, GSURF_CONTROL_ERROR_FAILED,
			"typing the secret failed: %s", error->message);
		goto out;
	}
	/* 4. Only once the page has the keys: the caller's next command
	 *    must not overtake the secret's tail (see reply_when_typed()). */
	reply_when_typed(run->inv, run->view, NULL, secret_reply(), typed_baseline(state + 3),
		(guint)g_utf8_strlen(run->text, -1) + (run->submit ? 1 : 0));
out:
	secret_run_free(run);
}

/* TRUE when @text has a control character (a newline would press Enter). */
static gboolean
has_control_char(const gchar *text)
{
	const gchar *p;

	for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
		if (g_unichar_iscntrl(g_utf8_get_char(p)))
			return TRUE;
	}
	return FALSE;
}

static void
m_page_fill_secret(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *selector = NULL;
	const gchar *text = NULL;
	const gchar *host = NULL;
	gboolean submit = FALSE;
	g_autofree gchar *script = NULL;
	SecretRun *run;

	/* A discarded tab first gets its page back (since 0.10.0). */
	if (wake_then(server, inv, data, m_page_fill_secret))
		return;

	(void)data;
	/* 1. Arguments; no message below ever quotes 'text'. */
	if (!arg_string(params, "selector", &selector, &error) ||
	    !arg_string(params, "text", &text, &error) ||
	    !arg_bool(params, "submit", &submit, &error) ||
	    !arg_string(params, "host", &host, &error) ||
	    kiosk_refuses("driving the page", &error)) {
		fail(inv, error);
		return;
	}
	if (selector == NULL || *selector == '\0') {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "missing 'selector' (the field)");
		return;
	}
	if (text == NULL || *text == '\0' || !g_utf8_validate(text, -1, NULL) ||
	    has_control_char(text)) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'text' must be non-empty UTF-8 without control characters "
			"(use 'submit' to press Enter)");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}

	/* 2. The hold goes on before a single key is sent: a fill that fails
	 *    half-way may have left part of the secret in the page. */
	gsurf_view_set_secret_hold(view);

	/* 3. Focus and select the field, then type (secret_located()). */
	run = g_new0(SecretRun, 1);
	run->inv = g_object_ref(inv);
	run->view = g_object_ref(view);
	run->text = g_strdup(text);
	run->selector = g_strdup(selector);
	run->host = host != NULL && *host != '\0' ? g_strdup(host) : NULL;
	run->submit = submit;
	script = secret_field_script(selector);
	gsurf_view_run_javascript_async(view, script, NULL, secret_located, run);
}

static void
m_page_secret_hold(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	gboolean hold = FALSE;
	g_autoptr(JsonBuilder) b = NULL;

	(void)data;
	if (!arg_bool(params, "hold", &hold, &error)) {
		fail(inv, error);
		return;
	}
	/* Only navigating away clears a hold: there is no 'hold: false'. */
	if (arg_has(params, "hold") && !hold) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_PERMISSION_DENIED,
			"a secret hold cannot be lifted; it ends when the view navigates away");
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}
	if (hold)
		gsurf_view_set_secret_hold(view);

	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "view");
	json_builder_add_int_value(b, (gint64)gsurf_view_get_id(view));
	json_builder_set_member_name(b, "secret_hold");
	json_builder_add_boolean_value(b, gsurf_view_get_secret_hold(view));
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* page.mute (since 0.9.0): set a view's mute flag ('muted'), or flip it
 * when 'muted' is absent; replies {view, muted, playing_audio}. */
static void
m_page_mute(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	gboolean muted = FALSE;
	g_autoptr(JsonBuilder) b = NULL;

	(void)data;
	/* 1. The arguments: an optional boolean and the target view. */
	if (!arg_bool(params, "muted", &muted, &error)) {
		fail(inv, error);
		return;
	}
	view = target_view(server, params, NULL, &error);
	if (view == NULL) {
		fail(inv, error);
		return;
	}

	/* 2. Set or toggle. */
	if (arg_has(params, "muted"))
		gsurf_view_set_muted(view, muted);
	else
		gsurf_view_toggle_muted(view);

	/* 3. The state now. */
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "view");
	json_builder_add_int_value(b, (gint64)gsurf_view_get_id(view));
	json_builder_set_member_name(b, "muted");
	json_builder_add_boolean_value(b, gsurf_view_get_muted(view));
	json_builder_set_member_name(b, "playing_audio");
	json_builder_add_boolean_value(b, gsurf_view_get_playing_audio(view));
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

/* --- Per-site settings (since 0.11.0, docs/site-settings.org) --- */

/* The default store, or NULL with @error set. */
static GsurfSiteSettings *
site_store(GError **error)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();

	if (store == NULL)
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_UNSUPPORTED,
			"this instance keeps no site settings");
	return store;
}

/* The site a site.* method addresses: 'host' (a host or *.domain), else
 * the site of the target view (view/index, default the active one). */
static gchar *
site_target(GsurfControlServer *server, JsonObject *params, gboolean allow_view,
            GError **error)
{
	const gchar *host = NULL;
	GsurfView *view;
	gchar *site;

	if (!arg_string(params, "host", &host, error))
		return NULL;
	if (host != NULL) {
		site = gsurf_site_settings_normalize_pattern(host);
		if (site == NULL)
			g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"'%s' is not a host or *.domain", host);
		return site;
	}
	if (!allow_view) {
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'host'");
		return NULL;
	}
	view = target_view(server, params, NULL, error);
	if (view == NULL)
		return NULL;
	site = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));
	if (site == NULL)
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"the page has no site (about:, file: and data: pages have none)");
	return site;
}

/* A stored value as JSON: booleans as booleans, zoom as a number, the
 * rest as strings, none as null. */
static void
add_site_value(JsonBuilder *b, const gchar *key, const gchar *value)
{
	if (value == NULL)
		json_builder_add_null_value(b);
	else if (gsurf_site_settings_key_is_boolean(key))
		json_builder_add_boolean_value(b, g_strcmp0(value, "true") == 0);
	else if (g_strcmp0(key, "zoom") == 0)
		json_builder_add_double_value(b, g_ascii_strtod(value, NULL));
	else
		json_builder_add_string_value(b, value);
}

/* {host, saved, settings: {key: {value, source, reload}}} for @site. */
static JsonNode *
site_json(GsurfSiteSettings *store, const gchar *site)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	const gchar *const *keys = gsurf_site_settings_list_keys();
	const gchar *host = g_str_has_prefix(site, "*.") ? site + 2 : site;
	guint i;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "host");
	json_builder_add_string_value(b, site);
	json_builder_set_member_name(b, "saved");
	json_builder_add_boolean_value(b, gsurf_site_settings_get_path(store) != NULL);
	json_builder_set_member_name(b, "settings");
	json_builder_begin_object(b);
	for (i = 0; keys[i] != NULL; i++) {
		GsurfSiteSettingSource source;
		g_autofree gchar *value = gsurf_site_settings_describe(store, host, keys[i], &source);

		json_builder_set_member_name(b, keys[i]);
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "value");
		add_site_value(b, keys[i], value);
		json_builder_set_member_name(b, "source");
		json_builder_add_string_value(b, gsurf_site_setting_source_to_string(source));
		json_builder_set_member_name(b, "reload");
		json_builder_add_boolean_value(b, gsurf_site_settings_key_needs_reload(keys[i]));
		json_builder_end_object(b);
	}
	json_builder_end_object(b);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* site.get {host?, view?}: every setting of a site, effective value and
 * source. */
static void
m_site_get(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfSiteSettings *store = site_store(&error);
	g_autofree gchar *site = NULL;

	(void)data;
	if (store == NULL || (site = site_target(server, params, TRUE, &error)) == NULL) {
		fail(inv, error);
		return;
	}
	gsurf_control_invocation_return_value(inv, site_json(store, site));
}

/* site.set {host?, key, value}: a choice; value null or "default"
 * forgets it. Open tabs of the site follow (reloaded when needed). */
static void
m_site_set(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfSiteSettings *store = site_store(&error);
	g_autofree gchar *site = NULL;
	g_autofree gchar *value = NULL;
	const gchar *key = NULL;
	JsonNode *node;
	JsonNode *reply;
	guint reloaded;

	(void)data;
	/* 1. The arguments: the site, the key, the value as any scalar. */
	if (store == NULL || kiosk_refuses("changing site settings", &error) ||
	    !arg_string(params, "key", &key, &error)) {
		fail(inv, error);
		return;
	}
	if (key == NULL || !gsurf_site_settings_key_is_valid(key)) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'key' must be a site setting (%s)",
			key != NULL ? key : "missing");
		return;
	}
	if (params == NULL || !json_object_has_member(params, "value")) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'value' (null or \"default\" forgets the choice)");
		return;
	}
	site = site_target(server, params, TRUE, &error);
	if (site == NULL) {
		fail(inv, error);
		return;
	}
	node = json_object_get_member(params, "value");
	if (node != NULL && JSON_NODE_HOLDS_VALUE(node)) {
		GType type = json_node_get_value_type(node);

		if (type == G_TYPE_BOOLEAN)
			value = g_strdup(json_node_get_boolean(node) ? "true" : "false");
		else if (type == G_TYPE_INT64)
			value = g_strdup_printf("%" G_GINT64_FORMAT, json_node_get_int(node));
		else if (type == G_TYPE_DOUBLE) {
			gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

			value = g_strdup(g_ascii_dtostr(buf, sizeof buf, json_node_get_double(node)));
		} else if (type == G_TYPE_STRING && g_strcmp0(json_node_get_string(node), "default") != 0)
			value = g_strdup(json_node_get_string(node));
	} else if (node != NULL && !JSON_NODE_HOLDS_NULL(node)) {
		gsurf_control_invocation_return_error_literal(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'value' must be a string, a number, a boolean or null");
		return;
	}

	/* 2. Set it; a refusal is the caller's, a file error is reported
	 *    but the choice holds for this run. */
	if (!gsurf_site_settings_set(store, site, key, value, &error)) {
		gboolean unsupported = g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
		gboolean refused = unsupported ||
			g_error_matches(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);

		/* A bad value is the caller's; zoom without a zoom store
		 * (remember_zoom off) is something this instance cannot do. */
		if (refused) {
			gsurf_control_invocation_return_error_literal(inv,
				unsupported ? GSURF_CONTROL_ERROR_UNSUPPORTED
				            : GSURF_CONTROL_ERROR_INVALID_PARAMS, error->message);
			g_error_free(error);
			return;
		}
		g_warning("gsurf: site settings: %s", error->message);
		g_clear_error(&error);
	}

	/* 3. The open tabs follow; the reply is the site now. */
	reloaded = gsurf_site_settings_apply_live(store, site, key);
	reply = site_json(store, site);
	json_object_set_int_member(json_node_get_object(reply), "reloaded", reloaded);
	gsurf_control_invocation_return_value(inv, reply);
}

/* site.reset {host?}: forget every choice for a site. */
static void
m_site_reset(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfSiteSettings *store = site_store(&error);
	g_autofree gchar *site = NULL;
	JsonNode *reply;
	guint reloaded;

	(void)data;
	if (store == NULL || kiosk_refuses("changing site settings", &error) ||
	    (site = site_target(server, params, TRUE, &error)) == NULL) {
		fail(inv, error);
		return;
	}
	if (!gsurf_site_settings_reset_site(store, site, &error)) {
		g_warning("gsurf: site settings: %s", error->message);
		g_clear_error(&error);
	}
	reloaded = gsurf_site_settings_apply_live(store, site, NULL);
	reply = site_json(store, site);
	json_object_set_int_member(json_node_get_object(reply), "reloaded", reloaded);
	gsurf_control_invocation_return_value(inv, reply);
}

/* site.list: every site with choices of its own and those choices. */
static void
m_site_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	GError *error = NULL;
	GsurfSiteSettings *store = site_store(&error);
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(GPtrArray) sites = NULL;
	guint i;

	(void)server;
	(void)data;
	if (store == NULL) {
		fail(inv, error);
		return;
	}
	sites = gsurf_site_settings_list_sites(store);
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "saved");
	json_builder_add_boolean_value(b, gsurf_site_settings_get_path(store) != NULL);
	json_builder_set_member_name(b, "path");
	if (gsurf_site_settings_get_path(store) != NULL)
		json_builder_add_string_value(b, gsurf_site_settings_get_path(store));
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "sites");
	json_builder_begin_array(b);
	for (i = 0; i < sites->len; i++) {
		const gchar *site = g_ptr_array_index(sites, i);
		g_autoptr(GHashTable) choices = gsurf_site_settings_dup_choices(store, site);
		const gchar *const *keys = gsurf_site_settings_list_keys();
		guint k;

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "host");
		json_builder_add_string_value(b, site);
		json_builder_set_member_name(b, "settings");
		json_builder_begin_object(b);
		for (k = 0; keys[k] != NULL; k++) {
			const gchar *value = g_hash_table_lookup(choices, keys[k]);

			if (value == NULL)
				continue;
			json_builder_set_member_name(b, keys[k]);
			add_site_value(b, keys[k], value);
		}
		json_builder_end_object(b);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);
	gsurf_control_invocation_return_value(inv, json_builder_get_root(b));
}

#define VIEW_DOC "view?: id, index?: int (default: the active view)"
#define FRAME_DOC "frame?: id | string (a frame id from page.frames, or a site: host, " \
	"host:port or *.host; default: the main frame)"

typedef struct {
	const gchar            *name;
	const gchar            *description;
	const gchar            *params;
	GsurfControlMethodFunc  handler;
	gint                    data;
} CoreMethod;

static const CoreMethod core_methods[] = {
	{ "instance.info", "This instance: pid, version, backend, name, socket, kiosk, windows, "
	  "views, active view (id, uri, title), focused_at and now (monotonic microseconds)",
	  "{}", m_instance_info, 0 },
	{ "open", "Open a URI in a new view (a tab; a child of 'parent' in the tab tree) and focus "
	  "it unless 'background'; returns the view. Refused in kiosk mode",
	  "{uri?: string (default: new_view_uri), background?: bool, parent?: id, "
	  "container?: id|\"temporary\"|\"default\"}", m_open, 0 },
	{ "navigate", "Load a URI in a view (search-engine prefixes apply); returns the view. "
	  "Refused in kiosk mode", "{uri: string, " VIEW_DOC "}", m_navigate, 0 },
	{ "back", "Go back in a view's history", "{" VIEW_DOC "}", m_nav, NAV_BACK },
	{ "forward", "Go forward in a view's history", "{" VIEW_DOC "}", m_nav, NAV_FORWARD },
	{ "reload", "Reload a view ('hard' bypasses the cache; 'ignore_cors' loads this one "
	  "document without CORS, which kiosk mode refuses)",
	  "{hard?: bool, ignore_cors?: bool, " VIEW_DOC "}",
	  m_nav, NAV_RELOAD },
	{ "stop", "Stop loading a view", "{" VIEW_DOC "}", m_nav, NAV_STOP },
	{ "views.list", "The views (tabs) of the window in order: index, id, uri, title, active, "
	  "visible, opener_id, parent_id, container, container_name, container_color, "
	  "container_temporary, pane ({window, index} or null)", "{}", m_views_list, 0 },
	{ "views.activate", "Make a view the active (focused) one; returns it",
	  "{view: id | index: int}", m_views_activate, 0 },
	{ "views.close", "Close a view (default: the active one; not the last one)",
	  "{" VIEW_DOC "}",
	  m_views_close, 0 },
	{ "page.uri", "A view's URI", "{" VIEW_DOC "}", m_page_uri, 0 },
	{ "page.title", "A view's page title", "{" VIEW_DOC "}", m_page_title, 0 },
	{ "page.text", "A view's rendered text (document.body.innerText), or one frame's",
	  "{" FRAME_DOC ", " VIEW_DOC "}", m_page_text, 0 },
	{ "page.eval", "Run JavaScript in a view's page, or in one frame of it; returns its last "
	  "value as JSON. 'args' is an object the script sees as `args`. 'await' waits for a "
	  "promise and runs the script as an async function: an expression, or statements with "
	  "`return`. Refused in kiosk mode",
	  "{script: string, await?: bool, args?: {name: value}, " FRAME_DOC ", " VIEW_DOC "}",
	  m_page_eval, 0 },
	{ "page.frames", "A view's frames, cross-origin ones included, in document order with "
	  "the main frame first: id, uri, main, parent, x, y, width, height (the frame's content "
	  "box in the view's CSS pixels), visible. Needs the frames module",
	  "{" VIEW_DOC "}", m_page_frames, 0 },
	{ "lrg.state", "The --lrg=3d scene: arrangement, environment, reading, history, "
	  "panels, pinned tabs (with placements) and camera bookmarks", "{}", m_lrg_state, 0 },
	{ "lrg.arrange", "Set the 3D tab arrangement (carousel, grid, free, single-panel, stack, "
	  "per-window); without one, step to the next", "{arrangement?: string}", m_lrg_mode, 0 },
	{ "lrg.environment", "Set the 3D environment (studio, sky, workshop, cockpit, void); "
	  "without one, step to the next", "{environment?: string}", m_lrg_mode, 1 },
	{ "lrg.reading", "3D reading mode: fly to the active tab and show it pixel-exact "
	  "(no 'enabled': toggle)", "{enabled?: bool}", m_lrg_toggle, 0 },
	{ "lrg.history", "3D history depth: the active tab's back/forward pages as a stack "
	  "(no 'enabled': toggle)", "{enabled?: bool}", m_lrg_toggle, 1 },
	{ "lrg.focus", "Make a view active and fly the 3D camera to it", "{" VIEW_DOC "}",
	  m_lrg_focus, 0 },
	{ "lrg.pin", "Pin a view's 3D panel where it is, or at 'placement' (from lrg.state); "
	  "'enabled': false unpins", "{enabled?: bool, placement?: string, " VIEW_DOC "}",
	  m_lrg_pin, 0 },
	{ "lrg.unpin_all", "Unpin every 3D panel", "{}", m_lrg_unpin_all, 0 },
	{ "lrg.camera", "Move the 3D camera: op = orbit {yaw, pitch degrees} | zoom {factor} | "
	  "reset | overview | save {name} | restore {name}",
	  "{op: string, yaw?: number, pitch?: number, factor?: number, name?: string}",
	  m_lrg_camera, 0 },
	{ "lrg.screenshot", "Write the next 3D frame (scene and chrome, as shown) as a PNG to "
	  "'path'; returns {path, bytes}", "{path: string}", m_lrg_screenshot, 0 },
	{ "page.screenshot", "Write a PNG of a view's visible page to 'path' (relative paths "
	  "resolve against gsurf's launch directory), and/or return it as 'png_base64' with "
	  "'inline': true; returns {path?, bytes, png_base64?}",
	  "{path?: string, inline?: bool, " VIEW_DOC "}", m_page_screenshot, 0 },
	{ "window.screenshot", "Write a PNG of the whole window -- the page and gsurf's chrome around "
	  "it (tabs, address bar, minibuffer, panes) -- to 'path', and/or return it as 'png_base64' "
	  "with 'inline': true; refused while any of its views holds a secret; returns "
	  "{path?, bytes, png_base64?}", "{path?: string, inline?: bool}", m_window_screenshot, 0 },
	{ "page.click", "Click in a view: at the element matching 'selector' (scrolled into "
	  "view first; in 'frame' when given) or at 'x', 'y' (CSS pixels of the view). Native "
	  "input where the backend has it (GTK3: trusted events). Refused in kiosk mode; "
	  "returns {done, x, y} (the view's point)",
	  "{selector?: string, x?: number, y?: number, button?: 1|2|3, modifiers?: [string], "
	  FRAME_DOC ", " VIEW_DOC "}", m_page_click, 0 },
	{ "page.type", "Type 'text' into the focused element, or into the element matching "
	  "'selector' (focused first; in 'frame' when given); a newline is Enter. Refused in "
	  "kiosk mode", "{text: string, selector?: string, clear?: bool (empty the field first), " FRAME_DOC ", " VIEW_DOC "}",
	  m_page_type, 0 },
	{ "page.fill_secret", "Type a secret (a password, a one-time code) into the field "
	  "matching 'selector' as key input, replacing its contents; 'submit' presses Enter "
	  "after. Puts a secret hold on the view first: page.screenshot, page.eval and "
	  "lrg.screenshot are refused until it navigates away. Never echoes 'text'. Refused "
	  "in kiosk mode. With 'host', refused unless the page is still on that host when "
	  "the field is found", "{selector: string, text: string, submit?: bool, "
	  "host?: string, " VIEW_DOC "}",
	  m_page_fill_secret, 0 },
	{ "page.secret_hold", "A view's secret hold: {view, secret_hold}; 'hold': true sets it "
	  "(nothing lifts it but navigating away)", "{hold?: true, " VIEW_DOC "}",
	  m_page_secret_hold, 0 },
	{ "page.mute", "Mute or unmute a view's audio: 'muted' sets it, without it the mute "
	  "flips; returns {view, muted, playing_audio}", "{muted?: bool, " VIEW_DOC "}",
	  m_page_mute, 0 },
	{ "page.key", "Press one key: a name (Enter, Tab, Escape, Backspace, Delete, ArrowUp, "
	  "Home, PageDown, space, ...) or one character, with optional modifiers. Refused in "
	  "kiosk mode", "{key: string, modifiers?: [ctrl|shift|alt|super], " VIEW_DOC "}",
	  m_page_key, 0 },
	{ "actions.list", "Every action name action.run accepts, with 'allowed' (false when kiosk "
	  "mode forbids it)", "{}", m_actions_list, 0 },
	{ "action.run", "Perform an action exactly as its key binding would (zoom-in, tab-next, "
	  "pane-split-right, ...)", "{name: string, " VIEW_DOC "}", m_action_run, 0 },
	{ "keymap.get", "The keymap profiles, the active one, and a profile's bindings "
	  "({keys, state, command, description})", "{profile?: string}", m_keymap_get, 0 },
	{ "keymap.set_profile", "Switch keymap profiles (default, vim, doom, emacs, ...); returns "
	  "keymap.get", "{profile: string}", m_keymap_set_profile, 0 },
	{ "keymap.bind", "Bind a key sequence in a profile (runtime only); 'state' is global, "
	  "normal, leader or localleader; 'site' a host regex for a local leader binding",
	  "{keys: string, command: string, profile?: string, state?: string, site?: string}",
	  m_keymap_bind, 0 },
	{ "keymap.unbind", "Unbind a key sequence in a profile (runtime only)",
	  "{keys: string, profile?: string, state?: string, site?: string}", m_keymap_unbind, 0 },
	{ "keymap.press", "Type keys as from the keyboard of the active window: an open "
	  "minibuffer prompt first, then the active keymap profile (\"C-x b\", \"SPC b b\"); "
	  "returns {result: none|pending|done, consumed, pending}",
	  "{keys: string, typing?: bool (default: whether a field has the focus)}",
	  m_keymap_press, 0 },
	{ "minibuffer.get", "The active window's minibuffer: {state (hidden, echo, message, "
	  "prompt), prompt, input, cursor, list, selected, matches: [{label, detail, color, "
	  "marked}], sequence, entries: [{key, description, prefix}], message}", "{}",
	  m_minibuffer_get, 0 },
	{ "mode.get", "The input mode: {mode, label, passthrough, modal_active}", "{}",
	  m_mode_get, 0 },
	{ "mode.set", "Switch the vim-style input mode (needs the modal module); returns the mode",
	  "{mode: \"normal\"|\"insert\", " VIEW_DOC "}", m_mode_set, 0 },
	{ "tree.get", "The tab tree: 'tree' (roots with 'children' and 'collapsed'), and with wmux "
	  "'grouped' and 'groups' (per wmux window, then the background group)", "{}",
	  m_tree_get, 0 },
	{ "tree.move", "Move a view with its subtree: exactly one of parent (0 = a root at the "
	  "end), before, after (view ids) or index (a window position); returns the view",
	  "{view: id, parent?: id, before?: id, after?: id, index?: int}", m_tree_move, 0 },
	{ "tree.collapse", "Collapse (or with collapsed=false expand) a view's subtree in the tab "
	  "sidebar (needs the tabs module)", "{view?: id, collapsed?: bool (default true)}",
	  m_tree_collapse, 0 },
	{ "containers.list", "The containers: default first, then each defined one (id, name, "
	  "color, temporary, default, n_views, rules, rules_active)", "{}", m_containers_list, 0 },
	{ "containers.reopen", "Reopen a view's page in another container in place; the new view "
	  "(a NEW id) is returned. Refused in kiosk mode",
	  "{container: id|\"temporary\"|\"default\", " VIEW_DOC "}", m_containers_reopen, 0 },
	{ "layout.describe", "The window layout (wmux): loaded, enabled, active, kiosk and what "
	  "the layout says about itself (name, prefix, status, mouse, width, height)", "{}",
	  m_layout_describe, 0 },
	{ "layout.groups", "The wmux windows with their panes (index, name, current, last, "
	  "zoomed, panes)", "{}", m_layout_groups, 0 },
	{ "layout.panes", "One wmux window (default: the current one) with its panes: index, id, "
	  "view, uri, title, active, focused, zoomed, visible, rect, fraction",
	  "{window?: int}", m_layout_panes, 0 },
	{ "layout.command", "Run a wmux (tmux-subset) command line, e.g. \"split-window -h "
	  "https://example.org\"; returns the current wmux window", "{command: string}",
	  m_layout_command, 0 },
	{ "layout.select_group", "Show a wmux window; returns it", "{window: int}",
	  m_layout_select_group, 0 },
	{ "layout.rename_group", "Rename a wmux window (default: the current one; no name = "
	  "automatic naming); returns it", "{window?: int, name?: string}",
	  m_layout_rename_group, 0 },
	{ "layout.show_view_at", "Show a view in a pane (zone center) or split a pane and show it "
	  "on one side (left, right, top, bottom); the pane is 'pane' of the current (or given) "
	  "wmux window, or the one showing view 'target'",
	  "{view: id, pane?: int, window?: int, target?: id, zone?: string}",
	  m_layout_show_view_at, 0 },
	{ "config.get", "A configuration value: a core key (browser.homepage, control.name, ...; "
	  "no key lists them all) or modules[.<name>[.<key>...]] from the YAML",
	  "{key?: string}", m_config_get, 0 },
	{ "modules.list", "The loaded modules: name, description, enabled, active, priority",
	  "{}", m_modules_list, 0 },
	{ "modules.toggle", "Activate or deactivate a loaded module (without 'enabled' it flips); "
	  "returns it. Refused in kiosk mode", "{name: string, enabled?: bool}",
	  m_modules_toggle, 0 },
	{ "site.get", "A site's per-site settings: every key with its effective value, where it "
	  "comes from (default, module, config, site, session) and whether a change needs a "
	  "reload. The site is 'host' (a host or *.domain), else the view's",
	  "{host?: string, " VIEW_DOC "}", m_site_get, 0 },
	{ "site.set", "Set a per-site setting (kept in site-settings.yaml); value null or "
	  "\"default\" forgets the choice. The site's open tabs follow (reloaded when the key "
	  "needs it); returns the site as site.get does, with 'reloaded'. Refused in kiosk mode",
	  "{host?: string, key: string, value: string | number | bool | null, " VIEW_DOC "}",
	  m_site_set, 0 },
	{ "site.reset", "Forget every per-site choice for a site (the config's sites: stays); "
	  "returns the site as site.get does. Refused in kiosk mode",
	  "{host?: string, " VIEW_DOC "}", m_site_reset, 0 },
	{ "site.list", "Every site with per-site choices of its own, and those choices",
	  "{}", m_site_list, 0 },
	{ NULL, NULL, NULL, NULL, 0 }
};

void
gsurf_control_methods_register(GsurfControlServer *server)
{
	guint i;

	for (i = 0; core_methods[i].name != NULL; i++)
		gsurf_control_server_add_method(server, core_methods[i].name,
			core_methods[i].description, core_methods[i].params, core_methods[i].handler,
			GINT_TO_POINTER(core_methods[i].data), NULL);
	gsurf_control_automation_register(server);
}
