/*
 * gsurf-view-automation.c - Drive a page from a program: async scripts,
 * the cookie jar, the page's requests
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The backend-neutral half: what a backend does is in its vfuncs
 * (src/backend/webkit/gsurf-webkit-automation.c for the WebKit family).
 * Scripts in a frame go through the frames module's extension, like
 * gsurf_view_run_javascript_in_frame_async(); bodies of fetch() and
 * XMLHttpRequest calls come from a script of our own in the page, since no
 * engine interface gives them.
 */

#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include "core/gsurf-view-automation.h"
#include "core/gsurf-view-frames.h"

/* --- async scripts --- */

/* A frame's value: the extension answered once the promise settled. */
static void
frame_called(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	GError *error = NULL;
	gchar *text;

	text = gsurf_view_run_javascript_in_frame_finish(GSURF_VIEW(source), result, NULL, NULL,
		NULL, &error);
	if (text == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, text, g_free);
}

void
gsurf_view_call_javascript_async(GsurfView *self, const gchar *frame, const gchar *require,
                                 const gchar *body, const gchar *world,
                                 GsurfJavascriptFlags flags, GCancellable *cancellable,
                                 GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;
	GTask *task;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(body != NULL);
	g_return_if_fail(frame == NULL || (world == NULL && flags == GSURF_JAVASCRIPT_NONE));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_call_javascript_async);

	/* 1. A frame: the extension waits for a promise, so call the function. */
	if (frame != NULL) {
		g_autofree gchar *script = g_strconcat("(async function(){", body, "\n})()", NULL);

		gsurf_view_run_javascript_in_frame_async(self, frame, require, script, cancellable,
			frame_called, task);
		return;
	}

	/* 2. The main frame: the backend. */
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->call_javascript == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"this backend runs no async scripts");
		g_object_unref(task);
		return;
	}
	klass->call_javascript(self, body, world, flags, task);
}

gchar *
gsurf_view_call_javascript_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/* --- cookies --- */

void
gsurf_view_list_cookies_async(GsurfView *self, const gchar *uri, GCancellable *cancellable,
                              GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;
	GTask *task;

	g_return_if_fail(GSURF_IS_VIEW(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_list_cookies_async);
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->list_cookies == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"Cookies not supported by this backend");
		g_object_unref(task);
		return;
	}
	klass->list_cookies(self, uri, task);
}

gchar *
gsurf_view_list_cookies_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

/* --- a document without CORS --- */

gboolean
gsurf_view_reload_ignoring_cors(GsurfView *self, gboolean bypass_cache)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->reload_ignoring_cors != NULL &&
		klass->reload_ignoring_cors(self, bypass_cache);
}

/* --- network capture --- */

/* The handler the page script posts to and the tag it is injected under. */
#define BODY_HANDLER "gsurfNetworkBody"
#define BODY_TAG     "gsurf-network-bodies"

/* Longer bodies are cut, in characters. */
#define BODY_LIMIT "262144"

/*
 * The body hook. It wraps fetch() and XMLHttpRequest once per document
 * and posts {method, url, status, request, response, *_truncated} after
 * each answer. A body that is not text is described, not copied; an event
 * stream never ends, so its body is not read. Every step is guarded: the
 * page's own call must behave as if the hook were not there.
 */
