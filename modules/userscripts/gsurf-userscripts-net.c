/*
 * gsurf-userscripts-net.c - GM_xmlhttpRequest and script downloads
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Both run in the UI process on libsoup, never in the page:
 *   - GM_xmlhttpRequest: the request a script world posted is checked
 *     field by field (method, URL, headers, body, timeout), then only
 *     sent when the script's @connect (or the page's own host) allows
 *     the host; redirects are followed by hand so every hop is checked
 *     again. The session has no cookie jar: no cookies are sent or
 *     kept. It uses the tab's container proxy (else the global one).
 *     The response is read up to `xhr_max_bytes`, `xhr_timeout` bounds
 *     the whole exchange, and the page can abort it. Progress, load,
 *     error, timeout and abort events go back to the script's world
 *     (top frame) through gsurf_us_deliver();
 *   - downloads for installs and updates (the script, @require,
 *     @resource): http(s) or local files, size-capped.
 * See docs/userscripts.org, "Security model".
 */

#include "gsurf-userscripts-private.h"

#include <string.h>

/* Redirect hops followed per request. */
#define MAX_REDIRECTS 10

/* Request headers and their sizes. */
#define MAX_HEADERS      64
#define HEADER_NAME_MAX  256
#define HEADER_VALUE_MAX (8 * 1024)

/* Read size, and the interval between progress events. */
#define CHUNK            (64 * 1024)
#define PROGRESS_US      (250 * 1000)

/* Request headers a script may not set: the transport's own, and
 * cookies (requests carry none). */
static const gchar *const forbidden_headers[] = {
	"host", "content-length", "connection", "transfer-encoding", "te", "upgrade",
	"keep-alive", "expect", "cookie", "cookie2", "trailer", "via", NULL
};

/* ================================================================== */
/* Sessions                                                            */
/* ================================================================== */

/*
 * gsurf_us_session_for:
 *
 * The session for requests made on behalf of @view: one per proxy, with
 * the tab's container proxy, else `network.proxy`. No cookie jar.
 */
SoupSession *
gsurf_us_session_for(GsurfUserscriptsModule *self, GsurfView *view)
{
	GsurfConfig *config = gsurf_module_manager_get_config(gsurf_module_manager_get_default());
	GsurfContainer *container = NULL;
	const gchar *const *ignore = NULL;
	const gchar *proxy = NULL;
	SoupSession *session;

	/* 1. The proxy: the container's, else the global setting. */
	if (view != NULL && gsurf_view_get_container_id(view) != NULL)
		container = gsurf_container_registry_lookup(gsurf_container_registry_get_default(),
			gsurf_view_get_container_id(view));
	if (container != NULL) {
		proxy = gsurf_container_get_proxy(container);
		ignore = gsurf_container_get_proxy_ignore(container);
	}
	if (proxy == NULL && config != NULL) {
		if (g_strcmp0(config->proxy_mode, "none") == 0)
			proxy = GSURF_CONTAINER_PROXY_NONE;
		else if (g_strcmp0(config->proxy_mode, "custom") == 0 && config->proxy_uri != NULL)
			proxy = config->proxy_uri;
	}

	/* 2. One session per proxy. */
	session = g_hash_table_lookup(self->sessions, proxy != NULL ? proxy : "");
	if (session != NULL)
		return session;
	session = soup_session_new_with_options("idle-timeout", 60, NULL);
	if (proxy != NULL) {
		g_autoptr(GProxyResolver) resolver = NULL;

		resolver = strcmp(proxy, GSURF_CONTAINER_PROXY_NONE) == 0
			? g_simple_proxy_resolver_new("direct://", NULL)
			: g_simple_proxy_resolver_new(proxy, (gchar **)ignore);
		soup_session_set_proxy_resolver(session, resolver);
	}
	g_hash_table_insert(self->sessions, g_strdup(proxy != NULL ? proxy : ""), session);
	return session;
}

/* ================================================================== */
/* GM_xmlhttpRequest                                                   */
/* ================================================================== */

