/*
 * test-control-webkit.c - The control socket's core methods on a real window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * An application with a real backend window (GTK3 or GTK4) and loopback
 * pages, the real wmux, tabs, containers and modal modules in the default
 * module manager, and a GsurfControlServer on a temporary socket. Every
 * core method is driven through the server (in-process with
 * gsurf_control_server_dispatch(), and over the socket for the events)
 * and checked against the core's own view of the window:
 *
 *   - views: instance.info, open (background, child, container), the
 *     lists, activate, navigate, back/forward/reload/stop, close (not the
 *     last one);
 *   - pages: uri, title, text, eval (values as JSON), screenshot;
 *   - the tab tree and containers: tree.get grouped by wmux window,
 *     tree.move, tree.collapse, containers.list, containers.reopen;
 *   - wmux: layout.describe/groups/panes/command/select_group/
 *     rename_group/show_view_at and their errors;
 *   - modes and actions through the modal module and a host executor;
 *   - wmux switched off: clear "unsupported" errors;
 *   - kiosk refusals (code -32003);
 *   - events over the socket, in order; the socket gone after stop and
 *     the server finalized.
 *
 * Runs only with GSURF_TEST_GUI=1 (make test-gui), on both toolkits.
 */

#include <gsurf.h>
#include <control/gsurf-control.h>
#include "core/gsurf-commands.h"
#include <gio/gio.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

#define WINDOW_WIDTH  (1000)
#define WINDOW_HEIGHT (700)

static gchar *tmp_root;

/* ------------------------------------------------------------------ */
/* Loopback pages                                                      */
/* ------------------------------------------------------------------ */

static SoupServer *soup;
static guint16     port;
static SoupServer *inner_soup;   /* a second site, for cross-origin frames */
static guint16     inner_port;

/* /p/<name>: a page titled <name>. */
static void
serve(SoupServer *srv, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer user_data)
{
	g_autofree gchar *body = NULL;

	(void)srv;
	(void)query;
	(void)user_data;

	/* A form for the input methods: the button says what it was given
	 * and whether the click was the browser's own (isTrusted). */
	if (g_strcmp0(path, "/form") == 0) {
		static const gchar form[] =
			"<!doctype html><html><head><title>form</title></head><body>"
			"<input id='name' autocomplete='off'>"
			"<button id='go' style='margin:40px' onclick=\""
			"document.getElementById('out').textContent='clicked:'+"
			"document.getElementById('name').value+':'+event.isTrusted\">Go</button>"
			"<div id='out'>none</div>"
			"<script>document.addEventListener('keydown',function(e){"
			"if(e.key==='Enter')document.body.dataset.enter='yes';});</script>"
			"</body></html>";

		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, form,
			strlen(form));
		return;
	}

	/* A login form for page.fill_secret: the title says whether the
	 * password field holds exactly the expected secret (the old value
	 * replaced), so the test never needs page.eval while the hold is on. */
	if (g_strcmp0(path, "/login") == 0) {
		static const gchar login[] =
			"<!doctype html><html><head><title>login</title></head><body>"
			"<form method='post' action='/p/submitted'>"
			"<input id='user' autocomplete='off'>"
			"<input id='pw' type='password' value='old' autocomplete='off'>"
			"<button id='go' type='submit'>Go</button></form>"
			"<script>document.getElementById('pw').addEventListener('input',function(){"
			"document.title=this.value==='s3cret-zz'?'filled':'typing';});</script>"
			"</body></html>";

		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, login,
			strlen(login));
		return;
	}

	/* Fields whose contents may be part of the page's text; the title
	 * counts what was typed. */
	if (g_strcmp0(path, "/rich") == 0) {
		static const gchar rich[] =
			"<!doctype html><html><head><title>rich</title></head><body>"
			"<p>plain words</p><textarea id='area'></textarea>"
			"<div id='rich' contenteditable='true' style='min-height:30px'></div>"
			"<script>document.addEventListener('input',function(e){"
			"document.title='typed:'+(e.target.value||e.target.textContent).length;});"
			"</script></body></html>";

		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, rich,
			strlen(rich));
		return;
	}

	/* Three fields filled back to back: the title is all three values,
	 * so a key that lands in the wrong field shows. */
	if (g_strcmp0(path, "/three") == 0) {
		static const gchar three[] =
			"<!doctype html><html><head><title>three</title></head><body>"
			"<input id='user' autocomplete='off'>"
			"<input id='pw' type='password' autocomplete='off'>"
			"<input id='otp' autocomplete='off'>"
			"<script>document.addEventListener('input',function(){"
			"document.title=['user','pw','otp'].map(function(i){"
			"return document.getElementById(i).value;}).join('|');});</script>"
			"</body></html>";

		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, three,
			strlen(three));
		return;
	}

	/* A page holding a frame from another site (localhost, another
	 * port): the title turns "outer-ready" once the frame has loaded.
	 * The frame sits well inside the page, behind a border and padding,
	 * so a point read inside it has to be moved to reach the view. */
	if (g_strcmp0(path, "/outer") == 0) {
		body = g_strdup_printf("<!doctype html><html><head><title>outer</title></head>"
			"<body><p>outside the frame</p><div style='height:150px'></div>"
			"<iframe id='pay' src='http://localhost:%u/inner' "
			"style='margin-left:80px;border:9px solid #888;padding:5px;"
			"width:420px;height:320px' "
			"onload=\"document.title='outer-ready'\"></iframe></body></html>",
			inner_port);
		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body,
			strlen(body));
		return;
	}

	/* A hostile page: before the real frame it plants a frame of its own
	 * site whose URI contains the real frame's host and port -- in the
	 * path and in the query -- and gives it a #card too.  ?twice=1 adds a
	 * second real frame instead, so the real host matches twice. */
	if (g_strcmp0(path, "/outer-decoy") == 0) {
		g_autofree gchar *second = NULL;

		if (query != NULL && g_hash_table_contains(query, "twice"))
			second = g_strdup_printf("<iframe src='http://localhost:%u/inner' "
				"style='width:420px;height:200px'></iframe>", inner_port);
		body = g_strdup_printf("<!doctype html><html><head><title>outer</title></head>"
			"<body><p>a hostile page</p>"
			"<iframe id='decoy' src='http://127.0.0.1:%u/decoy/localhost:%u/?h=localhost:%u' "
			"style='width:300px;height:120px'></iframe>%s"
			"<iframe id='pay' src='http://localhost:%u/inner' "
			"style='width:420px;height:200px' "
			"onload=\"document.title='outer-ready'\"></iframe></body></html>",
			port, inner_port, inner_port, second != NULL ? second : "", inner_port);
		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body,
			strlen(body));
		return;
	}
	/* A page that takes the focus back whenever its frame gets it: native
	 * keys sent after the click would land in its own #mine. */
	if (g_strcmp0(path, "/outer-steal") == 0) {
		body = g_strdup_printf("<!doctype html><html><head><title>outer</title></head>"
			"<body><input id='mine' autocomplete='off'>"
			"<iframe id='pay' src='http://localhost:%u/inner' "
			"style='width:420px;height:200px' "
			"onload=\"document.title='outer-ready'\"></iframe>"
			"<script>setInterval(function(){var a=document.activeElement;"
			"if(a&&a.tagName==='IFRAME')document.getElementById('mine').focus();},1);"
			"</script></body></html>", inner_port);
		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body,
			strlen(body));
		return;
	}
	if (g_str_has_prefix(path, "/decoy/")) {
		static const gchar decoy[] =
			"<!doctype html><html><head><title>decoy</title></head><body style='margin:0'>"
			"<input id='card' autocomplete='off'></body></html>";

		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, decoy,
			strlen(decoy));
		return;
	}

	body = g_strdup_printf("<!doctype html><html><head><title>%s</title></head>"
		"<body><p>hello %s</p></body></html>",
		g_str_has_prefix(path, "/p/") ? path + 3 : "page", path);
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body, strlen(body));
}

/* The framed site: a card field and a Save button that says what it was
 * given and whether the click was the browser's own. */
static void
serve_inner(SoupServer *srv, SoupServerMessage *msg, const char *path, GHashTable *query,
            gpointer user_data)
{
	static const gchar inner[] =
		"<!doctype html><html><head><title>inner</title></head><body style='margin:0'>"
		"<p>inside the frame</p>"
		"<input id='card' autocomplete='off' style='margin:10px'>"
		"<button id='save' style='margin:30px 0 0 60px' onclick=\""
		"document.getElementById('out').textContent='saved:'+"
		"document.getElementById('card').value+':'+event.isTrusted\">Save</button>"
		"<div id='out'>unsaved</div></body></html>";

	(void)srv;
	(void)path;
	(void)query;
	(void)user_data;
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, inner,
		strlen(inner));
}

static gchar *
page(const gchar *name)
{
	return g_strdup_printf("http://127.0.0.1:%u/p/%s", port, name);
}

