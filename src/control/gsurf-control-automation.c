/*
 * gsurf-control-automation.c - The control methods that drive a page from
 * a program (since 0.12.0)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * page.eval with 'await', page.wait, page.request, page.select,
 * page.check, page.upload and cookies.list. They share one way of running
 * a script: an async function (gsurf_view_call_javascript_async()) whose
 * parameters are a JSON literal named `args`, never text pasted into the
 * code, and which answers a JSON object:
 *   {"value": ...}    it worked
 *   {"error": "..."}  the script threw, or the page cannot do it
 *   {"missing": true} nothing matched 'selector'
 * Errors are caught inside the function, so an error from the engine
 * itself means that the function did not compile, or that the page went
 * away.
 */

#include "control/gsurf-control-private.h"

#include <glib/gstdio.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* Shared                                                              */
/* ------------------------------------------------------------------ */

/* @object as JSON text, which is also JavaScript source. */
static gchar *
object_literal(JsonObject *object)
{
	g_autoptr(JsonNode) node = json_node_new(JSON_NODE_OBJECT);

	json_node_set_object(node, object);
	return json_to_string(node, FALSE);
}

static void
return_error(GsurfControlInvocation *inv, GsurfControlError code, const gchar *message)
{
	gsurf_control_invocation_return_error_literal(inv, code, message);
}

static void
return_gerror(GsurfControlInvocation *inv, GError *error)
{
	gsurf_control_invocation_return_gerror(inv, error);
	g_error_free(error);
}

/* Whether the engine refused to compile the function. */
static gboolean
is_syntax_error(const GError *error)
{
	return error != NULL && strstr(error->message, "SyntaxError") != NULL;
}

/* A script's {value|error|missing} answer: the value (null when it gave
 * none), or NULL with @error set. */
static JsonNode *
parse_answer(const gchar *text, const gchar *selector, GError **error)
{
	g_autoptr(JsonNode) root = json_from_string(text, NULL);
	JsonObject *object;

	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root)) {
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_FAILED,
			"javascript failed: unreadable answer");
		return NULL;
	}
	object = json_node_get_object(root);
	if (json_object_has_member(object, "missing")) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"nothing on the page matches '%s'", selector != NULL ? selector : "");
		return NULL;
	}
	if (json_object_has_member(object, "error")) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_FAILED,
			"javascript failed: %s", json_object_get_string_member(object, "error"));
		return NULL;
	}
	if (!json_object_has_member(object, "value"))
		return json_node_new(JSON_NODE_NULL);
	return json_node_copy(json_object_get_member(object, "value"));
}

/* ------------------------------------------------------------------ */
/* page.eval with 'await'                                              */
/* ------------------------------------------------------------------ */

/* The end of an eval body: `v` as exact JSON (a DOM node or a cycle falls
 * back to its string form). */
#define EVAL_TAIL \
	"let s;try{s=JSON.stringify(v===undefined?null:v);}catch(e){s=JSON.stringify(String(v));}" \
	"return '{\"value\":'+(s===undefined?'null':s)+'}';" \
	"}catch(e){return JSON.stringify({error:String(e)});}"

/* @script without the blanks and semicolons at its end, which would not
 * parse inside parentheses. */
static gchar *
as_expression(const gchar *script)
{
	gsize length = strlen(script);

	while (length > 0 && (g_ascii_isspace(script[length - 1]) || script[length - 1] == ';'))
		length--;
	return g_strndup(script, length);
}

/*
 * The body that runs @script. As an expression first, `await`ed, so that
 * "fetch(u).then(r => r.json())" gives its value; a script that is no
 * expression does not compile like that, has run nothing, and is run
 * again as the statements of a function, where `return` gives the value.
 */
static gchar *
eval_body(const gchar *script, const gchar *args, gboolean statements)
{
	g_autofree gchar *expression = NULL;

	if (statements)
		return g_strdup_printf("const args=%s;try{const v=await (async()=>{\n%s\n})();"
			EVAL_TAIL, args, script);
	expression = as_expression(script);
	return g_strdup_printf("const args=%s;try{const v=await (\n%s\n);" EVAL_TAIL, args,
		expression);
}

typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;   /* ref */
	gchar                  *frame;
	gchar                  *script;
	gchar                  *args;   /* a JSON object */
	gboolean                statements;
} EvalRun;

static void
eval_run_free(EvalRun *run)
{
	g_object_unref(run->inv);
	g_object_unref(run->view);
	g_free(run->frame);
	g_free(run->script);
	g_free(run->args);
	g_free(run);
}

static void eval_done(GObject *source, GAsyncResult *result, gpointer user_data);

static void
eval_start(EvalRun *run)
{
	g_autofree gchar *body = eval_body(run->script, run->args, run->statements);

	gsurf_view_call_javascript_async(run->view, run->frame, NULL, body, NULL,
		GSURF_JAVASCRIPT_NONE, NULL, eval_done, run);
}

static void
eval_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	EvalRun *run = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	GError *failed = NULL;
	JsonNode *value;

	text = gsurf_view_call_javascript_finish(GSURF_VIEW(source), result, &error);

	/* 1. A secret typed while the script ran: the answer may have it. */
	if (gsurf_control_hold_refuses(run->view, "page.eval", &failed)) {
		return_gerror(run->inv, failed);
		eval_run_free(run);
		return;
	}

	/* 2. Not an expression: statements. */
	if (text == NULL && !run->statements && is_syntax_error(error)) {
		run->statements = TRUE;
		eval_start(run);
		return;
	}
	if (text == NULL) {
		gsurf_control_fail_script(run->inv, error);
		eval_run_free(run);
		return;
	}

	/* 3. The value. */
	value = parse_answer(text, NULL, &failed);
	if (value == NULL)
		return_gerror(run->inv, failed);
	else
		gsurf_control_invocation_return_value(run->inv, value);
	eval_run_free(run);
}

