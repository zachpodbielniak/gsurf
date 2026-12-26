/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <gsurf.h>
#include "backend/webkit/gsurf-webkit-protocol.h"
#include "protocol/gsurf-protocol.h"
#include "protocol-server.h"
#include "webkit-test-util.h"
#include <string.h>
#include <unistd.h>

/* Run only when explicitly opted into a display/web-process integration. */
static gboolean
have_display(void)
{
	if (g_getenv("GSURF_TEST_GUI") == NULL) {
		g_test_skip("set GSURF_TEST_GUI=1 to exercise WebKit protocols");
		return FALSE;
	}
#ifdef GSURF_BACKEND_GTK3
	g_assert_true(gtk_init_check(NULL, NULL));
#else
	g_assert_true(gtk_init_check());
#endif
	return TRUE;
}

/* A bound applies to both loading and embedding-side script evaluation. */
static gboolean
deadline(gpointer data)
{
	g_error("WebKit protocol integration timed out");
	return G_SOURCE_REMOVE;
}

typedef struct {
	GMainLoop *loop;
	const gchar *uri;
	gboolean started;
} LoadWait;

/* A cancelled older load can emit FINISHED while a new one is pending. */
static void
loaded(WebKitWebView *view, WebKitLoadEvent event, gpointer data)
{
	LoadWait *wait = data;
	if (event == WEBKIT_LOAD_STARTED)
		wait->started = TRUE;
	if (event == WEBKIT_LOAD_FINISHED && wait->started &&
	    (wait->uri == NULL || g_strcmp0(wait->uri, webkit_web_view_get_uri(view)) == 0))
		g_main_loop_quit(wait->loop);
}

/* Report actual navigation failures instead of mistaking an error document
 * for successful native protocol integration. */
static gboolean
load_failed(WebKitWebView *view, WebKitLoadEvent event, const gchar *uri,
	GError *error, gpointer data)
{
	if (!g_error_matches(error, WEBKIT_NETWORK_ERROR, WEBKIT_NETWORK_ERROR_CANCELLED) &&
	    !g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
		g_error("WebKit failed loading %s: %s", uri, error->message);
	return FALSE;
}

/* Wait for document loading, bounded by a source we always remove. */
static void
wait_load(WebKitWebView *view, const gchar *uri)
{
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	LoadWait wait = { loop, uri, uri == NULL };
	gulong handler = g_signal_connect(view, "load-changed", G_CALLBACK(loaded), &wait);
	guint timeout = g_timeout_add_seconds(15, deadline, NULL);
	if (uri != NULL)
		gsurf_webkit_protocol_load_uri(view, uri);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_signal_handler_disconnect(view, handler);
}

/* Return the result of a test-side DOM inspection. No page script is trusted. */
typedef struct {
	GMainLoop *loop;
	gchar *text;
} ScriptResult;

static void
script_done(GObject *source, GAsyncResult *result, gpointer data)
{
	ScriptResult *script = data;
	g_autoptr(GError) error = NULL;
	g_autoptr(JSCValue) value = webkit_web_view_evaluate_javascript_finish(WEBKIT_WEB_VIEW(source), result, &error);
	g_assert_no_error(error);
	script->text = jsc_value_to_string(value);
	g_main_loop_quit(script->loop);
}

/* Embedding-side evaluation remains available with page JavaScript disabled. */
static gchar *
evaluate(WebKitWebView *view, const gchar *expression)
{
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	ScriptResult result = { loop, NULL };
	guint timeout = g_timeout_add_seconds(10, deadline, NULL);
	webkit_web_view_evaluate_javascript(view, expression, -1, NULL, NULL, NULL, script_done, &result);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	return result.text;
}

/* Load a real Gopher menu through the public view and inspect its DOM. */
static void
test_menu(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *href = NULL;
	const gchar *reply = "iLocal menu <safe>\tfake\tfake\t0\r\n1Next\t/next\tlocalhost\t70\r\n.\r\n";
	if (!have_display())
		return;
	protocol_server_start(&server, reply, strlen(reply), NULL);
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/", server.port);
	wait_load(native, uri);
	protocol_server_stop(&server);
	text = evaluate(native, "document.body.textContent");
	href = evaluate(native, "document.querySelector('a').getAttribute('href')");
	g_assert_nonnull(strstr(text, "Local menu <safe>"));
	g_assert_cmpstr(href, ==, "gopher://localhost/1/next");
	g_assert_cmpstr(gsurf_view_get_uri(view), ==, uri);
	g_free(server.request);
}

/* A type-7 prompt submits a standard HTML GET form;
 * the adapter converts that navigation into a Gopher selector TAB query. */
static void
test_search(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *ignored = NULL;
	g_autofree gchar *text = NULL;
	const gchar *reply = "iSearch result\tfake\tfake\t0\r\n.\r\n";
	if (!have_display())
		return;
	protocol_server_start(&server, reply, strlen(reply), NULL);
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/7find", server.port);
	wait_load(native, uri);
	ignored = evaluate(native, "document.querySelector('input').value='a b+c'; document.querySelector('form').requestSubmit(); 'submitted'");
	wait_load(native, NULL);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, "find\ta b+c\r\n");
	text = evaluate(native, "document.body.textContent");
	g_assert_nonnull(strstr(text, "Search result"));
	g_assert_nonnull(strstr(webkit_web_view_get_uri(native), "/7find%09a%20b%2Bc"));
	g_clear_pointer(&server.request, g_free);
	/* Restore the prompt through browser history and submit it again. */
	webkit_web_view_go_back(native);
	wait_load(native, NULL);
	g_assert_cmpstr(webkit_web_view_get_uri(native), ==, uri);
	protocol_server_start(&server, reply, strlen(reply), NULL);
	g_clear_pointer(&ignored, g_free);
	ignored = evaluate(native, "document.querySelector('input').value='again'; document.querySelector('form').requestSubmit(); 'submitted'");
	wait_load(native, NULL);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, "find\tagain\r\n");
	g_free(server.request);
}

