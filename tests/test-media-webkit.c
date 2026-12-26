/*
 * test-media-webkit.c - Mute, playing-audio and the autoplay policy in a
 * real WebKit view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Drives WebKit views (GTK3/4.1 or GTK4/6.0) against a loopback HTTP
 * server reachable as 127.0.0.1 and as localhost, so per-site rules can
 * be told apart. The audio is a short square-wave WAV generated here (no tool
 * needed); a headless run has no sound server, so GStreamer plays it
 * into its fake sink, which WebKit still counts as playing audio.
 *
 *   - GsurfView:muted reaches the WebKitWebView and back, notified once
 *     per change; GsurfView:playing-audio follows an audible page and
 *     drops when it goes away;
 *   - the media module: deny keeps an <audio autoplay> paused and makes
 *     a page's play() reject with NotAllowedError; no-sound plays muted;
 *     a per-site rule overrides the default, in cross-origin frames too
 *     (they follow the top page); after a click play() works; without
 *     the module (allow) everything plays with sound.
 *
 * The pages run their own play attempts and report through the title,
 * and nothing is evaluated before they did: a script run through the
 * WebKit API counts as a user gesture and would activate the page.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

static guint16 server_port;
static GBytes *tone;

#define WAIT_UNTIL(cond) G_STMT_START { \
	guint wait_i_; \
	for (wait_i_ = 0; wait_i_ < 600 && !(cond); wait_i_++) \
		gsurf_webkit_test_spin(25); \
	if (!(cond)) \
		g_error("%s:%d: timed out waiting for %s", __FILE__, __LINE__, #cond); \
} G_STMT_END

/* ------------------------------------------------------------------ */
/* Fixtures                                                            */
/* ------------------------------------------------------------------ */

/* Put a little-endian 16/32-bit value into @out at @at. */
static void
put_le(guint8 *out, gsize at, guint32 value, guint bytes)
{
	guint i;

	for (i = 0; i < bytes; i++)
		out[at + i] = (guint8)((value >> (8 * i)) & 0xff);
}

/* One second of a 400 Hz square wave, 8 kHz mono 16-bit PCM WAV: an
 * audible track WebKit decodes with GStreamer's wavparse. */
static GBytes *
make_tone(void)
{
	const guint rate = 8000;
	const guint samples = rate;
	gsize size = 44 + samples * 2;
	guint8 *wav = g_malloc0(size);
	guint i;

	/* 1. RIFF/WAVE header, fmt chunk (PCM, 1 channel, 16 bits). */
	memcpy(wav, "RIFF", 4);
	put_le(wav, 4, (guint32)(size - 8), 4);
	memcpy(wav + 8, "WAVEfmt ", 8);
	put_le(wav, 16, 16, 4);
	put_le(wav, 20, 1, 2);
	put_le(wav, 22, 1, 2);
	put_le(wav, 24, rate, 4);
	put_le(wav, 28, rate * 2, 4);
	put_le(wav, 32, 2, 2);
	put_le(wav, 34, 16, 2);

	/* 2. The data chunk. */
	memcpy(wav + 36, "data", 4);
	put_le(wav, 40, samples * 2, 4);
	for (i = 0; i < samples; i++) {
		gint16 v = (gint16)(((i / 10) % 2) == 0 ? 8000 : -8000);

		put_le(wav, 44 + i * 2, (guint16)v, 2);
	}
	return g_bytes_new_take(wav, size);
}

/* /autoplay: an <audio autoplay loop> reporting {paused, muted} in the
 * title once it plays (or after 3 s).  /play: a script play() before any
 * interaction ("done:..."), then one per click ("click:...").  /frame:
 * /child from the other host name, whose report the top page shows. */
