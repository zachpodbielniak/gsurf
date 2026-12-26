/*
 * Shared scheme adapter for GTK3, GTK4, and the offscreen LRG engine.
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "gsurf-webkit-protocol.h"
#include "protocol/gsurf-protocol.h"
#include "config/gsurf-config.h"
#include "util/gsurf-runtime-dir.h"
#include <libsoup/soup.h>

/* Keep a weak view reference: closing a tab cancels I/O and never makes a
 * late completion call into a destroyed view. Requests are finished once. */
typedef struct {
	WebKitURISchemeRequest *request;
	GWeakRef view;
	GCancellable *cancellable;
	gboolean main; /* the view's own document, not something inside it */
} SchemeRequest;

/*
 * Who asked for a gopher or gemini address.
 *
 * A gopher request is one line of plain TCP to any host and port, so a web
 * page that could choose it would speak to local services. WebKit does not
 * say who started a navigation: a user gesture is any click on the page,
 * and the view's URI is already the new address while the old page's
 * scripts still run. So the adapter keeps its own record per view, and
 * whatever it cannot attribute has the rights of a web page
 * (GSURF_PROTOCOL_FROM_WEB):
 *
 *   - grants: addresses the user or the host asked for, by
 *     gsurf_webkit_protocol_load_uri(), a click in a gopher or gemini
 *     document, or going back to one. Used up by the view's next top-level
 *     request for exactly that address.
 *   - request: the last top-level request: one for an address WebKit asked
 *     about, after the load-started event it sends for the main frame only.
 *     Everything else is a frame or a subresource. (A frame that loads in
 *     the very moment its page leaves can be taken for the page's load;
 *     it then has a web page's rights, which such a load has as well.)
 *   - document: what the view shows, set only when a response of ours is
 *     committed. Documents gsurf generated run no script and navigate on
 *     clicks alone.
 *   - linked: the view was opened by a web page, or opened one. Pages in
 *     such a group can navigate each other, so what the view shows does
 *     not prove who navigates it: there it also takes a key press or a
 *     click the user just made in this very view.
 */
typedef struct {
	gchar *uri;               /* NULL: not one of our documents */
	GsurfProtocolFlags flags; /* what fetching it was allowed */
	gboolean generated;       /* gsurf rendered it, no server HTML */
} Document;

typedef struct {
	GHashTable *grants;  /* uri -> GsurfProtocolFlags */
	GHashTable *visited; /* uri -> Document, for back, forward and reload */
	GHashTable *decided; /* set of uri: navigations not requested yet */
	gboolean starting;   /* the main frame's load began, not requested yet */
	gchar *returning;    /* where an accepted back/forward/reload goes */
	Document request;
	gboolean answered;   /* the request got its content */
	Document document;
	gboolean linked;
	gint64 input_time;   /* the last key press or click in the view */
} ViewState;

#define STATE_KEY "gsurf-protocol-state"
/* Far more than a view has; the tables only must not grow for ever. */
#define STATE_LIMIT (1024)
/* How long after an input a navigation still counts as its effect. */
#define INPUT_WINDOW (G_USEC_PER_SEC)

static void
document_set(Document *document, const Document *from)
{
	gchar *uri = from != NULL ? g_strdup(from->uri) : NULL;

	g_free(document->uri);
	document->uri = uri;
	document->flags = from != NULL ? from->flags : GSURF_PROTOCOL_FROM_WEB;
	document->generated = from != NULL && from->generated;
}

static void
document_free(gpointer data)
{
	Document *document = data;

	g_free(document->uri);
	g_free(document);
}

static void
state_free(gpointer data)
{
	ViewState *state = data;

	g_hash_table_unref(state->grants);
	g_hash_table_unref(state->visited);
	g_hash_table_unref(state->decided);
	g_free(state->returning);
	g_free(state->request.uri);
	g_free(state->document.uri);
	g_free(state);
}

/* The state of an attached view, NULL for any other. */
static ViewState *
view_state(WebKitWebView *view)
{
	return view != NULL ? g_object_get_data(G_OBJECT(view), STATE_KEY) : NULL;
}

