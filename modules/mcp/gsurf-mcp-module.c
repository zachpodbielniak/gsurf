/*
 * gsurf-mcp-module.c - MCP server for AI assistant control of the browser
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Exposes browser navigation, content, and scripting as MCP tools over a
 * Unix-domain socket (via deps/mcp-glib). Built only when MCP=1. Every
 * tool defaults OFF and is enabled per-tool under modules.mcp.tools.
 *
 * This file holds the module (configuration, server life cycle, tool
 * registration, the in-process entry points) and the page tools; the
 * view / tab tree / container / mode / action tools live in
 * gsurf-mcp-views.c and the wmux tools in gsurf-mcp-wmux.c (see
 * gsurf-mcp-private.h).
 */

#include <gio/gio.h>
#include <gio/gunixsocketaddress.h>
#include <glib/gstdio.h>
#include <gmodule.h>
#include <yaml-glib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "gsurf-mcp-private.h"
#include "modules/include/gsurf-sync-wait.h"

#define GSURF_TYPE_MCP_MODULE (gsurf_mcp_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfMcpModule, gsurf_mcp_module, GSURF, MCP_MODULE, GsurfModule)

struct _GsurfMcpModule
{
	GsurfModule parent_instance;

	gchar *transport;     /* "unix-socket", the only one */
	gchar *socket_name;   /* optional custom name */

	McpUnixSocketServer *unix_server;
	McpServer           *local_server; /* in-process calls (gsurf_mcp_module_call_tool) */

	/* Per-tool enable flags (all default FALSE). */
	GHashTable *tools;    /* gchar* tool-name -> GINT(enabled) */
};

G_DEFINE_FINAL_TYPE(GsurfMcpModule, gsurf_mcp_module, GSURF_TYPE_MODULE)

/* ===== helpers ===== */

static GsurfView *
active_view(void)
{
	return gsurf_module_manager_get_active_view(gsurf_module_manager_get_default());
}

static McpToolResult *
text_result(const gchar *text)
{
	return gsurf_mcp_text(text);
}

static McpToolResult *
error_result(const gchar *text)
{
	return gsurf_mcp_error("%s", text != NULL ? text : "error");
}

typedef struct {
	GsurfSyncWait w;     /* the loop, the view and the bound */
	gchar     *result;
	GError    *error;
	gdouble    frame_x;   /* the frame's origin in the view */
	gdouble    frame_y;
	guint64    frame_id;
	gboolean   typed;
} JsCtx;

static void
js_done(GObject *source, GAsyncResult *res, gpointer data)
{
	JsCtx *c = data;
	c->result = gsurf_view_run_javascript_in_frame_finish(c->w.view, res, &c->frame_x,
		&c->frame_y, &c->frame_id, &c->error);
	gsurf_sync_wait_quit(&c->w);
}

/*
 * Run JS in @frame of @view (NULL: the main frame; @require picks among
 * frames on that site) and return its (string/JSON) value
 * synchronously via a nested main loop; @c (may be NULL) gets where the
 * frame is.  Returns newly-allocated text, or %NULL on error.
 */
static gchar *
run_js_in_frame_sync(GsurfView *view, const gchar *frame, const gchar *require,
                     const gchar *script, JsCtx *out, GError **error)
{
	JsCtx c = { 0 };

	gsurf_sync_wait_begin(&c.w, view);
	gsurf_view_run_javascript_in_frame_async(c.w.view, frame, require, script,
		c.w.cancellable, js_done, &c);
	gsurf_sync_wait_run(&c.w, GSURF_SYNC_WAIT_SECONDS);
	gsurf_sync_wait_end(&c.w);
	if (out != NULL) {
		out->frame_x = c.frame_x;
		out->frame_y = c.frame_y;
		out->frame_id = c.frame_id;
	}

	if (c.error != NULL) {
		g_propagate_error(error, c.error);
		return NULL;
	}
	return c.result;
}

/* Run JS in the main frame; see run_js_in_frame_sync(). */
static gchar *
run_js_sync(GsurfView *view, const gchar *script, GError **error)
{
	return run_js_in_frame_sync(view, NULL, NULL, script, NULL, error);
}

/* What a reader hands out: %GSURF_READ_TEXT is the page's rendered text,
 * without the contents of its form fields. */
typedef enum {
	GSURF_READ_ANY,
	GSURF_READ_TEXT
} GsurfRead;

/*
 * run_js_in_frame_sync() for a tool that hands the page's content to the
 * client: refused while @view holds a secret, asked before the page is
 * and again with its answer, since a secret may be typed meanwhile.
 */
static gchar *
read_page_sync(GsurfView *view, GsurfRead what, const gchar *tool, const gchar *frame,
               const gchar *script, GError **error)
{
	g_autoptr(GsurfView) kept = g_object_ref(view);   /* the wait may close its tab */
	gboolean (*check)(GsurfView *, const gchar *, GError **) = what == GSURF_READ_TEXT
		? gsurf_view_check_secret_hold_text : gsurf_view_check_secret_hold;
	g_autofree gchar *result = NULL;

	if (!check(kept, tool, error))
		return NULL;
	result = run_js_in_frame_sync(kept, frame, NULL, script, NULL, error);
	if (result == NULL || !check(kept, tool, error))
		return NULL;
	return g_steal_pointer(&result);
}

/*
 * The optional 'frame' argument: a frame id (list_frames 'id') or a site
 * (host, host:port or *.host), matched on the frame URI's host, never on
 * text in the URI.  NULL in @out when absent; FALSE with @error_text when
 * it is something else.
 */
static gboolean
frame_arg(JsonObject *args, gchar **out, gchar **error_text)
{
	JsonNode *node = args != NULL && json_object_has_member(args, "frame")
		? json_object_get_member(args, "frame") : NULL;

	*out = NULL;
	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
		return TRUE;
	if (JSON_NODE_HOLDS_VALUE(node)) {
		GType type = json_node_get_value_type(node);

		if (type == G_TYPE_INT64 && json_node_get_int(node) > 0) {
			*out = g_strdup_printf("%" G_GINT64_FORMAT, json_node_get_int(node));
			return TRUE;
		}
		/* A whole number that did not fit in an int64 still names an id.
		 * A fraction does not: truncating it would select a different frame. */
		if (type == G_TYPE_DOUBLE) {
			gdouble n = json_node_get_double(node);

			if (n >= 1 && n < (gdouble)G_MAXINT64 && n == (gdouble)(gint64)n) {
				*out = g_strdup_printf("%" G_GINT64_FORMAT, (gint64)n);
				return TRUE;
			}
		}
		if (type == G_TYPE_STRING && *json_node_get_string(node) != '\0') {
			*out = g_strdup(json_node_get_string(node));
			return TRUE;
		}
	}
	*error_text = g_strdup("'frame' must be a frame id (list_frames gives them) or a site: "
		"host, host:port or *.host");
	return FALSE;
}

/* An error from a frame: the page methods' words say where to look. */
static McpToolResult *
frame_error_result(const GError *error)
{
	g_autofree gchar *text = NULL;

	if (error == NULL)
		return error_result("javascript failed");
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
		/* the extension names page.frames; MCP clients know list_frames */
		g_autoptr(GString) said = g_string_new(error->message);

		g_string_replace(said, "page.frames", "list_frames", 0);
		return error_result(said->str);
	}
	text = g_strdup(error->message);
	return error_result(text);
}

static void
frames_listed(GObject *source, GAsyncResult *res, gpointer data)
{
	JsCtx *c = data;

	c->result = gsurf_view_list_frames_finish(c->w.view, res, &c->error);
	gsurf_sync_wait_quit(&c->w);
}

/* ===== tool handlers ===== */

static McpToolResult *
tool_navigate(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	const gchar *uri = args && json_object_has_member(args, "uri")
		? json_object_get_string_member(args, "uri") : NULL;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (uri == NULL)
		return error_result("missing 'uri'");
	if (!gsurf_remote_check_uri(view, uri, &verr))
		return gsurf_mcp_gerror(verr, NULL);

	gsurf_view_load_uri(view, uri);
	return text_result("ok");
}