#ifdef GSURF_BACKEND_GTK3
/* Inject real key events, as the offscreen engine does, without evaluating
 * JavaScript in a document whose scripting capability is disabled. */
static void
send_key(GtkWidget *widget, guint keyval)
{
	GdkDisplay *display = gtk_widget_get_display(widget);
	GdkKeymapKey *keys = NULL;
	gint count = 0;
	guint i;
	g_assert_true(gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(display),
		keyval, &keys, &count));
	for (i = 0; i < 2; i++) {
		GdkEvent *event = gdk_event_new(i == 0 ? GDK_KEY_PRESS : GDK_KEY_RELEASE);
		event->key.window = g_object_ref(gtk_widget_get_window(widget));
		event->key.send_event = TRUE;
		event->key.time = GDK_CURRENT_TIME;
		event->key.keyval = keyval;
		event->key.hardware_keycode = (guint16)keys[0].keycode;
		event->key.group = (guint8)keys[0].group;
		gdk_event_set_device(event, gdk_seat_get_keyboard(gdk_display_get_default_seat(display)));
		gtk_main_do_event(event);
		gdk_event_free(event);
	}
	g_free(keys);
}

/* A native Enter key submits the prompt while page JavaScript is disabled. */
/* A real Enter event submits a Gopher+ ASK form with scripting disabled. */
static void
test_scriptless_ask(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	GtkWidget *window;
	WebKitWebView *native;
	g_autofree gchar *uri = NULL;
	const gchar *prompt = "+-1\r\n+ASK:\r\n Ask: Name\r\n.\r\n";
	const gchar *expected = "ask\t+\t1\r\n+-1\r\na\r\n.\r\n";
	if (!have_display())
		return;
	protocol_server_start(&server, prompt, strlen(prompt), NULL);
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	webkit_settings_set_hardware_acceleration_policy(webkit_web_view_get_settings(native),
		WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
	window = gtk_offscreen_window_new();
	gtk_window_set_default_size(GTK_WINDOW(window), 800, 600);
	gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(native));
	gtk_widget_show_all(window);
	webkit_settings_set_enable_javascript(webkit_web_view_get_settings(native), FALSE);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/0ask%%09%%09%%3F", server.port);
	wait_load(native, uri);
	protocol_server_stop(&server);
	g_clear_pointer(&server.request, g_free);
	server.request_length = strlen(expected);
	protocol_server_start(&server, "+2\r\nOK", 6, NULL);
	gtk_widget_grab_focus(GTK_WIDGET(native));
	send_key(GTK_WIDGET(native), GDK_KEY_a);
	send_key(GTK_WIDGET(native), GDK_KEY_Return);
	wait_load(native, NULL);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, expected);
	g_free(server.request);
	gtk_widget_destroy(window);
}
static void
test_scriptless_search(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	GtkWidget *window;
	WebKitWebView *native;
	g_autofree gchar *uri = NULL;
	const gchar *reply = "iKeyboard result\tfake\tfake\t0\r\n.\r\n";
	if (!have_display())
		return;
	protocol_server_start(&server, reply, strlen(reply), NULL);
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	window = gtk_offscreen_window_new();
	webkit_settings_set_hardware_acceleration_policy(webkit_web_view_get_settings(native),
		WEBKIT_HARDWARE_ACCELERATION_POLICY_NEVER);
	gtk_window_set_default_size(GTK_WINDOW(window), 800, 600);
	gtk_container_add(GTK_CONTAINER(window), GTK_WIDGET(native));
	gtk_widget_show_all(window);
	webkit_settings_set_enable_javascript(webkit_web_view_get_settings(native), FALSE);
	g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/7find", server.port);
	wait_load(native, uri);
	gtk_widget_grab_focus(GTK_WIDGET(native));
	send_key(GTK_WIDGET(native), GDK_KEY_a);
	send_key(GTK_WIDGET(native), GDK_KEY_Return);
	wait_load(native, NULL);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, "find\ta\r\n");
	g_free(server.request);
	gtk_widget_destroy(window);
}
#endif

/* Same adapter on a WebView created without the gsurf GTK view subclass,
 * matching the offscreen engine's attachment path. */
static void
test_gemini(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(WebKitWebView) native = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *text = NULL;
	const gchar *reply = "20 text/gemini\r\n# Native capsule\n=> /next Next\n";
	if (!have_display())
		return;
	protocol_server_start(&server, reply, strlen(reply), "tests/fixtures/gemini-server.pem");
	native = WEBKIT_WEB_VIEW(g_object_ref_sink(webkit_web_view_new()));
	gsurf_webkit_protocol_attach(native);
	g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
	uri = g_strdup_printf("gemini://127.0.0.1:%u/", server.port);
	wait_load(native, uri);
	protocol_server_stop(&server);
	text = evaluate(native, "document.querySelector('h1').textContent");
	g_assert_cmpstr(text, ==, " Native capsule");
	g_free(server.request);
}

/* A temporary container pins on first use too, but with its own data in
 * the runtime directory; a pin of the persistent sessions still holds. */