void
gsurf_control_eval_await(GsurfControlInvocation *inv, GsurfView *view, const gchar *frame,
                         const gchar *script, JsonObject *args)
{
	EvalRun *run = g_new0(EvalRun, 1);

	run->inv = g_object_ref(inv);
	run->view = g_object_ref(view);
	run->frame = g_strdup(frame);
	run->script = g_strdup(script);
	run->args = args != NULL ? object_literal(args) : g_strdup("{}");
	eval_start(run);
}

/* ------------------------------------------------------------------ */
/* page.wait                                                           */
/* ------------------------------------------------------------------ */

#define WAIT_POLL_MS       (100)
#define WAIT_TIMEOUT_SEC   (30)

/*
 * One look at the page. Every condition given must hold at once. An
 * element is visible when it has a box and is not visibility:hidden. What
 * 'js' throws counts as "not yet": a page that is still loading lacks
 * what the expression is about; a selector that is none never gets
 * better, so that one is `fatal`.
 */
#define WAIT_BODY \
	"const no=(o)=>JSON.stringify(Object.assign({value:{met:false}},o));" \
	"const shown=(e)=>e.getClientRects().length>0&&getComputedStyle(e).visibility==='visible';" \
	"try{" \
	"if(args.selector!==null&&!document.querySelector(args.selector))return no();" \
	"if(args.visible!==null&&!Array.from(document.querySelectorAll(args.visible)).some(shown))" \
	"return no();" \
	"if(args.gone!==null&&Array.from(document.querySelectorAll(args.gone)).some(shown))" \
	"return no();" \
	"}catch(e){return JSON.stringify({error:String(e)});}" \
	"if(args.load&&document.readyState!=='complete')return no();"

#define WAIT_JS_TAIL \
	"if(!v)return no();let s;try{s=JSON.parse(JSON.stringify(v));}catch(e){s=String(v);}" \
	"return JSON.stringify({value:{met:true,value:s===undefined?null:s}});" \
	"}catch(e){return no({value:{met:false,why:String(e)}});}"

typedef struct {
	GsurfControlInvocation *inv;      /* ref; NULL once answered */
	GsurfView              *view;     /* ref */
	gchar                  *frame;
	gchar                  *require;  /* the selector that picks among frames */
	GPatternSpec           *uri;
	gchar                  *uri_text;
	gboolean                load;
	gchar                  *js;
	gboolean                statements;
	gchar                  *args;
	gchar                  *why;      /* what 'js' last threw */
	gint64                  started;
	guint                   poll_id;
	guint                   deadline_id;
	gboolean                looking;  /* a script is out: it frees us */
} Wait;

static void
wait_free(Wait *wait)
{
	g_clear_handle_id(&wait->poll_id, g_source_remove);
	g_clear_handle_id(&wait->deadline_id, g_source_remove);
	g_clear_object(&wait->inv);
	g_object_unref(wait->view);
	g_clear_pointer(&wait->uri, g_pattern_spec_free);
	g_free(wait->uri_text);
	g_free(wait->frame);
	g_free(wait->require);
	g_free(wait->js);
	g_free(wait->args);
	g_free(wait->why);
	g_free(wait);
}

/* The wait is answered: gone, now or when the script that is out is back. */
static void
wait_end(Wait *wait)
{
	g_clear_handle_id(&wait->poll_id, g_source_remove);
	g_clear_handle_id(&wait->deadline_id, g_source_remove);
	g_clear_object(&wait->inv);
	if (!wait->looking)
		wait_free(wait);
}

/* Takes @error. */
static void
wait_fail(Wait *wait, GError *error)
{
	return_gerror(wait->inv, error);
	wait_end(wait);
}

static gboolean
on_wait_deadline(gpointer user_data)
{
	Wait *wait = user_data;
	gint64 waited = (g_get_monotonic_time() - wait->started) / 1000;

	wait->deadline_id = 0;
	gsurf_control_invocation_return_error(wait->inv, GSURF_CONTROL_ERROR_TIMEOUT,
		"timed out after %.1f s%s%s", (gdouble)waited / 1000.0,
		wait->why != NULL ? "; the script last said: " : "",
		wait->why != NULL ? wait->why : "");
	wait_end(wait);
	return G_SOURCE_REMOVE;
}

static gboolean wait_look(gpointer user_data);

/* Whether the view itself is where it should be; the page is asked only
 * then. */
static gboolean
wait_view_ready(Wait *wait)
{
	const gchar *uri = gsurf_view_get_uri(wait->view);
	gdouble progress;

	if (wait->uri != NULL &&
	    !g_pattern_spec_match_string(wait->uri, uri != NULL ? uri : ""))
		return FALSE;
	if (!wait->load)
		return TRUE;
	/* 0: nothing was ever loaded, or a backend that does not say */
	progress = gsurf_view_get_estimated_load_progress(wait->view);
	return progress <= 0.0 || progress >= 1.0;
}

static void
wait_met(Wait *wait, JsonObject *answer)
{
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	JsonObject *object = json_object_new();
	const gchar *uri = gsurf_view_get_uri(wait->view);

	json_object_set_int_member(object, "view", (gint64)gsurf_view_get_id(wait->view));
	json_object_set_string_member(object, "uri", uri != NULL ? uri : "");
	json_object_set_int_member(object, "waited_ms",
		(g_get_monotonic_time() - wait->started) / 1000);
	if (json_object_has_member(answer, "value"))
		json_object_set_member(object, "value",
			json_node_copy(json_object_get_member(answer, "value")));
	json_node_take_object(node, object);
	gsurf_control_invocation_return_value(wait->inv, node);
	wait_end(wait);
}