typedef struct {
	GsurfUserscriptsModule *self;
	GsurfView              *view;      /* weak */
	gchar                  *script_id;
	gchar                  *rid;
	gchar                  *method;
	gchar                  *url;       /* the current hop */
	gchar                  *page_uri;  /* for @connect "self" */
	gchar                 **connect;   /* the script's @connect */
	GPtrArray              *headers;   /* name, value, name, value, ... */
	GBytes                 *body;
	gchar                  *content_type;
	gchar                  *response_type;
	gchar                  *override_mime;
	guint                   redirects;
	GCancellable           *cancellable;
	guint                   timeout_id;
	SoupMessage            *msg;
	GInputStream           *stream;
	GByteArray             *received;
	goffset                 total;
	gint64                  last_progress;
	gboolean                timed_out;
	gboolean                aborted;
} UsXhr;

static void
xhr_free(UsXhr *x)
{
	g_clear_handle_id(&x->timeout_id, g_source_remove);
	if (x->view != NULL)
		g_object_remove_weak_pointer(G_OBJECT(x->view), (gpointer *)&x->view);
	g_free(x->script_id);
	g_free(x->rid);
	g_free(x->method);
	g_free(x->url);
	g_free(x->page_uri);
	g_strfreev(x->connect);
	g_ptr_array_unref(x->headers);
	g_clear_pointer(&x->body, g_bytes_unref);
	g_free(x->content_type);
	g_free(x->response_type);
	g_free(x->override_mime);
	g_clear_object(&x->cancellable);
	g_clear_object(&x->msg);
	g_clear_object(&x->stream);
	g_clear_pointer(&x->received, g_byte_array_unref);
	g_object_unref(x->self);
	g_free(x);
}

/* The response headers as XMLHttpRequest prints them. */
static void
append_header(const char *name, const char *value, gpointer user_data)
{
	g_string_append_printf(user_data, "%s: %s\r\n", name, value);
}

/* The body as text: the override's or the response's charset, else UTF-8
 * (invalid bytes, and NULs, which a C string cannot hold, replaced). NULL
 * for "x-user-defined", binary-as-text: one character per byte, which
 * the page side makes of the bytes themselves. */
static gchar *
body_text(UsXhr *x, const gchar *data, gsize len)
{
	g_autoptr(GHashTable) params = NULL;
	g_autofree gchar *forced = NULL;
	const gchar *charset = NULL;
	gchar *converted;

	/* 1. The charset: overrideMimeType's, else the response's. */
	if (x->override_mime != NULL) {
		const gchar *p = strstr(x->override_mime, "charset=");

		if (p != NULL) {
			p += strlen("charset=");
			forced = g_strndup(p, strcspn(p, "; \t"));
			charset = forced;
		}
	}
	if (charset == NULL && x->msg != NULL) {
		soup_message_headers_get_content_type(soup_message_get_response_headers(x->msg),
			&params);
		charset = params != NULL ? g_hash_table_lookup(params, "charset") : NULL;
	}

	/* 2. Decoded. */
	if (charset != NULL && g_ascii_strcasecmp(charset, "x-user-defined") == 0)
		return NULL;
	if (charset != NULL && g_ascii_strcasecmp(charset, "utf-8") != 0 &&
	    g_ascii_strcasecmp(charset, "utf8") != 0) {
		gsize written = 0;

		converted = g_convert(data, (gssize)len, "UTF-8", charset, NULL, &written, NULL);
		if (converted != NULL && memchr(converted, '\0', written) != NULL) {
			gchar *whole = g_utf8_make_valid(converted, (gssize)written);

			g_free(converted);
			return whole;
		}
		if (converted != NULL)
			return converted;
	}
	return g_utf8_make_valid(data, (gssize)len);
}

/*
 * xhr_send_event:
 *
 * Delivers one event (@ev: progress, load, error, timeout, abort) to the
 * script world: {t: "xhr", rid, ev, r: {readyState, status, statusText,
 * responseHeaders, finalUrl, loaded, total, mime, error, text | b64 |
 * bytes}} (b64: base64 of the body for a binary response type; bytes:
 * the same for the page side to turn into x-user-defined text).
 */