static void
test_gemini_temporary(void)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	const gchar *reply = "20 text/gemini\r\n# Private capsule\n";
	ProtocolServer server = { 0 };
	g_autofree gchar *uri = NULL;
	guint i;

	if (!have_display())
		return;
	/* 0: temporary; 1: the default session pins; 2: temporary again, and
	 * the certificate changed. */
	for (i = 0; i < 3; i++) {
		g_autoptr(GsurfView) view = NULL;
		g_autofree gchar *id = NULL;
		g_autofree gchar *text = NULL;
		WebKitWebView *native;

		protocol_server_start(&server, reply, strlen(reply), i == 2 ?
			"tests/fixtures/gemini-changed.pem" : "tests/fixtures/gemini-server.pem");
		if (uri == NULL)
			uri = g_strdup_printf("gemini://127.0.0.1:%u/", server.port);
		if (i != 1)
			id = g_strdup(gsurf_container_get_id(
				gsurf_container_registry_new_temporary(registry, NULL)));
		view = gsurf_view_new_full(NULL, id, NULL, FALSE);
		native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
		g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
		wait_load(native, uri);
		protocol_server_stop(&server);
		g_clear_pointer(&server.request, g_free);
		text = evaluate(native, "document.body.textContent");
		g_assert_nonnull(strstr(text, i == 2 ? "certificate changed" : "Private capsule"));
		g_assert_cmpint(gsurf_protocol_has_pin(uri, NULL), ==, i != 0);
		if (i == 0) {
			g_autofree gchar *pins = g_build_filename(gsurf_container_get_data_dir(
				gsurf_container_registry_lookup(registry, id)),
				"gemini", "certificates", NULL);

			g_assert_true(gsurf_protocol_has_pin(uri, pins));
		}
	}
}

/* Sensitive input replaces the existing query and reuses the pinned TLS
 * identity when the form navigates to its encoded response URI. */
static void
test_gemini_input(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *input_type = NULL;
	g_autofree gchar *ignored = NULL;
	g_autofree gchar *expected = NULL;
	const gchar *prompt = "11 Enter a value\r\n";
	const gchar *reply = "20 text/gemini\r\n# Input accepted\n";
	if (!have_display())
		return;
	protocol_server_start(&server, prompt, strlen(prompt), "tests/fixtures/gemini-server.pem");
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
	uri = g_strdup_printf("gemini://127.0.0.1:%u/input?old-query", server.port);
	wait_load(native, uri);
	protocol_server_stop(&server);
	g_clear_pointer(&server.request, g_free);
	input_type = evaluate(native, "document.querySelector('input').type");
	g_assert_cmpstr(input_type, ==, "password");
	protocol_server_start(&server, reply, strlen(reply), "tests/fixtures/gemini-server.pem");
	expected = g_strdup_printf("gemini://127.0.0.1:%u/input?a%sb%sc\r\n", server.port, "%20", "%2B");
	ignored = evaluate(native, "document.querySelector('input').value='a b+c'; document.querySelector('form').requestSubmit(); 'submitted'");
	wait_load(native, NULL);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, expected);
	g_free(server.request);
}

/* Switching pages or stopping a pending scheme load cancels its socket work,
 * and a later completion must not replace the new document. */
static void
test_cancel_navigation(void)
{
	guint i;
	if (!have_display())
		return;
	for (i = 0; i < 3; i++) {
		ProtocolServer server = { 0 };
		g_autoptr(GsurfView) view = gsurf_view_new();
		WebKitWebView *native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
		g_autoptr(WebKitWebView) retained_native = g_object_ref(native);
		g_autoptr(GCancellable) cancel = NULL;
		g_autofree gchar *uri = NULL;
		guint timeout = g_timeout_add_seconds(10, deadline, NULL);
		server.stall = TRUE;
		protocol_server_start(&server, "", 0, NULL);
		uri = g_strdup_printf("gopher://127.0.0.1:%u/0pending", server.port);
		g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);
		gsurf_webkit_protocol_load_uri(native, uri);
		while (g_object_get_data(G_OBJECT(native), "gsurf-protocol-cancellable") == NULL)
			g_main_context_iteration(NULL, TRUE);
		cancel = g_object_ref(g_object_get_data(G_OBJECT(native), "gsurf-protocol-cancellable"));
		if (i == 0) {
			webkit_web_view_stop_loading(native);
			while (!g_cancellable_is_cancelled(cancel))
				g_main_context_iteration(NULL, TRUE);
		}
		if (i == 2) {
			g_clear_object(&view);
			g_assert_true(g_cancellable_is_cancelled(cancel));
		}
		wait_load(native, "about:blank");
		g_assert_true(g_cancellable_is_cancelled(cancel));
		protocol_server_stop(&server);
		g_assert_cmpstr(webkit_web_view_get_uri(native), ==, "about:blank");
		g_source_remove(timeout);
		g_free(server.request);
	}
}

/* An explicit browser proxy must receive the connection attempt. A denied
 * CONNECT fails closed instead of falling back to direct destination access. */