static const gchar autoplay_page[] =
	"<!DOCTYPE html><html><head><title>wait</title></head><body>"
	"<audio id=a src='/tone.wav' autoplay loop></audio><script>"
	"var a = document.getElementById('a'), sent = false;"
	"function report() { if (sent) return; sent = true;"
	"  document.title = 'done:' + JSON.stringify({paused: a.paused, muted: a.muted}); }"
	"a.addEventListener('playing', function () { setTimeout(report, 200); });"
	"a.addEventListener('error', function () {"
	"  document.title = 'error:' + (a.error ? a.error.code : '?'); });"
	"setTimeout(report, 3000);"
	"</script></body></html>";

static const gchar play_page[] =
	"<!DOCTYPE html><html><head><title>wait</title></head>"
	"<body style='margin:0'><div style='position:fixed;left:0;top:0;right:0;bottom:0'>"
	"</div><script>"
	"function attempt(tag) { var el = new Audio('/tone.wav'); el.loop = true;"
	"  el.play().then(function () { document.title = tag + 'played:' + el.muted; },"
	"    function (e) { document.title = tag + e.name; }); }"
	"attempt('done:');"
	"document.addEventListener('click', function () { attempt('click:'); });"
	"</script></body></html>";

static const gchar child_page[] =
	"<!DOCTYPE html><html><body>"
	"<audio id=a src='/tone.wav' autoplay loop></audio><script>"
	"var a = document.getElementById('a'), sent = false;"
	"function report() { if (sent) return; sent = true;"
	"  parent.postMessage(JSON.stringify({paused: a.paused, muted: a.muted}), '*'); }"
	"a.addEventListener('playing', function () { setTimeout(report, 200); });"
	"setTimeout(report, 3000);"
	"</script></body></html>";

static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	GUri *uri = soup_server_message_get_uri(msg);
	g_autofree gchar *body = NULL;
	const gchar *other;

	(void)server;
	(void)query;
	(void)data;
	other = g_strcmp0(g_uri_get_host(uri), "localhost") == 0 ? "127.0.0.1" : "localhost";
	soup_server_message_set_status(msg, 200, NULL);
	if (g_str_equal(path, "/tone.wav")) {
		gsize size = 0;
		gconstpointer bytes = g_bytes_get_data(tone, &size);

		soup_server_message_set_response(msg, "audio/wav", SOUP_MEMORY_COPY, bytes, size);
		return;
	}
	if (g_str_equal(path, "/autoplay"))
		body = g_strdup(autoplay_page);
	else if (g_str_equal(path, "/play"))
		body = g_strdup(play_page);
	else if (g_str_equal(path, "/child"))
		body = g_strdup(child_page);
	else if (g_str_equal(path, "/frame"))
		body = g_strdup_printf("<!DOCTYPE html><html><head><title>wait</title></head><body>"
			"<script>window.addEventListener('message', function (e) {"
			"document.title = 'done:' + e.data; });</script>"
			"<iframe src='http://%s:%u/child'></iframe></body></html>", other, server_port);
	else
		body = g_strdup("<!DOCTYPE html><html><head><title>blank</title></head></html>");
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body, strlen(body));
}

static gchar *
url(const gchar *host, const gchar *path)
{
	return g_strdup_printf("http://%s:%u%s", host, server_port, path);
}

/* ------------------------------------------------------------------ */
/* Views                                                               */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfView *view;
	GtkWidget *window;
} Shown;

/* A view on screen (media of a view never shown may wait for it), with
 * @manager's scripts injected as main.c does (NULL: no module). */
static void
shown_new(Shown *shown, GsurfModuleManager *manager)
{
	WebKitWebView *native;

	shown->view = gsurf_view_new();
	if (manager != NULL)
		gsurf_module_manager_dispatch_inject_scripts(manager, shown->view, NULL);
	native = gsurf_webkit_test_native(shown->view);
#ifdef GSURF_BACKEND_GTK4
	shown->window = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(shown->window), 640, 480);
	gtk_window_set_child(GTK_WINDOW(shown->window), GTK_WIDGET(native));
	gtk_window_present(GTK_WINDOW(shown->window));
