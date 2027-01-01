/*
 * gsurf-webkit-automation.c - Async scripts, the cookie jar, the page's
 * requests and CORS, for every WebKit backend
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * What the engine gives and what it does not (WebKitGTK 2.54):
 *   - webkit_web_view_call_async_javascript_function() awaits a promise
 *     and needs no eval() in the page;
 *   - "resource-load-started" covers every load of the page, fetch() and
 *     XMLHttpRequest included, with the request headers a page set
 *     (Authorization), but the Cookie and Set-Cookie headers stay in the
 *     network process, and no body of a fetch() is kept;
 *   - a load CORS refuses ends in "failed" with the reason, which the
 *     page's own "Load failed" does not say;
 *   - a document takes "disable-web-security" when it is made and keeps
 *     it: switching the setting changes the next document, not this one.
 */

#include <json-glib/json-glib.h>
#include <libsoup/soup.h>
#include <string.h>

#include "backend/webkit/gsurf-webkit-automation.h"

/* ------------------------------------------------------------------ */
/* Async scripts                                                       */
/* ------------------------------------------------------------------ */

/*
 * A hidden document with the page's address and session but no web
 * security (GSURF_JAVASCRIPT_IGNORE_CORS). A view related to the page's
 * own shares its session; its settings and user content are its own, so
 * neither the page nor its scripts see any of this.
 */
typedef struct {
	WebKitWebView *webview;   /* ref; dropped with the call */
	gchar         *body;
	gchar         *world;
	gboolean       started;   /* the function has been handed over */
} Scratch;

static void
scratch_free(gpointer data)
{
	Scratch *scratch = data;

	if (scratch->webview != NULL) {
		g_signal_handlers_disconnect_matched(scratch->webview, G_SIGNAL_MATCH_DATA, 0, 0,
			NULL, NULL, scratch);
#ifdef GSURF_BACKEND_GTK3
		gtk_widget_destroy(GTK_WIDGET(scratch->webview));
#endif
		g_object_unref(scratch->webview);
	}
	g_free(scratch->body);
	g_free(scratch->world);
	g_free(scratch);
}

static void
on_called(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	g_autoptr(JSCValue) value = NULL;
	GError *error = NULL;
	gchar *text;

	value = webkit_web_view_call_async_javascript_function_finish(WEBKIT_WEB_VIEW(source),
		result, &error);
	if (value == NULL) {
		g_task_return_error(task, error);
		return;
	}
	if (jsc_value_is_string(value))
		text = jsc_value_to_string(value);
	else
		text = jsc_value_to_json(value, 0);   /* NULL: undefined */
	g_task_return_pointer(task, text != NULL ? text : g_strdup("null"), g_free);
}

static void
on_scratch_loaded(WebKitWebView *webview, WebKitLoadEvent event, gpointer user_data)
{
	Scratch *scratch = user_data;
	GTask *task = g_object_get_data(G_OBJECT(webview), "gsurf-scratch-task");

	if (event != WEBKIT_LOAD_FINISHED || scratch->started)
		return;
	scratch->started = TRUE;
	webkit_web_view_call_async_javascript_function(webview, scratch->body, -1, NULL,
		scratch->world, NULL, g_task_get_cancellable(task), on_called, task);
}

/* The web process died: a call already handed over ends by itself. */
static void
on_scratch_terminated(WebKitWebView *webview, WebKitWebProcessTerminationReason reason,
                      gpointer user_data)
{
	Scratch *scratch = user_data;
	GTask *task = g_object_get_data(G_OBJECT(webview), "gsurf-scratch-task");

	(void)reason;
	if (scratch->started)
		return;
	scratch->started = TRUE;
	g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "the web process ended");
	g_object_unref(task);
}

static void
call_in_scratch(WebKitWebView *webview, const gchar *body, const gchar *world, GTask *task)
{
	g_autoptr(WebKitUserContentManager) ucm = webkit_user_content_manager_new();
	g_autoptr(WebKitSettings) settings = webkit_settings_new();
	WebKitSettings *own = webkit_web_view_get_settings(webview);
	const gchar *uri = webkit_web_view_get_uri(webview);
	Scratch *scratch = g_new0(Scratch, 1);

	/* 1. The page's identity, without its web security. */
	webkit_settings_set_user_agent(settings, webkit_settings_get_user_agent(own));
	g_object_set(settings, "disable-web-security", TRUE, NULL);
	scratch->body = g_strdup(body);
	scratch->world = g_strdup(world);
	scratch->webview = g_object_ref_sink(g_object_new(WEBKIT_TYPE_WEB_VIEW,
		"related-view", webview,
		"user-content-manager", ucm,
		"settings", settings,
		NULL));

	/* 2. The task owns the view; the view only borrows the task. */
	g_task_set_task_data(task, scratch, scratch_free);
	g_object_set_data(G_OBJECT(scratch->webview), "gsurf-scratch-task", task);
	g_signal_connect(scratch->webview, "load-changed", G_CALLBACK(on_scratch_loaded), scratch);
	g_signal_connect(scratch->webview, "web-process-terminated",
		G_CALLBACK(on_scratch_terminated), scratch);

	/* 3. An empty document at the page's address; the call follows. */
	webkit_web_view_load_html(scratch->webview, "<!doctype html><title></title>", uri);
}