static void
test_proxy(gconstpointer data)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autofree gchar *proxy = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfConfig) saved_config = NULL;
	const gchar *reply = "HTTP/1.0 403 Forbidden\r\nContent-Length: 0\r\n\r\n";
	if (!have_display())
		return;
	protocol_server_start(&server, reply, strlen(reply), NULL);
	proxy = g_strdup_printf("http://127.0.0.1:%u", server.port);
	if (GPOINTER_TO_INT(data) == 1) {
		if (gsurf_config_get_default() != NULL)
			saved_config = g_object_ref(gsurf_config_get_default());
		config = gsurf_config_new();
		g_free(config->proxy_mode);
		g_free(config->proxy_uri);
		config->proxy_mode = g_strdup("custom");
		config->proxy_uri = g_strdup(proxy);
		gsurf_config_set_default(config);
	}
	if (GPOINTER_TO_INT(data) == 2) {
		/* a container's own proxy (#511): its views' gopher and gemini
		 * fetches go through it too, not only WebKit's HTTP */
		GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
		GsurfContainer *box = gsurf_container_registry_new_temporary(registry, NULL);
		g_autoptr(GError) error = NULL;

		g_assert_true(gsurf_container_registry_set_network(registry,
			gsurf_container_get_id(box), proxy, NULL, NULL, &error));
		g_assert_no_error(error);
		view = gsurf_view_new_full(NULL, gsurf_container_get_id(box), NULL, FALSE);
	} else {
		view = gsurf_view_new();
	}
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	if (GPOINTER_TO_INT(data) == 1) {
		gsurf_config_set_default(saved_config);
	} else if (GPOINTER_TO_INT(data) == 0) {
		gsurf_view_set_proxy(view, proxy);
	} else if (GPOINTER_TO_INT(data) == 3) {
		/* a proxy given at run time, then another tab of the session */
		if (gsurf_config_get_default() != NULL)
			saved_config = g_object_ref(gsurf_config_get_default());
		config = gsurf_config_new();
		g_free(config->proxy_mode);
		config->proxy_mode = g_strdup("none");
		gsurf_config_set_default(config);
		g_object_unref(gsurf_view_new());
		gsurf_view_set_proxy(view, proxy);
		g_object_unref(gsurf_view_new());
		gsurf_config_set_default(saved_config);
	}
	wait_load(native, "gopher://gsurf-proxy-test.invalid/0text");
	protocol_server_stop(&server);
	gsurf_view_set_proxy(view, NULL);
	g_assert_nonnull(server.request);
	g_assert_true(g_str_has_prefix(server.request, "CONNECT gsurf-proxy-test.invalid:70 HTTP/1."));
	text = evaluate(native, "document.body.textContent");
	g_assert_nonnull(strstr(text, "Unable to load page"));
	g_free(server.request);
}

/* Keep certificate persistence away from the user's real browser profile. */
/* A '?' menu item retrieves attributes and submits all ASK answers through
 * WebKit's form policy, including multiline framing and masked input. */
static void
test_gopher_plus_ask(void)
{
	ProtocolServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *ignored = NULL;
	g_autofree gchar *text = NULL;
	const gchar *prompt = "+-1\r\n+ASK:\r\n Ask: Name\r\n AskP: Secret\r\n AskL: Notes\r\n.\r\n";
	const gchar *reply = "+8\r\nAccepted";
	const gchar *expected = "ask\t+\t1\r\n+-1\r\nAlice\r\nsecret\r\n2\r\n..\r\nnext\r\n.\r\n";
	guint i;
	if (!have_display())
		return;
	protocol_server_start(&server, prompt, strlen(prompt), NULL);
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	uri = g_strdup_printf("gopher://127.0.0.1:%u/0ask%%09%%09%%3F", server.port);
	wait_load(native, uri);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, "ask\t!+ASK\r\n");
	g_clear_pointer(&server.request, g_free);
	for (i = 0; i < 2; i++) {
		server.request_length = strlen(expected);
		server.hold_open = TRUE;
		protocol_server_start(&server, reply, strlen(reply), NULL);
		g_clear_pointer(&ignored, g_free);
		ignored = evaluate(native, "document.querySelectorAll('input')[0].value='Alice'; "
			"document.querySelector('input[type=password]').value='secret'; "
			"document.querySelector('textarea').value='.\\nnext'; document.querySelector('form').requestSubmit(); 'submitted'");
		wait_load(native, NULL);
		protocol_server_stop(&server);
		g_assert_cmpstr(server.request, ==, expected);
		g_clear_pointer(&server.request, g_free);
		g_clear_pointer(&text, g_free);
		text = evaluate(native, "document.body.textContent");
		g_assert_nonnull(strstr(text, "Accepted"));
		if (i == 0) {
			webkit_web_view_go_back(native);
			wait_load(native, NULL);
			g_assert_cmpstr(webkit_web_view_get_uri(native), ==, uri);
		}
	}
}
/* Connect first, then load, so a fast file load cannot finish unobserved. */
static void
load_path(GsurfView *view, const gchar *input, const gchar *expected)
{
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	WebKitWebView *native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	LoadWait wait = { loop, expected, FALSE };
	gulong handler = g_signal_connect(native, "load-changed", G_CALLBACK(loaded), &wait);
	guint timeout = g_timeout_add_seconds(15, deadline, NULL);

	gsurf_view_load_uri(view, input);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_signal_handler_disconnect(native, handler);
}