static void
wait_looked(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Wait *wait = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(JsonNode) value = NULL;
	GError *failed = NULL;

	text = gsurf_view_call_javascript_finish(GSURF_VIEW(source), result, &error);
	wait->looking = FALSE;
	if (wait->inv == NULL) {
		wait_free(wait);
		return;
	}
	if (wait->js != NULL && gsurf_control_hold_refuses(wait->view, "page.wait", &failed)) {
		wait_fail(wait, failed);
		return;
	}

	/* 1. No answer: what will not change ends the wait, and the rest (a
	 *    document on its way out, a frame that is not there yet) does not. */
	if (text == NULL) {
		if (is_syntax_error(error) && wait->js != NULL && !wait->statements) {
			wait->statements = TRUE;
			wait_look(wait);
			return;
		}
		if (is_syntax_error(error) ||
		    g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CLOSED) ||
		    g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
			gsurf_control_fail_script(wait->inv, error);
			wait_end(wait);
			return;
		}
	} else {
		/* 2. An answer: {met, value, why}. */
		value = parse_answer(text, NULL, &failed);
		if (value == NULL) {
			wait_fail(wait, failed);
			return;
		}
		if (JSON_NODE_HOLDS_OBJECT(value)) {
			JsonObject *answer = json_node_get_object(value);

			/* The page may have moved on while the script ran. */
			if (json_object_get_boolean_member_with_default(answer, "met", FALSE) &&
			    wait_view_ready(wait)) {
				wait_met(wait, answer);
				return;
			}
			g_free(wait->why);
			wait->why = g_strdup(json_object_get_string_member_with_default(answer,
				"why", NULL));
		}
	}
	wait->poll_id = g_timeout_add(WAIT_POLL_MS, wait_look, wait);
}

static gboolean
wait_look(gpointer user_data)
{
	Wait *wait = user_data;
	g_autofree gchar *body = NULL;
	g_autofree gchar *expression = NULL;

	/* 1. Nobody is left to tell. */
	if (gsurf_control_invocation_is_abandoned(wait->inv)) {
		wait->poll_id = 0;
		wait_end(wait);
		return G_SOURCE_REMOVE;
	}
	if (!wait_view_ready(wait)) {
		if (wait->poll_id == 0)
			wait->poll_id = g_timeout_add(WAIT_POLL_MS, wait_look, wait);
		return G_SOURCE_CONTINUE;
	}

	/* 2. Ask the page. */
	wait->poll_id = 0;
	if (wait->js == NULL) {
		body = g_strdup_printf("const args=%s;" WAIT_BODY
			"return JSON.stringify({value:{met:true}});", wait->args);
	} else if (wait->statements) {
		body = g_strdup_printf("const args=%s;" WAIT_BODY "try{const v=await (async()=>{\n"
			"%s\n})();" WAIT_JS_TAIL, wait->args, wait->js);
	} else {
		expression = as_expression(wait->js);
		body = g_strdup_printf("const args=%s;" WAIT_BODY "try{const v=await (\n%s\n);"
			WAIT_JS_TAIL, wait->args, expression);
	}
	wait->looking = TRUE;
	gsurf_view_call_javascript_async(wait->view, wait->frame, wait->require, body, NULL,
		GSURF_JAVASCRIPT_NONE, NULL, wait_looked, wait);
	return G_SOURCE_REMOVE;
}

static void
set_string_or_null(JsonObject *object, const gchar *name, const gchar *value)
{
	if (value != NULL)
		json_object_set_string_member(object, name, value);
	else
		json_object_set_null_member(object, name);
}

static void
m_page_wait(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	g_autoptr(JsonObject) args = NULL;
	g_autofree gchar *frame = NULL;
	GError *error = NULL;
	GsurfView *view;
	const gchar *selector = NULL;
	const gchar *visible = NULL;
	const gchar *gone = NULL;
	const gchar *uri = NULL;
	const gchar *js = NULL;
	gboolean load = FALSE;
	gdouble timeout = WAIT_TIMEOUT_SEC;
	Wait *wait;

	if (gsurf_control_wake_then(server, inv, data, m_page_wait))
		return;
	if (!gsurf_control_arg_string(params, "selector", &selector, &error) ||
	    !gsurf_control_arg_string(params, "visible", &visible, &error) ||
	    !gsurf_control_arg_string(params, "gone", &gone, &error) ||
	    !gsurf_control_arg_string(params, "uri", &uri, &error) ||
	    !gsurf_control_arg_string(params, "js", &js, &error) ||
	    !gsurf_control_arg_bool(params, "load", &load, &error) ||
	    !gsurf_control_arg_double(params, "timeout", &timeout, &error) ||
	    (view = gsurf_control_page(server, params, &frame,
	                               js != NULL ? "running scripts" : NULL, &error)) == NULL ||
	    (js != NULL && gsurf_control_hold_refuses(view, "page.wait", &error))) {
		return_gerror(inv, error);
		return;
	}
	if (selector == NULL && visible == NULL && gone == NULL && uri == NULL && js == NULL &&
	    !load) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"give something to wait for: 'selector', 'visible', 'gone', 'uri', 'load' or "
			"'js'");
		return;
	}
	if (timeout < 0 || timeout > G_MAXUINT / 1000) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'timeout' is a number of seconds (0: wait for ever)");
		return;
	}

	args = json_object_new();
	set_string_or_null(args, "selector", selector);
	set_string_or_null(args, "visible", visible);
	set_string_or_null(args, "gone", gone);
	json_object_set_boolean_member(args, "load", load);
	wait = g_new0(Wait, 1);
	wait->inv = g_object_ref(inv);
	wait->view = g_object_ref(view);
	wait->frame = g_steal_pointer(&frame);
	/* only a frame that must hold something can be picked by it */
	wait->require = g_strdup(selector != NULL ? selector : visible);
	wait->uri = uri != NULL ? g_pattern_spec_new(uri) : NULL;
	wait->load = load;
	wait->js = g_strdup(js);
	wait->args = object_literal(args);
	wait->started = g_get_monotonic_time();
	if (timeout > 0)
		wait->deadline_id = g_timeout_add((guint)(timeout * 1000), on_wait_deadline, wait);
	wait_look(wait);
}