static McpToolResult *
tool_get_current_uri(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	return text_result(gsurf_view_get_uri(view));
}

static McpToolResult *
tool_get_title(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	return text_result(gsurf_view_get_title(view));
}

static McpToolResult *
tool_go_back(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	gsurf_view_go_back(view);
	return text_result("ok");
}

static McpToolResult *
tool_go_forward(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	gsurf_view_go_forward(view);
	return text_result("ok");
}

static McpToolResult *
tool_reload(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	gboolean bypass = FALSE;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (!gsurf_mcp_arg_bool(args, "bypass_cache", &bypass, &verr))
		return gsurf_mcp_gerror(verr, NULL);
	gsurf_view_reload(view, bypass);
	return text_result("ok");
}

static McpToolResult *
tool_stop(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	gsurf_view_stop_loading(view);
	return text_result("ok");
}

static McpToolResult *
tool_get_page_text(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;

	g_autofree gchar *frame = NULL;
	g_autofree gchar *why = NULL;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (!frame_arg(args, &frame, &why))
		return error_result(why);
	text = read_page_sync(view, GSURF_READ_TEXT, "get_page_text", frame,
		"document.body ? document.body.innerText : ''", &error);
	if (text == NULL)
		return frame_error_result(error);
	return text_result(text);
}

static McpToolResult *
tool_get_page_html(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *html = NULL;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	html = read_page_sync(view, GSURF_READ_ANY, "get_page_html", NULL,
		"document.documentElement.outerHTML", &error);
	if (html == NULL)
		return error_result(error ? error->message : "javascript failed");
	return text_result(html);
}

static McpToolResult *
tool_get_links(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;
	static const gchar *js =
		"JSON.stringify(Array.from(document.querySelectorAll('a[href]'))"
		".slice(0,500).map(a=>({text:(a.innerText||'').trim().slice(0,200),href:a.href})))";

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	json = read_page_sync(view, GSURF_READ_TEXT, "get_links", NULL, js, &error);
	if (json == NULL)
		return error_result(error ? error->message : "javascript failed");
	return text_result(json);
}

static McpToolResult *
tool_execute_javascript(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	const gchar *code = args && json_object_has_member(args, "code")
		? json_object_get_string_member(args, "code") : NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *result = NULL;
	g_autofree gchar *frame = NULL;
	g_autofree gchar *why = NULL;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (!gsurf_view_check_secret_hold(view, "execute_javascript", &verr))
		return error_result(verr->message);
	if (code == NULL)
		return error_result("missing 'code'");
	if (!frame_arg(args, &frame, &why))
		return error_result(why);
	result = read_page_sync(view, GSURF_READ_ANY, "execute_javascript", frame, code, &error);
	if (result == NULL && error != NULL)
		return frame != NULL ? frame_error_result(error) : error_result(error->message);
	return text_result(result ? result : "null");
}

static McpToolResult *
tool_list_frames(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	JsCtx c = { 0 };

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	gsurf_sync_wait_begin(&c.w, view);
	gsurf_view_list_frames_async(c.w.view, c.w.cancellable, frames_listed, &c);
	gsurf_sync_wait_run(&c.w, GSURF_SYNC_WAIT_SECONDS);
	gsurf_sync_wait_end(&c.w);
	if (c.result == NULL) {
		g_autoptr(GError) error = c.error;

		return error_result(error != NULL ? error->message : "no frame list");
	}
	{
		McpToolResult *result = text_result(c.result);

		g_free(c.result);
		return result;
	}
}

static McpToolResult *
tool_scroll(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	const gchar *dir = args && json_object_has_member(args, "direction")
		? json_object_get_string_member(args, "direction") : "down";
	const gchar *js;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");

	if (g_strcmp0(dir, "up") == 0)        js = "window.scrollBy(0,-window.innerHeight*0.9)";
	else if (g_strcmp0(dir, "top") == 0)  js = "window.scrollTo(0,0)";
	else if (g_strcmp0(dir, "bottom") == 0) js = "window.scrollTo(0,document.body.scrollHeight)";
	else                                  js = "window.scrollBy(0,window.innerHeight*0.9)";

	gsurf_view_run_javascript_async(view, js, NULL, NULL, NULL);
	return text_result("ok");
}

/* ----- find / interaction ----- */

static McpToolResult *
tool_find_text(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	const gchar *text = args && json_object_has_member(args, "text")
		? json_object_get_string_member(args, "text") : NULL;
	gboolean backward = FALSE;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (!gsurf_mcp_arg_bool(args, "backward", &backward, &verr))
		return gsurf_mcp_gerror(verr, NULL);
	if (text == NULL)
		return error_result("missing 'text'");
	gsurf_view_find(view, text, FALSE, !backward);
	return text_result("ok");
}

static McpToolResult *
tool_click_link(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfWindow *window = gsurf_mcp_window(&verr);
	/* 'index' is the link's index here, never a tab position: only
	 * 'view' picks the tab */
	GsurfView *view = window != NULL
		? gsurf_mcp_resolve_view(window, args, "view", NULL, TRUE, &verr) : NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *js = NULL;
	g_autofree gchar *result = NULL;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");

	if (args && json_object_has_member(args, "selector")) {
		const gchar *sel = gsurf_mcp_arg_string(args, "selector");
		g_autoptr(JsonNode) node = json_node_new(JSON_NODE_VALUE);
		g_autofree gchar *literal = NULL;

		/* a JSON string is a JavaScript one, whatever it holds */
		json_node_set_string(node, sel != NULL ? sel : "");
		literal = json_to_string(node, FALSE);
		js = g_strdup_printf(
			"(function(){var e=document.querySelector(%s);"
			"if(e){e.click();return e.href||'clicked';}return null;})()", literal);
	} else {
		gint64 idx = (args && json_object_has_member(args, "index"))
			? json_object_get_int_member(args, "index") : 0;
		js = g_strdup_printf(
			"(function(){var a=document.querySelectorAll('a[href]');"
			"if(a[%" G_GINT64_FORMAT "]){a[%" G_GINT64_FORMAT "].click();"
			"return a[%" G_GINT64_FORMAT "].href;}return null;})()",
			idx, idx, idx);
	}

	result = run_js_sync(view, js, &error);
	if (result == NULL)
		return error_result(error ? error->message : "no matching link");
	return text_result(result);
}

/* ----- input: click, type_text, press_key ----- */

/*
 * Where the element matching @selector is: scrolled into view, focused,
 * and its centre as view coordinates -- gsurf_view_locate_script(), the
 * same reading the control socket's page.click uses.  In @frame (NULL:
 * the main frame) the point is moved to the view's, and @where (may be
 * NULL) gets the frame: its origin and id.  FALSE with @error_text when
 * nothing matches.
 */
static gboolean
locate(GsurfView *view, const gchar *frame, const gchar *selector, gdouble *x, gdouble *y,
       JsCtx *where_frame, gchar **error_text)
{
	g_autofree gchar *script = gsurf_view_locate_script(selector);
	g_autoptr(GError) error = NULL;
	JsCtx at = { 0 };
	g_autofree gchar *where = run_js_in_frame_sync(view, frame, selector, script, &at, &error);

	if (where == NULL) {
		if (error != NULL && g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND)) {
			g_autoptr(GString) said = g_string_new(error->message);

			g_string_replace(said, "page.frames", "list_frames", 0);
			*error_text = g_string_free(g_steal_pointer(&said), FALSE);
		} else {
			*error_text = g_strdup(error != NULL ? error->message : "javascript failed");
		}
		return FALSE;
	}
	switch (gsurf_view_parse_located(where, x, y)) {
	case GSURF_VIEW_LOCATED_POINT:
		break;
	case GSURF_VIEW_LOCATED_NO_POSITION:
		*error_text = g_strdup_printf("'%s' matches, but it has no position on the page "
			"(not laid out)", selector);
		return FALSE;
	case GSURF_VIEW_LOCATED_NOTHING:
	default:
		*error_text = frame != NULL
			? g_strdup_printf("nothing in frame '%s' matches '%s'", frame, selector)
			: g_strdup_printf("nothing on the page matches '%s'", selector);
		return FALSE;
	}
	*x += at.frame_x;
	*y += at.frame_y;
	if (where_frame != NULL)
		*where_frame = at;
	return TRUE;
}