static void
xhr_send_event(UsXhr *x, const gchar *ev, const gchar *error)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *json = NULL;
	gboolean done = strcmp(ev, "progress") != 0;
	UsScript *s = gsurf_us_find_script(x->self, x->script_id);

	if (x->view == NULL || s == NULL)
		return;
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "t");
	json_builder_add_string_value(b, "xhr");
	json_builder_set_member_name(b, "rid");
	json_builder_add_string_value(b, x->rid);
	json_builder_set_member_name(b, "ev");
	json_builder_add_string_value(b, ev);
	json_builder_set_member_name(b, "r");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "readyState");
	json_builder_add_int_value(b, done ? 4 : 3);
	json_builder_set_member_name(b, "finalUrl");
	json_builder_add_string_value(b, x->url);
	json_builder_set_member_name(b, "loaded");
	json_builder_add_int_value(b, x->received != NULL ? x->received->len : 0);
	json_builder_set_member_name(b, "total");
	json_builder_add_int_value(b, x->total > 0 ? x->total : 0);
	if (error != NULL) {
		json_builder_set_member_name(b, "error");
		json_builder_add_string_value(b, error);
	}
	if (x->msg != NULL && soup_message_get_status(x->msg) != 0) {
		GString *headers = g_string_new(NULL);
		const gchar *mime = soup_message_headers_get_content_type(
			soup_message_get_response_headers(x->msg), NULL);

		soup_message_headers_foreach(soup_message_get_response_headers(x->msg),
			append_header, headers);
		json_builder_set_member_name(b, "status");
		json_builder_add_int_value(b, soup_message_get_status(x->msg));
		json_builder_set_member_name(b, "statusText");
		json_builder_add_string_value(b, soup_message_get_reason_phrase(x->msg) != NULL
			? soup_message_get_reason_phrase(x->msg) : "");
		json_builder_set_member_name(b, "responseHeaders");
		json_builder_add_string_value(b, headers->str);
		json_builder_set_member_name(b, "mime");
		json_builder_add_string_value(b, mime != NULL ? mime : "");
		g_string_free(headers, TRUE);
	}
	/* The body, once complete: base64 for binary response types. */
	if (strcmp(ev, "load") == 0 && x->received != NULL) {
		if (g_strcmp0(x->response_type, "arraybuffer") == 0 ||
		    g_strcmp0(x->response_type, "blob") == 0) {
			g_autofree gchar *b64 = g_base64_encode(x->received->data, x->received->len);

			json_builder_set_member_name(b, "b64");
			json_builder_add_string_value(b, b64);
		} else {
			g_autofree gchar *text = body_text(x, (const gchar *)x->received->data,
				x->received->len);

			if (text != NULL) {
				json_builder_set_member_name(b, "text");
				json_builder_add_string_value(b, text);
			} else {
				g_autofree gchar *b64 = g_base64_encode(x->received->data,
					x->received->len);

				json_builder_set_member_name(b, "bytes");
				json_builder_add_string_value(b, b64);
			}
		}
	}
	json_builder_end_object(b);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	json = json_to_string(root, FALSE);
	gsurf_us_deliver(x->self, x->view, s, json);
}

/* The request is over: its last event, then it is forgotten. */
static void
xhr_finish(UsXhr *x, const gchar *ev, const gchar *error)
{
	if (error != NULL)
		g_debug("userscripts: %s: GM_xmlhttpRequest %s %s: %s", x->script_id, x->method,
			x->url, error);
	xhr_send_event(x, ev, error);
	g_ptr_array_remove(x->self->xhrs, x);
	xhr_free(x);
}

static void xhr_send_hop(UsXhr *x);

static void
on_xhr_read(GObject *source, GAsyncResult *result, gpointer user_data)
{
	UsXhr *x = user_data;
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) chunk = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), result,
		&error);
	gint64 now;

	if (chunk == NULL) {
		if (x->timed_out)
			xhr_finish(x, "timeout", "timed out");
		else if (x->aborted)
			xhr_finish(x, "abort", "aborted");
		else
			xhr_finish(x, "error", error->message);
		return;
	}
	if (g_bytes_get_size(chunk) == 0) {
		xhr_finish(x, "load", NULL);
		return;
	}
	if (x->received->len + g_bytes_get_size(chunk) > x->self->xhr_max_bytes) {
		g_cancellable_cancel(x->cancellable);
		xhr_finish(x, "error", "the response is larger than xhr_max_bytes");
		return;
	}
	g_byte_array_append(x->received, g_bytes_get_data(chunk, NULL), g_bytes_get_size(chunk));
	now = g_get_monotonic_time();
	if (now - x->last_progress >= PROGRESS_US) {
		x->last_progress = now;
		xhr_send_event(x, "progress", NULL);
	}
	g_input_stream_read_bytes_async(x->stream, CHUNK, G_PRIORITY_DEFAULT, x->cancellable,
		on_xhr_read, x);
}