/* Whether @uri is an address this adapter serves. */
static gboolean
is_protocol_uri(const gchar *uri)
{
	const gchar *scheme = uri != NULL ? g_uri_peek_scheme(uri) : NULL;

	return g_strcmp0(scheme, "gopher") == 0 || g_strcmp0(scheme, "gemini") == 0;
}

/* Whether two addresses name the same server. */
static gboolean
same_server(const gchar *a, const gchar *b)
{
	g_autoptr(GUri) first = g_uri_parse(a, G_URI_FLAGS_ENCODED, NULL);
	g_autoptr(GUri) second = g_uri_parse(b, G_URI_FLAGS_ENCODED, NULL);

	return first != NULL && second != NULL &&
		g_strcmp0(g_uri_get_scheme(first), g_uri_get_scheme(second)) == 0 &&
		g_strcmp0(g_uri_get_host(first), g_uri_get_host(second)) == 0 &&
		g_uri_get_port(first) == g_uri_get_port(second);
}

static void
grant(ViewState *state, const gchar *uri, GsurfProtocolFlags flags)
{
	if (flags == GSURF_PROTOCOL_FROM_WEB || !is_protocol_uri(uri))
		return;
	if (g_hash_table_size(state->grants) >= STATE_LIMIT)
		g_hash_table_remove_all(state->grants);
	g_hash_table_replace(state->grants, g_strdup(uri), GUINT_TO_POINTER((guint)flags));
}

/* Whether the view shows one of our documents and a navigation now is that
 * document's own (see "linked" above). */
static gboolean
shows_document(WebKitWebView *view, ViewState *state)
{
	if (state->document.uri == NULL || !is_protocol_uri(webkit_web_view_get_uri(view)))
		return FALSE;
	return !state->linked || (state->input_time != 0 &&
		g_get_monotonic_time() - state->input_time < INPUT_WINDOW);
}

void
gsurf_webkit_protocol_note_input(WebKitWebView *view)
{
	ViewState *state = view_state(view);

	if (state != NULL)
		state->input_time = g_get_monotonic_time();
}

/* The input the view's widget gets; keys a window consumes before it are
 * noted by the window. */
static gboolean
note_event(GdkEventType type, WebKitWebView *view)
{
	if (type == GDK_BUTTON_PRESS || type == GDK_BUTTON_RELEASE || type == GDK_KEY_PRESS ||
	    type == GDK_TOUCH_BEGIN || type == GDK_TOUCH_END)
		gsurf_webkit_protocol_note_input(view);
	return FALSE;
}

#ifdef GSURF_BACKEND_GTK4
static gboolean
on_input_event(GtkEventControllerLegacy *controller, GdkEvent *event, gpointer data)
{
	return note_event(gdk_event_get_event_type(event),
		WEBKIT_WEB_VIEW(gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(controller))));
}
#else
static gboolean
on_input_event(GtkWidget *widget, GdkEvent *event, gpointer data)
{
	return note_event(gdk_event_get_event_type(event), WEBKIT_WEB_VIEW(widget));
}
#endif

static void
track_input(WebKitWebView *view)
{
#ifdef GSURF_BACKEND_GTK4
	GtkEventController *controller = gtk_event_controller_legacy_new();

	gtk_event_controller_set_propagation_phase(controller, GTK_PHASE_CAPTURE);
	g_signal_connect(controller, "event", G_CALLBACK(on_input_event), NULL);
	gtk_widget_add_controller(GTK_WIDGET(view), controller);
#else
	g_signal_connect(view, "event", G_CALLBACK(on_input_event), NULL);
#endif
}

static void
load_granted(WebKitWebView *view, const gchar *uri, GsurfProtocolFlags flags)
{
	ViewState *state = view_state(view);

	if (state != NULL)
		grant(state, uri, flags);
	webkit_web_view_load_uri(view, uri);
	/* WebKit writes the address its own way (host case, empty path), and
	 * that spelling is the one the request will have. */
	if (state != NULL && is_protocol_uri(uri))
		grant(state, webkit_web_view_get_uri(view), flags);
}