static void
typed_in_frame(GObject *source, GAsyncResult *res, gpointer data)
{
	JsCtx *c = data;

	c->typed = gsurf_view_type_in_frame_finish(c->w.view, res, &c->error);
	gsurf_sync_wait_quit(&c->w);
}

static McpToolResult *
tool_click(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *target = gsurf_mcp_target_view(args, &verr);
	/* kept past the waits, whose loop may close its tab */
	g_autoptr(GsurfView) view = target != NULL ? g_object_ref(target) : NULL;
	const gchar *selector = args && json_object_has_member(args, "selector")
		? json_object_get_string_member(args, "selector") : NULL;
	gint64 button = args && json_object_has_member(args, "button")
		? json_object_get_int_member(args, "button") : 1;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *why = NULL;
	g_autofree gchar *said = NULL;
	g_autofree gchar *frame = NULL;
	JsCtx at = { 0 };
	gdouble x = -1;
	gdouble y = -1;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (!frame_arg(args, &frame, &why))
		return error_result(why);
	if (frame != NULL && (selector == NULL || *selector == '\0'))
		return error_result("with 'frame', give a 'selector' (x and y are the view's; "
			"list_frames says where each frame is)");

	if (selector != NULL && *selector != '\0') {
		if (!locate(view, frame, selector, &x, &y, &at, &why))
			return error_result(why);
	} else if (args && json_object_has_member(args, "x") &&
	           json_object_has_member(args, "y")) {
		x = json_object_get_double_member(args, "x");
		y = json_object_get_double_member(args, "y");
	} else {
		return error_result("give a 'selector', or 'x' and 'y'");
	}

	if (frame != NULL && at.frame_id != 0) {
		g_free(frame);
		frame = g_strdup_printf("%" G_GUINT64_FORMAT, at.frame_id);
	}
	if (!gsurf_view_send_click_in_frame(view, frame, x, y, at.frame_x, at.frame_y,
	                                    (guint)CLAMP(button, 1, 3), 0, &error))
		return error_result(error->message);
	said = g_strdup_printf("clicked at %.0f, %.0f", x, y);
	return text_result(said);
}

static McpToolResult *
tool_type_text(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *target = gsurf_mcp_target_view(args, &verr);
	/* kept past the waits, whose loop may close its tab */
	g_autoptr(GsurfView) view = target != NULL ? g_object_ref(target) : NULL;
	const gchar *text = args && json_object_has_member(args, "text")
		? json_object_get_string_member(args, "text") : NULL;
	const gchar *selector = args && json_object_has_member(args, "selector")
		? json_object_get_string_member(args, "selector") : NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *why = NULL;
	g_autofree gchar *frame = NULL;
	JsCtx at = { 0 };
	gdouble x;
	gdouble y;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (text == NULL)
		return error_result("missing 'text'");
	if (!frame_arg(args, &frame, &why))
		return error_result(why);
	/* locating focuses the element, which is where the text goes */
	if (selector != NULL && *selector != '\0' &&
	    !locate(view, frame, selector, &x, &y, &at, &why))
		return error_result(why);
	/* in a frame the field is clicked into first: a script cannot move the
	 * focus there (gsurf_view_type_in_frame_async()) */
	if (frame != NULL && selector != NULL && *selector != '\0') {
		g_autofree gchar *id = g_strdup_printf("%" G_GUINT64_FORMAT, at.frame_id);

		gsurf_sync_wait_begin(&at.w, view);
		gsurf_view_type_in_frame_async(at.w.view, at.frame_id != 0 ? id : frame, selector, x, y,
			at.frame_x, at.frame_y, text, at.w.cancellable, typed_in_frame, &at);
		gsurf_sync_wait_run(&at.w, GSURF_SYNC_WAIT_SECONDS);
		gsurf_sync_wait_end(&at.w);
		if (!at.typed) {
			g_autoptr(GError) failed = at.error;

			return error_result(failed != NULL ? failed->message : "typing failed");
		}
		return text_result("typed");
	}
	if (!gsurf_view_send_text(view, text, &error))
		return error_result(error->message);
	return text_result("typed");
}

static McpToolResult *
tool_press_key(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	const gchar *key = args && json_object_has_member(args, "key")
		? json_object_get_string_member(args, "key") : NULL;
	const gchar *mods_text = args && json_object_has_member(args, "modifiers")
		? json_object_get_string_member(args, "modifiers") : NULL;
	g_autoptr(GError) error = NULL;
	guint keyval = gsurf_view_keyval_from_name(key);
	guint mods = 0;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (keyval == 0)
		return error_result("not a key: name one (Enter, Tab, Escape, Backspace, Delete, "
		                    "ArrowUp, Home, PageDown, space, ...) or give one character");

	/* "ctrl+shift" -- one string, since a tool argument here is a scalar */
	if (mods_text != NULL) {
		g_auto(GStrv) names = g_strsplit_set(mods_text, "+, ", -1);
		guint i;

		for (i = 0; names[i] != NULL; i++) {
			if (*names[i] == '\0')
				continue;
			if (g_ascii_strcasecmp(names[i], "ctrl") == 0 ||
			    g_ascii_strcasecmp(names[i], "control") == 0)
				mods |= GSURF_MOD_CTRL;
			else if (g_ascii_strcasecmp(names[i], "shift") == 0)
				mods |= GSURF_MOD_SHIFT;
			else if (g_ascii_strcasecmp(names[i], "alt") == 0)
				mods |= GSURF_MOD_ALT;
			else if (g_ascii_strcasecmp(names[i], "super") == 0 ||
			         g_ascii_strcasecmp(names[i], "meta") == 0)
				mods |= GSURF_MOD_SUPER;
			else
				return error_result("modifiers are ctrl, shift, alt and super, "
				                    "joined with '+'");
		}
	}

	if (!gsurf_view_send_key(view, keyval, mods, &error))
		return error_result(error->message);
	return text_result("pressed");
}

/* ----- capture ----- */

typedef struct {
	GsurfSyncWait w;     /* the loop, the view and the bound */
	GBytes    *bytes;
	GError    *error;
} SnapCtx;

static void
snap_done(GObject *source, GAsyncResult *res, gpointer data)
{
	SnapCtx *c = data;
	c->bytes = gsurf_view_get_snapshot_finish(c->w.view, res, &c->error);
	gsurf_sync_wait_quit(&c->w);
}

static GBytes *
snapshot_sync(GsurfView *view, GError **error)
{
	g_autoptr(GsurfView) kept = g_object_ref(view);
	SnapCtx c = { 0 };

	gsurf_sync_wait_begin(&c.w, view);
	gsurf_view_get_snapshot_async(c.w.view, c.w.cancellable, snap_done, &c);
	gsurf_sync_wait_run(&c.w, GSURF_SYNC_WAIT_SECONDS);
	gsurf_sync_wait_end(&c.w);

	if (c.error != NULL) {
		g_propagate_error(error, c.error);
		return NULL;
	}
	/* a secret typed while the picture was taken may be on it */
	if (!gsurf_view_check_secret_hold(kept, "the picture", error))
		g_clear_pointer(&c.bytes, g_bytes_unref);
	return c.bytes;
}

static McpToolResult *
tool_screenshot(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) bytes = NULL;
	g_autofree gchar *b64 = NULL;
	gsize len;
	const guchar *data;
	McpToolResult *r;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (!gsurf_view_check_secret_hold(view, "screenshot", &verr))
		return error_result(verr->message);
	bytes = snapshot_sync(view, &error);
	if (bytes == NULL)
		return error_result(error ? error->message : "snapshot failed");

	data = g_bytes_get_data(bytes, &len);
	b64 = g_base64_encode(data, len);
	r = mcp_tool_result_new(FALSE);
	mcp_tool_result_add_image(r, b64, "image/png");
	return r;
}