/* A CLI path and a file URI both load through gsurf_view_load_uri. */
static void
test_local_file(void)
{
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autoptr(GFile) absolute_file = NULL;
	g_autoptr(GFile) other_file = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-file-XXXXXX", NULL);
	g_autofree gchar *previous = g_get_current_dir();
	g_autofree gchar *page = NULL;
	g_autofree gchar *other = NULL;
	g_autofree gchar *expected = NULL;
	g_autofree gchar *other_uri = NULL;
	g_autofree gchar *title = NULL;
	g_autofree gchar *localhost = NULL;
	const gchar *html =
		"<html><head><title>gsurf local file</title></head>"
		"<body><p id=\"mark\">opened from a path</p></body></html>\n";

	if (!have_display())
		return;
	page = g_build_filename(dir, "page.html", NULL);
	other = g_build_filename(dir, "other.html", NULL);
	g_assert_true(g_file_set_contents(page, html, -1, NULL));
	g_assert_true(g_file_set_contents(other, html, -1, NULL));
	absolute_file = g_file_new_for_path(page);
	other_file = g_file_new_for_path(other);
	expected = g_file_get_uri(absolute_file);
	other_uri = g_file_get_uri(other_file);
	view = gsurf_view_new();
	native = WEBKIT_WEB_VIEW(gsurf_view_get_native_widget(view));
	g_signal_connect(native, "load-failed", G_CALLBACK(load_failed), NULL);

	load_path(view, page, expected);
	g_assert_cmpstr(webkit_web_view_get_uri(native), ==, expected);
	g_assert_cmpstr(gsurf_view_get_uri(view), ==, expected);
	title = evaluate(native, "document.title");
	g_assert_cmpstr(title, ==, "gsurf local file");

	g_assert_cmpint(chdir(dir), ==, 0);
	load_path(view, "./other.html", other_uri);
	g_assert_cmpstr(webkit_web_view_get_uri(native), ==, other_uri);
	g_assert_cmpint(chdir(previous), ==, 0);

	localhost = g_strdup_printf("file://localhost%s", page);
	load_path(view, localhost, expected);
	g_assert_cmpstr(webkit_web_view_get_uri(native), ==, expected);
}

/* --- Who asked for the address (0.11.3) --- */

/* A gopher server on an ephemeral loopback port that answers every request
 * and counts them: "nothing was contacted" must be observable. */
typedef struct {
	GSocketService *service;
	guint16 port;
	GMutex lock;
	GPtrArray *requests;
	const gchar *body; /* the reply; NULL: a one-link menu */
} CountingServer;

static gboolean
counting_run(GThreadedSocketService *service, GSocketConnection *connection, GObject *source,
	gpointer data)
{
	CountingServer *server = data;
	g_autoptr(GString) line = g_string_new(NULL);
	g_autofree gchar *menu = NULL;
	const gchar *reply;
	gchar byte;

	g_socket_set_timeout(g_socket_connection_get_socket(connection), 5);
	while (g_input_stream_read(g_io_stream_get_input_stream(G_IO_STREAM(connection)),
		&byte, 1, NULL, NULL) == 1 && byte != '\n')
		g_string_append_c(line, byte);
	g_mutex_lock(&server->lock);
	g_ptr_array_add(server->requests, g_strchomp(g_strdup(line->str)));
	g_mutex_unlock(&server->lock);
	menu = g_strdup_printf("1next\t/next\t127.0.0.1\t%u\r\n.\r\n", server->port);
	reply = server->body != NULL ? server->body : menu;
	g_output_stream_write_all(g_io_stream_get_output_stream(G_IO_STREAM(connection)),
		reply, strlen(reply), NULL, NULL, NULL);
	return TRUE;
}

static void
counting_start(CountingServer *server, const gchar *body)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GInetAddress) ip = g_inet_address_new_from_string("127.0.0.1");
	g_autoptr(GSocketAddress) address = g_inet_socket_address_new(ip, 0);
	g_autoptr(GSocketAddress) effective = NULL;

	g_mutex_init(&server->lock);
	server->requests = g_ptr_array_new_with_free_func(g_free);
	server->body = body;
	server->service = g_threaded_socket_service_new(4);
	g_assert_true(g_socket_listener_add_address(G_SOCKET_LISTENER(server->service), address,
		G_SOCKET_TYPE_STREAM, G_SOCKET_PROTOCOL_TCP, NULL, &effective, &error));
	g_assert_no_error(error);
	server->port = g_inet_socket_address_get_port(G_INET_SOCKET_ADDRESS(effective));
	g_signal_connect(server->service, "run", G_CALLBACK(counting_run), server);
	g_socket_service_start(server->service);
}

static guint
counting_count(CountingServer *server)
{
	guint count;

	g_mutex_lock(&server->lock);
	count = server->requests->len;
	g_mutex_unlock(&server->lock);
	return count;
}

static void
counting_stop(CountingServer *server)
{
	g_socket_service_stop(server->service);
	g_socket_listener_close(G_SOCKET_LISTENER(server->service));
	g_clear_object(&server->service);
	g_ptr_array_unref(server->requests);
	g_mutex_clear(&server->lock);
}

/* An ordinary web page, on a real http origin. */
static void
web_page(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
	gpointer data)
{
	const gchar *html = "<!doctype html><title>web</title><body>web page</body>";

	/* /redirect?URI: an HTTP redirect to anywhere */
	if (g_str_equal(path, "/redirect")) {
		soup_server_message_set_redirect(msg, 302,
			g_uri_get_query(soup_server_message_get_uri(msg)));
		return;
	}
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, html, strlen(html));
}

/* Wait (bounded) until the view's document contains @text. */
static void
wait_text(WebKitWebView *view, const gchar *text)
{
	guint i;

	for (i = 0; i < 100; i++) {
		g_autofree gchar *body = evaluate(view, "document.body ? document.body.textContent : ''");

		if (strstr(body, text) != NULL)
			return;
		gsurf_webkit_test_spin(50);
	}
	g_error("'%s' did not appear in %s", text, webkit_web_view_get_uri(view));
}

/* A view showing the web page of @http. */
static GsurfView *
view_on_web(SoupServer **http, gchar **page)
{
	GsurfView *view = gsurf_view_new();

	*http = soup_server_new(NULL, NULL);
	soup_server_add_handler(*http, NULL, web_page, NULL, NULL);
	*page = g_strdup_printf("http://127.0.0.1:%u/", gsurf_webkit_test_listen(*http));
	wait_load(gsurf_webkit_test_native(view), *page);
	return view;
}