void
gsurf_webkit_protocol_load_uri(WebKitWebView *view, const gchar *uri)
{
	g_return_if_fail(WEBKIT_IS_WEB_VIEW(view));
	g_return_if_fail(uri != NULL);

	load_granted(view, uri, GSURF_PROTOCOL_FROM_USER);
}

void
gsurf_webkit_protocol_load_link(WebKitWebView *view, WebKitWebView *source, const gchar *uri)
{
	ViewState *state = view_state(source);
	GsurfProtocolFlags flags = GSURF_PROTOCOL_FROM_WEB;

	g_return_if_fail(WEBKIT_IS_WEB_VIEW(view));
	g_return_if_fail(uri != NULL);

	if (state != NULL) {
		flags = GPOINTER_TO_UINT(g_hash_table_lookup(state->grants, uri));
		/* The very load @source made, moved to another view; else a
		 * link of a gopher or gemini document, opened elsewhere (by a
		 * command of the user's, whatever the page). */
		if (g_strcmp0(uri, state->request.uri) == 0)
			flags |= state->request.flags;
		else if (state->document.uri != NULL && is_protocol_uri(webkit_web_view_get_uri(source)))
			flags |= GSURF_PROTOCOL_FROM_USER;
	}
	load_granted(view, uri, flags & ~GSURF_PROTOCOL_FORM_DATA);
}

void
gsurf_webkit_protocol_popup(WebKitWebView *source, WebKitWebView *popup,
	WebKitNavigationAction *action)
{
	ViewState *from = view_state(source);
	ViewState *to = view_state(popup);

	if (from == NULL || to == NULL)
		return;
	if (shows_document(source, from)) {
		grant(to, webkit_uri_request_get_uri(webkit_navigation_action_get_request(action)),
			GSURF_PROTOCOL_FROM_USER);
	} else {
		from->linked = TRUE;
		to->linked = TRUE;
	}
}

/* GTK3 proxy policy belongs to the context; GTK4 uses a network session. */
static GObject *
proxy_owner(WebKitWebView *view)
{
#ifdef GSURF_BACKEND_GTK4
	return G_OBJECT(webkit_web_view_get_network_session(view));
#else
	return G_OBJECT(webkit_web_view_get_context(view));
#endif
}

/* Keep explicit gsurf proxy changes effective for non-HTTP protocols too. */
void
gsurf_webkit_protocol_set_proxy(WebKitWebView *view, const gchar *uri)
{
	g_object_set_data_full(proxy_owner(view), "gsurf-protocol-proxy", g_strdup(uri), g_free);
}

void
gsurf_webkit_protocol_set_session_proxy(GObject *owner, const gchar *uri)
{
	g_return_if_fail(G_IS_OBJECT(owner));
	g_object_set_data_full(owner, "gsurf-protocol-container-proxy",
		uri != NULL && *uri != '\0' ? g_strdup(uri) : NULL, g_free);
}

/* The proxy a fetch for @view goes through: its container's, else the
 * global one, else none (GIO's default resolver). */
static const gchar *
fetch_proxy(WebKitWebView *view)
{
	GObject *owner;
	const gchar *proxy;

	if (view == NULL)
		return NULL;
	owner = proxy_owner(view);
	proxy = g_object_get_data(owner, "gsurf-protocol-container-proxy");
	return proxy != NULL ? proxy : g_object_get_data(owner, "gsurf-protocol-proxy");
}

/*
 * Where the pin of the gemini server of @uri belongs: NULL for the shared,
 * persistent directory. A view of a temporary container or of an ephemeral
 * session leaves no trace of the capsules it visits on the disk: its pins
 * are with its session's data, in this process's runtime directory. A
 * server that is already pinned persistently is held to that pin, which
 * writes nothing.
 */