static McpToolResult *
tool_save_screenshot(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	const gchar *path = args && json_object_has_member(args, "path")
		? json_object_get_string_member(args, "path") : NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) bytes = NULL;
	gsize len;
	const guchar *data;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	if (path == NULL)
		return error_result("missing 'path'");
	if (!gsurf_view_check_secret_hold(view, "save_screenshot", &verr))
		return error_result(verr->message);
	bytes = snapshot_sync(view, &error);
	if (bytes == NULL)
		return error_result(error ? error->message : "snapshot failed");

	data = g_bytes_get_data(bytes, &len);
	if (!g_file_set_contents(path, (const gchar *)data, len, &error))
		return error_result(error ? error->message : "write failed");
	return text_result(path);
}

/* ----- history / cookies ----- */

static McpToolResult *
tool_get_history(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfConfig *config = gsurf_config_get_default();
	const gchar *file;
	g_autofree gchar *expanded = NULL;
	g_autofree gchar *contents = NULL;
	gint64 limit = (args && json_object_has_member(args, "limit"))
		? json_object_get_int_member(args, "limit") : 100;

	if (config == NULL)
		return error_result("no config");
	/* The history module's file: NULL is its default, "" means off. */
	file = config->modules.history.file;
	if (file != NULL && *file == '\0')
		return error_result("history is off (modules.history.file is empty)");
	expanded = (file != NULL) ? gsurf_resolve_path(file)
		: g_build_filename(g_get_user_data_dir(), "gsurf", "history", NULL);
	if (!g_file_get_contents(expanded, &contents, NULL, NULL))
		return text_result("");

	/* Return the last `limit` lines. */
	{
		g_auto(GStrv) lines = g_strsplit(contents, "\n", -1);
		guint total = g_strv_length(lines);
		guint start = (limit > 0 && total > limit) ? (guint)(total - limit) : 0;
		g_autoptr(GString) out = g_string_new(NULL);
		for (guint i = start; i < total; i++)
			if (*lines[i] != '\0')
				g_string_append_printf(out, "%s\n", lines[i]);
		return text_result(out->str);
	}
}

static McpToolResult *
tool_get_cookies(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) verr = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &verr);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *cookies = NULL;

	if (view == NULL)
		return gsurf_mcp_gerror(verr, "no active view");
	/* Non-HttpOnly cookies visible to the current document. */
	cookies = run_js_sync(view, "document.cookie", &error);
	if (cookies == NULL)
		return error_result(error ? error->message : "javascript failed");
	return text_result(cookies);
}

typedef struct {
	GsurfSyncWait w;     /* the loop, the view and the bound */
	gboolean   done;
	GError    *error;
} CookieCtx;

static void
cookie_done(GObject *source, GAsyncResult *res, gpointer data)
{
	CookieCtx *c = data;

	c->done = gsurf_view_add_cookie_finish(c->w.view, res, &c->error);
	gsurf_sync_wait_quit(&c->w);
}

/* set_cookie: put one cookie into the view's session cookie store, HttpOnly
 * included, as if a server had set it. A page that needs a sign-in cookie
 * (an access gate, a saved session) opens signed in from its first request. */
static McpToolResult *
tool_set_cookie(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	g_autoptr(GError) error = NULL;
	GsurfView *view = gsurf_mcp_target_view(args, &error);
	const gchar *same = gsurf_mcp_arg_string(args, "same_site");
	GsurfCookie cookie = { 0 };
	CookieCtx c = { 0 };
	gint64 expires = 0;

	if (view == NULL)
		return gsurf_mcp_gerror(error, "no active view");
	cookie.name = gsurf_mcp_arg_string(args, "name");
	cookie.value = gsurf_mcp_arg_string(args, "value");
	cookie.domain = gsurf_mcp_arg_string(args, "domain");
	cookie.path = gsurf_mcp_arg_string(args, "path");
	if (cookie.name == NULL || *cookie.name == '\0')
		return error_result("missing 'name'");
	if (cookie.value == NULL)
		return error_result("missing 'value'");
	if (cookie.domain == NULL || *cookie.domain == '\0')
		return error_result("missing 'domain'");
	if (gsurf_mcp_arg_has(args, "expires") && !gsurf_mcp_arg_int(args, "expires", &expires, &error))
		return gsurf_mcp_gerror(error, "bad 'expires'");
	cookie.expires = expires;
	if (!gsurf_mcp_arg_bool(args, "secure", &cookie.secure, &error) ||
	    !gsurf_mcp_arg_bool(args, "http_only", &cookie.http_only, &error))
		return gsurf_mcp_gerror(error, "bad flag");
	if (same == NULL || g_ascii_strcasecmp(same, "lax") == 0)
		cookie.same_site = 1;
	else if (g_ascii_strcasecmp(same, "none") == 0)
		cookie.same_site = 0;
	else if (g_ascii_strcasecmp(same, "strict") == 0)
		cookie.same_site = 2;
	else
		return gsurf_mcp_error("'same_site' must be none, lax or strict, not '%s'", same);

	gsurf_sync_wait_begin(&c.w, view);
	gsurf_view_add_cookie_async(c.w.view, &cookie, c.w.cancellable, cookie_done, &c);
	gsurf_sync_wait_run(&c.w, GSURF_SYNC_WAIT_SECONDS);
	gsurf_sync_wait_end(&c.w);
	if (!c.done) {
		McpToolResult *r = gsurf_mcp_gerror(c.error, "cookie not stored");
		g_clear_error(&c.error);
		return r;
	}
	return text_result("ok");
}

/* ----- config / settings ----- */

static gchar *
config_to_json(GsurfConfig *c)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonGenerator) gen = NULL;
	g_autoptr(JsonNode) root = NULL;

	json_builder_begin_object(b);
#define ADD_STR(k, v) do { json_builder_set_member_name(b, k); \
	json_builder_add_string_value(b, (v) ? (v) : ""); } while (0)
#define ADD_INT(k, v) do { json_builder_set_member_name(b, k); \
	json_builder_add_int_value(b, (v)); } while (0)
#define ADD_DBL(k, v) do { json_builder_set_member_name(b, k); \
	json_builder_add_double_value(b, (v)); } while (0)
#define ADD_BOOL(k, v) do { json_builder_set_member_name(b, k); \
	json_builder_add_boolean_value(b, (v)); } while (0)
	ADD_STR("homepage", c->homepage);
	ADD_STR("new_view_uri", c->new_view_uri);
	ADD_STR("user_agent", c->user_agent);
	ADD_STR("window_title", c->window_title);
	ADD_INT("window_width", c->window_width);
	ADD_INT("window_height", c->window_height);
	ADD_DBL("default_zoom", c->default_zoom);
	ADD_BOOL("remember_zoom", c->remember_zoom);
	ADD_BOOL("smooth_scroll", c->smooth_scroll);
	ADD_BOOL("fullscreen_on_start", c->fullscreen_on_start);
	ADD_STR("cookie_jar", c->cookie_jar);
	ADD_STR("proxy_mode", c->proxy_mode);
	ADD_STR("proxy_uri", c->proxy_uri);
	ADD_BOOL("do_not_track", c->do_not_track);
	ADD_BOOL("tls_strict", c->tls_strict);
	ADD_BOOL("ephemeral", c->ephemeral);
	ADD_BOOL("enable_disk_cache", c->enable_disk_cache);
#undef ADD_STR
#undef ADD_INT
#undef ADD_DBL
#undef ADD_BOOL
	json_builder_end_object(b);

	root = json_builder_get_root(b);
	gen = json_generator_new();
	json_generator_set_root(gen, root);
	return json_generator_to_data(gen, NULL);
}

static McpToolResult *
tool_get_config(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfConfig *config = gsurf_config_get_default();
	g_autofree gchar *json = NULL;

	if (config == NULL)
		return error_result("no config");
	json = config_to_json(config);
	return text_result(json);
}

/* A string argument, or NULL. */
static const gchar *
string_arg(JsonObject *args, const gchar *key)
{
	JsonNode *node = args != NULL && json_object_has_member(args, key)
		? json_object_get_member(args, key) : NULL;

	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node) ||
	    json_node_get_value_type(node) != G_TYPE_STRING)
		return NULL;
	return json_node_get_string(node);
}