/* Every way a web page can go to a gopher address of its choosing: nothing
 * is contacted. A top-level navigation says why, WebKit itself fails a
 * redirect to another scheme, and the rest leaves the page as it is. */
static void
test_web_page_navigates(gconstpointer data)
{
	const gchar *script = data;
	CountingServer server = { 0 };
	g_autoptr(SoupServer) http = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *page = NULL;
	g_autofree gchar *full = NULL;
	g_autofree gchar *ignored = NULL;
	gboolean top = strstr(script, "/*top*/") != NULL;

	if (!have_display())
		return;
	counting_start(&server, NULL);
	view = view_on_web(&http, &page);
	full = g_strdup_printf("{const U='gopher://127.0.0.1:%u/0x', "
		"A='gopher://127.0.0.1:%u/0x%%09%%09%%2B%%091%%0D%%0A%%2B-1%%0D%%0AFLUSHALL%%0D%%0A.%%0D%%0A';"
		"%s} 'ran'", server.port, server.port, script);
	ignored = evaluate(gsurf_webkit_test_native(view), full);
	if (top)
		wait_text(gsurf_webkit_test_native(view), "Unable to load page");
	gsurf_webkit_test_spin(400);
	g_assert_cmpuint(counting_count(&server), ==, 0);
	if (!top && strstr(script, "/*error*/") == NULL)
		g_assert_cmpstr(gsurf_view_get_uri(view), ==, page);
	counting_stop(&server);
}

/* What the user asks for reaches a local server: a typed address, a link
 * in a menu, Back from a web page, reload; and form data in a typed
 * address does not go out. */
static void
test_user_navigates(void)
{
	CountingServer server = { 0 };
	g_autoptr(SoupServer) http = NULL;
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	g_autofree gchar *page = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *next = NULL;
	g_autofree gchar *ask = NULL;
	g_autofree gchar *ignored = NULL;

	if (!have_display())
		return;
	counting_start(&server, NULL);
	view = view_on_web(&http, &page);
	native = gsurf_webkit_test_native(view);
	/* The spelling WebKit changes (an empty path) counts all the same. */
	uri = g_strdup_printf("gopher://127.0.0.1:%u", server.port);
	next = g_strdup_printf("gopher://127.0.0.1:%u/1/next", server.port);
	gsurf_view_load_uri(view, uri);
	wait_text(native, "next");
	g_assert_cmpuint(counting_count(&server), ==, 1);

	ignored = evaluate(native, "document.querySelector('a').click(); 'clicked'");
	wait_load(native, NULL);
	g_assert_cmpstr(gsurf_view_get_uri(view), ==, next);
	g_assert_cmpuint(counting_count(&server), ==, 2);

	gsurf_view_reload(view, FALSE);
	wait_load(native, NULL);
	g_assert_cmpuint(counting_count(&server), ==, 3);
	wait_text(native, "next");

	/* Back from a web page, with the page cache and without. */
	wait_load(native, page);
	gsurf_view_go_back(view);
	wait_text(native, "next");
	g_clear_pointer(&ignored, g_free);
	ignored = evaluate(native, "document.querySelector('a').click(); 'clicked'");
	wait_load(native, NULL);
	wait_text(native, "next");
	webkit_settings_set_enable_page_cache(webkit_web_view_get_settings(native), FALSE);
	wait_load(native, page);
	gsurf_view_go_back(view);
	wait_text(native, "next");

	g_mutex_lock(&server.lock);
	g_ptr_array_set_size(server.requests, 0);
	g_mutex_unlock(&server.lock);
	ask = g_strdup_printf("gopher://127.0.0.1:%u/0x%%09%%09%%2B%%091%%0D%%0A%%2B-1%%0D%%0Aline%%0D%%0A.%%0D%%0A",
		server.port);
	gsurf_view_load_uri(view, ask);
	wait_text(native, "form answers");
	g_assert_cmpuint(counting_count(&server), ==, 0);
	counting_stop(&server);
}

/* Server HTML is a web page to its links, except a real click: a page that
 * refreshes itself to a local service, and an image from another server. */
static void
test_server_html(void)
{
	CountingServer victim = { 0 };
	CountingServer server = { 0 };
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *body = NULL;

	if (!have_display())
		return;
	counting_start(&victim, NULL);
	body = g_strdup_printf("<!doctype html><meta http-equiv=refresh content='1;url=gopher://127.0.0.1:%u/0x'>"
		"<img src='gopher://127.0.0.1:%u/gx'>server html", victim.port, victim.port);
	counting_start(&server, body);
	view = gsurf_view_new();
	uri = g_strdup_printf("gopher://127.0.0.1:%u/hpage", server.port);
	gsurf_view_load_uri(view, uri);
	wait_text(gsurf_webkit_test_native(view), "server html");
	wait_text(gsurf_webkit_test_native(view), "Unable to load page");
	g_assert_cmpuint(counting_count(&server), ==, 1);
	g_assert_cmpuint(counting_count(&victim), ==, 0);
	counting_stop(&server);
	counting_stop(&victim);
}

static GsurfView *popup_view;

static GsurfView *
make_popup(GsurfView *source, const gchar *uri, gpointer data)
{
	popup_view = gsurf_view_new_full(source, NULL, uri, TRUE);
	return popup_view;
}

/* The page that opened a view can navigate it, also while it shows a menu
 * the user opened there. A link the user just clicked in it works. */