/* ------------------------------------------------------------------ */
/* page.request                                                        */
/* ------------------------------------------------------------------ */

/* The script world requests run in: not the page's, so the page sees
 * neither the headers nor the answer, and its CSP does not decide where
 * they may go. */
#define REQUEST_WORLD "gsurf-request"

/* How long the engine has to say why a request failed. */
#define REQUEST_REASON_MS (150)

/* fetch() drops these without a word, so asking for one is an error. */
static const gchar *const forbidden_headers[] = {
	"accept-charset", "accept-encoding", "access-control-request-headers",
	"access-control-request-method", "access-control-request-private-network",
	"connection", "content-length", "cookie", "cookie2", "date", "dnt", "expect", "host",
	"keep-alive", "origin", "referer", "set-cookie", "te", "trailer", "transfer-encoding",
	"upgrade", "via", NULL
};

/*
 * The request. A body that reads as text in the charset it says (UTF-8
 * when it says none) is text; anything else, or text with a NUL, which
 * would not survive, is base64.
 */
#define REQUEST_BODY \
	"try{" \
	"const o={method:args.method,headers:args.headers,credentials:args.credentials};" \
	"if(args.body!==null)o.body=args.body;" \
	"if(args.body_base64!==null)o.body=Uint8Array.from(atob(args.body_base64)," \
	"(c)=>c.charCodeAt(0));" \
	"const t=performance.now();const r=await fetch(args.url,o);" \
	"const b=new Uint8Array(await r.arrayBuffer());const ms=performance.now()-t;" \
	"const h={};r.headers.forEach((v,k)=>{h[k]=v;});" \
	"const v={url:r.url||args.url,status:r.status,status_text:r.statusText,ok:r.ok," \
	"redirected:r.redirected,type:r.type,headers:h,bytes:b.length," \
	"duration_ms:Math.round(ms)};" \
	"let s=null;try{const m=/charset=\"?([^\";]+)/i.exec(h['content-type']||'');" \
	"s=new TextDecoder(m?m[1].trim():'utf-8',{fatal:true}).decode(b);" \
	"if(s.indexOf('\\u0000')>=0)s=null;}catch(e){s=null;}" \
	"if(s!==null)v.body=s;else{let x='';for(let i=0;i<b.length;i+=32768)" \
	"x+=String.fromCharCode.apply(null,b.subarray(i,i+32768));v.body_base64=btoa(x);}" \
	"return JSON.stringify({value:v});" \
	"}catch(e){return JSON.stringify({error:String(e)});}"

typedef struct {
	GsurfControlInvocation *inv;
	GsurfView              *view;       /* ref */
	gchar                  *url;
	gchar                  *method;
	gboolean                ignore_cors;
	gint64                  id;         /* the engine's request; 0: not seen */
	gchar                  *reason;     /* why the engine failed it */
	gboolean                cors;
	gchar                  *message;    /* what the script said */
} Request;

static void on_request_network(GsurfView *view, const gchar *event, const gchar *json,
                               gpointer user_data);

static void
request_free(Request *request)
{
	g_signal_handlers_disconnect_by_func(request->view, on_request_network, request);
	gsurf_view_stop_network_capture(request->view, FALSE);
	g_object_unref(request->inv);
	g_object_unref(request->view);
	g_free(request->url);
	g_free(request->method);
	g_free(request->reason);
	g_free(request->message);
	g_free(request);
}

/*
 * A failed fetch() says "Load failed" and no more; the engine's own event
 * for the same request has the reason.
 */
static void
on_request_network(GsurfView *view, const gchar *event, const gchar *json, gpointer user_data)
{
	Request *request = user_data;
	g_autoptr(JsonNode) node = json_from_string(json, NULL);
	JsonObject *object = json_node_get_object(node);

	(void)view;
	if (g_strcmp0(event, "request") == 0 && request->id == 0 &&
	    g_strcmp0(json_object_get_string_member(object, "uri"), request->url) == 0 &&
	    g_strcmp0(json_object_get_string_member(object, "method"), request->method) == 0) {
		request->id = json_object_get_int_member(object, "request");
	} else if (g_strcmp0(event, "failed") == 0 && request->id != 0 &&
	           json_object_get_int_member(object, "request") == request->id) {
		g_free(request->reason);
		request->reason = g_strdup(json_object_get_string_member(object, "error"));
		request->cors = json_object_get_boolean_member(object, "cors");
	}
}

static gboolean
request_failed(gpointer user_data)
{
	Request *request = user_data;

	if (request->cors)
		gsurf_control_invocation_return_error(request->inv, GSURF_CONTROL_ERROR_FAILED,
			"CORS refused the answer: %s ('ignore_cors' reads it all the same)",
			request->reason);
	else
		gsurf_control_invocation_return_error(request->inv, GSURF_CONTROL_ERROR_FAILED,
			"the request failed: %s",
			request->reason != NULL ? request->reason : request->message);
	request_free(request);
	return G_SOURCE_REMOVE;
}