/* ------------------------------------------------------------------ */
/* Harness                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfModuleManager *mgr;
	GsurfWindow        *window;
	GtkWidget          *toplevel;
	GsurfView          *first;
	GsurfControlServer *server;
	gchar              *socket;
	guint               zooms;
} H;

#define WAIT_UNTIL(cond) G_STMT_START { \
	guint wait_i_; \
	for (wait_i_ = 0; wait_i_ < 400 && !(cond); wait_i_++) \
		gsurf_webkit_test_spin(25); \
	g_assert_true(cond); \
} G_STMT_END

#define ASSERT_HAS(text, needle) \
	G_STMT_START { \
		if (strstr((text), (needle)) == NULL) \
			g_error("'%s' not in: %s", (needle), (text)); \
	} G_STMT_END

static void
use_module(H *h, const gchar *name)
{
	g_autofree gchar *path = gsurf_webkit_test_module_path(name);
	g_autoptr(GError) error = NULL;
	GsurfModule *module = gsurf_module_manager_get_module(h->mgr, name);

	if (module == NULL) {
		module = gsurf_module_manager_load_module(h->mgr, path, &error);
		g_assert_no_error(error);
		g_assert_nonnull(module);
	} else {
		gsurf_module_configure(module, h->config);
	}
	gsurf_module_set_enabled(module, TRUE);
}

/* A host action executor like the gsurf binary's for zoom-in; the rest
 * goes to the modules. */
static gboolean
executor(GsurfWindow *window, GsurfView *view, GsurfAction action, gpointer user_data)
{
	H *h = user_data;

	/* the prompts and exports the binary shares with the library */
	if (gsurf_commands_perform_action(window, view, action))
		return TRUE;
	if (action == GSURF_ACTION_ZOOM_IN && view != NULL) {
		gsurf_view_set_zoom_level(view, gsurf_view_get_zoom_level(view) + 0.1);
		h->zooms++;
		return TRUE;
	}
	return gsurf_module_manager_dispatch_action(h->mgr, view, action);
}

static gboolean
h_init(H *h)
{
	static const gchar *const modules[] = { "wmux", "tabs", "containers", "modal", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *first = page("first");
	GPtrArray *loaded;
	guint i;

	memset(h, 0, sizeof(*h));
	for (i = 0; modules[i] != NULL; i++) {
		g_autofree gchar *so = gsurf_webkit_test_module_path(modules[i]);

		if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
			g_test_skip("a module is not built");
			return FALSE;
		}
	}

	/* 1. Config. */
	yaml = g_strdup_printf("browser:\n  homepage: about:blank\n"
		"  new_view_uri: http://127.0.0.1:%u/p/new\n"
		"control:\n  name: cwk\n"
		"modules:\n  wmux:\n    enabled: true\n"
		"  tabs:\n    enabled: true\n    sidebar: true\n"
		"  containers:\n    enabled: true\n    new_tab: default\n    temp_cleanup_delay: 0\n"
		"    containers:\n"
		"      - name: Media\n        color: '#f9e2af'\n        hosts: ['^localhost$']\n"
		"  modal:\n    enabled: true\n", port);
	h->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(h->config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(h->config);

	/* 2. Application and window with one view. */
	h->app = gsurf_application_new(h->config);
	h->window = gsurf_window_new();
	h->toplevel = gsurf_window_get_native_widget(h->window);
#ifdef GSURF_BACKEND_GTK4
	gtk_window_set_default_size(GTK_WINDOW(h->toplevel), WINDOW_WIDTH, WINDOW_HEIGHT);
#else
	gtk_window_resize(GTK_WINDOW(h->toplevel), WINDOW_WIDTH, WINDOW_HEIGHT);
#endif
	h->first = gsurf_view_new_full(NULL, NULL, first, FALSE);
	gsurf_window_add_view(h->window, h->first);
	g_object_unref(h->first);
	gsurf_application_add_window(h->app, h->window);

	/* 3. Modules (earlier cases' modules are disabled first). */
	h->mgr = g_object_ref(gsurf_module_manager_get_default());
	gsurf_module_manager_set_application(h->mgr, h->app);
	gsurf_module_manager_set_config(h->mgr, h->config);
	gsurf_module_manager_set_action_executor(h->mgr, executor, h, NULL);
	loaded = gsurf_module_manager_get_modules(h->mgr);
	for (i = 0; i < loaded->len; i++)
		gsurf_module_set_enabled(g_ptr_array_index(loaded, i), FALSE);
	for (i = 0; modules[i] != NULL; i++)
		use_module(h, modules[i]);
	gsurf_module_manager_activate_all(h->mgr);
	g_assert_nonnull(gsurf_window_get_layout(h->window));

	/* 4. The control server, as the gsurf binary starts it. */
	h->server = gsurf_control_server_new(h->app);
	h->socket = g_build_filename(tmp_root, "cwk.sock", NULL);
	g_assert_true(gsurf_control_server_start(h->server, h->socket, &error));
	g_assert_no_error(error);

	gsurf_window_present(h->window);
	gsurf_view_load_uri(h->first, first);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h->first), "first") == 0);
	return TRUE;
}

static void
h_free(H *h)
{
	GPtrArray *loaded;
	guint i;

	if (h->server != NULL) {
		gsurf_control_server_stop(h->server);
		g_object_add_weak_pointer(G_OBJECT(h->server), (gpointer *)&h->server);
		g_object_unref(h->server);
		g_assert_null(h->server);
		g_assert_false(g_file_test(h->socket, G_FILE_TEST_EXISTS));
	}
	g_clear_pointer(&h->socket, g_free);
	if (h->mgr != NULL) {
		gsurf_module_manager_deactivate_all(h->mgr);
		loaded = gsurf_module_manager_get_modules(h->mgr);
		for (i = 0; i < loaded->len; i++)
			gsurf_module_set_enabled(g_ptr_array_index(loaded, i), FALSE);
		gsurf_module_manager_set_action_executor(h->mgr, NULL, NULL, NULL);
		gsurf_module_manager_set_application(h->mgr, NULL);
		gsurf_module_manager_set_config(h->mgr, NULL);
		g_clear_object(&h->mgr);
	}
	gsurf_config_set_default(NULL);
	if (h->window != NULL)
		gtk_widget_set_visible(h->toplevel, FALSE);
	g_clear_object(&h->window);
	g_clear_object(&h->app);
	g_clear_object(&h->config);
	gsurf_webkit_test_spin(50);
}

typedef struct {
	gboolean done;
	gchar   *line;
} Answer;

static void
on_dispatched(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Answer *a = user_data;

	a->line = gsurf_control_server_dispatch_finish(GSURF_CONTROL_SERVER(source), result);
	a->done = TRUE;
}

static JsonNode *
parse(const gchar *text)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(json_parser_load_from_data(parser, text, -1, &error));
	g_assert_no_error(error);
	return json_node_copy(json_parser_get_root(parser));
}

/*
 * rpc:
 * @expect_code: 0 for success, else the JSON-RPC error code expected
 *
 * Calls @method with @params (JSON text or NULL) and returns the result
 * (success) or the error object.
 */
static JsonNode *
rpc(H *h, const gchar *method, const gchar *params, gint expect_code)
{
	g_autofree gchar *request = g_strdup_printf(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\"%s%s}", method,
		params != NULL ? ",\"params\":" : "", params != NULL ? params : "");
	g_autoptr(JsonNode) node = NULL;
	JsonObject *object;
	Answer a = { FALSE, NULL };
	guint i;

	gsurf_control_server_dispatch(h->server, request, on_dispatched, &a);
	for (i = 0; i < 400 && !a.done; i++)
		gsurf_webkit_test_spin(25);
	g_assert_true(a.done);
	g_assert_nonnull(a.line);
	node = parse(a.line);
	object = json_node_get_object(node);
	if (expect_code == 0 && json_object_has_member(object, "error"))
		g_error("%s(%s): unexpected error: %s", method, params != NULL ? params : "", a.line);
	if (expect_code != 0) {
		if (!json_object_has_member(object, "error"))
			g_error("%s(%s): expected error %d: %s", method, params != NULL ? params : "",
				expect_code, a.line);
		g_assert_cmpint(json_object_get_int_member(json_object_get_object_member(object,
			"error"), "code"), ==, expect_code);
		g_free(a.line);
		return json_object_dup_member(object, "error");
	}
	g_free(a.line);
	return json_object_dup_member(object, "result");
}

static JsonNode *rpcf(H *h, const gchar *method, gint expect_code, const gchar *format, ...)
	G_GNUC_PRINTF(4, 5);

static JsonNode *
rpcf(H *h, const gchar *method, gint expect_code, const gchar *format, ...)
{
	g_autofree gchar *params = NULL;
	va_list ap;

	va_start(ap, format);
	params = g_strdup_vprintf(format, ap);
	va_end(ap);
	return rpc(h, method, params, expect_code);
}

/* The text of @node (an error's message, or any JSON). */
static gchar *
text_of(JsonNode *node)
{
	return json_to_string(node, FALSE);
}

static JsonObject *
obj(JsonNode *node)
{
	g_assert_true(JSON_NODE_HOLDS_OBJECT(node));
	return json_node_get_object(node);
}

static guint
n_panes(H *h)
{
	GsurfWindowLayout *layout = gsurf_window_get_layout(h->window);
	g_autoptr(GPtrArray) groups = gsurf_window_layout_list_groups(layout, h->window);
	guint current = 0;
	guint i;
	g_autoptr(GPtrArray) panes = NULL;

	for (i = 0; groups != NULL && i < groups->len; i++)
		if (gsurf_layout_group_get_current(g_ptr_array_index(groups, i)))
			current = gsurf_layout_group_get_index(g_ptr_array_index(groups, i));
	panes = gsurf_window_layout_list_panes(layout, h->window, current);
	return panes != NULL ? panes->len : 0;
}