static gchar *
fetch_trust_directory(WebKitWebView *view, const gchar *uri)
{
	GsurfConfig *config = gsurf_config_get_default();
	WebKitWebsiteDataManager *manager;
	const gchar *runtime;
	const gchar *base;

	if (view == NULL || g_ascii_strncasecmp(uri, "gemini:", 7) != 0)
		return NULL;
#ifdef GSURF_BACKEND_GTK4
	manager = webkit_network_session_get_website_data_manager(
		webkit_web_view_get_network_session(view));
#else
	manager = webkit_web_view_get_website_data_manager(view);
#endif
	base = webkit_website_data_manager_get_base_data_directory(manager);
	/* A temporary container's session is a persistent one to WebKit, in
	 * the runtime directory (gsurf-container-registry.c). */
	runtime = gsurf_runtime_dir_get(NULL);
	if (runtime == NULL ||
	    !(webkit_website_data_manager_is_ephemeral(manager) ||
	      (config != NULL && config->ephemeral) ||
	      (base != NULL && g_str_has_prefix(base, runtime))))
		return NULL;
	if (gsurf_protocol_has_pin(uri, NULL))
		return NULL;
	return g_build_filename(base != NULL && g_str_has_prefix(base, runtime) ? base : runtime,
		"gemini", "certificates", NULL);
}

/* Called when the view navigates or releases its current cancellable. */
static void
cancel_request(gpointer data)
{
	g_cancellable_cancel(G_CANCELLABLE(data));
	g_object_unref(data);
}

/* Explicit owner teardown must cancel even when an embedder or WebKit
 * retains the native view after the library wrapper has been disposed. */
void
gsurf_webkit_protocol_cancel(WebKitWebView *view)
{
	g_object_set_data(G_OBJECT(view), "gsurf-protocol-cancellable", NULL);
}

/* Finish with an explicit content policy, including server-supplied HTML.
 * Small-web pages can display passive content, but cannot execute scripts
 * or make automatic HTTP fetches. Downloads retain the exact body bytes. */
static void
finish_content(WebKitURISchemeRequest *request, GBytes *bytes, const gchar *mime)
{
	g_autoptr(GInputStream) stream = g_memory_input_stream_new_from_bytes(bytes);
	g_autoptr(WebKitURISchemeResponse) response = webkit_uri_scheme_response_new(stream, g_bytes_get_size(bytes));
	SoupMessageHeaders *headers = soup_message_headers_new(SOUP_MESSAGE_HEADERS_RESPONSE);
	webkit_uri_scheme_response_set_content_type(response, mime);
	soup_message_headers_append(headers, "Content-Security-Policy",
		"default-src 'none'; style-src 'unsafe-inline'; img-src data: gopher: gemini:; "
		"form-action gopher: gemini:; base-uri 'none'; frame-ancestors 'none'");
	soup_message_headers_append(headers, "X-Content-Type-Options", "nosniff");
	webkit_uri_scheme_response_set_http_headers(response, headers);
	/* set_http_headers takes full ownership of headers. */
	webkit_uri_scheme_request_finish_with_response(request, response);
}

/* Apply only to the request that started this worker; an obsolete completion
 * is cancelled without replacing the current page or its form state. */
static void
fetch_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	SchemeRequest *pending = user_data;
	g_autoptr(WebKitWebView) view = g_weak_ref_get(&pending->view);
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = gsurf_protocol_fetch_finish(result, &error);
	g_autofree gchar *html = NULL;
	g_autoptr(GBytes) bytes = NULL;
	g_autofree gchar *title = NULL;
	g_autofree gchar *target = NULL;
	const gchar *uri = webkit_uri_scheme_request_get_uri(pending->request);
	ViewState *state = view_state(view);

	if (view == NULL || g_cancellable_is_cancelled(pending->cancellable)) {
		g_clear_error(&error);
		error = g_error_new_literal(G_IO_ERROR, G_IO_ERROR_CANCELLED, "Navigation cancelled");
		webkit_uri_scheme_request_finish_error(pending->request, error);
	} else {
		if (response == NULL) {
			html = gsurf_protocol_message_page("Unable to load page", error->message, NULL);
		} else if (response->status / 10 == 1) {
			html = gsurf_protocol_input_page(uri, response->meta, response->status == 11);
		} else if (response->status / 10 == 3) {
			target = g_uri_resolve_relative(uri, response->meta, G_URI_FLAGS_ENCODED, NULL);
			html = gsurf_protocol_message_page("Gemini redirect", response->meta, target);
		} else if (response->status / 10 != 2) {
			title = g_strdup_printf("Gemini status %d%s", response->status,
				response->status / 10 == 6 ? " — client certificate required (unsupported)" : "");
			html = gsurf_protocol_message_page(title, response->meta, NULL);
		}
		/* What the main frame is about to commit. */
		if (pending->main && state != NULL && g_strcmp0(uri, state->request.uri) == 0) {
			state->request.generated = html != NULL || response->generated;
			state->answered = TRUE;
		}
		if (html != NULL) {
			bytes = g_bytes_new(html, strlen(html));
			finish_content(pending->request, bytes, "text/html; charset=utf-8");
		} else {
			finish_content(pending->request, response->body, response->mime);
		}
	}
	g_weak_ref_clear(&pending->view);
	g_object_unref(pending->cancellable);
	g_object_unref(pending->request);
	g_free(pending);
}