static void
request_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Request *request = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(JsonNode) root = NULL;
	GError *failed = NULL;
	JsonObject *object;

	text = gsurf_view_call_javascript_finish(GSURF_VIEW(source), result, &error);
	if (gsurf_control_hold_refuses(request->view, "page.request", &failed)) {
		return_gerror(request->inv, failed);
		request_free(request);
		return;
	}
	if (text == NULL) {
		gsurf_control_fail_script(request->inv, error);
		request_free(request);
		return;
	}
	root = json_from_string(text, NULL);
	object = root != NULL && JSON_NODE_HOLDS_OBJECT(root) ? json_node_get_object(root) : NULL;
	if (object != NULL && json_object_has_member(object, "value")) {
		JsonObject *value = json_object_get_object_member(object, "value");

		json_object_set_string_member(value, "cors",
			request->ignore_cors ? "ignored" : "enforced");
		gsurf_control_invocation_return_value(request->inv,
			json_node_copy(json_object_get_member(object, "value")));
		request_free(request);
		return;
	}
	request->message = g_strdup(object != NULL
		? json_object_get_string_member_with_default(object, "error", "no reason given")
		: "unreadable answer");
	/* The engine's reason comes by another way and may be behind. */
	if (request->reason == NULL && !request->ignore_cors)
		g_timeout_add(REQUEST_REASON_MS, request_failed, request);
	else
		request_failed(request);
}

/* The 'headers' parameter: an object of strings without the names fetch()
 * ignores. */
static gboolean
check_headers(JsonObject *params, GError **error)
{
	JsonNode *node = json_object_get_member(params, "headers");
	g_autoptr(GList) names = NULL;
	GList *l;

	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
		return TRUE;
	if (!JSON_NODE_HOLDS_OBJECT(node)) {
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'headers' must be an object: {name: value}");
		return FALSE;
	}
	names = json_object_get_members(json_node_get_object(node));
	for (l = names; l != NULL; l = l->next) {
		g_autofree gchar *lower = g_ascii_strdown(l->data, -1);
		JsonNode *value = json_object_get_member(json_node_get_object(node), l->data);

		if (!JSON_NODE_HOLDS_VALUE(value) || json_node_get_value_type(value) != G_TYPE_STRING) {
			g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"the value of header '%s' must be a string", (const gchar *)l->data);
			return FALSE;
		}
		if (g_strv_contains(forbidden_headers, lower) || g_str_has_prefix(lower, "sec-") ||
		    g_str_has_prefix(lower, "proxy-")) {
			g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
				"the browser sets the header '%s' itself and lets no request change it%s",
				(const gchar *)l->data, g_strcmp0(lower, "cookie") == 0
					? " ('credentials': \"include\" sends the session's cookies)" : "");
			return FALSE;
		}
	}
	return TRUE;
}

static void
m_page_request(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	static const gchar *const modes[] = { "same-origin", "include", "omit", NULL };
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	g_autoptr(JsonObject) args = NULL;
	g_autofree gchar *upper = NULL;
	g_autofree gchar *literal_args = NULL;
	g_autofree gchar *body_js = NULL;
	g_autofree gchar *resolved = NULL;
	g_autoptr(GUri) parsed = NULL;
	GError *error = NULL;
	GsurfView *view;
	const gchar *url = NULL;
	const gchar *method = NULL;
	const gchar *body = NULL;
	const gchar *body_base64 = NULL;
	const gchar *credentials = NULL;
	const gchar *page;
	gboolean ignore_cors = FALSE;
	JsonNode *headers;
	Request *request;

	if (gsurf_control_wake_then(server, inv, data, m_page_request))
		return;
	if (!gsurf_control_arg_string(params, "url", &url, &error) ||
	    !gsurf_control_arg_string(params, "method", &method, &error) ||
	    !gsurf_control_arg_string(params, "body", &body, &error) ||
	    !gsurf_control_arg_string(params, "body_base64", &body_base64, &error) ||
	    !gsurf_control_arg_string(params, "credentials", &credentials, &error) ||
	    !gsurf_control_arg_bool(params, "ignore_cors", &ignore_cors, &error) ||
	    !check_headers(params, &error) ||
	    (view = gsurf_control_page(server, params, NULL, "sending requests", &error)) == NULL ||
	    gsurf_control_hold_refuses(view, "page.request", &error)) {
		return_gerror(inv, error);
		return;
	}

	/* 1. The address, relative to the page's. */
	page = gsurf_view_get_uri(view);
	if (url != NULL && *url != '\0')
		resolved = page != NULL && *page != '\0'
			? g_uri_resolve_relative(page, url, G_URI_FLAGS_ENCODED | G_URI_FLAGS_PARSE_RELAXED,
				NULL)
			: g_strdup(url);
	if (resolved != NULL)
		parsed = g_uri_parse(resolved, G_URI_FLAGS_ENCODED | G_URI_FLAGS_PARSE_RELAXED, NULL);
	if (parsed == NULL || (g_strcmp0(g_uri_get_scheme(parsed), "http") != 0 &&
	                       g_strcmp0(g_uri_get_scheme(parsed), "https") != 0)) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'url' must be an http or https address, or relative to a page that has one");
		return;
	}
	if (body != NULL && body_base64 != NULL) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"give 'body' or 'body_base64', not both");
		return;
	}
	if (credentials == NULL)
		credentials = modes[0];
	if (!g_strv_contains(modes, credentials)) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'credentials' is \"same-origin\", \"include\" or \"omit\"");
		return;
	}
	if (method == NULL || *method == '\0')
		method = body != NULL || body_base64 != NULL ? "POST" : "GET";
	upper = g_ascii_strup(method, -1);

	/* 2. The function's parameters. */
	args = json_object_new();
	json_object_set_string_member(args, "url", resolved);
	json_object_set_string_member(args, "method", upper);
	json_object_set_string_member(args, "credentials", credentials);
	set_string_or_null(args, "body", body);
	set_string_or_null(args, "body_base64", body_base64);
	headers = json_object_get_member(params, "headers");
	if (headers != NULL && JSON_NODE_HOLDS_OBJECT(headers))
		json_object_set_member(args, "headers", json_node_copy(headers));
	else
		json_object_set_object_member(args, "headers", json_object_new());
	literal_args = object_literal(args);
	body_js = g_strconcat("const args=", literal_args, ";" REQUEST_BODY, NULL);

	/* 3. Send it, listening to what the engine says about it. */
	request = g_new0(Request, 1);
	request->inv = g_object_ref(inv);
	request->view = g_object_ref(view);
	request->url = g_steal_pointer(&resolved);
	request->method = g_steal_pointer(&upper);
	request->ignore_cors = ignore_cors;
	g_signal_connect(view, "network-event", G_CALLBACK(on_request_network), request);
	gsurf_view_start_network_capture(view, FALSE);
	gsurf_view_call_javascript_async(view, NULL, NULL, body_js,
		ignore_cors ? NULL : REQUEST_WORLD,
		ignore_cors ? GSURF_JAVASCRIPT_IGNORE_CORS : GSURF_JAVASCRIPT_NONE, NULL,
		request_done, request);
}