/* A response arrived: a redirect is checked and followed by hand, any
 * other response is read. */
static void
on_xhr_sent(GObject *source, GAsyncResult *result, gpointer user_data)
{
	UsXhr *x = user_data;
	g_autoptr(GError) error = NULL;
	GInputStream *stream = soup_session_send_finish(SOUP_SESSION(source), result, &error);
	guint status;

	if (stream == NULL) {
		if (x->timed_out)
			xhr_finish(x, "timeout", "timed out");
		else if (x->aborted)
			xhr_finish(x, "abort", "aborted");
		else
			xhr_finish(x, "error", error->message);
		return;
	}
	x->stream = stream;
	status = soup_message_get_status(x->msg);

	/* 1. A redirect: the next hop must pass @connect too. */
	if (SOUP_STATUS_IS_REDIRECTION(status) && status != 304) {
		const gchar *location = soup_message_headers_get_one(
			soup_message_get_response_headers(x->msg), "Location");
		g_autoptr(GUri) next = NULL;
		g_autoptr(GError) policy = NULL;

		if (location != NULL)
			next = g_uri_parse_relative(soup_message_get_uri(x->msg), location,
				G_URI_FLAGS_ENCODED, NULL);
		if (next == NULL) {
			xhr_finish(x, "error", "a redirect without a usable Location");
			return;
		}
		if (++x->redirects > MAX_REDIRECTS) {
			xhr_finish(x, "error", "too many redirects");
			return;
		}
		g_free(x->url);
		x->url = g_uri_to_string(next);
		if (!gsurf_userscript_connect_allowed((const gchar * const *)x->connect,
				x->page_uri, x->url, &policy)) {
			xhr_finish(x, "error", policy->message);
			return;
		}
		/* 303, and 301/302 after a POST, become a GET without a body. */
		if (status == 303 || ((status == 301 || status == 302) &&
		                      strcmp(x->method, "POST") == 0)) {
			g_free(x->method);
			x->method = g_strdup("GET");
			g_clear_pointer(&x->body, g_bytes_unref);
		}
		g_clear_object(&x->stream);
		g_clear_object(&x->msg);
		xhr_send_hop(x);
		return;
	}

	/* 2. Anything else: the body. */
	x->total = soup_message_headers_get_content_length(
		soup_message_get_response_headers(x->msg));
	if (x->total > 0 && (guint64)x->total > x->self->xhr_max_bytes) {
		xhr_finish(x, "error", "the response is larger than xhr_max_bytes");
		return;
	}
	x->received = g_byte_array_new();
	g_input_stream_read_bytes_async(x->stream, CHUNK, G_PRIORITY_DEFAULT, x->cancellable,
		on_xhr_read, x);
}

/* Sends the current hop (x->url, x->method, x->body). */
static void
xhr_send_hop(UsXhr *x)
{
	SoupMessageHeaders *headers;
	const gchar *ua;
	guint i;

	x->msg = soup_message_new(x->method, x->url);
	if (x->msg == NULL) {
		xhr_finish(x, "error", "not a URL libsoup can request");
		return;
	}
	soup_message_add_flags(x->msg, SOUP_MESSAGE_NO_REDIRECT);
	headers = soup_message_get_request_headers(x->msg);
	ua = x->view != NULL ? gsurf_view_get_container_user_agent(x->view) : NULL;
	soup_message_headers_replace(headers, "User-Agent",
		ua != NULL ? ua : "Mozilla/5.0 (X11; Linux) gsurf/" GSURF_VERSION_STRING " userscript");
	for (i = 0; i + 1 < x->headers->len; i += 2)
		soup_message_headers_replace(headers, g_ptr_array_index(x->headers, i),
			g_ptr_array_index(x->headers, i + 1));
	if (x->body != NULL)
		soup_message_set_request_body_from_bytes(x->msg, x->content_type, x->body);
	soup_session_send_async(gsurf_us_session_for(x->self, x->view), x->msg,
		G_PRIORITY_DEFAULT, x->cancellable, on_xhr_sent, x);
}

static gboolean
on_xhr_timeout(gpointer user_data)
{
	UsXhr *x = user_data;

	x->timeout_id = 0;
	x->timed_out = TRUE;
	g_cancellable_cancel(x->cancellable);
	return G_SOURCE_REMOVE;
}