static void
test_popup(void)
{
	CountingServer victim = { 0 };
	CountingServer server = { 0 };
	g_autoptr(SoupServer) http = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *page = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *script = NULL;
	g_autofree gchar *ignored = NULL;
	WebKitWebView *native, *popup;

	if (!have_display())
		return;
	counting_start(&victim, NULL);
	counting_start(&server, NULL);
	view = view_on_web(&http, &page);
	native = gsurf_webkit_test_native(view);
	webkit_settings_set_javascript_can_open_windows_automatically(
		webkit_web_view_get_settings(native), TRUE);
	g_signal_connect(view, "create-view", G_CALLBACK(make_popup), NULL);

	/* 1. The popup's own first address is the page's. */
	script = g_strdup_printf("var w = window.open('gopher://127.0.0.1:%u/0x', 'w'); String(!!w)",
		victim.port);
	ignored = evaluate(native, script);
	g_assert_cmpstr(ignored, ==, "true");
	g_assert_nonnull(popup_view);
	popup = gsurf_webkit_test_native(popup_view);
	wait_text(popup, "Unable to load page");
	g_assert_cmpuint(counting_count(&victim), ==, 0);

	/* 2. The user opens a menu there; the opener navigates it away. */
	uri = g_strdup_printf("gopher://127.0.0.1:%u/", server.port);
	gsurf_view_load_uri(popup_view, uri);
	wait_text(popup, "next");
	g_assert_cmpuint(counting_count(&server), ==, 1);
	g_clear_pointer(&script, g_free);
	g_clear_pointer(&ignored, g_free);
	script = g_strdup_printf("w.location = 'gopher://127.0.0.1:%u/0x'; 'ran'", victim.port);
	ignored = evaluate(native, script);
	wait_text(popup, "Unable to load page");
	g_clear_pointer(&script, g_free);
	g_clear_pointer(&ignored, g_free);
	gsurf_view_load_uri(popup_view, uri);
	wait_text(popup, "next");
	script = g_strdup_printf("{const a = document.createElement('a'); a.target = 'w'; "
		"a.href = 'gopher://127.0.0.1:%u/0x'; document.body.append(a); a.click();} 'ran'",
		victim.port);
	ignored = evaluate(native, script);
	wait_text(popup, "Unable to load page");
	g_assert_cmpuint(counting_count(&victim), ==, 0);

	/* 3. The user's click in the popup. */
	gsurf_view_load_uri(popup_view, uri);
	wait_text(popup, "next");
	g_clear_pointer(&ignored, g_free);
	gsurf_webkit_protocol_note_input(popup);
	ignored = evaluate(popup, "document.querySelector('a').click(); 'clicked'");
	wait_load(popup, NULL);
	wait_text(popup, "next");
	g_assert_true(g_str_has_suffix(gsurf_view_get_uri(popup_view), "/1/next"));
	g_assert_cmpuint(counting_count(&server), ==, 4);
	g_clear_object(&popup_view);
	counting_stop(&server);
	counting_stop(&victim);
}

static GsurfView *opened_view;

/* A host that knows nothing of links: it loads what it is asked to. */
static gboolean
open_requested(GsurfView *source, const gchar *uri, gboolean background, gpointer data)
{
	g_clear_object(&opened_view);
	opened_view = gsurf_view_new_full(source, NULL, uri, FALSE);
	gsurf_view_load_uri(opened_view, uri);
	return TRUE;
}

/* A link opened in a new view keeps the rights of the page it is on; an
 * address the user typed for a new tab has the user's. */