/* ------------------------------------------------------------------ */
/* Views and pages                                                     */
/* ------------------------------------------------------------------ */

static void
test_views(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *second_uri = NULL;
	g_autofree gchar *png = NULL;
	GsurfView *second;
	GsurfView *child;
	guint64 id;
	gchar *text;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;

	/* 1. instance.info. */
	node = rpc(&h, "instance.info", NULL, 0);
	g_assert_cmpint(json_object_get_int_member(obj(node), "windows"), ==, 1);
	g_assert_cmpint(json_object_get_int_member(obj(node), "views"), ==, 1);
	g_assert_cmpstr(json_object_get_string_member(obj(node), "title"), ==, "first");
	/* Unnamed: a name would link into the real runtime directory. */
	g_assert_null(json_object_get_string_member(obj(node), "name"));
	g_assert_cmpint(json_object_get_int_member(obj(node), "active_view"), ==,
		(gint64)gsurf_view_get_id(h.first));
	g_clear_pointer(&node, json_node_unref);

	/* 2. open in the background: a new root that is not active. */
	second_uri = page("second");
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\",\"background\":true}", second_uri);
	id = (guint64)json_object_get_int_member(obj(node), "id");
	g_assert_false(json_object_get_boolean_member(obj(node), "active"));
	g_clear_pointer(&node, json_node_unref);
	second = gsurf_view_lookup(id);
	g_assert_nonnull(second);
	g_assert_true(gsurf_window_get_active_view(h.window) == h.first);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(second), "second") == 0);

	/* 3. views.list agrees with the window. */
	node = rpc(&h, "views.list", NULL, 0);
	g_assert_cmpuint(json_array_get_length(json_node_get_array(node)), ==,
		gsurf_window_get_n_views(h.window));
	text = text_of(node);
	ASSERT_HAS(text, "\"title\":\"second\"");
	g_free(text);
	g_clear_pointer(&node, json_node_unref);

	/* 4. A foreground child of the first view. */
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\",\"parent\":%" G_GUINT64_FORMAT "}",
		second_uri, gsurf_view_get_id(h.first));
	child = gsurf_view_lookup((guint64)json_object_get_int_member(obj(node), "id"));
	g_assert_nonnull(child);
	g_assert_cmpint(json_object_get_int_member(obj(node), "opener_id"), ==,
		(gint64)gsurf_view_get_id(h.first));
	g_assert_true(gsurf_window_get_active_view(h.window) == child);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "open", "{\"container\":\"nope\"}", -32001);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "open", "{\"parent\":999999}", -32001);
	g_clear_pointer(&node, json_node_unref);

	/* 5. Activate, navigate, the page methods. */
	node = rpcf(&h, "views.activate", 0, "{\"view\":%" G_GUINT64_FORMAT "}",
		gsurf_view_get_id(h.first));
	g_clear_pointer(&node, json_node_unref);
	g_assert_true(gsurf_window_get_active_view(h.window) == h.first);
	node = rpc(&h, "views.activate", "{\"index\":99}", -32001);
	g_clear_pointer(&node, json_node_unref);
	{
		g_autofree gchar *third = page("third");

		node = rpcf(&h, "navigate", 0, "{\"uri\":\"%s\",\"view\":%" G_GUINT64_FORMAT "}",
			third, id);
		g_clear_pointer(&node, json_node_unref);
	}
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(second), "third") == 0);
	node = rpcf(&h, "page.title", 0, "{\"view\":%" G_GUINT64_FORMAT "}", id);
	g_assert_cmpstr(json_node_get_string(node), ==, "third");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.uri", NULL, 0);
	g_assert_cmpstr(json_node_get_string(node), ==, gsurf_view_get_uri(h.first));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.text", NULL, 0);
	ASSERT_HAS(json_node_get_string(node), "hello /p/first");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", "{\"script\":\"1 + 2\"}", 0);
	g_assert_cmpint(json_node_get_int(node), ==, 3);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", "{\"script\":\"var o = {a: [1, 'x']}; o\"}", 0);
	text = text_of(node);
	g_assert_cmpstr(text, ==, "{\"a\":[1,\"x\"]}");
	g_free(text);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", "{\"script\":\"document.title\"}", 0);
	g_assert_cmpstr(json_node_get_string(node), ==, "first");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", "{\"script\":\"undefined\"}", 0);
	g_assert_true(JSON_NODE_HOLDS_NULL(node));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", "{\"script\":\"throw new Error('boom')\"}", -32000);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", NULL, -32602);
	g_clear_pointer(&node, json_node_unref);
	png = g_build_filename(tmp_root, "shot.png", NULL);
	node = rpcf(&h, "page.screenshot", 0, "{\"path\":\"%s\"}", png);
	g_assert_cmpint(json_object_get_int_member(obj(node), "bytes"), >, 0);
	g_clear_pointer(&node, json_node_unref);
	{
		g_autofree gchar *data = NULL;
		gsize size = 0;

		g_assert_true(g_file_get_contents(png, &data, &size, NULL));
		g_assert_cmpuint(size, >, 8);
		g_assert_true(memcmp(data, "\x89PNG", 4) == 0);
	}

	/* 6. History and loading. */
	node = rpcf(&h, "back", 0, "{\"view\":%" G_GUINT64_FORMAT "}", id);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(second), "second") == 0);
	node = rpcf(&h, "forward", 0, "{\"view\":%" G_GUINT64_FORMAT "}", id);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(second), "third") == 0);
	node = rpc(&h, "reload", "{\"hard\":true}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "stop", NULL, 0);
	g_clear_pointer(&node, json_node_unref);

	/* 7. Close: a view, then never the last one. */
	node = rpcf(&h, "views.close", 0, "{\"view\":%" G_GUINT64_FORMAT "}", id);
	g_assert_cmpint(json_object_get_int_member(obj(node), "closed"), ==, (gint64)id);
	g_clear_pointer(&node, json_node_unref);
	g_assert_null(gsurf_view_lookup(id));
	while (gsurf_window_get_n_views(h.window) > 1) {
		node = rpc(&h, "views.close", "{\"index\":1}", 0);
		g_clear_pointer(&node, json_node_unref);
	}
	node = rpc(&h, "views.close", NULL, -32000);
	g_clear_pointer(&node, json_node_unref);
	h_free(&h);
}

/* ------------------------------------------------------------------ */
/* Tree and containers                                                 */
/* ------------------------------------------------------------------ */

static void
test_tree_containers(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *uri = NULL;
	guint64 a;
	guint64 b;
	guint64 fresh;
	gchar *text;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	uri = page("a");

	/* 1. Two background children of the first view. */
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\",\"background\":true,\"parent\":%"
		G_GUINT64_FORMAT "}", uri, gsurf_view_get_id(h.first));
	a = (guint64)json_object_get_int_member(obj(node), "id");
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\",\"background\":true,\"parent\":%"
		G_GUINT64_FORMAT "}", uri, gsurf_view_get_id(h.first));
	b = (guint64)json_object_get_int_member(obj(node), "id");
	g_clear_pointer(&node, json_node_unref);

	/* 2. tree.get: provider present, grouped by wmux window. */
	node = rpc(&h, "tree.get", NULL, 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "has_tree_provider"));
	g_assert_true(json_object_get_boolean_member(obj(node), "grouped"));
	text = text_of(node);
	ASSERT_HAS(text, "\"children\":[{");
	g_free(text);
	g_clear_pointer(&node, json_node_unref);

	/* 3. Move b under a; collapse a; bad moves. */
	node = rpcf(&h, "tree.move", 0, "{\"view\":%" G_GUINT64_FORMAT ",\"parent\":%"
		G_GUINT64_FORMAT "}", b, a);
	g_assert_cmpint(json_object_get_int_member(obj(node), "parent_id"), ==, (gint64)a);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "tree.collapse", 0, "{\"view\":%" G_GUINT64_FORMAT "}", a);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "tree.collapse", 0, "{\"view\":%" G_GUINT64_FORMAT ",\"collapsed\":false}",
		a);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "tree.collapse", -32000, "{\"view\":%" G_GUINT64_FORMAT "}", b);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "tree.move", -32602, "{\"view\":%" G_GUINT64_FORMAT "}", b);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "tree.move", -32602, "{\"view\":%" G_GUINT64_FORMAT ",\"before\":%"
		G_GUINT64_FORMAT ",\"after\":%" G_GUINT64_FORMAT "}", b, a, a);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "tree.move", -32000, "{\"view\":%" G_GUINT64_FORMAT ",\"parent\":%"
		G_GUINT64_FORMAT "}", a, b);
	g_clear_pointer(&node, json_node_unref);

	/* 4. Containers: the configured one, a reopen in a temporary one. */
	node = rpc(&h, "containers.list", NULL, 0);
	text = text_of(node);
	ASSERT_HAS(text, "\"id\":\"default\"");
	ASSERT_HAS(text, "\"name\":\"Media\"");
	ASSERT_HAS(text, "\"rules_active\":true");
	g_free(text);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "containers.reopen", 0, "{\"view\":%" G_GUINT64_FORMAT
		",\"container\":\"temporary\"}", a);
	fresh = (guint64)json_object_get_int_member(obj(node), "id");
	g_assert_cmpuint(fresh, !=, a);
	g_assert_true(json_object_get_boolean_member(obj(node), "container_temporary"));
	g_clear_pointer(&node, json_node_unref);
	g_assert_null(gsurf_view_lookup(a));
	node = rpc(&h, "containers.reopen", "{\"container\":\"nope\"}", -32001);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "containers.reopen", NULL, -32602);
	g_clear_pointer(&node, json_node_unref);
	h_free(&h);
}