/* The context may outlive every gsurf view. The callback owns no host state;
 * any view using that context can retrieve the registered schemes. */
static void
scheme_requested(WebKitURISchemeRequest *request, gpointer data)
{
	WebKitWebView *view = webkit_uri_scheme_request_get_web_view(request);
	const gchar *uri = webkit_uri_scheme_request_get_uri(request);
	ViewState *state = view_state(view);
	GsurfProtocolFlags flags = GSURF_PROTOCOL_FROM_WEB;
	g_autofree gchar *trust = NULL;
	SchemeRequest *pending;
	GCancellable *group;
	gboolean main;

	/* An address with a grant is what the user asked for: a frame that
	 * loads meanwhile must not take its place. */
	main = state != NULL && g_hash_table_remove(state->decided, uri) &&
		(state->starting || g_hash_table_contains(state->grants, uri));
	if (main) {
		/* 1. The view's own document: the rights somebody gave this
		 *    address, else a web page's. */
		Document document = { (gchar *)uri, GSURF_PROTOCOL_FROM_WEB, FALSE };

		flags = GPOINTER_TO_UINT(g_hash_table_lookup(state->grants, uri));
		g_hash_table_remove(state->grants, uri);
		state->starting = FALSE;
		document.flags = flags;
		document_set(&state->request, &document);
		state->answered = FALSE;
	} else if (state != NULL && state->document.uri != NULL) {
		/* 2. An image of a gopher or gemini document: from the same
		 *    server as the document itself, else as from a web page. */
		if (same_server(uri, state->document.uri))
			flags = state->document.flags & ~GSURF_PROTOCOL_FORM_DATA;
	} else {
		/* 3. A frame, image or fetch of a web page (or of a view gsurf
		 *    does not know): nothing is contacted. */
		g_autoptr(GError) error = g_error_new_literal(G_IO_ERROR,
			G_IO_ERROR_PERMISSION_DENIED,
			"A web page may not load gopher or gemini content into itself");

		webkit_uri_scheme_request_finish_error(request, error);
		return;
	}

	pending = g_new0(SchemeRequest, 1);
	group = g_object_get_data(G_OBJECT(view), "gsurf-protocol-cancellable");
	pending->main = main;
	pending->request = g_object_ref(request);
	pending->cancellable = group != NULL ? g_object_ref(group) : g_cancellable_new();
	g_weak_ref_init(&pending->view, view);
	if (group == NULL)
		g_object_set_data_full(G_OBJECT(view), "gsurf-protocol-cancellable",
			g_object_ref(pending->cancellable), cancel_request);
	trust = fetch_trust_directory(view, uri);
	gsurf_protocol_fetch_async(uri, trust, fetch_proxy(view), flags,
		pending->cancellable, fetch_done, pending);
}

/* The stop action changes is-loading without starting another navigation. */
static void
loading_changed(WebKitWebView *view, GParamSpec *pspec, gpointer data)
{
	if (!webkit_web_view_is_loading(view))
		g_object_set_data(G_OBJECT(view), "gsurf-protocol-cancellable", NULL);
}

/* The page the main frame now shows: one of ours only when it is the answer
 * to our last top-level request, or comes back from WebKit's page cache
 * (no request) by an accepted back, forward or reload. */