/*
 * tool_site_settings (since 0.11.0):
 *
 * A site's per-site settings (docs/site-settings.org): with 'key' and
 * 'value' it sets one ("default" forgets the choice), with 'reset' it
 * forgets them all; either way it answers with every setting's
 * effective value and source. The site is 'host', else the view's.
 */
static McpToolResult *
tool_site_settings(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();
	const gchar *host_arg = string_arg(args, "host");
	const gchar *key = string_arg(args, "key");
	const gchar *value = string_arg(args, "value");
	gboolean reset = FALSE;
	g_autoptr(JsonBuilder) b = NULL;
	g_autoptr(JsonGenerator) gen = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *site = NULL;
	g_autofree gchar *json = NULL;
	const gchar *const *keys = gsurf_site_settings_list_keys();
	guint i;

	(void)s;
	(void)name;
	(void)ud;
	if (store == NULL)
		return error_result("this instance keeps no site settings");
	if (!gsurf_mcp_arg_bool(args, "reset", &reset, &error))
		return gsurf_mcp_gerror(error, NULL);

	/* 1. The site: 'host', else the target view's. */
	if (host_arg != NULL) {
		site = gsurf_site_settings_normalize_pattern(host_arg);
		if (site == NULL)
			return error_result("'host' is not a host or *.domain");
	} else {
		GsurfView *view = gsurf_mcp_target_view(args, &error);

		if (view == NULL)
			return gsurf_mcp_gerror(error, "no active view");
		site = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));
		if (site == NULL)
			return error_result("the page has no site (about:, file:, data:)");
	}

	/* 2. A change, if asked for; the site's open tabs follow. */
	if (reset) {
		if (!gsurf_site_settings_reset_site(store, site, &error))
			return error_result(error->message);
		gsurf_site_settings_apply_live(store, site, NULL);
	} else if (key != NULL && value != NULL) {
		if (!gsurf_site_settings_set(store, site, key,
				g_strcmp0(value, "default") == 0 ? NULL : value, &error))
			return error_result(error->message);
		gsurf_site_settings_apply_live(store, site, key);
	} else if (key != NULL && !gsurf_site_settings_key_is_valid(key)) {
		return error_result("'key' is not a site setting");
	}

	/* 3. The answer: {host, settings: {key: {value, source}}}. */
	b = json_builder_new();
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "host");
	json_builder_add_string_value(b, site);
	json_builder_set_member_name(b, "settings");
	json_builder_begin_object(b);
	for (i = 0; keys[i] != NULL; i++) {
		GsurfSiteSettingSource source;
		g_autofree gchar *now = NULL;

		if (key != NULL && g_strcmp0(key, keys[i]) != 0)
			continue;
		now = gsurf_site_settings_describe(store,
			g_str_has_prefix(site, "*.") ? site + 2 : site, keys[i], &source);
		json_builder_set_member_name(b, keys[i]);
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "value");
		if (now != NULL)
			json_builder_add_string_value(b, now);
		else
			json_builder_add_null_value(b);
		json_builder_set_member_name(b, "source");
		json_builder_add_string_value(b, gsurf_site_setting_source_to_string(source));
		json_builder_end_object(b);
	}
	json_builder_end_object(b);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	gen = json_generator_new();
	json_generator_set_root(gen, root);
	json = json_generator_to_data(gen, NULL);
	return text_result(json);
}

static gboolean
parse_bool(const gchar *v)
{
	return g_strcmp0(v, "true") == 0 || g_strcmp0(v, "1") == 0 ||
	       g_strcmp0(v, "yes") == 0 || g_strcmp0(v, "on") == 0;
}

static McpToolResult *
tool_set_config(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfConfig *config = gsurf_config_get_default();
	const gchar *key = args && json_object_has_member(args, "key")
		? json_object_get_string_member(args, "key") : NULL;
	const gchar *value = args && json_object_has_member(args, "value")
		? json_object_get_string_member(args, "value") : NULL;

	if (config == NULL)
		return error_result("no config");
	if (key == NULL || value == NULL)
		return error_result("missing 'key' or 'value'");

	if (g_strcmp0(key, "homepage") == 0) {
		g_free(config->homepage); config->homepage = g_strdup(value);
	} else if (g_strcmp0(key, "new_view_uri") == 0) {
		g_free(config->new_view_uri); config->new_view_uri = g_strdup(value);
	} else if (g_strcmp0(key, "user_agent") == 0) {
		g_free(config->user_agent); config->user_agent = g_strdup(value);
	} else if (g_strcmp0(key, "default_zoom") == 0) {
		config->default_zoom = g_ascii_strtod(value, NULL);
	} else if (g_strcmp0(key, "tls_strict") == 0) {
		config->tls_strict = parse_bool(value);
	} else if (g_strcmp0(key, "do_not_track") == 0) {
		config->do_not_track = parse_bool(value);
	} else if (g_strcmp0(key, "ephemeral") == 0) {
		config->ephemeral = parse_bool(value);
	} else if (g_strcmp0(key, "enable_disk_cache") == 0) {
		config->enable_disk_cache = parse_bool(value);
	} else {
		return error_result("unknown or read-only config key");
	}
	return text_result("ok");
}

static McpToolResult *
tool_set_setting(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfConfig *config = gsurf_config_get_default();
	GsurfView *view = active_view();
	GsurfSettings *st = config ? config->settings : NULL;
	const gchar *key = args && json_object_has_member(args, "key")
		? json_object_get_string_member(args, "key") : NULL;
	const gchar *value = args && json_object_has_member(args, "value")
		? json_object_get_string_member(args, "value") : NULL;
	gboolean on;

	if (st == NULL)
		return error_result("no settings");
	if (key == NULL || value == NULL)
		return error_result("missing 'key' or 'value'");
	on = parse_bool(value);

	if      (g_strcmp0(key, "javascript") == 0)             st->javascript = on;
	else if (g_strcmp0(key, "images") == 0)                 st->images = on;
	else if (g_strcmp0(key, "webgl") == 0)                  st->webgl = on;
	else if (g_strcmp0(key, "webaudio") == 0)               st->webaudio = on;
	else if (g_strcmp0(key, "media") == 0)                  st->media = on;
	else if (g_strcmp0(key, "media_stream") == 0)           st->media_stream = on;
	else if (g_strcmp0(key, "webrtc") == 0)                 st->webrtc = on;
	else if (g_strcmp0(key, "plugins") == 0)                st->plugins = on;
	else if (g_strcmp0(key, "smooth_scrolling") == 0)       st->smooth_scrolling = on;
	else if (g_strcmp0(key, "caret_browsing") == 0)         st->caret_browsing = on;
	else if (g_strcmp0(key, "dns_prefetch") == 0)           st->dns_prefetch = on;
	else if (g_strcmp0(key, "hyperlink_auditing") == 0)     st->hyperlink_auditing = on;
	else if (g_strcmp0(key, "site_quirks") == 0)            st->site_quirks = on;
	else if (g_strcmp0(key, "developer_extras") == 0)       st->developer_extras = on;
	else if (g_strcmp0(key, "js_can_open_windows") == 0)    st->js_can_open_windows = on;
	else if (g_strcmp0(key, "js_can_access_clipboard") == 0) st->js_can_access_clipboard = on;
	else if (g_strcmp0(key, "user_agent") == 0)             gsurf_settings_set_user_agent(st, value);
	else
		return error_result("unknown setting key");

	/* Apply immediately to the active view, under its page's rules and
	 * per-site settings. */
	if (view != NULL)
		gsurf_view_reapply_settings(view);
	return text_result("ok");
}

/* ----- modules ----- */