/* An HTTP token (a method or a header name). */
static gboolean
is_token(const gchar *s, gsize max)
{
	gsize n = 0;

	for (; *s != '\0'; s++, n++)
		if (n >= max || !(g_ascii_isalnum(*s) || strchr("!#$%&'*+-.^_`|~", *s) != NULL))
			return FALSE;
	return n > 0;
}

/* Copies and checks the request's headers into @x; FALSE on a bad one. */
static gboolean
take_headers(UsXhr *x, JsonObject *request, gchar **why)
{
	JsonNode *node = json_object_get_member(request, "headers");
	g_autoptr(GList) names = NULL;
	JsonObject *headers;
	GList *l;

	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
		return TRUE;
	if (!JSON_NODE_HOLDS_OBJECT(node)) {
		*why = g_strdup("headers must be an object");
		return FALSE;
	}
	headers = json_node_get_object(node);
	if (json_object_get_size(headers) > MAX_HEADERS) {
		*why = g_strdup_printf("more than %d headers", MAX_HEADERS);
		return FALSE;
	}
	names = json_object_get_members(headers);
	for (l = names; l != NULL; l = l->next) {
		const gchar *name = l->data;
		JsonNode *v = json_object_get_member(headers, name);
		g_autofree gchar *lower = g_ascii_strdown(name, -1);
		const gchar *value;

		if (!JSON_NODE_HOLDS_VALUE(v) || json_node_get_value_type(v) != G_TYPE_STRING) {
			*why = g_strdup_printf("header %s is not a string", name);
			return FALSE;
		}
		value = json_node_get_string(v);
		if (!is_token(name, HEADER_NAME_MAX) || strlen(value) > HEADER_VALUE_MAX ||
		    strpbrk(value, "\r\n") != NULL) {
			*why = g_strdup_printf("header %s is not valid", name);
			return FALSE;
		}
		/* The transport's own headers and cookies are dropped. */
		if (g_strv_contains(forbidden_headers, lower) || g_str_has_prefix(lower, "proxy-") ||
		    g_str_has_prefix(lower, "sec-"))
			continue;
		if (strcmp(lower, "content-type") == 0) {
			g_free(x->content_type);
			x->content_type = g_strdup(value);
			continue;
		}
		g_ptr_array_add(x->headers, g_strdup(name));
		g_ptr_array_add(x->headers, g_strdup(value));
	}
	return TRUE;
}

/* A member of @o that is a string of at most @max bytes, or NULL. */
static const gchar *
str_member(JsonObject *o, const gchar *name, gsize max)
{
	JsonNode *n = json_object_get_member(o, name);
	const gchar *v;

	if (n == NULL || !JSON_NODE_HOLDS_VALUE(n) || json_node_get_value_type(n) != G_TYPE_STRING)
		return NULL;
	v = json_node_get_string(n);
	return v != NULL && strlen(v) <= max ? v : NULL;
}

/* A member of @o that is a number, or @def. */
static gdouble
num_member(JsonObject *o, const gchar *name, gdouble def)
{
	JsonNode *n = json_object_get_member(o, name);

	if (n == NULL || !JSON_NODE_HOLDS_VALUE(n))
		return def;
	if (json_node_get_value_type(n) == G_TYPE_INT64)
		return (gdouble)json_node_get_int(n);
	if (json_node_get_value_type(n) == G_TYPE_DOUBLE)
		return json_node_get_double(n);
	return def;
}

/* A member of @o that is TRUE. */
static gboolean
true_member(JsonObject *o, const gchar *name)
{
	JsonNode *n = json_object_get_member(o, name);

	return n != NULL && JSON_NODE_HOLDS_VALUE(n) &&
		json_node_get_value_type(n) == G_TYPE_BOOLEAN && json_node_get_boolean(n);
}

/* An immediate failure, before anything was sent. */
static void
xhr_refuse(UsXhr *x, const gchar *why)
{
	g_message("userscripts: %s: GM_xmlhttpRequest refused: %s", x->script_id, why);
	g_ptr_array_add(x->self->xhrs, x);
	xhr_finish(x, "error", why);
}

/*
 * gsurf_us_xhr_start:
 *
 * The UI side of GM_xmlhttpRequest. @request is the script world's
 * message (untrusted): {rid, method, url, headers, data, binary,
 * timeout, responseType, overrideMimeType}.
 */