#define BODY_SCRIPT \
	"(function(){'use strict';var K='__gsurfNetworkBodies',w=window;" \
	"if(w[K]){w[K].on=true;return;}var S={on:true};" \
	"Object.defineProperty(w,K,{value:S,enumerable:false});" \
	"var h;try{h=w.webkit.messageHandlers." BODY_HANDLER ";}catch(e){}if(!h)return;" \
	"var L=" BODY_LIMIT ";" \
	"function post(o){if(!S.on)return;try{['request','response'].forEach(function(k){" \
	"if(typeof o[k]==='string'&&o[k].length>L){o[k]=o[k].slice(0,L);o[k+'_truncated']=true;}});" \
	"h.postMessage(JSON.stringify(o));}catch(e){}}" \
	"function size(n,t){return '['+(t||'binary')+', '+n+' bytes]';}" \
	"function text(b){try{if(b===null||b===undefined)return Promise.resolve(null);" \
	"if(typeof b==='string')return Promise.resolve(b);" \
	"if(b instanceof URLSearchParams)return Promise.resolve(b.toString());" \
	"if(b instanceof FormData){var l=[];b.forEach(function(v,k){" \
	"l.push(k+'='+(typeof v==='string'?v:'[file '+v.name+', '+v.size+' bytes]'));});" \
	"return Promise.resolve(l.join('\\n'));}" \
	"if(b instanceof Blob)return /^text\\/|json|xml|urlencoded/.test(b.type)?b.text()" \
	":Promise.resolve(size(b.size,b.type));" \
	"if(b instanceof ArrayBuffer||ArrayBuffer.isView(b)){try{return Promise.resolve(" \
	"new TextDecoder('utf-8',{fatal:true}).decode(b));}catch(e){" \
	"return Promise.resolve(size(b.byteLength));}}" \
	"return Promise.resolve('['+Object.prototype.toString.call(b).slice(8,-1)+']');" \
	"}catch(e){return Promise.resolve(null);}}" \
	"function textual(t){return !t||/^text\\/|json|xml|javascript|urlencoded/i.test(t);}" \
	"var F=w.fetch;if(F)w.fetch=function(i,o){var r,q=Promise.resolve(null),m='GET',u='';" \
	"try{var R=(typeof Request!=='undefined'&&i instanceof Request);" \
	"m=String((o&&o.method)||(R?i.method:'GET')).toUpperCase();" \
	"u=new URL(R?i.url:String(i),document.baseURI).href;" \
	"if(S.on)q=(o&&o.body!==undefined&&o.body!==null)?text(o.body)" \
	":(R&&i.body!==null&&!i.bodyUsed&&m!=='GET'&&m!=='HEAD')?i.clone().text():q;}catch(e){}" \
	"q=q.catch(function(){return null;});" \
	"r=F.apply(this,arguments);if(S.on)r.then(function(a){try{" \
	"var t=a.headers.get('content-type')||'';" \
	"var b=/event-stream/i.test(t)?Promise.resolve('[event stream]')" \
	":textual(t)?a.clone().text():a.clone().arrayBuffer().then(function(x){" \
	"return size(x.byteLength,t);});" \
	"Promise.all([q,b]).then(function(x){post({method:m,url:u,status:a.status," \
	"request:x[0],response:x[1]});},function(){});}catch(e){}},function(){});return r;};" \
	"var X=w.XMLHttpRequest;if(X){var P=X.prototype,O=P.open,D=P.send,M=new WeakMap();" \
	"P.open=function(m,u){try{M.set(this,{m:String(m).toUpperCase()," \
	"u:new URL(String(u),document.baseURI).href});}catch(e){}return O.apply(this,arguments);};" \
	"P.send=function(b){var x=this,c=M.get(x);if(c&&S.on){var q=text(b);" \
	"x.addEventListener('loadend',function(){var s=null;try{var t=x.responseType;" \
	"s=(t===''||t==='text')?x.responseText:t==='json'?JSON.stringify(x.response)" \
	":x.response?size(x.response.byteLength||x.response.size||0,t):null;}catch(e){}" \
	"q.then(function(r){post({method:c.m,url:c.u,status:x.status,request:r,response:s});}," \
	"function(){});},{once:true});}return D.apply(this,arguments);};}" \
	"})();"

/* The current document's hook goes quiet; the next one has none. */
#define BODY_STOP_SCRIPT \
	"(function(){var s=window.__gsurfNetworkBodies;if(s)s.on=false;})()"

typedef struct {
	guint    captures;   /* running captures */
	guint    bodies;     /* ... of them with bodies */
	gboolean listening;  /* the page's messages are connected */
} Capture;

static Capture *
capture_of(GsurfView *self)
{
	static GQuark quark = 0;
	Capture *capture;

	if (quark == 0)
		quark = g_quark_from_static_string("gsurf-network-capture");
	capture = g_object_get_qdata(G_OBJECT(self), quark);
	if (capture == NULL) {
		capture = g_new0(Capture, 1);
		g_object_set_qdata_full(G_OBJECT(self), quark, capture, g_free);
	}
	return capture;
}