static void
document_committed(WebKitWebView *view, ViewState *state)
{
	const gchar *uri = webkit_web_view_get_uri(view);
	const Document *document = NULL;

	if (state->answered && g_strcmp0(uri, state->request.uri) == 0)
		document = &state->request;
	else if (g_strcmp0(uri, state->returning) == 0)
		document = g_hash_table_lookup(state->visited, uri);
	document_set(&state->document, document);
	state->starting = FALSE;
	state->answered = FALSE;
	g_clear_pointer(&state->returning, g_free);
	if (document == NULL) {
		document_set(&state->request, NULL);
		return;
	}
	document_set(&state->request, &state->document);

	/* What the user once asked for stays allowed for going back to it,
	 * even if a page linked there later. */
	if (g_hash_table_size(state->visited) >= STATE_LIMIT)
		g_hash_table_remove_all(state->visited);
	{
		const Document *before = g_hash_table_lookup(state->visited, uri);
		Document *copy = g_new0(Document, 1);

		document_set(copy, &state->document);
		if (before != NULL)
			copy->flags |= before->flags;
		g_hash_table_replace(state->visited, g_strdup(uri), copy);
	}
}

/* Navigation interrupts blocked socket I/O from the previous document. */
static void
load_changed(WebKitWebView *view, WebKitLoadEvent event, gpointer data)
{
	ViewState *state = view_state(view);

	if (event == WEBKIT_LOAD_STARTED)
		gsurf_webkit_protocol_cancel(view);
	if (state == NULL)
		return;
	/* These events are the main frame's alone, and come right before its
	 * request: the one way to tell it from a frame's. The view's address
	 * is still the old page's then. */
	if (event == WEBKIT_LOAD_STARTED || event == WEBKIT_LOAD_REDIRECTED) {
		state->starting = TRUE;
		state->answered = FALSE;
	} else if (event == WEBKIT_LOAD_COMMITTED) {
		document_committed(view, state);
	}
}

/* Give a gopher or gemini navigation the rights of who started it. Frames
 * come here too and cannot be told apart, which is harmless: only the main
 * frame's request uses a grant. */
static void
attribute_navigation(WebKitWebView *view, ViewState *state, WebKitNavigationAction *action,
	const gchar *uri)
{
	WebKitNavigationType type = webkit_navigation_action_get_navigation_type(action);

	if (g_hash_table_size(state->decided) >= STATE_LIMIT)
		g_hash_table_remove_all(state->decided);
	g_hash_table_add(state->decided, g_strdup(uri));
	if (g_hash_table_contains(state->grants, uri))
		return;
	if (type == WEBKIT_NAVIGATION_TYPE_BACK_FORWARD || type == WEBKIT_NAVIGATION_TYPE_RELOAD) {
		/* The rights the page had when it was opened. */
		const Document *document = g_hash_table_lookup(state->visited, uri);

		g_free(state->returning);
		state->returning = g_strdup(uri);
		if (document != NULL)
			grant(state, uri, document->flags);
		return;
	}
	/* A generated document has only links and forms. HTML from a server
	 * runs no script either (Content-Security-Policy), but can refresh
	 * itself to anywhere, so there it takes a click. */
	if (state->linked && type != WEBKIT_NAVIGATION_TYPE_LINK_CLICKED)
		return;
	if (shows_document(view, state) && (state->document.generated ||
	    (type == WEBKIT_NAVIGATION_TYPE_LINK_CLICKED &&
	     webkit_navigation_action_is_user_gesture(action))))
		grant(state, uri, GSURF_PROTOCOL_FROM_USER);
}

/* WebKit handles form encoding; the protocol wants a raw encoded query (or
 * selector TAB query), not a named HTML field. Recognize same-resource forms
 * by their field and URI, including prompts restored from the back/forward
 * cache without a new scheme request. Only a document gsurf generated has
 * such a form, and its answers become a Gopher+ data block only when no web
 * page can have submitted it (shows_document()). */