#else
	shown->window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_default_size(GTK_WINDOW(shown->window), 640, 480);
	gtk_container_add(GTK_CONTAINER(shown->window), GTK_WIDGET(native));
	gtk_widget_show_all(shown->window);
#endif
	WAIT_UNTIL(gtk_widget_get_realized(GTK_WIDGET(native)));
}

static void
shown_free(Shown *shown)
{
#ifdef GSURF_BACKEND_GTK4
	gtk_window_destroy(GTK_WINDOW(shown->window));
#else
	gtk_widget_destroy(shown->window);
#endif
	g_clear_object(&shown->view);
	gsurf_webkit_test_spin(50);
}

static void
load(GsurfView *view, const gchar *host, const gchar *path)
{
	g_autofree gchar *uri = url(host, path);

	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);
}

/* Wait (bounded) for the title to start with @prefix; returns the rest. */
static const gchar *
wait_title(GsurfView *view, const gchar *prefix)
{
	guint i;

	for (i = 0; i < 600; i++) {
		const gchar *title = gsurf_view_get_title(view);

		if (title != NULL && g_str_has_prefix(title, prefix))
			return title + strlen(prefix);
		gsurf_webkit_test_spin(25);
	}
	g_error("timed out waiting for a title starting with '%s' (title: '%s')", prefix,
		gsurf_view_get_title(view));
	return NULL;
}

/* A manager with only the media module, configured from @section (the
 * module's options, indented under modules: media:). */