/* ------------------------------------------------------------------ */
/* page.select, page.check, page.upload                                */
/* ------------------------------------------------------------------ */

#define FIELD_HEAD \
	"try{const e=document.querySelector(args.selector);" \
	"if(!e)return JSON.stringify({missing:true});" \
	"const fail=(m)=>JSON.stringify({error:m});" \
	"const fire=()=>{e.dispatchEvent(new Event('input',{bubbles:true,composed:true}));" \
	"e.dispatchEvent(new Event('change',{bubbles:true}));};"
#define FIELD_TAIL \
	"}catch(x){return JSON.stringify({error:String(x)});}"

/* An option is named by its value, else by what it shows. */
#define SELECT_BODY FIELD_HEAD \
	"if(e.tagName!=='SELECT')return fail('not a <select>: '+args.selector);" \
	"if(args.values.length>1&&!e.multiple)return fail('this list takes one value');" \
	"const all=Array.from(e.options),picked=[];for(const w of args.values){" \
	"const o=all.find((x)=>x.value===w)||all.find((x)=>x.label.trim()===w.trim()" \
	"||x.text.trim()===w.trim());" \
	"if(!o)return fail('no option '+JSON.stringify(w)+' (there are: '" \
	"+all.map((x)=>JSON.stringify(x.value)).join(', ')+')');picked.push(o);}" \
	"e.focus();if(e.multiple)all.forEach((o)=>{o.selected=picked.includes(o);});" \
	"else picked[0].selected=true;fire();" \
	"return JSON.stringify({value:{selected:picked.map((o)=>({value:o.value," \
	"label:o.label}))}});" FIELD_TAIL

/* A click, as a person's: the page's own handlers run, and may refuse. */
#define CHECK_BODY FIELD_HEAD \
	"const r=e.getAttribute('role'),n=e.tagName==='INPUT'&&(e.type==='checkbox'" \
	"||e.type==='radio');" \
	"if(!n&&!['checkbox','switch','radio','menuitemcheckbox','menuitemradio'].includes(r))" \
	"return fail('not a checkbox, radio button or switch: '+args.selector);" \
	"const on=()=>n?e.checked:e.getAttribute('aria-checked')==='true';" \
	"const was=on();if(was!==args.checked){" \
	"if(!args.checked&&(n?e.type==='radio':r==='radio'))" \
	"return fail('a radio button is turned off by turning on another');" \
	"e.click();await new Promise((f)=>setTimeout(f,0));" \
	"if(on()!==args.checked)return fail('the page did not take it: '+args.selector);}" \
	"return JSON.stringify({value:{checked:args.checked,changed:was!==args.checked}});" \
	FIELD_TAIL

#define UPLOAD_BODY FIELD_HEAD \
	"if(e.tagName!=='INPUT'||e.type!=='file')" \
	"return fail('not a file field: '+args.selector);" \
	"if(args.files.length>1&&!e.multiple)return fail('this field takes one file');" \
	"const t=new DataTransfer();for(const f of args.files)t.items.add(new File([" \
	"Uint8Array.from(atob(f.data),(c)=>c.charCodeAt(0))],f.name,{type:f.type}));" \
	"e.files=t.files;fire();return JSON.stringify({value:{files:Array.from(e.files)" \
	".map((f)=>({name:f.name,bytes:f.size,type:f.type}))}});" FIELD_TAIL

/* All the files of one page.upload together. */
#define UPLOAD_LIMIT (32 * 1024 * 1024)

typedef struct {
	GsurfControlInvocation *inv;
	gchar                  *selector;
} FieldRun;

static void
field_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	FieldRun *run = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	GError *failed = NULL;
	JsonNode *value;

	text = gsurf_view_call_javascript_finish(GSURF_VIEW(source), result, &error);
	if (text == NULL) {
		gsurf_control_fail_script(run->inv, error);
	} else {
		value = parse_answer(text, run->selector, &failed);
		if (value == NULL)
			return_gerror(run->inv, failed);
		else
			gsurf_control_invocation_return_value(run->inv, value);
	}
	g_object_unref(run->inv);
	g_free(run->selector);
	g_free(run);
}

/* The view, frame and selector every field method starts with. */
static GsurfView *
field_target(GsurfControlServer *server, JsonObject *params, gchar **frame,
             const gchar **selector, GError **error)
{
	*selector = NULL;
	if (!gsurf_control_arg_string(params, "selector", selector, error))
		return NULL;
	if (*selector == NULL || **selector == '\0') {
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"missing 'selector'");
		return NULL;
	}
	return gsurf_control_page(server, params, frame, "driving the page", error);
}