/* Copies @from's string member @name to @to as @as (null otherwise). */
static void
copy_text(JsonObject *from, JsonObject *to, const gchar *name, const gchar *as)
{
	JsonNode *node = json_object_get_member(from, name);

	if (node != NULL && JSON_NODE_HOLDS_VALUE(node) &&
	    json_node_get_value_type(node) == G_TYPE_STRING)
		json_object_set_string_member(to, as, json_node_get_string(node));
	else
		json_object_set_null_member(to, as);
}

/*
 * A body from the page. The page can post anything here, so only the
 * members we know are taken, each as the type it must have.
 */
static void
on_body_message(GsurfView *self, const gchar *name, const gchar *json, gpointer user_data)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(JsonParser) inner = json_parser_new();
	g_autoptr(JsonObject) out = NULL;
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *text = NULL;
	static const gchar *const cut[] = { "request_truncated", "response_truncated", NULL };
	JsonObject *in;
	JsonNode *node;
	guint i;

	(void)name;
	(void)user_data;
	if (json == NULL || capture_of(self)->bodies == 0)
		return;

	/* 1. The message is a JSON string holding the object. */
	if (!json_parser_load_from_data(parser, json, -1, NULL))
		return;
	node = json_parser_get_root(parser);
	if (node != NULL && JSON_NODE_HOLDS_VALUE(node) &&
	    json_node_get_value_type(node) == G_TYPE_STRING) {
		if (!json_parser_load_from_data(inner, json_node_get_string(node), -1, NULL))
			return;
		node = json_parser_get_root(inner);
	}
	if (node == NULL || !JSON_NODE_HOLDS_OBJECT(node))
		return;
	in = json_node_get_object(node);

	/* 2. The event. */
	out = json_object_new();
	copy_text(in, out, "method", "method");
	copy_text(in, out, "url", "uri");
	node = json_object_get_member(in, "status");
	json_object_set_int_member(out, "status",
		node != NULL && JSON_NODE_HOLDS_VALUE(node) ? json_node_get_int(node) : 0);
	copy_text(in, out, "request", "request_body");
	copy_text(in, out, "response", "response_body");
	for (i = 0; cut[i] != NULL; i++)
		if (json_object_has_member(in, cut[i]))
			json_object_set_boolean_member(out, i == 0 ? "request_truncated"
			                                           : "response_truncated", TRUE);
	root = json_node_new(JSON_NODE_OBJECT);
	json_node_set_object(root, out);
	text = json_to_string(root, FALSE);
	gsurf_view_emit_network_event(self, "body", text);
}

static void
start_bodies(GsurfView *self, Capture *capture)
{
	if (!capture->listening) {
		capture->listening = TRUE;
		g_signal_connect(self, "script-message::" BODY_HANDLER,
			G_CALLBACK(on_body_message), NULL);
		gsurf_view_register_script_message(self, BODY_HANDLER, NULL);
	}
	/* Every document from now on, and the one shown. */
	gsurf_view_add_tagged_user_script(self, BODY_TAG, BODY_SCRIPT,
		GSURF_USER_SCRIPT_NONE, NULL, NULL, NULL);
	gsurf_view_run_javascript_async(self, BODY_SCRIPT, NULL, NULL, NULL);
}

static void
stop_bodies(GsurfView *self)
{
	gsurf_view_remove_tagged_user_scripts(self, BODY_TAG);
	gsurf_view_run_javascript_async(self, BODY_STOP_SCRIPT, NULL, NULL, NULL);
}

void
gsurf_view_start_network_capture(GsurfView *self, gboolean bodies)
{
	GsurfViewClass *klass;
	Capture *capture;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	capture = capture_of(self);
	if (capture->captures++ == 0 && klass->capture_network != NULL)
		klass->capture_network(self, TRUE);
	if (bodies && capture->bodies++ == 0)
		start_bodies(self, capture);
}

void
gsurf_view_stop_network_capture(GsurfView *self, gboolean bodies)
{
	GsurfViewClass *klass;
	Capture *capture;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	capture = capture_of(self);
	g_return_if_fail(capture->captures > 0);
	g_return_if_fail(!bodies || capture->bodies > 0);
	if (bodies && --capture->bodies == 0)
		stop_bodies(self);
	if (--capture->captures == 0 && klass->capture_network != NULL)
		klass->capture_network(self, FALSE);
}

gboolean
gsurf_view_get_network_capture(GsurfView *self)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	return capture_of(self)->captures > 0;
}