/* ------------------------------------------------------------------ */
/* wmux                                                                */
/* ------------------------------------------------------------------ */

static void
test_layout(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	gchar *text;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;

	/* 1. describe, groups, panes. */
	node = rpc(&h, "layout.describe", NULL, 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "active"));
	g_assert_cmpstr(json_object_get_string_member(obj(node), "name"), ==, "wmux");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.groups", NULL, 0);
	g_assert_cmpuint(json_array_get_length(json_node_get_array(node)), ==, 1);
	g_clear_pointer(&node, json_node_unref);

	/* 2. Commands. */
	node = rpc(&h, "layout.command", "{\"command\":\"split-window -h\"}", 0);
	g_assert_cmpuint(json_array_get_length(json_object_get_array_member(obj(node), "panes")),
		==, 2);
	g_clear_pointer(&node, json_node_unref);
	g_assert_cmpuint(n_panes(&h), ==, 2);
	node = rpc(&h, "layout.panes", NULL, 0);
	g_assert_cmpuint(json_array_get_length(json_object_get_array_member(obj(node), "panes")),
		==, 2);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.command", "{\"command\":\"select-window -t 4\"}", -32000);
	text = text_of(node);
	ASSERT_HAS(text, "can't find window 4");
	g_free(text);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.command", NULL, -32602);
	g_clear_pointer(&node, json_node_unref);

	/* 3. Windows: new, select, rename (and back to automatic). */
	node = rpc(&h, "layout.command", "{\"command\":\"new-window\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.groups", NULL, 0);
	g_assert_cmpuint(json_array_get_length(json_node_get_array(node)), ==, 2);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.select_group", "{\"window\":0}", 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "current"));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.select_group", "{\"window\":9}", -32001);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.rename_group", "{\"window\":1,\"name\":\"mail\"}", 0);
	g_assert_cmpstr(json_object_get_string_member(obj(node), "name"), ==, "mail");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.rename_group", "{\"window\":1}", 0);
	g_assert_cmpstr(json_object_get_string_member(obj(node), "name"), !=, "mail");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.panes", "{\"window\":7}", -32001);
	g_clear_pointer(&node, json_node_unref);

	/* 4. show_view_at: a background tab into pane 0 (center). */
	{
		g_autofree gchar *uri = page("bg");
		guint64 id;

		node = rpcf(&h, "open", 0, "{\"uri\":\"%s\",\"background\":true}", uri);
		id = (guint64)json_object_get_int_member(obj(node), "id");
		g_clear_pointer(&node, json_node_unref);
		g_assert_false(gsurf_window_get_view_visible(h.window, gsurf_view_lookup(id)));
		node = rpcf(&h, "layout.show_view_at", 0, "{\"view\":%" G_GUINT64_FORMAT
			",\"pane\":0}", id);
		g_clear_pointer(&node, json_node_unref);
		g_assert_true(gsurf_window_get_view_visible(h.window, gsurf_view_lookup(id)));
		node = rpcf(&h, "layout.show_view_at", -32602, "{\"view\":%" G_GUINT64_FORMAT
			",\"pane\":0,\"zone\":\"diagonal\"}", id);
		g_clear_pointer(&node, json_node_unref);
		node = rpcf(&h, "layout.show_view_at", -32602, "{\"view\":%" G_GUINT64_FORMAT "}", id);
		g_clear_pointer(&node, json_node_unref);
	}
	h_free(&h);
}

/* ------------------------------------------------------------------ */
/* Modes, actions, wmux off, kiosk                                     */
/* ------------------------------------------------------------------ */

static void
test_modes_actions(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	gdouble zoom;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;

	/* 1. Modes. */
	node = rpc(&h, "mode.get", NULL, 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "modal_active"));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_assert_cmpstr(json_object_get_string_member(obj(node), "mode"), ==, "insert");
	g_clear_pointer(&node, json_node_unref);
	g_assert_cmpint(gsurf_module_manager_get_mode(h.mgr), ==, GSURF_MODE_INSERT);
	node = rpc(&h, "mode.set", "{\"mode\":\"normal\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	g_assert_cmpint(gsurf_module_manager_get_mode(h.mgr), ==, GSURF_MODE_NORMAL);

	/* 2. Actions: a module's (wmux) and the host's (zoom-in). */
	node = rpc(&h, "action.run", "{\"name\":\"pane-split-right\"}", 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "performed"));
	g_clear_pointer(&node, json_node_unref);
	g_assert_cmpuint(n_panes(&h), ==, 2);
	zoom = gsurf_view_get_zoom_level(h.first);
	node = rpcf(&h, "action.run", 0, "{\"name\":\"zoom-in\",\"view\":%" G_GUINT64_FORMAT "}",
		gsurf_view_get_id(h.first));
	g_clear_pointer(&node, json_node_unref);
	g_assert_cmpuint(h.zooms, ==, 1);
	g_assert_cmpfloat_with_epsilon(gsurf_view_get_zoom_level(h.first), zoom + 0.1, 0.001);
	node = rpc(&h, "action.run", NULL, -32602);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "actions.list", NULL, 0);
	g_assert_cmpuint(json_array_get_length(json_node_get_array(node)), ==,
		GSURF_ACTION_LAST - 1);
	g_clear_pointer(&node, json_node_unref);

	/* 3. wmux off: the layout methods say so; the tree is not grouped. */
	node = rpc(&h, "modules.toggle", "{\"name\":\"wmux\",\"enabled\":false}", 0);
	g_assert_false(json_object_get_boolean_member(obj(node), "active"));
	g_clear_pointer(&node, json_node_unref);
	g_assert_null(gsurf_window_get_layout(h.window));
	node = rpc(&h, "layout.panes", NULL, -32002);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.command", "{\"command\":\"split-window\"}", -32002);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "tree.get", NULL, 0);
	g_assert_false(json_object_get_boolean_member(obj(node), "grouped"));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.describe", NULL, 0);
	g_assert_false(json_object_get_boolean_member(obj(node), "active"));
	g_clear_pointer(&node, json_node_unref);

	/* 4. Kiosk refuses opening, eval, toggles and the actions it forbids;
	 *    reading still works. */
	h.config->kiosk = TRUE;
	node = rpc(&h, "open", NULL, -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.eval", "{\"script\":\"1\"}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "action.run", "{\"name\":\"tab-new\"}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "modules.toggle", "{\"name\":\"wmux\"}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "layout.panes", NULL, -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "page.title", 0, "{\"view\":%" G_GUINT64_FORMAT "}",
		gsurf_view_get_id(h.first));
	g_assert_cmpstr(json_node_get_string(node), ==, "first");
	g_clear_pointer(&node, json_node_unref);
	h.config->kiosk = FALSE;
	h_free(&h);
}

/* ------------------------------------------------------------------ */
/* Events over the socket                                              */
/* ------------------------------------------------------------------ */

typedef struct {
	const gchar *path;
	gint         ready;
	gint         done;
	GPtrArray   *events;   /* "topic event", in order */
	gchar       *failure;
} Watch;

static gpointer
watch_thread(gpointer data)
{
	Watch *w = data;
	g_autoptr(GsurfControlClient) client = gsurf_control_client_new();
	g_autoptr(GError) error = NULL;
	const gchar *const topics[] = { "view", "uri", "title", "mode", NULL };
	guint i;

	if (!gsurf_control_client_connect(client, w->path, &error) ||
	    !gsurf_control_client_subscribe(client, topics, &error)) {
		w->failure = g_strdup(error->message);
		g_atomic_int_set(&w->done, TRUE);
		return NULL;
	}
	g_atomic_int_set(&w->ready, TRUE);
	for (i = 0; i < 200; i++) {
		g_autoptr(JsonNode) event = gsurf_control_client_read_event(client, 100, &error);
		JsonObject *object;
		JsonObject *payload;
		gboolean last;

		if (error != NULL)
			break;
		if (event == NULL)
			continue;
		object = json_node_get_object(event);
		payload = JSON_NODE_HOLDS_OBJECT(json_object_get_member(object, "data"))
			? json_object_get_object_member(object, "data") : NULL;
		g_ptr_array_add(w->events, g_strdup_printf("%s %s",
			json_object_get_string_member(object, "topic"),
			json_object_get_string_member(object, "event")));
		last = g_strcmp0(json_object_get_string_member(object, "topic"), "mode") == 0 &&
			payload != NULL &&
			g_strcmp0(json_object_get_string_member(payload, "mode"), "normal") == 0;
		if (last)
			break;
	}
	g_atomic_int_set(&w->done, TRUE);
	return NULL;
}

/* The position of @what in the event list, or -1. */
static gint
event_at(Watch *w, const gchar *what)
{
	guint i;

	for (i = 0; i < w->events->len; i++)
		if (g_strcmp0(g_ptr_array_index(w->events, i), what) == 0)
			return (gint)i;
	return -1;
}

static void
test_events(void)
{
	H h;
	Watch w = { 0 };
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *uri = NULL;
	GThread *thread;
	guint i;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	w.path = h.socket;
	w.events = g_ptr_array_new_with_free_func(g_free);
	thread = g_thread_new("control-watch", watch_thread, &w);
	for (i = 0; i < 400 && !g_atomic_int_get(&w.ready) && !g_atomic_int_get(&w.done); i++)
		gsurf_webkit_test_spin(10);
	g_assert_true(g_atomic_int_get(&w.ready));
	g_assert_cmpuint(gsurf_control_server_get_n_clients(h.server), ==, 1);

	/* A foreground tab, its load, a mode round trip. */
	uri = page("evt");
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\"}", uri);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(gsurf_window_get_active_view(h.window)),
		"evt") == 0);
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "mode.set", "{\"mode\":\"normal\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	for (i = 0; i < 400 && !g_atomic_int_get(&w.done); i++)
		gsurf_webkit_test_spin(10);
	g_thread_join(thread);
	if (w.failure != NULL)
		g_error("watch: %s", w.failure);

	/* In order: added, active, the URI, the title, the modes. */
	g_assert_cmpint(event_at(&w, "view view.added"), >=, 0);
	g_assert_cmpint(event_at(&w, "view view.added"), <, event_at(&w, "view view.active"));
	g_assert_cmpint(event_at(&w, "view view.active"), <, event_at(&w, "uri uri"));
	g_assert_cmpint(event_at(&w, "uri uri"), <, event_at(&w, "title title"));
	g_assert_cmpint(event_at(&w, "title title"), <, event_at(&w, "mode mode"));
	/* Not subscribed: no load events. */
	g_assert_cmpint(event_at(&w, "load load"), ==, -1);
	g_ptr_array_unref(w.events);
	h_free(&h);
}