static McpToolResult *
tool_list_modules(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GPtrArray *mods = gsurf_module_manager_get_modules(mgr);
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonGenerator) gen = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *out = NULL;
	guint i;

	json_builder_begin_array(b);
	for (i = 0; mods != NULL && i < mods->len; i++) {
		GsurfModule *mod = g_ptr_array_index(mods, i);
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "name");
		json_builder_add_string_value(b, gsurf_module_get_name(mod));
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, gsurf_module_get_description(mod));
		json_builder_set_member_name(b, "active");
		json_builder_add_boolean_value(b, gsurf_module_is_active(mod));
		json_builder_end_object(b);
	}
	json_builder_end_array(b);

	root = json_builder_get_root(b);
	gen = json_generator_new();
	json_generator_set_root(gen, root);
	out = json_generator_to_data(gen, NULL);
	return text_result(out);
}

static McpToolResult *
tool_toggle_module(McpServer *s, const gchar *name, JsonObject *args, gpointer ud)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	const gchar *mod_name = args && json_object_has_member(args, "name")
		? json_object_get_string_member(args, "name") : NULL;
	g_autoptr(GError) error = NULL;
	gboolean enable = TRUE;
	GsurfModule *mod;

	if (mod_name == NULL)
		return error_result("missing 'name'");
	mod = gsurf_module_manager_get_module(mgr, mod_name);
	if (mod == NULL)
		return error_result("no such module");
	if (!gsurf_mcp_arg_bool(args, "enabled", &enable, &error))
		return gsurf_mcp_gerror(error, NULL);

	/* set_module_active() sorts the modules again: activate() may have set
	 * the priority the keys are dispatched by */
	gsurf_module_set_enabled(mod, enable);
	if (!gsurf_module_manager_set_module_active(mgr, mod, enable))
		return gsurf_mcp_error("module '%s' did not %s", mod_name,
			enable ? "activate" : "deactivate");
	return text_result(enable ? "activated" : "deactivated");
}

/* ===== tool registration ===== */

#define VIEW_ARG { "view", "integer", "stable view id (list_views 'id'); default: the active view", FALSE }
#define FRAME_ARG { "frame", "string", "a frame of the page: its id (list_frames 'id') or " \
	"its site (host, host:port or *.host), e.g. js.stripe.com; default: the main frame", FALSE }

static const GsurfMcpToolDef page_tools[] = {
	{ "navigate", "Load a URI in a view (default: the active view)",
	  {{ "uri", "string", "the URI to load", TRUE }, VIEW_ARG }, tool_navigate },
	{ "get_current_uri", "Get a view's current URI", {VIEW_ARG}, tool_get_current_uri },
	{ "get_title", "Get a view's page title", {VIEW_ARG}, tool_get_title },
	{ "go_back", "Navigate back in a view's history", {VIEW_ARG}, tool_go_back },
	{ "go_forward", "Navigate forward in a view's history", {VIEW_ARG}, tool_go_forward },
	{ "reload", "Reload a view",
	  {{ "bypass_cache", "boolean", "bypass the cache", FALSE }, VIEW_ARG }, tool_reload },
	{ "stop", "Stop loading a view", {VIEW_ARG}, tool_stop },
	{ "get_page_text", "Get the rendered text of a view's page, or of one frame of it",
	  {FRAME_ARG, VIEW_ARG}, tool_get_page_text },
	{ "list_frames", "List a view's frames, cross-origin ones included, main frame first, as "
	  "JSON [{id, uri, main, parent, x, y, width, height, visible}]; needs the frames module",
	  {VIEW_ARG}, tool_list_frames },
	{ "get_page_html", "Get the full HTML of a view's page", {VIEW_ARG}, tool_get_page_html },
	{ "get_links", "List the links on a view's page as JSON [{text, href}]", {VIEW_ARG},
	  tool_get_links },
	{ "execute_javascript", "Run JavaScript in a view's page, or in one frame of it, and "
	  "return the result",
	  {{ "code", "string", "the JavaScript to run", TRUE }, FRAME_ARG, VIEW_ARG },
	  tool_execute_javascript },
	{ "scroll", "Scroll a view's page (direction: up/down/top/bottom)",
	  {{ "direction", "string", "scroll direction", FALSE }, VIEW_ARG }, tool_scroll },
	{ "find_text", "Find text in a view's page",
	  {{ "text", "string", "the text to find", TRUE },
	   { "backward", "boolean", "search backward", FALSE }, VIEW_ARG }, tool_find_text },
	{ "click_link", "Click a link by index (a[href] order) or CSS selector",
	  {{ "index", "number", "link index", FALSE },
	   { "selector", "string", "CSS selector", FALSE }, VIEW_ARG }, tool_click_link },
	{ "click", "Click in a view: at the element matching a CSS selector (scrolled into view "
	  "first; in 'frame' when given) or at x, y in CSS pixels of the view. Trusted input on "
	  "GTK3",
	  {{ "selector", "string", "CSS selector of the element to click", FALSE },
	   { "x", "number", "horizontal position, CSS pixels", FALSE },
	   { "y", "number", "vertical position, CSS pixels", FALSE },
	   { "button", "number", "1 left (default), 2 middle, 3 right", FALSE }, FRAME_ARG,
	   VIEW_ARG },
	  tool_click },
	{ "type_text", "Type text into the focused element, or the one matching 'selector' "
	  "(focused first; in 'frame' when given, clicked into first); a newline is Enter. "
	  "Trusted input on GTK3",
	  {{ "text", "string", "the text to type", TRUE },
	   { "selector", "string", "CSS selector to focus first", FALSE }, FRAME_ARG, VIEW_ARG },
	  tool_type_text },
	{ "press_key", "Press one key: Enter, Tab, Escape, Backspace, Delete, ArrowUp, Home, "
	  "PageDown, space, ... or one character. Trusted input on GTK3",
	  {{ "key", "string", "the key", TRUE },
	   { "modifiers", "string", "held modifiers joined with '+': ctrl+shift", FALSE },
	   VIEW_ARG }, tool_press_key },
	{ "screenshot", "Capture a view's visible page as a PNG image", {VIEW_ARG}, tool_screenshot },
	{ "save_screenshot", "Capture a view's visible page to a PNG file",
	  {{ "path", "string", "output file path", TRUE }, VIEW_ARG }, tool_save_screenshot },
	{ "get_history", "Get recent history entries",
	  {{ "limit", "number", "max entries", FALSE }}, tool_get_history },
	{ "get_cookies", "Get the cookies visible to a view's document", {VIEW_ARG}, tool_get_cookies },
	{ "set_cookie", "Store a cookie (HttpOnly too) in a view's session, as a server would set it",
	  {{ "name", "string", "cookie name", TRUE },
	   { "value", "string", "cookie value", TRUE },
	   { "domain", "string", "host, or .domain for its subdomains too", TRUE },
	   { "path", "string", "path (default /)", FALSE },
	   { "expires", "integer", "expiry in Unix seconds (default: a session cookie)", FALSE },
	   { "secure", "boolean", "https only", FALSE },
	   { "http_only", "boolean", "hidden from page scripts", FALSE },
	   { "same_site", "string", "none, lax (default) or strict", FALSE },
	   VIEW_ARG }, tool_set_cookie },
	{ "get_config", "Get the browser configuration as JSON", {{ NULL, NULL, NULL, FALSE }},
	  tool_get_config },
	{ "set_config", "Set a configuration value",
	  {{ "key", "string", "config key", TRUE },
	   { "value", "string", "new value", TRUE }}, tool_set_config },
	{ "set_setting", "Set a web-engine setting on the active view",
	  {{ "key", "string", "setting key", TRUE },
	   { "value", "string", "new value", TRUE }}, tool_set_setting },
	{ "list_modules", "List loaded modules as JSON", {{ NULL, NULL, NULL, FALSE }},
	  tool_list_modules },
	{ "site_settings", "A site's per-site settings (javascript, images, zoom, dark_mode, "
	  "user_agent, autoplay, notifications, ...): every key's effective value and where it "
	  "comes from. With key and value it sets one (kept; \"default\" forgets the choice); "
	  "with reset it forgets every choice for the site",
	  {{ "host", "string", "a host or *.domain (default: the view's site)", FALSE },
	   { "key", "string", "a setting (only it is shown; with value: set)", FALSE },
	   { "value", "string", "the new value: true/false, a zoom level, allow/deny/ask, "
	     "a user agent, ... or \"default\"", FALSE },
	   { "reset", "boolean", "forget every choice for the site", FALSE },
	   VIEW_ARG }, tool_site_settings },
	{ "toggle_module", "Activate or deactivate a module",
	  {{ "name", "string", "module name", TRUE },
	   { "enabled", "boolean", "enable (default true)", FALSE }}, tool_toggle_module },
	{ NULL, NULL, {{ NULL, NULL, NULL, FALSE }}, NULL }
};