static GsurfModuleManager *
manager_with(const gchar *section)
{
	g_autofree gchar *so = gsurf_webkit_test_module_path("media");
	g_autofree gchar *yaml = g_strdup_printf("modules:\n  media:\n    enabled: true\n%s",
		section);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *manager;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	/* The default config too: a view made while modules.media.enabled is
	 * set hands autoplay to the module (WebKit autoplay ALLOW). */
	gsurf_config_set_default(config);
	manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(manager, config);
	g_assert_nonnull(gsurf_module_manager_load_module(manager, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(manager);
	return manager;
}

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	(void)object;
	(void)pspec;
	(*(guint *)user_data)++;
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/* 1. Mute both ways: the view's flag mutes the WebKitWebView, the engine's
 *    own change comes back into the view; each change notifies once. */
static void
test_mute_round_trip(void)
{
	Shown shown;
	WebKitWebView *native;
	guint notifies = 0;

	if (!gsurf_webkit_test_init())
		return;
	shown_new(&shown, NULL);
	native = gsurf_webkit_test_native(shown.view);
	g_signal_connect(shown.view, "notify::muted", G_CALLBACK(count_notify), &notifies);
	g_assert_false(gsurf_view_get_muted(shown.view));
	g_assert_false(webkit_web_view_get_is_muted(native));

	/* View -> engine, by the setter and by the property. */
	gsurf_view_set_muted(shown.view, TRUE);
	WAIT_UNTIL(webkit_web_view_get_is_muted(native));
	g_assert_cmpuint(notifies, ==, 1);
	g_object_set(shown.view, "muted", FALSE, NULL);
	WAIT_UNTIL(!webkit_web_view_get_is_muted(native));
	g_assert_cmpuint(notifies, ==, 2);

	/* Engine -> view. */
	webkit_web_view_set_is_muted(native, TRUE);
	WAIT_UNTIL(gsurf_view_get_muted(shown.view));
	g_assert_cmpuint(notifies, ==, 3);

	/* The toggle, and the flag survives a navigation. */
	g_assert_false(gsurf_view_toggle_muted(shown.view));
	WAIT_UNTIL(!webkit_web_view_get_is_muted(native));
	g_assert_true(gsurf_view_toggle_muted(shown.view));
	load(shown.view, "127.0.0.1", "/blank");
	g_assert_true(gsurf_view_get_muted(shown.view));
	g_assert_true(webkit_web_view_get_is_muted(native));
	g_assert_cmpuint(notifies, ==, 5);
	shown_free(&shown);
}

/* 2. playing-audio follows a page that makes sound, once per change, and
 *    drops when the page goes away; a muted page that plays still counts. */
static void
test_playing_audio(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	Shown shown;
	guint notifies = 0;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    autoplay: allow\n");
	shown_new(&shown, manager);
	g_signal_connect(shown.view, "notify::playing-audio", G_CALLBACK(count_notify),
		&notifies);
	g_assert_false(gsurf_view_get_playing_audio(shown.view));

	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":false,\"muted\":false}");
	WAIT_UNTIL(gsurf_view_get_playing_audio(shown.view));
	g_assert_true(webkit_web_view_is_playing_audio(gsurf_webkit_test_native(shown.view)));
	g_assert_cmpuint(notifies, ==, 1);

	load(shown.view, "127.0.0.1", "/blank");
	WAIT_UNTIL(!gsurf_view_get_playing_audio(shown.view));
	g_assert_cmpuint(notifies, ==, 2);
	shown_free(&shown);
	gsurf_config_set_default(NULL);
}

/* 3. Without the module nothing changes: the web view keeps WebKit's own
 *    autoplay policy (a plain web view's), and a page's play() fares as it
 *    would there. With it, the engine allows and the module decides. */
static void
test_engine_policy(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(WebKitWebView) plain = NULL;
	WebKitWebsitePolicies *policies = NULL;
	WebKitAutoplayPolicy engine_default;
	Shown shown;

	if (!gsurf_webkit_test_init())
		return;

	/* 1. A default config (media off), as every existing setup has. The
	 *    gsurf view comes first: gsurf must be the first to touch the
	 *    default context, whose sandbox it sets up (a plain web view made
	 *    first starts a subprocess there, and WebKit then refuses the
	 *    sandbox setup fatally; docs/architecture.org). Alone, this case
	 *    used to be the first toucher. */
	gsurf_config_set_default(config);
	shown_new(&shown, NULL);
	plain = g_object_ref_sink(WEBKIT_WEB_VIEW(webkit_web_view_new()));
	g_object_get(plain, "website-policies", &policies, NULL);
	engine_default = webkit_website_policies_get_autoplay_policy(policies);
	g_clear_object(&policies);
	g_object_get(gsurf_webkit_test_native(shown.view), "website-policies", &policies, NULL);
	g_assert_cmpint(webkit_website_policies_get_autoplay_policy(policies), ==, engine_default);
	g_clear_object(&policies);
	load(shown.view, "127.0.0.1", "/play");
	wait_title(shown.view, "done:");
	shown_free(&shown);

	/* 2. The module on: the engine allows, and play() plays with sound. */
	manager = manager_with("    autoplay: allow\n");
	shown_new(&shown, manager);
	g_object_get(gsurf_webkit_test_native(shown.view), "website-policies", &policies, NULL);
	g_assert_cmpint(webkit_website_policies_get_autoplay_policy(policies), ==,
		WEBKIT_AUTOPLAY_ALLOW);
	g_clear_object(&policies);
	load(shown.view, "127.0.0.1", "/play");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "played:false");
	shown_free(&shown);
	gsurf_config_set_default(NULL);
}

/* 4. deny: <audio autoplay> stays paused, a page's play() rejects with
 *    NotAllowedError; after a click on the page play() works with sound. */
static void
test_deny(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(GError) error = NULL;
	Shown shown;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    autoplay: deny\n");
	shown_new(&shown, manager);

	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":true,\"muted\":false}");
	g_assert_false(gsurf_view_get_playing_audio(shown.view));

	load(shown.view, "127.0.0.1", "/play");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "NotAllowedError");

	/* A click is a user gesture. GTK3 sends a native one (trusted
	 * input). GTK4 has no native input path, and its script fallback
	 * picks the element at a point, which a freshly mapped headless
	 * window may not have laid out yet; the click is run by a script
	 * instead, which WebKit counts as a user gesture too. */
#ifdef GSURF_BACKEND_GTK3
	g_assert_true(gsurf_view_send_click(shown.view, 20, 20, 1, 0, &error));
	g_assert_no_error(error);