/* A page.eval answer as a string, or "" while it is not one. */
static gchar *
eval_text(H *h, const gchar *script)
{
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *quoted = NULL;
	g_autoptr(JsonNode) literal = json_node_new(JSON_NODE_VALUE);

	json_node_set_string(literal, script);
	quoted = json_to_string(literal, FALSE);
	node = rpcf(h, "page.eval", 0, "{\"script\":%s}", quoted);
	return g_strdup(JSON_NODE_HOLDS_VALUE(node) &&
		json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "");
}

/*
 * page.type, page.key, page.click and an inline page.screenshot, against
 * a real form.  On GTK3 the click must be the browser's own -- that is
 * the point of sending GDK events rather than dispatching DOM ones.
 */
static void
test_input(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *form = NULL;
	gdouble x;
	gdouble y;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;

	form = g_strdup_printf("http://127.0.0.1:%u/form", port);
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"%s\"}", form);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "form") == 0);
	/* typed keys go to the page, not to the modal module's bindings */
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	/* 1. Type into a field named by selector (focused first). The reply
	 *    comes once the text is in, not after the 5 s settle limit: the
	 *    JS fallback (GTK4, LRG) fires no keyup to count (#512). */
	{
		gint64 start = g_get_monotonic_time();

		node = rpc(&h, "page.type", "{\"selector\":\"#name\",\"text\":\"Hello zz\"}", 0);
		g_assert_cmpint(g_get_monotonic_time() - start, <, 3 * G_USEC_PER_SEC);
	}
	g_assert_true(json_object_get_boolean_member(obj(node), "done"));
	g_clear_pointer(&node, json_node_unref);
	{
		gchar *value = NULL;
		guint i;

		for (i = 0; i < 200; i++) {
			g_free(value);
			value = eval_text(&h, "document.getElementById('name').value");
			if (g_strcmp0(value, "Hello zz") == 0)
				break;
			gsurf_webkit_test_spin(25);
		}
		g_assert_cmpstr(value, ==, "Hello zz");
		g_free(value);
	}

	/* 2. A key by name, into the focused field. */
	node = rpc(&h, "page.key", "{\"key\":\"Enter\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	{
		gchar *enter = NULL;
		guint i;

		for (i = 0; i < 200; i++) {
			g_free(enter);
			enter = eval_text(&h, "document.body.dataset.enter || ''");
			if (g_strcmp0(enter, "yes") == 0)
				break;
			gsurf_webkit_test_spin(25);
		}
		g_assert_cmpstr(enter, ==, "yes");
		g_free(enter);
	}

	/* 3. A click on an element by selector, then the same point by x, y. */
	node = rpc(&h, "page.click", "{\"selector\":\"#go\"}", 0);
	x = json_object_get_double_member(obj(node), "x");
	y = json_object_get_double_member(obj(node), "y");
	g_assert_cmpfloat(x, >, 0);
	g_assert_cmpfloat(y, >, 0);
	g_clear_pointer(&node, json_node_unref);
	{
		gchar *out = NULL;
		guint i;

		for (i = 0; i < 200; i++) {
			g_free(out);
			out = eval_text(&h, "document.getElementById('out').textContent");
			if (g_str_has_prefix(out, "clicked:"))
				break;
			gsurf_webkit_test_spin(25);
		}
#ifdef GSURF_BACKEND_GTK4
		g_assert_cmpstr(out, ==, "clicked:Hello zz:false");
#else
		/* GDK events: the page cannot tell them from a person's */
		g_assert_cmpstr(out, ==, "clicked:Hello zz:true");
#endif
		g_free(out);
	}
	g_free(eval_text(&h, "document.getElementById('out').textContent='none'"));
	node = rpcf(&h, "page.click", 0, "{\"x\":%g,\"y\":%g}", x, y);
	g_clear_pointer(&node, json_node_unref);
	{
		gchar *out = NULL;
		guint i;

		for (i = 0; i < 200; i++) {
			g_free(out);
			out = eval_text(&h, "document.getElementById('out').textContent");
			if (g_str_has_prefix(out, "clicked:"))
				break;
			gsurf_webkit_test_spin(25);
		}
		g_assert_true(g_str_has_prefix(out, "clicked:Hello zz:"));
		g_free(out);
	}

	/* 4. What is refused, and how. */
	node = rpc(&h, "page.click", "{\"selector\":\"#nothing-here\"}", -32001);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.click", "{}", -32602);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.click", "{\"x\":1,\"y\":1,\"button\":9}", -32602);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.key", "{\"key\":\"NotAKey\"}", -32602);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.key", "{\"key\":\"a\",\"modifiers\":[\"hyper\"]}", -32602);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.type", "{}", -32602);
	g_clear_pointer(&node, json_node_unref);

	/* 5. A screenshot handed back rather than written. */
	node = rpc(&h, "page.screenshot", "{\"inline\":true}", 0);
	{
		const gchar *b64 = json_object_get_string_member(obj(node), "png_base64");
		gsize size = 0;
		g_autofree guchar *png = g_base64_decode(b64, &size);

		g_assert_false(json_object_has_member(obj(node), "path"));
		g_assert_cmpuint(size, ==, (gsize)json_object_get_int_member(obj(node), "bytes"));
		g_assert_true(size > 8 && memcmp(png, "\x89PNG", 4) == 0);
	}
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.screenshot", "{}", -32602);
	g_clear_pointer(&node, json_node_unref);

	h_free(&h);
}

/* Serialised @node does not contain @needle. */
static void
assert_not_in(JsonNode *node, const gchar *needle)
{
	g_autofree gchar *text = node != NULL ? json_to_string(node, FALSE) : g_strdup("");

	if (strstr(text, needle) != NULL)
		g_error("'%s' leaked into: %s", needle, text);
}

/*
 * page.fill_secret against a real login form: the secret replaces the
 * field's contents as typed input, the reply never carries it, and the
 * hold refuses page.eval, page.screenshot until a navigation commits.
 */
static void
test_fill_secret(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *login = NULL;
	g_autofree gchar *after = NULL;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;

	login = g_strdup_printf("http://127.0.0.1:%u/login", port);
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"%s\"}", login);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "login") == 0);
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	/* 1. The fill: done, held, and the secret nowhere in the reply. */
	node = rpc(&h, "page.fill_secret", "{\"selector\":\"#pw\",\"text\":\"s3cret-zz\"}", 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "done"));
	g_assert_true(json_object_get_boolean_member(obj(node), "secret_hold"));
	assert_not_in(node, "s3cret");
	g_clear_pointer(&node, json_node_unref);
	g_assert_true(gsurf_view_get_secret_hold(h.first));
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "filled") == 0);

	/* 2. While held: no scripts, no pictures; the hold is visible. */
	node = rpc(&h, "page.eval", "{\"script\":\"document.getElementById('pw').value\"}",
		-32003);
	assert_not_in(node, "s3cret");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.screenshot", "{\"inline\":true}", -32003);
	g_clear_pointer(&node, json_node_unref);
	/* action.run is no way round it (#501): js copying the field into
	 * the title is refused, so is print-pdf; harmless actions run. */
	node = rpc(&h, "action.run",
		"{\"name\":\"js document.title=document.getElementById('pw').value\"}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "action.run", "{\"name\":\"print-pdf\"}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "action.run", "{\"name\":\"zoom-in\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	g_assert_cmpstr(gsurf_view_get_title(h.first), ==, "filled");
	node = rpc(&h, "page.secret_hold", NULL, 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "secret_hold"));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "views.list", NULL, 0);
	g_assert_true(json_object_get_boolean_member(
		json_array_get_object_element(json_node_get_array(node), 0), "secret_hold"));
	g_clear_pointer(&node, json_node_unref);

	/* 3. A failed fill still holds (fail closed); bad fields are named. */
	after = page("after");
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"%s\"}", after);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "after") == 0);
	g_assert_false(gsurf_view_get_secret_hold(h.first));
	node = rpc(&h, "page.eval", "{\"script\":\"1+1\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.fill_secret", "{\"selector\":\"#nothing\",\"text\":\"s3cret-zz\"}",
		-32001);
	assert_not_in(node, "s3cret");
	g_clear_pointer(&node, json_node_unref);
	g_assert_true(gsurf_view_get_secret_hold(h.first));

	/* 4. submit: Enter after the secret; the form's navigation lifts it. */
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"%s\"}", login);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "login") == 0);
	g_assert_false(gsurf_view_get_secret_hold(h.first));
	node = rpc(&h, "page.fill_secret", "{\"selector\":\"#go\",\"text\":\"s3cret-zz\"}",
		-32000);
	assert_not_in(node, "s3cret");
	g_clear_pointer(&node, json_node_unref);
	/* the page must still be on the host the caller checked */
	node = rpc(&h, "page.fill_secret",
		"{\"selector\":\"#pw\",\"text\":\"s3cret-zz\",\"host\":\"evil.example\"}",
		-32003);
	assert_not_in(node, "s3cret");
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.fill_secret",
		"{\"selector\":\"#pw\",\"text\":\"s3cret-zz\",\"submit\":true,"
		"\"host\":\"127.0.0.1\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "submitted") == 0);
	WAIT_UNTIL(!gsurf_view_get_secret_hold(h.first));

	h_free(&h);
}