static void
test_link_in_new_view(void)
{
	CountingServer server = { 0 };
	g_autoptr(SoupServer) http = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autoptr(GsurfView) moved = NULL;
	g_autofree gchar *page = NULL;
	g_autofree gchar *uri = NULL;

	if (!have_display())
		return;
	counting_start(&server, NULL);
	view = view_on_web(&http, &page);
	g_signal_connect(view, "new-view-requested", G_CALLBACK(open_requested), NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/", server.port);

	g_assert_true(gsurf_view_request_link_view(view, uri, TRUE));
	wait_text(gsurf_webkit_test_native(opened_view), "Unable to load page");
	g_assert_cmpuint(counting_count(&server), ==, 0);
	/* The refused load, moved to another view (a container), stays so. */
	moved = gsurf_view_new();
	gsurf_view_load_link(moved, opened_view, uri);
	wait_text(gsurf_webkit_test_native(moved), "Unable to load page");
	g_assert_cmpuint(counting_count(&server), ==, 0);

	g_assert_true(gsurf_view_request_new_view(view, uri, TRUE));
	wait_text(gsurf_webkit_test_native(opened_view), "next");
	g_assert_cmpuint(counting_count(&server), ==, 1);

	/* From a menu, the same link is the user's. */
	gsurf_view_load_uri(view, uri);
	wait_text(gsurf_webkit_test_native(view), "next");
	g_free(uri);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/1/next", server.port);
	g_assert_true(gsurf_view_request_link_view(view, uri, TRUE));
	wait_text(gsurf_webkit_test_native(opened_view), "next");
	g_assert_cmpuint(counting_count(&server), ==, 3);
	g_clear_object(&opened_view);
	counting_stop(&server);
}

/* What a page's link may open in another view: no file from a web page
 * (nor from one gsurf rendered, or a view without a page), all from a file. */
static void
test_may_open_link(void)
{
	static const gchar *const yes[] = { "http://a.example/", "HTTPS://a.example/",
		"gopher://a.example/", "gemini://a.example/", "mailto:a@b.example", "about:blank" };
	static const gchar *const no[] = { "file:///etc/passwd", "FILE:///etc/passwd",
		"view-source:file:///etc/passwd", "resource:///x", "webkit://gpu", "about:gpu",
		"javascript:alert(1)", "no-scheme", "" };
	g_autoptr(SoupServer) http = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autoptr(GsurfView) blank = NULL;
	g_autofree gchar *page = NULL;
	g_autofree gchar *cwd = g_get_current_dir();
	g_autofree gchar *file = g_strdup_printf("file://%s/", cwd);
	guint i;

	if (!have_display())
		return;
	view = view_on_web(&http, &page);
	blank = gsurf_view_new();
	g_signal_connect(view, "new-view-requested", G_CALLBACK(open_requested), NULL);
	for (i = 0; i < G_N_ELEMENTS(yes); i++)
		g_assert_true(gsurf_view_may_open_link(view, yes[i]));
	for (i = 0; i < G_N_ELEMENTS(no); i++) {
		g_assert_false(gsurf_view_may_open_link(view, no[i]));
		g_assert_false(gsurf_view_may_open_link(blank, no[i]));
		g_assert_false(gsurf_view_request_link_view(view, no[i], TRUE));
	}
	g_assert_null(opened_view);
	wait_load(gsurf_webkit_test_native(view), file);
	g_assert_true(gsurf_view_may_open_link(view, "file:///etc/passwd"));
}

int
main(int argc, char **argv)
{
	g_autofree gchar *state = g_dir_make_tmp("gsurf-protocol-webkit-XXXXXX", NULL);
	g_autofree gchar *pins = g_build_filename(state, "gsurf", "gemini", "certificates", NULL);
	g_autofree gchar *gemini = g_build_filename(state, "gsurf", "gemini", NULL);
	g_autofree gchar *gsurf = g_build_filename(state, "gsurf", NULL);
	gint result;
	g_setenv("XDG_DATA_HOME", state, TRUE);
	g_setenv("GIO_USE_PROXY_RESOLVER", "dummy", TRUE);
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/protocol-webkit/local-file", test_local_file);
	g_test_add_func("/protocol-webkit/gopher-plus-ask", test_gopher_plus_ask);
	g_test_add_func("/protocol-webkit/menu", test_menu);
	g_test_add_func("/protocol-webkit/user-navigates", test_user_navigates);
	g_test_add_func("/protocol-webkit/server-html", test_server_html);
	g_test_add_func("/protocol-webkit/popup", test_popup);
	g_test_add_func("/protocol-webkit/link-in-new-view", test_link_in_new_view);
	g_test_add_func("/protocol-webkit/may-open-link", test_may_open_link);
	g_test_add_data_func("/protocol-webkit/web-page/location",
		"/*top*/ location = U;", test_web_page_navigates);
	g_test_add_data_func("/protocol-webkit/web-page/location-again",
		"/*top*/ location = U; setTimeout(() => location = U, 0); setTimeout(() => location = U, 5);",
		test_web_page_navigates);
	g_test_add_data_func("/protocol-webkit/web-page/form-data",
		"/*top*/ location = A;", test_web_page_navigates);
	g_test_add_data_func("/protocol-webkit/web-page/link-click",
		"/*top*/ const a = document.createElement('a'); a.href = A; document.body.append(a); a.click();",
		test_web_page_navigates);
	g_test_add_data_func("/protocol-webkit/web-page/form",
		"/*top*/ const f = document.createElement('form'); f.action = U; "
		"f.innerHTML = '<input name=gsurf-query value=x>'; document.body.append(f); f.submit();",
		test_web_page_navigates);
	g_test_add_data_func("/protocol-webkit/web-page/redirect",
		"/*error*/ location = '/redirect?' + U;",
		test_web_page_navigates);
	g_test_add_data_func("/protocol-webkit/web-page/subresources",
		"for (const u of [U, A]) { const i = document.createElement('iframe'); i.src = u; "
		"document.body.append(i); const g = new Image(); g.src = u; document.body.append(g); "
		"fetch(u, {mode: 'no-cors'}).catch(() => 0); "
		"const l = document.createElement('link'); l.rel = 'stylesheet'; l.href = u; document.head.append(l); }",
		test_web_page_navigates);
	g_test_add_func("/protocol-webkit/search", test_search);
#ifdef GSURF_BACKEND_GTK3
	g_test_add_func("/protocol-webkit/scriptless-search", test_scriptless_search);
	g_test_add_func("/protocol-webkit/scriptless-ask", test_scriptless_ask);
#endif
	g_test_add_func("/protocol-webkit/gemini", test_gemini);
	g_test_add_func("/protocol-webkit/gemini-temporary", test_gemini_temporary);
	g_test_add_func("/protocol-webkit/gemini-input", test_gemini_input);
	g_test_add_func("/protocol-webkit/cancel-navigation", test_cancel_navigation);
	g_test_add_data_func("/protocol-webkit/proxy", GINT_TO_POINTER(0), test_proxy);
	g_test_add_data_func("/protocol-webkit/config-proxy", GINT_TO_POINTER(1), test_proxy);
	g_test_add_data_func("/protocol-webkit/container-proxy", GINT_TO_POINTER(2), test_proxy);
	g_test_add_data_func("/protocol-webkit/proxy-stays", GINT_TO_POINTER(3), test_proxy);
	result = g_test_run();
	if (g_file_test(pins, G_FILE_TEST_IS_DIR)) {
		protocol_remove_directory(pins);
		g_rmdir(gemini);
		g_rmdir(gsurf);
	}
	/* WebKit may create other owned cache files; preserve those on failure. */
	g_rmdir(state);
	return result;
}