void
gsurf_webkit_automation_call_javascript(WebKitWebView *webview, const gchar *body,
                                        const gchar *world, GsurfJavascriptFlags flags,
                                        GTask *task)
{
	GError *error = NULL;

	if (gsurf_webkit_common_is_closed(webview, &error)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	if ((flags & GSURF_JAVASCRIPT_IGNORE_CORS) != 0) {
		call_in_scratch(webview, body, world, task);
		return;
	}
	webkit_web_view_call_async_javascript_function(webview, body, -1, NULL, world, NULL,
		g_task_get_cancellable(task), on_called, task);
}

/* ------------------------------------------------------------------ */
/* Cookies                                                             */
/* ------------------------------------------------------------------ */

static WebKitCookieManager *
cookie_manager(WebKitWebView *webview)
{
#ifdef GSURF_BACKEND_GTK4
	return webkit_network_session_get_cookie_manager(
		webkit_web_view_get_network_session(webview));
#else
	return webkit_web_context_get_cookie_manager(webkit_web_view_get_context(webview));
#endif
}

static void
add_member(JsonBuilder *b, const gchar *name, const gchar *value)
{
	json_builder_set_member_name(b, name);
	json_builder_add_string_value(b, value != NULL ? value : "");
}

/* A soup cookie list (taken) as the JSON array of list_cookies_finish(). */
static gchar *
cookies_to_json(GList *cookies)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	GList *l;

	json_builder_begin_array(b);
	for (l = cookies; l != NULL; l = l->next) {
		SoupCookie *c = l->data;
		GDateTime *expires = soup_cookie_get_expires(c);
		SoupSameSitePolicy policy = soup_cookie_get_same_site_policy(c);

		json_builder_begin_object(b);
		add_member(b, "name", soup_cookie_get_name(c));
		add_member(b, "value", soup_cookie_get_value(c));
		add_member(b, "domain", soup_cookie_get_domain(c));
		add_member(b, "path", soup_cookie_get_path(c));
		json_builder_set_member_name(b, "expires");
		if (expires != NULL)
			json_builder_add_int_value(b, g_date_time_to_unix(expires));
		else
			json_builder_add_null_value(b);
		json_builder_set_member_name(b, "secure");
		json_builder_add_boolean_value(b, soup_cookie_get_secure(c));
		json_builder_set_member_name(b, "http_only");
		json_builder_add_boolean_value(b, soup_cookie_get_http_only(c));
		add_member(b, "same_site", policy == SOUP_SAME_SITE_POLICY_STRICT ? "strict"
			: policy == SOUP_SAME_SITE_POLICY_LAX ? "lax" : "none");
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	g_list_free_full(cookies, (GDestroyNotify)soup_cookie_free);
	root = json_builder_get_root(b);
	return json_to_string(root, FALSE);
}

static void
on_cookies(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	WebKitCookieManager *manager = WEBKIT_COOKIE_MANAGER(source);
	GError *error = NULL;
	GList *cookies;

	/* An empty list is NULL too: only @error tells a failure. */
	cookies = GPOINTER_TO_INT(g_task_get_task_data(task))
		? webkit_cookie_manager_get_cookies_finish(manager, result, &error)
		: webkit_cookie_manager_get_all_cookies_finish(manager, result, &error);
	if (error != NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, cookies_to_json(cookies), g_free);
}

void
gsurf_webkit_automation_list_cookies(WebKitWebView *webview, const gchar *uri, GTask *task)
{
	GError *error = NULL;

	if (gsurf_webkit_common_is_closed(webview, &error)) {
		g_task_return_error(task, error);
		g_object_unref(task);
		return;
	}
	g_task_set_task_data(task, GINT_TO_POINTER(uri != NULL), NULL);
	if (uri != NULL)
		webkit_cookie_manager_get_cookies(cookie_manager(webview), uri,
			g_task_get_cancellable(task), on_cookies, task);
	else
		webkit_cookie_manager_get_all_cookies(cookie_manager(webview),
			g_task_get_cancellable(task), on_cookies, task);
}

/* ------------------------------------------------------------------ */
/* Network capture                                                     */
/* ------------------------------------------------------------------ */

/* One load being followed (the resource's data). */
typedef struct {
	guint64  id;        /* process-unique: ties the events of a load together */
	gint64   started;   /* monotonic microseconds */
	gchar   *method;
	gchar   *uri;       /* the last one asked for (redirects move it) */
	gboolean ended;     /* "finished" follows "failed" */
} Load;

static void
load_free(gpointer data)
{
	Load *load = data;

	g_free(load->method);
	g_free(load->uri);
	g_free(load);
}

static void
add_header(const gchar *name, const gchar *value, gpointer user_data)
{
	JsonObject *headers = user_data;

	/* A repeated header is one list, as a fetch() shows it. */
	if (json_object_has_member(headers, name)) {
		g_autofree gchar *both = g_strconcat(json_object_get_string_member(headers, name),
			", ", value, NULL);

		json_object_set_string_member(headers, name, both);
	} else {
		json_object_set_string_member(headers, name, value);
	}
}

static JsonObject *
headers_object(SoupMessageHeaders *headers)
{
	JsonObject *object = json_object_new();

	if (headers != NULL)
		soup_message_headers_foreach(headers, add_header, object);
	return object;
}

/* The members every event of @load starts with. */
static JsonObject *
load_event(Load *load)
{
	JsonObject *object = json_object_new();

	json_object_set_int_member(object, "request", (gint64)load->id);
	json_object_set_string_member(object, "method", load->method);
	json_object_set_string_member(object, "uri", load->uri);
	return object;
}

static void
emit(GsurfView *view, const gchar *event, JsonObject *object)
{
	g_autoptr(JsonNode) root = json_node_new(JSON_NODE_OBJECT);
	g_autofree gchar *text = NULL;

	json_node_take_object(root, object);
	text = json_to_string(root, FALSE);
	gsurf_view_emit_network_event(view, event, text);
}

static void
set_duration(JsonObject *object, Load *load)
{
	json_object_set_int_member(object, "duration_ms",
		(g_get_monotonic_time() - load->started) / 1000);
}

#define LOAD_KEY "gsurf-network-load"

/* A request goes out again: a redirect moved it. */
static void
on_sent_request(WebKitWebResource *resource, WebKitURIRequest *request,
                WebKitURIResponse *redirected, gpointer user_data)
{
	Load *load = g_object_get_data(G_OBJECT(resource), LOAD_KEY);
	JsonObject *object;

	if (redirected == NULL || load == NULL)
		return;
	object = load_event(load);
	json_object_set_int_member(object, "status",
		webkit_uri_response_get_status_code(redirected));
	json_object_set_string_member(object, "to", webkit_uri_request_get_uri(request));
	json_object_set_object_member(object, "headers",
		headers_object(webkit_uri_response_get_http_headers(redirected)));
	g_free(load->uri);
	load->uri = g_strdup(webkit_uri_request_get_uri(request));
	emit(GSURF_VIEW(user_data), "redirect", object);
}

static void
on_resource_failed(WebKitWebResource *resource, GError *error, gpointer user_data)
{
	Load *load = g_object_get_data(G_OBJECT(resource), LOAD_KEY);
	JsonObject *object;

	if (load == NULL || load->ended)
		return;
	load->ended = TRUE;
	object = load_event(load);
	set_duration(object, load);
	json_object_set_string_member(object, "error", error->message);
	/* WebKit gives every refusal the same code; its text names the header
	 * that was missing or did not match. */
	json_object_set_boolean_member(object, "cors",
		strstr(error->message, "Access-Control-") != NULL);
	emit(GSURF_VIEW(user_data), "failed", object);
}

static void
on_resource_finished(WebKitWebResource *resource, gpointer user_data)
{
	Load *load = g_object_get_data(G_OBJECT(resource), LOAD_KEY);
	WebKitURIResponse *response = webkit_web_resource_get_response(resource);
	const gchar *mime;
	JsonObject *object;

	if (load == NULL || load->ended)
		return;
	load->ended = TRUE;
	object = load_event(load);
	set_duration(object, load);
	json_object_set_int_member(object, "status",
		response != NULL ? webkit_uri_response_get_status_code(response) : 0);
	mime = response != NULL ? webkit_uri_response_get_mime_type(response) : NULL;
	if (mime != NULL)
		json_object_set_string_member(object, "mime_type", mime);
	else
		json_object_set_null_member(object, "mime_type");
	json_object_set_object_member(object, "headers", headers_object(
		response != NULL ? webkit_uri_response_get_http_headers(response) : NULL));
	emit(GSURF_VIEW(user_data), "response", object);
}

static void
on_resource_started(WebKitWebView *webview, WebKitWebResource *resource,
                    WebKitURIRequest *request, gpointer user_data)
{
	static guint64 last_id = 0;
	GsurfView *view = GSURF_VIEW(user_data);
	const gchar *method = webkit_uri_request_get_http_method(request);
	SoupMessageHeaders *headers = webkit_uri_request_get_http_headers(request);
	const gchar *kind;
	JsonObject *object;
	Load *load;

	(void)webview;
	/* A page under a secret hold: this load may carry the secret, so its
	 * end is not told either, even when the hold has gone by then. */
	if (gsurf_view_get_secret_hold(view))
		return;
	load = g_new0(Load, 1);
	load->id = ++last_id;
	load->started = g_get_monotonic_time();
	load->method = g_strdup(method != NULL ? method : "GET");
	load->uri = g_strdup(webkit_uri_request_get_uri(request));
	g_object_set_data_full(G_OBJECT(resource), LOAD_KEY, load, load_free);
	g_signal_connect_object(resource, "sent-request", G_CALLBACK(on_sent_request), view, 0);
	g_signal_connect_object(resource, "failed", G_CALLBACK(on_resource_failed), view, 0);
	g_signal_connect_object(resource, "finished", G_CALLBACK(on_resource_finished), view, 0);

	object = load_event(load);
	/* "document", "script", "image", "empty" (fetch, XMLHttpRequest), ... */
	kind = headers != NULL ? soup_message_headers_get_one(headers, "Sec-Fetch-Dest") : NULL;
	if (kind != NULL)
		json_object_set_string_member(object, "destination", kind);
	else
		json_object_set_null_member(object, "destination");
	json_object_set_object_member(object, "headers", headers_object(headers));
	emit(view, "request", object);
}

void
gsurf_webkit_automation_capture_network(GsurfView *view, WebKitWebView *webview,
                                        gboolean enabled)
{
	if (webview == NULL)
		return;
	/* Loads already followed go quiet by themselves: nothing is emitted
	 * while the capture is off. */
	g_signal_handlers_disconnect_by_func(webview, on_resource_started, view);
	if (enabled)
		g_signal_connect_object(webview, "resource-load-started",
			G_CALLBACK(on_resource_started), view, 0);
}

/* ------------------------------------------------------------------ */
/* One document without CORS                                           */
/* ------------------------------------------------------------------ */

#define RELAXED_KEY "gsurf-cors-reload"

/*
 * The setting is on from just before the reload until its document and
 * frames have loaded, or until another load starts first. The first
 * "started" is the reload's: a load it interrupted can only still finish.
 */
static void
on_relaxed_load(WebKitWebView *webview, WebKitLoadEvent event, gpointer user_data)
{
	gboolean started = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(webview), RELAXED_KEY)) == 2;

	(void)user_data;
	if (event == WEBKIT_LOAD_STARTED && !started) {
		g_object_set_data(G_OBJECT(webview), RELAXED_KEY, GINT_TO_POINTER(2));
		return;
	}
	if (!started || (event != WEBKIT_LOAD_STARTED && event != WEBKIT_LOAD_FINISHED))
		return;
	g_object_set(webkit_web_view_get_settings(webview), "disable-web-security", FALSE, NULL);
	g_object_set_data(G_OBJECT(webview), RELAXED_KEY, NULL);
	g_signal_handlers_disconnect_by_func(webview, on_relaxed_load, NULL);
}

gboolean
gsurf_webkit_automation_reload_ignoring_cors(WebKitWebView *webview, gboolean bypass_cache)
{
	if (webview == NULL || webkit_web_view_get_uri(webview) == NULL)
		return FALSE;
	g_signal_handlers_disconnect_by_func(webview, on_relaxed_load, NULL);
	g_object_set_data(G_OBJECT(webview), RELAXED_KEY, GINT_TO_POINTER(1));
	g_signal_connect(webview, "load-changed", G_CALLBACK(on_relaxed_load), NULL);
	g_object_set(webkit_web_view_get_settings(webview), "disable-web-security", TRUE, NULL);
	if (bypass_cache)
		webkit_web_view_reload_bypass_cache(webview);
	else
		webkit_web_view_reload(webview);
	return TRUE;
}