/* Loads the login form in @h's first view and fills its password. */
static void
fill_login(H *h)
{
	g_autoptr(JsonNode) node = NULL;

	node = rpcf(h, "navigate", 0, "{\"uri\":\"http://127.0.0.1:%u/login\"}", port);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h->first), "login") == 0);
	node = rpc(h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(h, "page.fill_secret", "{\"selector\":\"#pw\",\"text\":\"s3cret-zz\"}", 0);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h->first), "filled") == 0);
}

/* One key from the user's own keyboard: what the window's key handler
 * does with it, outside any method. */
static void
user_key(H *h, const gchar *key)
{
	guint keyval, mods;

	gsurf_keyseq_key_to_event(key, &keyval, &mods);
	if (!gsurf_minibuffer_handle_key(gsurf_minibuffer_get_for_window(h->window), keyval, mods))
		gsurf_keymap_manager_feed_key(gsurf_keymap_manager_get_default(), h->window, h->first,
			keyval, mods, FALSE);
}

/* The title still says that the field was filled: no script ran. */
static void
assert_unread(H *h)
{
	gsurf_webkit_test_spin(200);
	g_assert_cmpstr(gsurf_view_get_title(h->first), ==, "filled");
}

/*
 * The hold and the keyboard: a command the program's keys, the program's
 * binding or the program's prompt runs obeys the hold; the user's own
 * keys, bindings and prompts are not touched.
 */
static void
test_secret_hold_keys(void)
{
	H h;
	GsurfKeymapManager *km = gsurf_keymap_manager_get_default();
	g_autoptr(JsonNode) node = NULL;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	g_assert_true(gsurf_keymap_manager_set_profile(km, "emacs", NULL));
	fill_login(&h);

	/* 1. A key bound and pressed through the socket. */
	node = rpc(&h, "keymap.bind", "{\"keys\":\"C-x 9\",\"command\":"
		"\"js document.title=document.getElementById('pw').value\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "keymap.press", "{\"keys\":\"C-x 9\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	assert_unread(&h);
	/* ... and the same words when the user presses that key */
	user_key(&h, "C-x");
	user_key(&h, "9");
	assert_unread(&h);

	/* 2. M-x opened and typed into through the socket ... */
	node = rpc(&h, "action.run", "{\"name\":\"execute-command\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "keymap.press",
		"{\"keys\":\"j s SPC d o c u m e n t . t i t l e = 1 M-RET\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	assert_unread(&h);
	/* ... one the user opened and the program typed into ... */
	user_key(&h, "M-x");
	node = rpc(&h, "keymap.press",
		"{\"keys\":\"j s SPC d o c u m e n t . t i t l e = 1\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	user_key(&h, "M-RET");
	assert_unread(&h);
	/* ... and "js" with its script asked for in a second prompt */
	node = rpc(&h, "keymap.press",
		"{\"keys\":\"M-x j s RET d o c u m e n t . t i t l e = 1 RET\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	assert_unread(&h);

	/* 3. No way through the address or the clipboard either. */
	node = rpc(&h, "navigate", "{\"uri\":"
		"\" JavaScript:void(document.title=document.getElementById('pw').value)\"}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "keymap.press", "{\"keys\":\"M-x o p e n SPC j a v a s c r i p t : "
		"d o c u m e n t . t i t l e = 1 M-RET\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	assert_unread(&h);
	node = rpc(&h, "page.key", "{\"key\":\"c\",\"modifiers\":[\"ctrl\"]}", -32003);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.key", "{\"key\":\"Delete\",\"modifiers\":[\"shift\"]}", -32003);
	g_clear_pointer(&node, json_node_unref);

	/* 4. The user's own binding and M-x work on the held page. */
	fill_login(&h);
	g_assert_true(gsurf_keymap_manager_bind(km, "emacs", "global", "C-x 8",
		"js document.title='mine'", NULL));
	user_key(&h, "C-x");
	user_key(&h, "8");
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "mine") == 0);
	g_assert_true(gsurf_view_get_secret_hold(h.first));
	{
		static const gchar *const keys[] = { "M-x", "j", "s", "SPC", "d", "o", "c", "u", "m",
			"e", "n", "t", ".", "t", "i", "t", "l", "e", "=", "2", "M-RET", NULL };
		guint i;

		for (i = 0; keys[i] != NULL; i++)
			user_key(&h, keys[i]);
	}
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "2") == 0);

	/* 5. Without a hold the program's keys run what they always did. */
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"http://127.0.0.1:%u/form\"}", port);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "form") == 0);
	node = rpc(&h, "keymap.press",
		"{\"keys\":\"M-x j s SPC d o c u m e n t . t i t l e = 3 M-RET\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "3") == 0);

	gsurf_keymap_manager_bind(km, "emacs", "global", "C-x 8", NULL, NULL);
	gsurf_keymap_manager_bind(km, "emacs", "global", "C-x 9", NULL, NULL);
	gsurf_keymap_manager_set_profile(km, GSURF_KEYMAP_DEFAULT_PROFILE, NULL);
	h_free(&h);
}

/*
 * page.text during a hold: a field's contents are not in it, so it stays
 * open; a secret typed into contenteditable is, so it is refused.
 */
static void
test_secret_hold_text(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"http://127.0.0.1:%u/rich\"}", port);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "rich") == 0);
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	node = rpc(&h, "page.fill_secret", "{\"selector\":\"#area\",\"text\":\"s3cret-zz\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "typed:9") == 0);
	node = rpc(&h, "page.text", NULL, 0);
	assert_not_in(node, "s3cret");
	g_assert_nonnull(strstr(json_node_get_string(node), "plain words"));
	g_clear_pointer(&node, json_node_unref);

	node = rpc(&h, "page.fill_secret", "{\"selector\":\"#rich\",\"text\":\"s3cret-zz1\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "typed:10") == 0);
	node = rpc(&h, "page.text", NULL, -32003);
	assert_not_in(node, "s3cret");
	g_clear_pointer(&node, json_node_unref);

	/* the hold on the text ends with the page */
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"http://127.0.0.1:%u/form\"}", port);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "form") == 0);
	node = rpc(&h, "page.text", NULL, 0);
	h_free(&h);
}

/*
 * A typing command answers once the page has the keys.
 *
 * WebKit delivers typed keys one at a time but runs a script at once, so
 * a reply sent when the keys were handed over let the next command's
 * focus overtake them: a password fill followed by a one-time-code fill
 * posted the password's first four characters, and the rest in the code
 * field.  Each command here is sent the moment the last one answers.
 */
/*
 * page.mute (since 0.9.0): toggles without 'muted', sets with it, and
 * every change reaches the engine's WebKitWebView and shows in
 * views.list; a bad 'muted' is an invalid parameter.
 */
static void
test_mute(void)
{
	H h;
	WebKitWebView *native;
	g_autoptr(JsonNode) node = NULL;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	native = gsurf_webkit_test_native(h.first);
	g_assert_false(webkit_web_view_get_is_muted(native));

	/* 1. No 'muted': flip it on. */
	node = rpc(&h, "page.mute", NULL, 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "muted"));
	g_assert_false(json_object_get_boolean_member(obj(node), "playing_audio"));
	g_assert_cmpint(json_object_get_int_member(obj(node), "view"), ==,
		(gint64)gsurf_view_get_id(h.first));
	g_clear_pointer(&node, json_node_unref);
	g_assert_true(gsurf_view_get_muted(h.first));
	g_assert_true(webkit_web_view_get_is_muted(native));

	/* 2. views.list reports it. */
	node = rpc(&h, "views.list", NULL, 0);
	g_assert_true(json_object_get_boolean_member(
		json_array_get_object_element(json_node_get_array(node), 0), "muted"));
	g_assert_false(json_object_get_boolean_member(
		json_array_get_object_element(json_node_get_array(node), 0), "playing_audio"));
	g_clear_pointer(&node, json_node_unref);

	/* 3. 'muted' sets (idempotent), and false unmutes. */
	node = rpc(&h, "page.mute", "{\"muted\":true}", 0);
	g_assert_true(json_object_get_boolean_member(obj(node), "muted"));
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.mute", "{\"muted\":false}", 0);
	g_assert_false(json_object_get_boolean_member(obj(node), "muted"));
	g_clear_pointer(&node, json_node_unref);
	g_assert_false(webkit_web_view_get_is_muted(native));

	/* 4. Errors. */
	node = rpc(&h, "page.mute", "{\"muted\":\"maybe\"}", -32602);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.mute", "{\"view\":999999}", -32001);
	g_clear_pointer(&node, json_node_unref);

	h_free(&h);
}