/* Every tool table, in tools/list order. */
static const GsurfMcpToolDef *const tool_tables[] = {
	page_tools,
	gsurf_mcp_view_tools,
	gsurf_mcp_wmux_tools,
	NULL
};

static JsonNode *
build_schema(const GsurfMcpToolDef *def)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	gint i;

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "type");
	json_builder_add_string_value(b, "object");
	json_builder_set_member_name(b, "properties");
	json_builder_begin_object(b);
	for (i = 0; i < GSURF_MCP_TOOL_MAX_ARGS && def->args[i].name != NULL; i++) {
		json_builder_set_member_name(b, def->args[i].name);
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "type");
		json_builder_add_string_value(b, def->args[i].type);
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, def->args[i].desc);
		json_builder_end_object(b);
	}
	json_builder_end_object(b); /* properties */

	json_builder_set_member_name(b, "required");
	json_builder_begin_array(b);
	for (i = 0; i < GSURF_MCP_TOOL_MAX_ARGS && def->args[i].name != NULL; i++)
		if (def->args[i].required)
			json_builder_add_string_value(b, def->args[i].name);
	json_builder_end_array(b);

	json_builder_end_object(b);

	return json_builder_get_root(b);
}

/* mcp-glib closes a session whose queued output reaches 16 MiB
 * (MCP_STDIO_MAX_QUEUED_BYTES), so a reply has to stay below it, with
 * room for the envelope and for small messages queued before it. */
#define MAX_REPLY_BYTES ((gsize)15 << 20)

/*
 * The size of @result as sent, or a lower one that is certainly small
 * enough: JSON makes at most six bytes of one, so only a large result is
 * worth serializing here.
 */
static gsize
result_size(McpToolResult *result)
{
	JsonArray *content = mcp_tool_result_get_content(result);
	g_autoptr(JsonNode) node = NULL;
	g_autofree gchar *text = NULL;
	gsize raw = 0;
	guint i;

	for (i = 0; content != NULL && i < json_array_get_length(content); i++) {
		JsonObject *item = json_array_get_object_element(content, i);
		const gchar *part = json_object_get_string_member_with_default(item, "text", NULL);

		if (part == NULL)
			part = json_object_get_string_member_with_default(item, "data", NULL);
		raw += part != NULL ? strlen(part) : 0;
	}
	if (raw < MAX_REPLY_BYTES / 8)
		return raw;
	node = mcp_tool_result_to_json(result);
	text = json_to_string(node, FALSE);
	return strlen(text);
}

/*
 * Every tool runs through here: @user_data is its definition. What it
 * runs (keys, commands, prompts) runs on behalf of a program, so the
 * secret hold covers a new tool without it doing anything
 * (core/gsurf-remote.h).
 */
static McpToolResult *
run_tool(McpServer *server, const gchar *name, JsonObject *args, gpointer user_data)
{
	const GsurfMcpToolDef *def = user_data;
	McpToolResult *result;
	gsize size;

	gsurf_remote_enter();
	result = def->handler(server, name, args, NULL);
	gsurf_remote_leave();

	size = result != NULL ? result_size(result) : 0;
	if (size > MAX_REPLY_BYTES) {
		mcp_tool_result_unref(result);
		return gsurf_mcp_error("the reply of %s is %.1f MiB; %.0f MiB is the most that can "
			"be sent (ask for less: one frame, a part of the page with "
			"execute_javascript, save_screenshot instead of screenshot)", name,
			(gdouble)size / (1 << 20), (gdouble)MAX_REPLY_BYTES / (1 << 20));
	}
	return result;
}

static void
register_tools(GsurfMcpModule *self, McpServer *server)
{
	guint t;
	guint i;

	for (t = 0; tool_tables[t] != NULL; t++) {
		for (i = 0; tool_tables[t][i].name != NULL; i++) {
			const GsurfMcpToolDef *def = &tool_tables[t][i];
			McpTool *tool;
			JsonNode *schema;

			if (!GPOINTER_TO_INT(g_hash_table_lookup(self->tools, def->name)))
				continue;

			tool = mcp_tool_new(def->name, def->description);
			schema = build_schema(def);
			mcp_tool_set_input_schema(tool, schema);
			json_node_unref(schema);

			mcp_server_add_tool(server, tool, run_tool, (gpointer)def, NULL);
			g_object_unref(tool);
		}
	}
}

/* The tools of an in-process server, (re)built after configure() so it
 * follows the enabled flags. */
static McpServer *
local_server(GsurfMcpModule *self)
{
	if (self->local_server == NULL) {
		self->local_server = mcp_server_new("gsurf", GSURF_VERSION_STRING);
		register_tools(self, self->local_server);
	}
	return self->local_server;
}

/**
 * gsurf_mcp_module_call_tool:
 * @module: the mcp module (gsurf_module_manager_get_module(mgr, "mcp"))
 * @name: a tool name
 * @arguments_json: (nullable): the arguments as a JSON object text; %NULL
 *   or "" for none
 * @is_error: (out) (optional): whether the tool reported an error
 * @error: return location for a #GError (bad JSON, a disabled or unknown
 *   tool)
 *
 * Calls a tool in-process, through the same registration (enabled flags,
 * schemas, handlers) the socket server uses, without a client or a
 * socket: for embedders and tests. Found with g_module_symbol() on
 * mcp.so; the module is not linked by anything.
 *
 * Returns: (transfer full) (nullable): the text of the result (text items
 *   joined with newlines; an image item as "[image <mime>]"), or %NULL
 *   with @error set
 *
 * Since: 0.4.4
 */
G_MODULE_EXPORT gchar *
gsurf_mcp_module_call_tool(GsurfModule *module, const gchar *name, const gchar *arguments_json,
                           gboolean *is_error, GError **error);

G_MODULE_EXPORT gchar *
gsurf_mcp_module_call_tool(GsurfModule *module, const gchar *name, const gchar *arguments_json,
                           gboolean *is_error, GError **error)
{
	GsurfMcpModule *self;
	g_autoptr(JsonParser) parser = NULL;
	JsonObject *args = NULL;
	McpToolResult *result;
	JsonArray *content;
	GString *out;
	guint i;

	g_return_val_if_fail(GSURF_IS_MCP_MODULE(module), NULL);
	g_return_val_if_fail(name != NULL, NULL);
	self = GSURF_MCP_MODULE(module);

	/* 1. Arguments: a JSON object, or none. */
	if (arguments_json != NULL && *arguments_json != '\0') {
		JsonNode *root;

		parser = json_parser_new();
		if (!json_parser_load_from_data(parser, arguments_json, -1, error))
			return NULL;
		root = json_parser_get_root(parser);
		if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root)) {
			g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"the arguments must be a JSON object");
			return NULL;
		}
		args = json_node_get_object(root);
	}

	/* 2. The call, through the registered (enabled) tools only. */
	result = mcp_server_invoke_tool(local_server(self), name, args, error);
	if (result == NULL)
		return NULL;

	/* 3. Its content as text. */
	out = g_string_new(NULL);
	content = mcp_tool_result_get_content(result);
	for (i = 0; content != NULL && i < json_array_get_length(content); i++) {
		JsonObject *item = json_array_get_object_element(content, i);
		const gchar *type = item != NULL && json_object_has_member(item, "type")
			? json_object_get_string_member(item, "type") : NULL;

		if (out->len > 0)
			g_string_append_c(out, '\n');
		if (g_strcmp0(type, "text") == 0)
			g_string_append(out, json_object_get_string_member(item, "text"));
		else if (g_strcmp0(type, "image") == 0)
			g_string_append_printf(out, "[image %s]",
				json_object_has_member(item, "mimeType")
					? json_object_get_string_member(item, "mimeType") : "?");
	}
	if (is_error != NULL)
		*is_error = mcp_tool_result_get_is_error(result);
	mcp_tool_result_unref(result);
	return g_string_free(out, FALSE);
}