static void
field_run(GsurfControlInvocation *inv, GsurfView *view, const gchar *frame,
          const gchar *selector, JsonObject *args, const gchar *script)
{
	g_autofree gchar *text = NULL;
	g_autofree gchar *body = NULL;
	FieldRun *run = g_new0(FieldRun, 1);

	json_object_set_string_member(args, "selector", selector);
	text = object_literal(args);
	body = g_strconcat("const args=", text, ";", script, NULL);
	run->inv = g_object_ref(inv);
	run->selector = g_strdup(selector);
	gsurf_view_call_javascript_async(view, frame, frame != NULL ? selector : NULL, body, NULL,
		GSURF_JAVASCRIPT_NONE, NULL, field_done, run);
}

/* A parameter that is one string or an array of them, as an array. */
static JsonArray *
arg_strings(JsonObject *params, const gchar *name, GError **error)
{
	JsonNode *node = json_object_get_member(params, name);
	g_autoptr(JsonArray) list = json_array_new();
	guint i;

	if (node != NULL && JSON_NODE_HOLDS_VALUE(node) &&
	    json_node_get_value_type(node) == G_TYPE_STRING) {
		json_array_add_string_element(list, json_node_get_string(node));
		return g_steal_pointer(&list);
	}
	if (node == NULL || !JSON_NODE_HOLDS_ARRAY(node))
		goto bad;
	for (i = 0; i < json_array_get_length(json_node_get_array(node)); i++) {
		JsonNode *one = json_array_get_element(json_node_get_array(node), i);

		if (!JSON_NODE_HOLDS_VALUE(one) || json_node_get_value_type(one) != G_TYPE_STRING)
			goto bad;
		json_array_add_string_element(list, json_node_get_string(one));
	}
	if (json_array_get_length(list) > 0)
		return g_steal_pointer(&list);
bad:
	g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
		"'%s' must be a string or an array of strings", name);
	return NULL;
}

static void
m_page_select(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	g_autoptr(JsonObject) args = json_object_new();
	g_autofree gchar *frame = NULL;
	GError *error = NULL;
	GsurfView *view;
	JsonArray *values;
	const gchar *selector;

	if (gsurf_control_wake_then(server, inv, data, m_page_select))
		return;
	view = field_target(server, params, &frame, &selector, &error);
	if (view == NULL || (values = arg_strings(params, "value", &error)) == NULL) {
		return_gerror(inv, error);
		return;
	}
	json_object_set_array_member(args, "values", values);
	field_run(inv, view, frame, selector, args, SELECT_BODY);
}

static void
m_page_check(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	g_autoptr(JsonObject) args = json_object_new();
	g_autofree gchar *frame = NULL;
	GError *error = NULL;
	GsurfView *view;
	gboolean checked = TRUE;
	const gchar *selector;

	if (gsurf_control_wake_then(server, inv, data, m_page_check))
		return;
	view = field_target(server, params, &frame, &selector, &error);
	if (view == NULL || !gsurf_control_arg_bool(params, "checked", &checked, &error)) {
		return_gerror(inv, error);
		return;
	}
	json_object_set_boolean_member(args, "checked", checked);
	field_run(inv, view, frame, selector, args, CHECK_BODY);
}

/* Adds the file at @path to @files; @left is what may still be read. */
static gboolean
add_file(JsonArray *files, const gchar *path, gsize *left, GError **error)
{
	g_autofree gchar *data = NULL;
	g_autofree gchar *encoded = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *type = NULL;
	g_autofree gchar *mime = NULL;
	g_autoptr(GError) failed = NULL;
	JsonObject *file;
	GStatBuf info;
	gsize length = 0;

	if (!g_path_is_absolute(path)) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"'%s' is not an absolute path", path);
		return FALSE;
	}
	/* Regular files only: opening a pipe would stop the browser. */
	if (g_stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no such file: %s", path);
		return FALSE;
	}
	if ((guint64)info.st_size > *left) {
		g_set_error(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_FAILED,
			"more than %d MiB to upload at once", UPLOAD_LIMIT / (1024 * 1024));
		return FALSE;
	}
	if (!g_file_get_contents(path, &data, &length, &failed)) {
		g_set_error_literal(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_FAILED,
			failed->message);
		return FALSE;
	}
	*left -= MIN(*left, length);
	encoded = g_base64_encode((const guchar *)data, length);
	name = g_path_get_basename(path);
	type = g_content_type_guess(name, (const guchar *)data, MIN(length, 4096), NULL);
	mime = g_content_type_get_mime_type(type);
	file = json_object_new();
	json_object_set_string_member(file, "name", name);
	json_object_set_string_member(file, "type",
		mime != NULL ? mime : "application/octet-stream");
	json_object_set_string_member(file, "data", encoded);
	json_array_add_object_element(files, file);
	return TRUE;
}

static void
m_page_upload(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	g_autoptr(JsonObject) args = json_object_new();
	g_autoptr(JsonArray) paths = NULL;
	g_autoptr(JsonArray) files = json_array_new();
	g_autofree gchar *frame = NULL;
	GError *error = NULL;
	GsurfView *view;
	const gchar *selector;
	gsize left = UPLOAD_LIMIT;
	guint i;

	if (gsurf_control_wake_then(server, inv, data, m_page_upload))
		return;
	view = field_target(server, params, &frame, &selector, &error);
	if (view == NULL || (paths = arg_strings(params, "files", &error)) == NULL) {
		return_gerror(inv, error);
		return;
	}
	for (i = 0; i < json_array_get_length(paths); i++) {
		if (!add_file(files, json_array_get_string_element(paths, i), &left, &error)) {
			return_gerror(inv, error);
			return;
		}
	}
	json_object_set_array_member(args, "files", g_steal_pointer(&files));
	field_run(inv, view, frame, selector, args, UPLOAD_BODY);
}