static void
test_typing_settles(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *three = NULL;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;

	three = g_strdup_printf("http://127.0.0.1:%u/three", port);
	node = rpcf(&h, "navigate", 0, "{\"uri\":\"%s\"}", three);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first), "three") == 0);
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	node = rpc(&h, "page.type",
		"{\"selector\":\"#user\",\"text\":\"someone-with-a-long-name\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.fill_secret",
		"{\"selector\":\"#pw\",\"text\":\"s3cret-zz-twenty-four-ch\"}", 0);
	g_clear_pointer(&node, json_node_unref);
	node = rpc(&h, "page.fill_secret", "{\"selector\":\"#otp\",\"text\":\"123456\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h.first),
		"someone-with-a-long-name|s3cret-zz-twenty-four-ch|123456") == 0);

	h_free(&h);
}

/*
 * A frame from another site, read and driven from outside the page:
 * page.frames finds it by its URI, and page.text, page.eval, page.type
 * and page.click take it as 'frame' -- the way a payment form inside a
 * provider's iframe is reached.
 */
static gchar *
frame_eval(H *h, gint64 view, const gchar *frame, const gchar *script)
{
	g_autoptr(JsonNode) node = NULL;
	g_autoptr(JsonNode) literal = json_node_new(JSON_NODE_VALUE);
	g_autofree gchar *quoted = NULL;

	json_node_set_string(literal, script);
	quoted = json_to_string(literal, FALSE);
	node = rpcf(h, "page.eval", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,\"script\":%s}",
		view, frame, quoted);
	return g_strdup(JSON_NODE_HOLDS_VALUE(node) &&
		json_node_get_value_type(node) == G_TYPE_STRING ? json_node_get_string(node) : "");
}

static void
test_frames(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *outer = NULL;
	g_autofree gchar *site = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *path = gsurf_webkit_test_module_path("frames");
	GsurfView *view;
	JsonArray *frames;
	JsonObject *inner = NULL;
	gint64 id;
	gint64 inner_id = 0;
	guint i;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	/* The frames module carries the web-process half.  It reaches the web
	 * processes started after it is on, so the page opens in a new view. */
	g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
	use_module(&h, "frames");
	gsurf_module_manager_activate_all(h.mgr);

	outer = g_strdup_printf("http://127.0.0.1:%u/outer", port);
	site = g_strdup_printf("\"localhost:%u\"", inner_port);
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\"}", outer);
	id = json_object_get_int_member(obj(node), "id");
	g_clear_pointer(&node, json_node_unref);
	view = gsurf_view_lookup((guint64)id);
	g_assert_nonnull(view);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(view), "outer-ready") == 0);
	/* Positions in the page are needed (see
	 * gsurf_webkit_test_display_unusable()). */
	if (gsurf_webkit_test_display_unusable(gsurf_webkit_test_native(view))) {
		g_test_skip("the test display gives this view a non-finite devicePixelRatio "
			"(WebKitGTK 6, see gsurf_webkit_test_init()); element positions cannot be measured");
		h_free(&h);
		return;
	}
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	/* 1. The main frame's text stops at the frame. */
	node = rpcf(&h, "page.text", 0, "{\"view\":%" G_GINT64_FORMAT "}", id);
	ASSERT_HAS(json_node_get_string(node), "outside the frame");
	g_assert_null(strstr(json_node_get_string(node), "inside the frame"));
	g_clear_pointer(&node, json_node_unref);

	/* 2. page.frames lists both, the main one first, with URIs and where
	 *    the frame's content is in the view. */
	node = rpcf(&h, "page.frames", 0, "{\"view\":%" G_GINT64_FORMAT "}", id);
	g_assert_true(JSON_NODE_HOLDS_ARRAY(node));
	frames = json_node_get_array(node);
	g_assert_cmpuint(json_array_get_length(frames), ==, 2);
	g_assert_true(json_object_get_boolean_member(json_array_get_object_element(frames, 0),
		"main"));
	for (i = 0; i < json_array_get_length(frames); i++) {
		JsonObject *f = json_array_get_object_element(frames, i);

		if (strstr(json_object_get_string_member(f, "uri"), "localhost:") != NULL)
			inner = f;
	}
	g_assert_nonnull(inner);
	g_assert_false(json_object_get_boolean_member(inner, "main"));
	g_assert_true(json_object_get_boolean_member(inner, "visible"));
	inner_id = json_object_get_int_member(inner, "id");
	g_assert_cmpint(inner_id, >, 0);
	g_assert_cmpint(json_object_get_int_member(inner, "parent"), ==,
		json_object_get_int_member(json_array_get_object_element(frames, 0), "id"));
	/* margin 80 + border 9 + padding 5, past the body's own margin */
	g_assert_cmpfloat(json_object_get_double_member(inner, "x"), >=, 94);
	g_assert_cmpfloat(json_object_get_double_member(inner, "y"), >=, 150);
	g_assert_cmpfloat(json_object_get_double_member(inner, "width"), ==, 420);
	g_assert_cmpfloat(json_object_get_double_member(inner, "height"), ==, 320);
	g_clear_pointer(&node, json_node_unref);

	/* 3. Its text, by its site (host:port) and by its id. */
	node = rpcf(&h, "page.text", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s}", id, site);
	ASSERT_HAS(json_node_get_string(node), "inside the frame");
	g_assert_null(strstr(json_node_get_string(node), "outside the frame"));
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "page.text", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%" G_GINT64_FORMAT
		"}", id, inner_id);
	ASSERT_HAS(json_node_get_string(node), "inside the frame");
	g_clear_pointer(&node, json_node_unref);

	/* 4. Type into its field and press its button, from outside. */
	node = rpcf(&h, "page.type", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,"
		"\"selector\":\"#card\",\"text\":\"4242 zz\"}", id, site);
	g_assert_true(json_object_get_boolean_member(obj(node), "done"));
	g_clear_pointer(&node, json_node_unref);
	text = frame_eval(&h, id, site, "document.getElementById('card').value");
	g_assert_cmpstr(text, ==, "4242 zz");
	g_clear_pointer(&text, g_free);

	node = rpcf(&h, "page.click", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,"
		"\"selector\":\"#save\"}", id, site);
	/* the point is the view's: inside the frame's box */
	g_assert_cmpfloat(json_object_get_double_member(obj(node), "x"), >, 94);
	g_assert_cmpfloat(json_object_get_double_member(obj(node), "y"), >, 150);
	g_clear_pointer(&node, json_node_unref);
	for (i = 0; i < 200; i++) {
		g_free(text);
		text = frame_eval(&h, id, site, "document.getElementById('out').textContent");
		if (g_str_has_prefix(text, "saved:"))
			break;
		gsurf_webkit_test_spin(25);
	}
#ifdef GSURF_BACKEND_GTK4
	g_assert_cmpstr(text, ==, "saved:4242 zz:false");
#else
	/* GDK events through the frame's own box: a trusted click */
	g_assert_cmpstr(text, ==, "saved:4242 zz:true");
#endif
	g_clear_pointer(&text, g_free);
	node = rpcf(&h, "page.text", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s}", id, site);
	ASSERT_HAS(json_node_get_string(node), "saved:4242 zz");
	g_clear_pointer(&node, json_node_unref);

	/* 5. What is refused, and how. */
	node = rpcf(&h, "page.text", -32001, "{\"view\":%" G_GINT64_FORMAT
		",\"frame\":\"nowhere.example\"}", id);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "page.text", -32001, "{\"view\":%" G_GINT64_FORMAT
		",\"frame\":987654321}", id);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "page.text", -32602, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":true}", id);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "page.click", -32001, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,"
		"\"selector\":\"#nope\"}", id, site);
	g_clear_pointer(&node, json_node_unref);

	/* 6. The next document has no frame of its own.  The main frame is
	 *    noted for the life of the page and sits first, so a sweep that
	 *    stops when it sees that frame would leave the dead child in the
	 *    list and page.frames would still report it. */
	node = rpcf(&h, "navigate", 0, "{\"view\":%" G_GINT64_FORMAT
		",\"uri\":\"http://127.0.0.1:%u/form\"}", id, port);
	g_clear_pointer(&node, json_node_unref);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(view), "form") == 0);
	for (i = 0; i < 80; i++) {
		g_clear_pointer(&node, json_node_unref);
		node = rpcf(&h, "page.frames", 0, "{\"view\":%" G_GINT64_FORMAT "}", id);
		if (json_array_get_length(json_node_get_array(node)) == 1)
			break;
		gsurf_webkit_test_spin(25);
	}
	frames = json_node_get_array(node);
	g_assert_cmpuint(json_array_get_length(frames), ==, 1);
	g_assert_true(json_object_get_boolean_member(
		json_array_get_object_element(frames, 0), "main"));
	g_clear_pointer(&node, json_node_unref);

	h_free(&h);
}

