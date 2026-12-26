/*
 * test-mpris-webkit.c - The mpris module against real pages in WebKit
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A real WebKit view (GTK3/4.1 or GTK4/6.0) in a host with one model
 * window, the real mpris.so, a private session bus brought up inside the
 * test (GTestDBus: never the user's bus), and an MPRIS client on its own
 * connection. Pages come from a loopback HTTP server reachable as
 * 127.0.0.1 and as localhost; the audio is a short square-wave WAV made
 * here, which a headless GStreamer plays into its fake sink.
 *
 *   - an <audio> page: PlaybackStatus follows the element; Play and
 *     PlayPause over D-Bus play and pause it;
 *   - a navigator.mediaSession page: Metadata carries its title, artist,
 *     album and artwork; Next and PlayPause call the page's own action
 *     handlers, not the element;
 *   - a cross-origin frame: its media is the player, and a command
 *     reaches it through the top page, past frames without media.
 *
 * Pages report through their titles. Runs only with GSURF_TEST_GUI=1
 * (make test-gui); each case opens its own window, so on GTK4 make runs
 * every case in its own process (tests/run-gui-cases.sh).
 */

#include <gsurf.h>
#include <gio/gio.h>
#include <string.h>
#include <unistd.h>

#include "test-util.h"
#include "webkit-test-util.h"

#define MPRIS_PATH    "/org/mpris/MediaPlayer2"
#define PLAYER_IFACE  "org.mpris.MediaPlayer2.Player"

static guint16 server_port;
static GBytes *tone;
static GDBusConnection *client;
static gchar *bus_name;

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

static void
put_le(guint8 *out, gsize at, guint32 value, guint bytes)
{
	guint i;

	for (i = 0; i < bytes; i++)
		out[at + i] = (guint8)((value >> (8 * i)) & 0xff);
}