#else
	(void)error;
	gsurf_view_run_javascript_async(shown.view, "document.body.click()", NULL, NULL, NULL);
#endif
	g_assert_cmpstr(wait_title(shown.view, "click:"), ==, "played:false");
	shown_free(&shown);
	gsurf_config_set_default(NULL);
}

/* 5. no-sound: autoplay and play() run, muted. */
static void
test_no_sound(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	Shown shown;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    autoplay: no-sound\n");
	shown_new(&shown, manager);

	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":false,\"muted\":true}");
	load(shown.view, "127.0.0.1", "/play");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "played:true");
	shown_free(&shown);
	gsurf_config_set_default(NULL);
}

/* 6. A site rule overrides the default for its pages, and a cross-origin
 *    frame follows the top page's policy, not its own host's. */
static void
test_site_rules(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	Shown shown;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    autoplay: deny\n"
		"    sites:\n"
		"      - match: '^http://localhost:'\n"
		"        autoplay: allow\n"
		"      - match: 'never-matches'\n"
		"        autoplay: no-sound\n");
	shown_new(&shown, manager);

	/* Top-level pages. */
	load(shown.view, "localhost", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":false,\"muted\":false}");
	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":true,\"muted\":false}");

	/* A localhost frame in a 127.0.0.1 page is denied; a 127.0.0.1 frame
	 * in a localhost page plays. */
	load(shown.view, "127.0.0.1", "/frame");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":true,\"muted\":false}");
	load(shown.view, "localhost", "/frame");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":false,\"muted\":false}");
	shown_free(&shown);
	gsurf_config_set_default(NULL);
}

/* 7. autoplay denied for a site while every page was allowed: the open
 *    view follows from its next load, and back. */
static void
test_deny_open_view(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(GsurfSiteSettings) store = NULL;
	g_autoptr(GError) error = NULL;
	Shown shown;

	if (!gsurf_webkit_test_init())
		return;
	store = gsurf_site_settings_new(NULL);
	gsurf_site_settings_set_default(store);
	manager = manager_with("    autoplay: allow\n");
	shown_new(&shown, manager);
	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":false,\"muted\":false}");

	g_assert_true(gsurf_site_settings_set(store, "127.0.0.1", "autoplay", "deny", &error));
	g_assert_no_error(error);
	load(shown.view, "127.0.0.1", "/blank");
	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":true,\"muted\":false}");

	g_assert_true(gsurf_site_settings_set(store, "127.0.0.1", "autoplay", NULL, &error));
	g_assert_no_error(error);
	load(shown.view, "127.0.0.1", "/blank");
	load(shown.view, "127.0.0.1", "/autoplay");
	g_assert_cmpstr(wait_title(shown.view, "done:"), ==, "{\"paused\":false,\"muted\":false}");
	shown_free(&shown);
	g_clear_object(&manager);
	gsurf_site_settings_set_default(NULL);
	gsurf_config_set_default(NULL);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-media-gui-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	g_autoptr(SoupServer) server = NULL;
	gint result;

	/* Keep WebKit's data out of the user's home. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);

	tone = make_tone();
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	server_port = gsurf_webkit_test_listen(server);

	g_test_add_func("/gsurf/media/webkit/mute-round-trip", test_mute_round_trip);
	g_test_add_func("/gsurf/media/webkit/playing-audio", test_playing_audio);
	g_test_add_func("/gsurf/media/webkit/engine-policy", test_engine_policy);
	g_test_add_func("/gsurf/media/webkit/deny", test_deny);
	g_test_add_func("/gsurf/media/webkit/no-sound", test_no_sound);
	g_test_add_func("/gsurf/media/webkit/site-rules", test_site_rules);
	g_test_add_func("/gsurf/media/webkit/deny-open-view", test_deny_open_view);
	result = g_test_run();

	g_clear_object(&server);
	g_bytes_unref(tone);
	gsurf_test_rmtree(home);
	return result;
}