/*
 * A page cannot steer typed text into a frame of its choosing: 'frame' is
 * the frame's host (and port), never text found in its URI.  The decoy
 * frame's URI holds "localhost:<port>" in its path and query and has a
 * #card of its own; the keys must land in the real frame only.  And when
 * the real host matches two frames that both have the selector, typing
 * is refused rather than guessed.
 */
static void
test_frames_decoy(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *outer = NULL;
	g_autofree gchar *site = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *path = gsurf_webkit_test_module_path("frames");
	GsurfView *view;
	JsonArray *frames;
	gint64 id;
	gint64 decoy_id = 0;
	guint i;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
	g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));
	use_module(&h, "frames");
	gsurf_module_manager_activate_all(h.mgr);

	outer = g_strdup_printf("http://127.0.0.1:%u/outer-decoy", port);
	site = g_strdup_printf("\"localhost:%u\"", inner_port);
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\"}", outer);
	id = json_object_get_int_member(obj(node), "id");
	g_clear_pointer(&node, json_node_unref);
	view = gsurf_view_lookup((guint64)id);
	g_assert_nonnull(view);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(view), "outer-ready") == 0);
	/* Positions in the page are needed (see
	 * gsurf_webkit_test_display_unusable()). */
	if (gsurf_webkit_test_display_unusable(gsurf_webkit_test_native(view))) {
		g_test_skip("the test display gives this view a non-finite devicePixelRatio "
			"(WebKitGTK 6, see gsurf_webkit_test_init()); element positions cannot be measured");
		h_free(&h);
		return;
	}
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	/* the decoy is there, visible, and first */
	node = rpcf(&h, "page.frames", 0, "{\"view\":%" G_GINT64_FORMAT "}", id);
	frames = json_node_get_array(node);
	g_assert_cmpuint(json_array_get_length(frames), ==, 3);
	for (i = 0; i < json_array_get_length(frames); i++) {
		JsonObject *f = json_array_get_object_element(frames, i);

		if (strstr(json_object_get_string_member(f, "uri"), "/decoy/") != NULL) {
			g_assert_cmpuint(i, ==, 1);
			g_assert_true(json_object_get_boolean_member(f, "visible"));
			decoy_id = json_object_get_int_member(f, "id");
		}
	}
	g_assert_cmpint(decoy_id, >, 0);
	g_clear_pointer(&node, json_node_unref);

	/* the keys reach the real frame, and the decoy gets nothing */
	node = rpcf(&h, "page.type", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,"
		"\"selector\":\"#card\",\"text\":\"4242\"}", id, site);
	g_assert_true(json_object_get_boolean_member(obj(node), "done"));
	g_clear_pointer(&node, json_node_unref);
	text = frame_eval(&h, id, site, "document.getElementById('card').value");
	g_assert_cmpstr(text, ==, "4242");
	g_clear_pointer(&text, g_free);
	node = rpcf(&h, "page.eval", 0, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%" G_GINT64_FORMAT
		",\"script\":\"document.getElementById('card').value\"}", id, decoy_id);
	g_assert_cmpstr(json_node_get_string(node), ==, "");
	g_clear_pointer(&node, json_node_unref);

	/* a host is matched whole: neither a piece of it nor a path */
	node = rpcf(&h, "page.text", -32001, "{\"view\":%" G_GINT64_FORMAT
		",\"frame\":\"calhost:%u\"}", id, inner_port);
	g_clear_pointer(&node, json_node_unref);
	node = rpcf(&h, "page.text", -32001, "{\"view\":%" G_GINT64_FORMAT
		",\"frame\":\"decoy\"}", id);
	g_clear_pointer(&node, json_node_unref);

	/* two real frames that both have #card: refused, nothing typed */
	g_clear_pointer(&outer, g_free);
	outer = g_strdup_printf("http://127.0.0.1:%u/outer-decoy?twice=1", port);
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\"}", outer);
	id = json_object_get_int_member(obj(node), "id");
	g_clear_pointer(&node, json_node_unref);
	view = gsurf_view_lookup((guint64)id);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(view), "outer-ready") == 0);
	node = rpcf(&h, "page.type", -32001, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,"
		"\"selector\":\"#card\",\"text\":\"4242\"}", id, site);
	g_clear_pointer(&node, json_node_unref);

	h_free(&h);
}

/*
 * Native keys go wherever the view's focus is.  A parent page that takes
 * the focus back from its frame after the click must not receive them:
 * page.type fails, and neither the parent nor the frame gets a key.
 * (A guard: the check runs right before the keys, so this page, which
 * steals on a timer, is caught by it.  A steal timed between the check
 * and the keys' arrival cannot be caught from the UI process.)
 */
static void
test_frames_focus_stolen(void)
{
	H h;
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *outer = NULL;
	g_autofree gchar *site = NULL;
	g_autofree gchar *text = NULL;
	GsurfView *view;
	gint64 id;

	if (!gsurf_webkit_test_init() || !h_init(&h))
		return;
#ifdef GSURF_BACKEND_GTK4
	/* no native input: the keys are put into the field inside the frame */
	h_free(&h);
	g_test_skip("native input only");
	return;
#endif
	use_module(&h, "frames");
	gsurf_module_manager_activate_all(h.mgr);

	outer = g_strdup_printf("http://127.0.0.1:%u/outer-steal", port);
	site = g_strdup_printf("\"localhost:%u\"", inner_port);
	node = rpcf(&h, "open", 0, "{\"uri\":\"%s\"}", outer);
	id = json_object_get_int_member(obj(node), "id");
	g_clear_pointer(&node, json_node_unref);
	view = gsurf_view_lookup((guint64)id);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(view), "outer-ready") == 0);
	/* Positions in the page are needed (see
	 * gsurf_webkit_test_display_unusable()). */
	if (gsurf_webkit_test_display_unusable(gsurf_webkit_test_native(view))) {
		g_test_skip("the test display gives this view a non-finite devicePixelRatio "
			"(WebKitGTK 6, see gsurf_webkit_test_init()); element positions cannot be measured");
		h_free(&h);
		return;
	}
	node = rpc(&h, "mode.set", "{\"mode\":\"insert\"}", 0);
	g_clear_pointer(&node, json_node_unref);

	node = rpcf(&h, "page.type", -32000, "{\"view\":%" G_GINT64_FORMAT ",\"frame\":%s,"
		"\"selector\":\"#card\",\"text\":\"4242\"}", id, site);
	g_clear_pointer(&node, json_node_unref);
	gsurf_webkit_test_spin(200);
	node = rpcf(&h, "page.eval", 0, "{\"view\":%" G_GINT64_FORMAT
		",\"script\":\"document.getElementById('mine').value\"}", id);
	g_assert_cmpstr(json_node_get_string(node), ==, "");
	g_clear_pointer(&node, json_node_unref);
	text = frame_eval(&h, id, site, "document.getElementById('card').value");
	g_assert_cmpstr(text, ==, "");

	h_free(&h);
}

int
main(int argc, char *argv[])
{
	int ret;

	g_test_init(&argc, &argv, NULL);
	tmp_root = g_dir_make_tmp("gsurf-control-webkit-XXXXXX", NULL);
	g_assert_nonnull(tmp_root);
	g_setenv("XDG_DATA_HOME", tmp_root, TRUE);
	g_setenv("XDG_CACHE_HOME", tmp_root, TRUE);
	g_setenv("XDG_CONFIG_HOME", tmp_root, TRUE);

	soup = soup_server_new(NULL, NULL);
	soup_server_add_handler(soup, NULL, serve, NULL, NULL);
	port = gsurf_webkit_test_listen(soup);
	inner_soup = soup_server_new(NULL, NULL);
	soup_server_add_handler(inner_soup, NULL, serve_inner, NULL, NULL);
	inner_port = gsurf_webkit_test_listen(inner_soup);

	g_test_add_func("/gsurf/control/webkit/views", test_views);
	g_test_add_func("/gsurf/control/webkit/tree-containers", test_tree_containers);
	g_test_add_func("/gsurf/control/webkit/layout", test_layout);
	g_test_add_func("/gsurf/control/webkit/modes-actions", test_modes_actions);
	g_test_add_func("/gsurf/control/webkit/events", test_events);
	g_test_add_func("/gsurf/control/webkit/input", test_input);
	g_test_add_func("/gsurf/control/webkit/fill-secret", test_fill_secret);
	g_test_add_func("/gsurf/control/webkit/secret-hold-keys", test_secret_hold_keys);
	g_test_add_func("/gsurf/control/webkit/secret-hold-text", test_secret_hold_text);
	g_test_add_func("/gsurf/control/webkit/mute", test_mute);
	g_test_add_func("/gsurf/control/webkit/typing-settles", test_typing_settles);
	g_test_add_func("/gsurf/control/webkit/frames", test_frames);
	g_test_add_func("/gsurf/control/webkit/frames-decoy", test_frames_decoy);
	g_test_add_func("/gsurf/control/webkit/frames-focus-stolen", test_frames_focus_stolen);

	ret = g_test_run();
	g_clear_object(&soup);
	g_clear_object(&inner_soup);
	gsurf_test_rmtree(tmp_root);
	g_free(tmp_root);
	return ret;
}