static gboolean
decide_policy(WebKitWebView *view, WebKitPolicyDecision *decision,
	WebKitPolicyDecisionType type, gpointer data)
{
	WebKitNavigationAction *action;
	ViewState *state = view_state(view);
	const gchar *requested;
	GsurfProtocolFlags flags;
	g_autoptr(GUri) current = NULL;
	g_autoptr(GUri) target = NULL;
	g_autofree gchar *uri = NULL;

	if (type != WEBKIT_POLICY_DECISION_TYPE_NAVIGATION_ACTION || state == NULL)
		return FALSE;
	action = webkit_navigation_policy_decision_get_navigation_action(WEBKIT_NAVIGATION_POLICY_DECISION(decision));
	requested = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));
	if (!is_protocol_uri(requested))
		return FALSE;
	if (webkit_navigation_action_get_navigation_type(action) != WEBKIT_NAVIGATION_TYPE_FORM_SUBMITTED ||
	    state->document.uri == NULL || !state->document.generated)
		goto attribute;
	current = g_uri_parse(state->document.uri, G_URI_FLAGS_ENCODED, NULL);
	target = g_uri_parse(requested, G_URI_FLAGS_ENCODED, NULL);
	if (current == NULL || target == NULL || !same_server(state->document.uri, requested) ||
	    g_strcmp0(g_uri_get_path(current), g_uri_get_path(target)) != 0)
		goto attribute;
	uri = gsurf_protocol_input_uri(requested, NULL);
	if (uri == NULL)
		goto attribute;
	/* The answers go where the form came from, with the same rights. */
	flags = GSURF_PROTOCOL_FROM_WEB;
	if (shows_document(view, state))
		flags = state->document.flags | GSURF_PROTOCOL_FORM_DATA;
	webkit_policy_decision_ignore(decision);
	load_granted(view, uri, flags);
	return TRUE;
attribute:
	attribute_navigation(view, state, action, requested);
	return FALSE;
}

/* Called before the first load on each native view, including LRG's hidden
 * WebView. Registration belongs to the context, while state belongs to views. */
void
gsurf_webkit_protocol_attach(WebKitWebView *view)
{
	WebKitWebContext *context = webkit_web_view_get_context(view);
	GsurfConfig *config = gsurf_config_get_default();
	ViewState *state;

	if (g_object_get_data(G_OBJECT(context), "gsurf-protocol-registered") == NULL) {
		webkit_web_context_register_uri_scheme(context, "gopher", scheme_requested, NULL, NULL);
		webkit_web_context_register_uri_scheme(context, "gemini", scheme_requested, NULL, NULL);
		g_object_set_data(G_OBJECT(context), "gsurf-protocol-registered", GINT_TO_POINTER(1));
	}
	if (g_object_get_data(G_OBJECT(view), "gsurf-protocol-attached") != NULL)
		return;
	if (config != NULL) {
		const gchar *proxy = "";
		const gchar *last = g_object_get_data(proxy_owner(view), "gsurf-protocol-config-proxy");

		if (g_strcmp0(config->proxy_mode, "none") == 0)
			proxy = "direct://";
		else if (g_strcmp0(config->proxy_mode, "custom") == 0 && config->proxy_uri != NULL)
			proxy = config->proxy_uri;
		/* Once per session and config value: another view of it may have
		 * been given a proxy since (gsurf_view_set_proxy()). */
		if (g_strcmp0(last, proxy) != 0) {
			g_object_set_data_full(proxy_owner(view), "gsurf-protocol-config-proxy",
				g_strdup(proxy), g_free);
			gsurf_webkit_protocol_set_proxy(view, *proxy != '\0' ? proxy : NULL);
		}
	}
	g_object_set_data(G_OBJECT(view), "gsurf-protocol-attached", GINT_TO_POINTER(1));
	state = g_new0(ViewState, 1);
	state->grants = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	state->decided = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	state->visited = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, document_free);
	g_object_set_data_full(G_OBJECT(view), STATE_KEY, state, state_free);
	track_input(view);
	g_signal_connect(view, "load-changed", G_CALLBACK(load_changed), NULL);
	g_signal_connect(view, "notify::is-loading", G_CALLBACK(loading_changed), NULL);
	g_signal_connect(view, "decide-policy", G_CALLBACK(decide_policy), NULL);
}