/* ------------------------------------------------------------------ */
/* cookies.list                                                        */
/* ------------------------------------------------------------------ */

static void
cookies_listed(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GsurfControlInvocation) inv = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;

	json = gsurf_view_list_cookies_finish(GSURF_VIEW(source), result, &error);
	if (json == NULL)
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED, "%s",
			error->message);
	else
		gsurf_control_invocation_return_value(inv, json_from_string(json, NULL));
}

/* The jar is the container's, not the page's: a secret held by any page
 * that shares it holds it. */
static gboolean
jar_hold_refuses(GsurfControlServer *server, GsurfView *view, GError **error)
{
	GsurfWindow *window = gsurf_control_server_get_window(server);
	const gchar *container = gsurf_view_get_container_id(view);
	guint i;

	if (gsurf_control_hold_refuses(view, "cookies.list", error))
		return TRUE;
	for (i = 0; window != NULL && i < gsurf_window_get_n_views(window); i++) {
		GsurfView *other = gsurf_window_get_nth_view(window, i);

		if (g_strcmp0(gsurf_view_get_container_id(other), container) == 0 &&
		    gsurf_control_hold_refuses(other, "cookies.list", error))
			return TRUE;
	}
	return FALSE;
}

static void
m_cookies_list(GsurfControlServer *server, GsurfControlInvocation *inv, gpointer data)
{
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	GError *error = NULL;
	GsurfView *view;
	const gchar *uri = NULL;
	gboolean all = FALSE;

	(void)data;
	if (!gsurf_control_arg_string(params, "uri", &uri, &error) ||
	    !gsurf_control_arg_bool(params, "all", &all, &error) ||
	    (view = gsurf_control_page(server, params, NULL, "reading cookies", &error)) == NULL ||
	    jar_hold_refuses(server, view, &error)) {
		return_gerror(inv, error);
		return;
	}
	if (all && uri != NULL) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS, "give 'uri' or 'all', not both");
		return;
	}
	if (!all && uri == NULL)
		uri = gsurf_view_get_uri(view);
	if (!all && (uri == NULL || (!g_str_has_prefix(uri, "http://") &&
	                             !g_str_has_prefix(uri, "https://")))) {
		return_error(inv, GSURF_CONTROL_ERROR_INVALID_PARAMS,
			"only http and https addresses have cookies ('all': true lists the whole jar)");
		return;
	}
	gsurf_view_list_cookies_async(view, all ? NULL : uri, NULL, cookies_listed,
		g_object_ref(inv));
}

/* ------------------------------------------------------------------ */
/* Registration                                                        */
/* ------------------------------------------------------------------ */

#define VIEW_DOC "view?: id, index?: int (default: the active view)"
#define FRAME_DOC "frame?: id | string"

void
gsurf_control_automation_register(GsurfControlServer *server)
{
	gsurf_control_server_add_method(server, "page.wait",
		"Answer once everything asked for holds at the same time: 'selector' matches "
		"something, 'visible' something that is shown, 'gone' nothing that is shown, the "
		"address matches the glob 'uri', the page has finished loading ('load'), 'js' gives a "
		"true value (awaited; what it throws counts as not yet). After 'timeout' seconds: "
		"error -32004. Returns {view, uri, waited_ms, value (of 'js')}",
		"{selector?: string, visible?: string, gone?: string, uri?: string, load?: bool, "
		"js?: string, timeout?: number (default 30; 0: for ever), " FRAME_DOC ", " VIEW_DOC
		"}", m_page_wait, NULL, NULL);
	gsurf_control_server_add_method(server, "page.request",
		"Send an HTTP request as the page would: its origin, its cookies, CORS. 'ignore_cors' "
		"sends it from a hidden document without CORS. Returns {url, status, status_text, ok, "
		"redirected, type, headers, body | body_base64, bytes, duration_ms, cors: "
		"\"enforced\"|\"ignored\"}. Refused in kiosk mode",
		"{url: string, method?: string, headers?: {name: value}, body?: string, body_base64?: "
		"string, credentials?: \"same-origin\"|\"include\"|\"omit\", ignore_cors?: bool, "
		VIEW_DOC "}", m_page_request, NULL, NULL);
	gsurf_control_server_add_method(server, "page.select",
		"Choose in a <select> by an option's value or label; returns {selected: [{value, "
		"label}]}. Refused in kiosk mode",
		"{selector: string, value: string | [string], " FRAME_DOC ", " VIEW_DOC "}",
		m_page_select, NULL, NULL);
	gsurf_control_server_add_method(server, "page.check",
		"Set a checkbox, radio button or switch, clicking it when it differs; returns "
		"{checked, changed}. Refused in kiosk mode",
		"{selector: string, checked?: bool (default true), " FRAME_DOC ", " VIEW_DOC "}",
		m_page_check, NULL, NULL);
	gsurf_control_server_add_method(server, "page.upload",
		"Put files into a file field (absolute paths, 32 MiB together); returns {files: "
		"[{name, bytes, type}]}. Refused in kiosk mode",
		"{selector: string, files: string | [string], " FRAME_DOC ", " VIEW_DOC "}",
		m_page_upload, NULL, NULL);
	gsurf_control_server_add_method(server, "cookies.list",
		"The cookies of a view's container, HttpOnly ones and every value included: those for "
		"'uri' (default: the page's address) or 'all' of them. [{name, value, domain, path, "
		"expires, secure, http_only, same_site}]. Refused in kiosk mode",
		"{uri?: string, all?: bool, " VIEW_DOC "}", m_cookies_list, NULL, NULL);
}