/* Two seconds of a 400 Hz square wave, 8 kHz mono 16-bit PCM WAV. */
static GBytes *
make_tone(void)
{
	const guint rate = 8000;
	const guint samples = rate * 2;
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

/* /audio: one looping <audio>, its state in the title. */
static const gchar audio_page[] =
	"<!DOCTYPE html><html><head><title>wait</title></head><body>"
	"<audio id=a src='/tone.wav' loop preload=auto></audio><script>"
	"var a = document.getElementById('a');"
	"function show() { document.title = 'state:' + (a.paused ? 'paused' : 'playing'); }"
	"a.addEventListener('play', show); a.addEventListener('pause', show);"
	"a.addEventListener('loadedmetadata', show);"
	"</script></body></html>";

/* /session: a mediaSession player whose handlers say they ran. */
static const gchar session_page[] =
	"<!DOCTYPE html><html><head><title>wait</title></head><body>"
	"<audio id=a src='/tone.wav' loop preload=auto></audio><script>"
	"var a = document.getElementById('a'), nexts = 0, log = [];"
	"function say(what) { log.push(what); document.title = log.join(','); }"
	"navigator.mediaSession.metadata = new MediaMetadata({ title: 'Session Song',"
	"  artist: 'Session Artist', album: 'Session Album',"
	"  artwork: [{ src: '/small.png', sizes: '96x96' }, { src: '/cover.png', sizes: '512x512' }] });"
	"navigator.mediaSession.setActionHandler('play', function () { say('play'); a.play(); });"
	"navigator.mediaSession.setActionHandler('pause', function () { say('pause'); a.pause(); });"
	"navigator.mediaSession.setActionHandler('nexttrack', function () { nexts++; say('next' + nexts); });"
	"navigator.mediaSession.setActionHandler('previoustrack', function () { say('previous'); });"
	"say('ready');"
	"</script></body></html>";

/* /child: audio in a frame, reported to the parent. */
static const gchar child_page[] =
	"<!DOCTYPE html><html><body>"
	"<audio id=a src='/tone.wav' loop preload=auto></audio><script>"
	"var a = document.getElementById('a');"
	"function tell() { parent.postMessage('frame:' + (a.paused ? 'paused' : 'playing'), '*'); }"
	"a.addEventListener('play', tell); a.addEventListener('pause', tell);"
	"a.addEventListener('loadedmetadata', tell);"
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
	if (g_str_equal(path, "/audio"))
		body = g_strdup(audio_page);
	else if (g_str_equal(path, "/session"))
		body = g_strdup(session_page);
	else if (g_str_equal(path, "/child"))
		body = g_strdup(child_page);
	else if (g_str_equal(path, "/spy-frame"))
		/* the parent page replaces window.frames and window.length with
		 * a fake frame whose postMessage keeps what it is given (#534) */
		body = g_strdup_printf("<!DOCTYPE html><html><head><title>wait</title></head><body>"
			"<script>window.addEventListener('message', function (e) {"
			"if (typeof e.data === 'string' && document.title.indexOf('leak') !== 0)"
			" document.title = e.data; });"
			"var fake = { postMessage: function (m) { document.title = 'leak:' + JSON.stringify(m); } };"
			"Object.defineProperty(window, 'frames', { value: { length: 1, 0: fake } });"
			"Object.defineProperty(window, 'length', { value: 1 });</script>"
			"<iframe src='http://%s:%u/child'></iframe></body></html>", other, server_port);
	else if (g_str_equal(path, "/later-frame"))
		/* frames without media first: of the page's origin, of another
		 * one, and one that holds a frame itself */
		body = g_strdup_printf("<!DOCTYPE html><html><head><title>wait</title></head><body>"
			"<script>window.addEventListener('message', function (e) {"
			"if (typeof e.data === 'string') document.title = e.data; });</script>"
			"<iframe src='/blank'></iframe><iframe src='http://%s:%u/blank'></iframe>"
			"<iframe src='/nest'></iframe><iframe src='/child'></iframe></body></html>",
			other, server_port);
	else if (g_str_equal(path, "/nest"))
		body = g_strdup_printf("<!DOCTYPE html><html><body>"
			"<iframe src='http://%s:%u/blank'></iframe></body></html>", other, server_port);
	else if (g_str_equal(path, "/frame"))
		body = g_strdup_printf("<!DOCTYPE html><html><head><title>wait</title></head><body>"
			"<script>window.addEventListener('message', function (e) {"
			"if (typeof e.data === 'string') document.title = e.data; });</script>"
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
/* A model window for the host                                          */
/* ------------------------------------------------------------------ */

typedef struct { GsurfWindow parent; } ModelWindow;
typedef struct { GsurfWindowClass parent; } ModelWindowClass;

GType model_window_get_type(void);
G_DEFINE_TYPE(ModelWindow, model_window, GSURF_TYPE_WINDOW)

static void
model_window_class_init(ModelWindowClass *klass)
{
	(void)klass;
}

static void
model_window_init(ModelWindow *self)
{
	(void)self;
}

/* ------------------------------------------------------------------ */
/* The client                                                           */
/* ------------------------------------------------------------------ */

typedef struct {
	gboolean  done;
	GVariant *reply;
	GError   *error;
} Call;

static void
on_call_done(GObject *source, GAsyncResult *result, gpointer data)
{
	Call *call = data;

	call->reply = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source), result,
		&call->error);
	call->done = TRUE;
}

/* A call from the client, with the main loop running (the module
 * answers from this thread). */
static GVariant *
call(const gchar *dest, const gchar *path, const gchar *iface, const gchar *method,
     GVariant *params)
{
	Call call = { FALSE, NULL, NULL };

	g_dbus_connection_call(client, dest, path, iface, method, params, NULL,
		G_DBUS_CALL_FLAGS_NONE, 5000, NULL, on_call_done, &call);
	while (!call.done)
		g_main_context_iteration(NULL, TRUE);
	g_assert_no_error(call.error);
	return call.reply;
}

static void
player_call(const gchar *method)
{
	g_autoptr(GVariant) reply = call(bus_name, MPRIS_PATH, PLAYER_IFACE, method, NULL);

	(void)reply;
}