void
gsurf_us_xhr_start(GsurfUserscriptsModule *self, GsurfView *view, UsScript *script,
                   JsonObject *request)
{
	g_autoptr(GError) policy = NULL;
	g_autofree gchar *why = NULL;
	const gchar *rid, *method, *url, *data, *type, *mime;
	gdouble asked;
	guint i, per_view = 0;
	gint64 ms;
	UsXhr *x;

	/* 1. The request id, or nothing can be answered. */
	rid = str_member(request, "rid", 128);
	if (rid == NULL)
		return;

	x = g_new0(UsXhr, 1);
	x->self = g_object_ref(self);
	x->view = view;
	g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&x->view);
	x->script_id = g_strdup(script->id);
	x->rid = g_strdup(rid);
	x->page_uri = g_strdup(gsurf_view_get_uri(view));
	x->connect = g_new0(gchar *, script->meta->connect->len + 1);
	for (i = 0; i < script->meta->connect->len; i++)
		x->connect[i] = g_strdup(g_ptr_array_index(script->meta->connect, i));
	x->headers = g_ptr_array_new_with_free_func(g_free);
	x->cancellable = g_cancellable_new();

	/* 2. Method and URL; the URL must pass @connect. */
	method = str_member(request, "method", 16);
	url = str_member(request, "url", 8 * 1024);
	x->method = g_ascii_strup(method != NULL ? method : "GET", -1);
	x->url = g_strdup(url != NULL ? url : "");
	if (!is_token(x->method, 16) || strcmp(x->method, "CONNECT") == 0 ||
	    strcmp(x->method, "TRACE") == 0 || strcmp(x->method, "TRACK") == 0) {
		xhr_refuse(x, "the method is not allowed");
		return;
	}
	if (url == NULL) {
		xhr_refuse(x, "no URL, or one longer than 8 KiB");
		return;
	}
	if (!gsurf_userscript_connect_allowed((const gchar * const *)x->connect, x->page_uri,
			x->url, &policy)) {
		xhr_refuse(x, policy->message);
		return;
	}

	/* 3. Headers, body, response type, timeout. */
	if (!take_headers(x, request, &why)) {
		xhr_refuse(x, why);
		return;
	}
	data = str_member(request, "data", self->xhr_max_bytes / 3 * 4 + 4);
	if (data != NULL) {
		gboolean binary = true_member(request, "binary");

		if (binary) {
			gsize len = 0;
			guchar *raw = g_base64_decode(data, &len);

			x->body = g_bytes_new_take(raw, len);
		} else {
			x->body = g_bytes_new(data, strlen(data));
		}
		if (g_bytes_get_size(x->body) > self->xhr_max_bytes) {
			xhr_refuse(x, "the request body is larger than xhr_max_bytes");
			return;
		}
		if (x->content_type == NULL && !binary)
			x->content_type = g_strdup("text/plain;charset=UTF-8");
	} else if (json_object_has_member(request, "data") &&
	           !JSON_NODE_HOLDS_NULL(json_object_get_member(request, "data"))) {
		xhr_refuse(x, "the request body is not a string, or larger than xhr_max_bytes");
		return;
	}
	type = str_member(request, "responseType", 32);
	x->response_type = g_strdup(type);
	mime = str_member(request, "overrideMimeType", 256);
	x->override_mime = g_strdup(mime);
	/* A script's own timeout may only be shorter. */
	ms = (gint64)self->xhr_timeout * 1000;
	asked = num_member(request, "timeout", 0);
	if (asked >= 1 && asked < (gdouble)ms)
		ms = (gint64)asked;

	/* 4. Not too many at once in one tab. */
	for (i = 0; i < self->xhrs->len; i++)
		if (((UsXhr *)g_ptr_array_index(self->xhrs, i))->view == view)
			per_view++;
	if (per_view >= US_XHR_PER_VIEW) {
		xhr_refuse(x, "too many requests at once in this tab");
		return;
	}

	/* 5. Off it goes. */
	g_ptr_array_add(self->xhrs, x);
	x->timeout_id = g_timeout_add((guint)ms, on_xhr_timeout, x);
	xhr_send_hop(x);
}