/**
 * gsurf_mcp_module_list_tools:
 * @module: the mcp module
 *
 * The enabled tools as the socket server's tools/list announces them.
 *
 * Returns: (transfer full): a JSON array text of {name, description,
 *   inputSchema}
 *
 * Since: 0.4.4
 */
G_MODULE_EXPORT gchar *gsurf_mcp_module_list_tools(GsurfModule *module);

G_MODULE_EXPORT gchar *
gsurf_mcp_module_list_tools(GsurfModule *module)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonGenerator) gen = json_generator_new();
	g_autoptr(JsonNode) root = NULL;
	GList *tools;
	GList *l;

	g_return_val_if_fail(GSURF_IS_MCP_MODULE(module), NULL);

	tools = mcp_server_list_tools(local_server(GSURF_MCP_MODULE(module)));
	json_builder_begin_array(b);
	for (l = tools; l != NULL; l = l->next)
		json_builder_add_value(b, mcp_tool_to_json(MCP_TOOL(l->data)));
	json_builder_end_array(b);
	g_list_free_full(tools, g_object_unref);
	root = json_builder_get_root(b);
	json_generator_set_root(gen, root);
	return json_generator_to_data(gen, NULL);
}

static void
on_session_created(McpUnixSocketServer *server, McpServer *session, gpointer user_data)
{
	register_tools(GSURF_MCP_MODULE(user_data), session);
}

/* ===== module lifecycle ===== */

/**
 * gsurf_mcp_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.mcp, #GsurfMcpConfig), from
 * YAML or a C config alike: the transport, the socket name and the tool
 * flags. Every configure() starts from the defaults, so a reload replaces
 * the flags (a tool no longer listed is off). Without a config every
 * option is its default (every tool off).
 */
static void
gsurf_mcp_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfMcpModule *self = GSURF_MCP_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfMcpConfig *opts = (config != NULL) ? &config->modules.mcp : NULL;
	GHashTableIter iter;
	gpointer name, on;

	/* 1. The in-process server follows the new flags. */
	g_clear_object(&self->local_server);

	/* 2. The defaults. */
	g_free(self->transport);
	self->transport = g_strdup("unix-socket");
	g_clear_pointer(&self->socket_name, g_free);
	g_hash_table_remove_all(self->tools);
	if (opts == NULL)
		return;

	/* 3. The typed options over them; "" is the default too. */
	if (opts->transport != NULL && *opts->transport != '\0') {
		g_free(self->transport);
		self->transport = g_strdup(opts->transport);
	}
	if (opts->socket_name != NULL && *opts->socket_name != '\0')
		self->socket_name = g_strdup(opts->socket_name);
	if (opts->tools != NULL) {
		g_hash_table_iter_init(&iter, opts->tools);
		while (g_hash_table_iter_next(&iter, &name, &on))
			g_hash_table_replace(self->tools, g_strdup(name),
				GINT_TO_POINTER(GPOINTER_TO_INT(on) != 0 ? 1 : 0));
	}
}

/*
 * Clears the way for a socket at @path. The path of a named socket
 * (socket_name) is the same in every run, and mcp-glib (since 1.1.0) refuses
 * to bind over anything that exists, so the socket an earlier gsurf left
 * would keep the server from ever starting again. Only a socket of ours that
 * nobody listens on is removed; a live gsurf keeps its own, and any other
 * file stays (the start then fails and says so).
 */
static gboolean
clear_dead_socket(const gchar *path, GError **error)
{
	g_autoptr(GSocketClient) client = NULL;
	g_autoptr(GSocketAddress) address = NULL;
	g_autoptr(GSocketConnection) connection = NULL;
	g_autoptr(GError) refused = NULL;
	GStatBuf st;

	if (g_lstat(path, &st) != 0 || !S_ISSOCK(st.st_mode) || st.st_uid != geteuid())
		return TRUE;
	client = g_socket_client_new();
	address = g_unix_socket_address_new(path);
	connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address), NULL, &refused);
	if (connection != NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_ADDRESS_IN_USE,
			"another gsurf is listening on %s", path);
		return FALSE;
	}
	if (g_error_matches(refused, G_IO_ERROR, G_IO_ERROR_CONNECTION_REFUSED))
		g_unlink(path);
	return TRUE;
}

static gboolean
gsurf_mcp_activate(GsurfModule *module)
{
	GsurfMcpModule *self = GSURF_MCP_MODULE(module);
	g_autofree gchar *sock = NULL;
	g_autoptr(GError) error = NULL;

	/* The Unix socket is the only transport: a browser's stdin and stdout
	 * are not a client's. */
	if (self->transport != NULL && g_strcmp0(self->transport, "unix-socket") != 0) {
		g_warning("gsurf mcp: transport '%s' is not supported, only 'unix-socket' is; "
			"the server is not started (a client that speaks stdio can connect "
			"with 'socat - UNIX-CONNECT:SOCKET')", self->transport);
		return FALSE;
	}

	if (self->socket_name != NULL)
		sock = g_strdup_printf("%s/gsurf-mcp-%s.sock",
			g_get_user_runtime_dir(), self->socket_name);
	else
		sock = g_strdup_printf("%s/gsurf-mcp-%d.sock",
			g_get_user_runtime_dir(), (int)getpid());

	self->unix_server = mcp_unix_socket_server_new("gsurf", GSURF_VERSION_STRING, sock);
	mcp_unix_socket_server_set_instructions(self->unix_server,
		"Control the gsurf web browser: navigate, read page content, run JavaScript, "
		"manage views by stable id, the tab tree, containers, input modes, any keybind "
		"action (run_action), and wmux panes and windows (wmux_status first).");
	g_signal_connect(self->unix_server, "session-created",
		G_CALLBACK(on_session_created), self);

	if (!clear_dead_socket(sock, &error) ||
	    !mcp_unix_socket_server_start(self->unix_server, &error)) {
		g_warning("gsurf mcp: failed to start server: %s",
			error ? error->message : "unknown");
		g_clear_object(&self->unix_server);
		return FALSE;
	}

	g_message("gsurf mcp: listening on %s", sock);
	return TRUE;
}

static void
gsurf_mcp_deactivate(GsurfModule *module)
{
	GsurfMcpModule *self = GSURF_MCP_MODULE(module);

	if (self->unix_server != NULL) {
		mcp_unix_socket_server_stop(self->unix_server);
		g_clear_object(&self->unix_server);
	}
}

static const gchar *
gsurf_mcp_get_name(GsurfModule *module)
{
	return "mcp";
}

static const gchar *
gsurf_mcp_get_description(GsurfModule *module)
{
	return "MCP server for AI assistant integration";
}

static void
gsurf_mcp_module_finalize(GObject *object)
{
	GsurfMcpModule *self = GSURF_MCP_MODULE(object);

	g_clear_pointer(&self->transport, g_free);
	g_clear_pointer(&self->socket_name, g_free);
	g_clear_pointer(&self->tools, g_hash_table_unref);
	g_clear_object(&self->local_server);

	G_OBJECT_CLASS(gsurf_mcp_module_parent_class)->finalize(object);
}

static void
gsurf_mcp_module_class_init(GsurfMcpModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_mcp_module_finalize;

	module_class->activate = gsurf_mcp_activate;
	module_class->deactivate = gsurf_mcp_deactivate;
	module_class->configure = gsurf_mcp_configure;
	module_class->get_name = gsurf_mcp_get_name;
	module_class->get_description = gsurf_mcp_get_description;
}

static void
gsurf_mcp_module_init(GsurfMcpModule *self)
{
	self->transport = g_strdup("unix-socket");
	self->socket_name = NULL;
	self->unix_server = NULL;
	self->tools = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MCP_MODULE;
}