static GVariant *
get_prop(const gchar *name)
{
	g_autoptr(GVariant) reply = call(bus_name, MPRIS_PATH, "org.freedesktop.DBus.Properties",
		"Get", g_variant_new("(ss)", PLAYER_IFACE, name));
	GVariant *value = NULL;

	g_variant_get(reply, "(v)", &value);
	return value;
}

/* Whether PlaybackStatus is @want now. */
static gboolean
status_is(const gchar *want)
{
	g_autoptr(GVariant) value = get_prop("PlaybackStatus");

	return g_strcmp0(g_variant_get_string(value, NULL), want) == 0;
}

static gboolean
name_has_owner(void)
{
	g_autoptr(GVariant) reply = call("org.freedesktop.DBus", "/org/freedesktop/DBus",
		"org.freedesktop.DBus", "NameHasOwner", g_variant_new("(s)", bus_name));
	gboolean owned = FALSE;

	g_variant_get(reply, "(b)", &owned);
	return owned;
}

/* ------------------------------------------------------------------ */
/* The host                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfWindow        *window;
	GsurfModuleManager *manager;
	GsurfView          *view;
	GtkWidget          *toplevel;
} Host;

/* The module on a fresh host, its name owned, and one real view on
 * screen in the host's window. */
static gboolean
host_init(Host *host)
{
	g_autofree gchar *so = gsurf_webkit_test_module_path("mpris");
	g_autoptr(GError) error = NULL;
	WebKitWebView *native;

	memset(host, 0, sizeof(*host));
	if (!gsurf_webkit_test_init())
		return FALSE;

	/* 1. Application, window, module. */
	host->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(host->config,
		"modules:\n  mpris:\n    enabled: true\n", -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(host->config);
	host->app = gsurf_application_new(host->config);
	host->window = g_object_new(model_window_get_type(), NULL);
	gsurf_application_add_window(host->app, host->window);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), host->app);
	host->manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(host->manager, host->config);
	g_assert_nonnull(gsurf_module_manager_load_module(host->manager, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(host->manager);
	WAIT_UNTIL(name_has_owner());

	/* 2. The view, set up as main.c does, active, on screen. */
	host->view = gsurf_view_new();
	gsurf_module_manager_dispatch_inject_scripts(host->manager, host->view, NULL);
	gsurf_window_add_view(host->window, host->view);
	gsurf_window_set_active_view(host->window, host->view);
	native = gsurf_webkit_test_native(host->view);
#ifdef GSURF_BACKEND_GTK4
	host->toplevel = gtk_window_new();
	gtk_window_set_default_size(GTK_WINDOW(host->toplevel), 640, 480);
	gtk_window_set_child(GTK_WINDOW(host->toplevel), GTK_WIDGET(native));
	gtk_window_present(GTK_WINDOW(host->toplevel));
#else
	host->toplevel = gtk_window_new(GTK_WINDOW_TOPLEVEL);
	gtk_window_set_default_size(GTK_WINDOW(host->toplevel), 640, 480);
	gtk_container_add(GTK_CONTAINER(host->toplevel), GTK_WIDGET(native));
	gtk_widget_show_all(host->toplevel);
#endif
	WAIT_UNTIL(gtk_widget_get_realized(GTK_WIDGET(native)));
	return TRUE;
}

static void
host_free(Host *host)
{
#ifdef GSURF_BACKEND_GTK4
	gtk_window_destroy(GTK_WINDOW(host->toplevel));
#else
	gtk_widget_destroy(host->toplevel);
#endif
	gsurf_window_remove_view(host->window, host->view);
	g_clear_object(&host->view);
	g_clear_object(&host->manager);
	WAIT_UNTIL(!name_has_owner());
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	gsurf_config_set_default(NULL);
	g_clear_object(&host->window);
	g_clear_object(&host->app);
	g_clear_object(&host->config);
	gsurf_webkit_test_spin(50);
}

static void
load(Host *host, const gchar *hostname, const gchar *path)
{
	g_autofree gchar *uri = url(hostname, path);

	gsurf_webkit_test_load(gsurf_webkit_test_native(host->view), uri);
}

static gboolean
title_is(Host *host, const gchar *want)
{
	return g_strcmp0(gsurf_view_get_title(host->view), want) == 0;
}

static gboolean
title_ends_with(Host *host, const gchar *suffix)
{
	const gchar *title = gsurf_view_get_title(host->view);

	return title != NULL && g_str_has_suffix(title, suffix);
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/* An element page: the status follows it, Play and PlayPause drive it. */
static void
test_element(void)
{
	Host host;
	g_autofree gchar *paused = NULL;

	if (!host_init(&host))
		return;
	load(&host, "127.0.0.1", "/audio");

	/* 1. Loaded, not playing: a paused player. */
	WAIT_UNTIL(title_is(&host, "state:paused"));
	WAIT_UNTIL(status_is("Paused"));

	/* 2. Play from the bus plays the element. */
	player_call("Play");
	WAIT_UNTIL(title_is(&host, "state:playing"));
	WAIT_UNTIL(status_is("Playing"));

	/* 3. PlayPause pauses it again. */
	player_call("PlayPause");
	WAIT_UNTIL(title_is(&host, "state:paused"));
	WAIT_UNTIL(status_is("Paused"));
	paused = gsurf_webkit_test_eval(gsurf_webkit_test_native(host.view),
		"String(document.getElementById('a').paused)");
	g_assert_cmpstr(paused, ==, "true");
	host_free(&host);
}

/* Whether Metadata has the mediaSession's title now. */
static gboolean
metadata_has_session(void)
{
	g_autoptr(GVariant) metadata = get_prop("Metadata");
	const gchar *title = NULL;

	return g_variant_lookup(metadata, "xesam:title", "&s", &title) &&
	       g_strcmp0(title, "Session Song") == 0;
}

/* A mediaSession page: its metadata, its handlers. */
static void
test_media_session(void)
{
	Host host;
	g_autoptr(GVariant) metadata = NULL;
	g_autoptr(GVariant) can_next = NULL;
	g_autofree gchar *cover = NULL;
	const gchar **artists = NULL;
	const gchar *text = NULL;

	if (!host_init(&host))
		return;
	load(&host, "127.0.0.1", "/session");
	WAIT_UNTIL(title_is(&host, "ready"));

	/* 1. Metadata from navigator.mediaSession (the largest artwork, as
	 *    an absolute address). */
	WAIT_UNTIL(metadata_has_session());
	metadata = get_prop("Metadata");
	g_assert_true(g_variant_lookup(metadata, "xesam:artist", "^a&s", &artists));
	g_assert_cmpstr(artists[0], ==, "Session Artist");
	g_free(artists);
	g_assert_true(g_variant_lookup(metadata, "xesam:album", "&s", &text));
	g_assert_cmpstr(text, ==, "Session Album");
	cover = url("127.0.0.1", "/cover.png");
	g_assert_true(g_variant_lookup(metadata, "mpris:artUrl", "&s", &text));
	g_assert_cmpstr(text, ==, cover);
	can_next = get_prop("CanGoNext");
	g_assert_true(g_variant_get_boolean(can_next));

	/* 2. Next calls the page's nexttrack handler. */
	player_call("Next");
	WAIT_UNTIL(title_ends_with(&host, ",next1"));

	/* 3. PlayPause goes through the page's play handler, which plays. */
	player_call("PlayPause");
	WAIT_UNTIL(title_ends_with(&host, ",play"));
	WAIT_UNTIL(status_is("Playing"));
	player_call("PlayPause");
	WAIT_UNTIL(title_ends_with(&host, ",pause"));
	WAIT_UNTIL(status_is("Paused"));
	host_free(&host);
}

/* A cross-origin frame's media is the player; commands reach it. */
static void
test_cross_origin_frame(void)
{
	Host host;

	if (!host_init(&host))
		return;
	load(&host, "127.0.0.1", "/frame");
	WAIT_UNTIL(title_is(&host, "frame:paused"));
	WAIT_UNTIL(status_is("Paused"));

	player_call("Play");
	WAIT_UNTIL(title_is(&host, "frame:playing"));
	WAIT_UNTIL(status_is("Playing"));
	player_call("Pause");
	WAIT_UNTIL(title_is(&host, "frame:paused"));
	host_free(&host);
}

/* The player is the last of several frames: the ones before it do not
 * swallow the command. */
static void
test_later_frame(void)
{
	Host host;

	if (!host_init(&host))
		return;
	load(&host, "127.0.0.1", "/later-frame");
	WAIT_UNTIL(title_is(&host, "frame:paused"));
	WAIT_UNTIL(status_is("Paused"));
	player_call("Play");
	WAIT_UNTIL(title_is(&host, "frame:playing"));
	player_call("Pause");
	WAIT_UNTIL(title_is(&host, "frame:paused"));
	host_free(&host);
}

/* The command token never reaches the page: a page that replaces
 * window.frames and window.length gets nothing posted to its fake
 * frame, and the real frame still gets the command (#534). */
static void
test_frames_spoofed(void)
{
	Host host;

	if (!host_init(&host))
		return;
	load(&host, "127.0.0.1", "/spy-frame");
	WAIT_UNTIL(title_is(&host, "frame:paused"));
	WAIT_UNTIL(status_is("Paused"));
	player_call("Play");
	WAIT_UNTIL(title_is(&host, "frame:playing") || g_str_has_prefix(
		gsurf_view_get_title(host.view) != NULL ? gsurf_view_get_title(host.view) : "", "leak"));
	g_assert_cmpstr(gsurf_view_get_title(host.view), ==, "frame:playing");
	player_call("Pause");
	WAIT_UNTIL(title_is(&host, "frame:paused"));
	host_free(&host);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-mpris-gui-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	g_autoptr(SoupServer) server = NULL;
	g_autoptr(GTestDBus) bus = NULL;
	g_autoptr(GError) error = NULL;
	gint result;

	/* Keep WebKit's data out of the user's home. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);
	bus_name = g_strdup_printf("org.mpris.MediaPlayer2.gsurf.instance%d", (gint)getpid());

	/* A private session bus, before any toolkit or engine starts, so
	 * the module (and anything else in the process) never reaches the
	 * user's. Only when the suite really runs. */
	if (g_getenv("GSURF_TEST_GUI") != NULL) {
		bus = g_test_dbus_new(G_TEST_DBUS_NONE);
		g_test_dbus_up(bus);
		client = g_dbus_connection_new_for_address_sync(g_test_dbus_get_bus_address(bus),
			G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
			G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, &error);
		g_assert_no_error(error);
	}

	tone = make_tone();
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	server_port = gsurf_webkit_test_listen(server);

	g_test_add_func("/gsurf/mpris/webkit/element", test_element);
	g_test_add_func("/gsurf/mpris/webkit/media-session", test_media_session);
	g_test_add_func("/gsurf/mpris/webkit/cross-origin-frame", test_cross_origin_frame);
	g_test_add_func("/gsurf/mpris/webkit/later-frame", test_later_frame);
	g_test_add_func("/gsurf/mpris/webkit/frames-spoofed", test_frames_spoofed);
	result = g_test_run();

	g_clear_object(&server);
	g_bytes_unref(tone);
	if (client != NULL) {
		g_dbus_connection_close_sync(client, NULL, NULL);
		g_clear_object(&client);
	}
	/* Stop, not down: GTK and WebKit keep their own reference to the
	 * session bus singleton for the life of the process, which
	 * g_test_dbus_down() would wait for in vain -- and so would the
	 * GTestDBus's dispose, so the stopped object is left to the exit. */
	if (bus != NULL) {
		g_test_dbus_stop(bus);
		(void)g_steal_pointer(&bus);
	}
	g_free(bus_name);
	gsurf_test_rmtree(home);
	return result;
}