void
gsurf_us_xhr_abort(GsurfUserscriptsModule *self, GsurfView *view, UsScript *script,
                   const gchar *rid)
{
	guint i;

	for (i = 0; i < self->xhrs->len; i++) {
		UsXhr *x = g_ptr_array_index(self->xhrs, i);

		if (x->view == view && strcmp(x->script_id, script->id) == 0 &&
		    strcmp(x->rid, rid) == 0) {
			x->aborted = TRUE;
			g_cancellable_cancel(x->cancellable);
			return;
		}
	}
}

/* Cancels @view's requests (a new document, or the tab closed): their
 * events go nowhere (the view is gone or the world is new). */
void
gsurf_us_xhr_cancel_view(GsurfUserscriptsModule *self, GsurfView *view)
{
	guint i;

	for (i = 0; i < self->xhrs->len; i++) {
		UsXhr *x = g_ptr_array_index(self->xhrs, i);

		if (x->view == view) {
			x->aborted = TRUE;
			g_cancellable_cancel(x->cancellable);
		}
	}
}

/* Cancels every request (deactivate): each is detached from its view
 * (no event is delivered) and freed when libsoup reports the
 * cancellation; each holds a reference on the module until then. */
void
gsurf_us_xhr_cancel_all(GsurfUserscriptsModule *self)
{
	guint i;

	for (i = 0; i < self->xhrs->len; i++) {
		UsXhr *x = g_ptr_array_index(self->xhrs, i);

		if (x->view != NULL) {
			g_object_remove_weak_pointer(G_OBJECT(x->view), (gpointer *)&x->view);
			x->view = NULL;
		}
		x->aborted = TRUE;
		g_cancellable_cancel(x->cancellable);
	}
}

/* ================================================================== */
/* Downloads (install / update)                                        */
/* ================================================================== */

typedef struct {
	gsize         max;
	gboolean      secure;       /* asked for over https ... */
	gboolean      downgraded;   /* ... and redirected to plain http */
	GByteArray   *data;
	gchar        *mime;
	SoupMessage  *msg;
	GInputStream *stream;
} Fetch;

static void
fetch_free(gpointer data)
{
	Fetch *f = data;

	g_clear_pointer(&f->data, g_byte_array_unref);
	g_free(f->mime);
	g_clear_object(&f->msg);
	g_clear_object(&f->stream);
	g_free(f);
}

static void
on_fetch_read(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	Fetch *f = g_task_get_task_data(task);
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) chunk = g_input_stream_read_bytes_finish(G_INPUT_STREAM(source), result,
		&error);
	GCancellable *cancellable;

	if (chunk == NULL) {
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	if (g_bytes_get_size(chunk) == 0) {
		g_task_return_pointer(task, g_byte_array_free_to_bytes(g_steal_pointer(&f->data)),
			(GDestroyNotify)g_bytes_unref);
		return;
	}
	if (f->data->len + g_bytes_get_size(chunk) > f->max) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
			"%s is larger than %" G_GSIZE_FORMAT " bytes",
			(const gchar *)g_task_get_name(task), f->max);
		return;
	}
	g_byte_array_append(f->data, g_bytes_get_data(chunk, NULL), g_bytes_get_size(chunk));
	cancellable = g_task_get_cancellable(task);
	g_input_stream_read_bytes_async(f->stream, CHUNK, G_PRIORITY_DEFAULT, cancellable,
		on_fetch_read, g_steal_pointer(&task));
}

/* A redirect: an https download that goes on over http, even for one hop,
 * can be replaced on the way. on_fetch_sent() then refuses what came. */
static void
on_fetch_restarted(SoupMessage *msg, gpointer user_data)
{
	Fetch *f = user_data;

	if (f->secure && g_strcmp0(g_uri_get_scheme(soup_message_get_uri(msg)), "https") != 0)
		f->downgraded = TRUE;
}

static void
on_fetch_sent(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	Fetch *f = g_task_get_task_data(task);
	g_autoptr(GError) error = NULL;
	GInputStream *stream = soup_session_send_finish(SOUP_SESSION(source), result, &error);
	GCancellable *cancellable;
	guint status;

	if (stream == NULL) {
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	f->stream = stream;
	if (f->downgraded) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"%s: redirected from https to http", (const gchar *)g_task_get_name(task));
		return;
	}
	status = soup_message_get_status(f->msg);
	if (!SOUP_STATUS_IS_SUCCESSFUL(status)) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "%s: HTTP %u %s",
			(const gchar *)g_task_get_name(task), status,
			soup_message_get_reason_phrase(f->msg) != NULL
				? soup_message_get_reason_phrase(f->msg) : "");
		return;
	}
	f->mime = g_strdup(soup_message_headers_get_content_type(
		soup_message_get_response_headers(f->msg), NULL));
	f->data = g_byte_array_new();
	cancellable = g_task_get_cancellable(task);
	g_input_stream_read_bytes_async(f->stream, CHUNK, G_PRIORITY_DEFAULT, cancellable,
		on_fetch_read, g_steal_pointer(&task));
}

static void
on_file_loaded(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	Fetch *f = g_task_get_task_data(task);
	g_autoptr(GError) error = NULL;
	gchar *contents = NULL;
	gsize length = 0;

	if (!g_file_load_contents_finish(G_FILE(source), result, &contents, &length, NULL,
			&error)) {
		g_task_return_error(task, g_steal_pointer(&error));
		return;
	}
	if (length > f->max) {
		g_free(contents);
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
			"%s is larger than %" G_GSIZE_FORMAT " bytes",
			(const gchar *)g_task_get_name(task), f->max);
		return;
	}
	g_task_return_pointer(task, g_bytes_new_take(contents, length),
		(GDestroyNotify)g_bytes_unref);
}

/*
 * gsurf_us_fetch_async:
 *
 * Downloads @uri (http, https or file; a plain path is a file) into
 * memory, refusing more than @max bytes. Over http(s): the global proxy,
 * no cookies, redirects followed, a 2xx answer required.
 */
void
gsurf_us_fetch_async(GsurfUserscriptsModule *self, const gchar *uri, gsize max,
                     GCancellable *cancellable, GAsyncReadyCallback callback,
                     gpointer user_data)
{
	g_autoptr(GTask) task = g_task_new(self, cancellable, callback, user_data);
	g_autoptr(GUri) parsed = g_uri_parse(uri, G_URI_FLAGS_ENCODED, NULL);
	const gchar *scheme = parsed != NULL ? g_uri_get_scheme(parsed) : NULL;
	Fetch *f = g_new0(Fetch, 1);

	f->max = max;
	g_task_set_task_data(task, f, fetch_free);
	g_task_set_name(task, uri);
	g_task_set_source_tag(task, gsurf_us_fetch_async);

	if (scheme == NULL || g_ascii_strcasecmp(scheme, "file") == 0) {
		g_autoptr(GFile) file = scheme == NULL ? g_file_new_for_path(uri)
		                                       : g_file_new_for_uri(uri);

		g_file_load_contents_async(file, cancellable, on_file_loaded, g_steal_pointer(&task));
		return;
	}
	if (g_ascii_strcasecmp(scheme, "http") != 0 && g_ascii_strcasecmp(scheme, "https") != 0) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"%s: only http, https and file URLs are downloaded", uri);
		return;
	}
	/* An http(s) URL with no host ("https:///a.js") is one libsoup
	 * cannot send: soup_message_new_from_uri() asserts on it. */
	if (g_uri_get_host(parsed) == NULL || *g_uri_get_host(parsed) == '\0') {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"%s: not a URL that can be downloaded (it names no host)", uri);
		return;
	}
	f->msg = soup_message_new_from_uri("GET", parsed);
	if (f->msg == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"%s: not a URL that can be downloaded", uri);
		return;
	}
	soup_message_headers_replace(soup_message_get_request_headers(f->msg), "User-Agent",
		"Mozilla/5.0 (X11; Linux) gsurf/" GSURF_VERSION_STRING);
	f->secure = g_ascii_strcasecmp(scheme, "https") == 0;
	g_signal_connect(f->msg, "restarted", G_CALLBACK(on_fetch_restarted), f);
	soup_session_send_async(gsurf_us_session_for(self, NULL), f->msg, G_PRIORITY_DEFAULT,
		cancellable, on_fetch_sent, g_steal_pointer(&task));
}

GBytes *
gsurf_us_fetch_finish(GAsyncResult *result, gchar **mime, GError **error)
{
	Fetch *f;

	g_return_val_if_fail(G_IS_TASK(result), NULL);
	g_return_val_if_fail(g_task_get_source_tag(G_TASK(result)) == gsurf_us_fetch_async, NULL);
	f = g_task_get_task_data(G_TASK(result));
	if (mime != NULL)
		*mime = g_strdup(f->mime);
	return g_task_propagate_pointer(G_TASK(result), error);
}
