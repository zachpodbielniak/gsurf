/*
 * test-mpris.c - The mpris module on a private session bus, headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The real mpris.so on model views and a model window, talking to a
 * private session bus brought up inside this test (GTestDBus); the
 * user's own session bus is never touched. A second connection plays the
 * MPRIS client (playerctl). The page side is faked: reports are emitted
 * as the page script would post them, and the commands the module sends
 * to the page are read back from the view. The real page script runs in
 * test-mpris-webkit.c.
 *
 *  1. The bus: the name, both interfaces' fixed properties, Quit and
 *     OpenUri refused, Raise showing the target tab;
 *  2. the page script: added once per view at document start, its
 *     handler registered in the page's main world;
 *  3. Metadata and PlaybackStatus from a report; Stopped and NoTrack
 *     without media; PropertiesChanged only on a real change; Seeked;
 *     Position extrapolated while playing;
 *  4. Play, Pause, PlayPause, Stop, Next, Previous, Seek, SetPosition
 *     reach the page as the right command for the right frame;
 *  5. follow: last-playing vs active; Volume <-> the tab's mute;
 *  6. the media-* commands and their echo-area messages;
 *  7. hostile reports are bounded; a closed tab stops the player;
 *  8. no session bus: one message, nothing else (a subprocess).
 */

#include <gsurf.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <unistd.h>

#include "test-util.h"

#define MPRIS_PATH    "/org/mpris/MediaPlayer2"
#define ROOT_IFACE    "org.mpris.MediaPlayer2"
#define PLAYER_IFACE  "org.mpris.MediaPlayer2.Player"
#define HANDLER       "gsurf_mpris"

static GDBusConnection *client;   /* the MPRIS client's connection */
static gchar *bus_name;           /* org.mpris.MediaPlayer2.gsurf.instance<PID> */

/* ------------------------------------------------------------------ */
/* A model view: records what the module asks of the page              */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfView  parent;
	gchar     *title;
	gchar     *uri;
	GPtrArray *scripts;    /* gchar*: "start:" / "end:" + source */
	GPtrArray *handlers;   /* gchar*: "name@world" ("main" for NULL) */
	GPtrArray *js;         /* gchar*: every script run in the page */
} MprisView;
typedef struct { GsurfViewClass parent; } MprisViewClass;

GType mpris_view_get_type(void);
G_DEFINE_TYPE(MprisView, mpris_view, GSURF_TYPE_VIEW)

static const gchar *
mpris_view_get_title(GsurfView *view)
{
	return ((MprisView *)view)->title;
}

static const gchar *
mpris_view_get_uri(GsurfView *view)
{
	return ((MprisView *)view)->uri;
}

static void
mpris_view_add_user_script_full(GsurfView *view, const gchar *source, gboolean at_end,
                                const gchar *const *allow)
{
	(void)allow;
	g_ptr_array_add(((MprisView *)view)->scripts,
		g_strconcat(at_end ? "end:" : "start:", source, NULL));
}

static void
mpris_view_register_script_message(GsurfView *view, const gchar *name, const gchar *world)
{
	g_ptr_array_add(((MprisView *)view)->handlers,
		g_strdup_printf("%s@%s", name, world != NULL ? world : "main"));
}

static void
mpris_view_run_javascript_async(GsurfView *view, const gchar *script,
                                GCancellable *cancellable, GAsyncReadyCallback callback,
                                gpointer user_data)
{
	(void)cancellable;
	(void)callback;
	(void)user_data;
	g_ptr_array_add(((MprisView *)view)->js, g_strdup(script));
}

static void
mpris_view_finalize(GObject *object)
{
	MprisView *self = (MprisView *)object;

	g_free(self->title);
	g_free(self->uri);
	g_ptr_array_unref(self->scripts);
	g_ptr_array_unref(self->handlers);
	g_ptr_array_unref(self->js);
	G_OBJECT_CLASS(mpris_view_parent_class)->finalize(object);
}

static void
mpris_view_class_init(MprisViewClass *klass)
{
	GsurfViewClass *view_class = GSURF_VIEW_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = mpris_view_finalize;
	view_class->get_title = mpris_view_get_title;
	view_class->get_uri = mpris_view_get_uri;
	view_class->add_user_script_full = mpris_view_add_user_script_full;
	view_class->register_script_message = mpris_view_register_script_message;
	view_class->run_javascript_async = mpris_view_run_javascript_async;
}

static void
mpris_view_init(MprisView *self)
{
	self->scripts = g_ptr_array_new_with_free_func(g_free);
	self->handlers = g_ptr_array_new_with_free_func(g_free);
	self->js = g_ptr_array_new_with_free_func(g_free);
}

static MprisView *
view_of(GsurfView *view)
{
	return (MprisView *)view;
}

/* ------------------------------------------------------------------ */
/* A model window                                                      */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfWindow parent;
	guint       presented;
} MprisWindow;
typedef struct { GsurfWindowClass parent; } MprisWindowClass;

GType mpris_window_get_type(void);
G_DEFINE_TYPE(MprisWindow, mpris_window, GSURF_TYPE_WINDOW)

static void
mpris_window_present(GsurfWindow *window)
{
	((MprisWindow *)window)->presented++;
}

static void
mpris_window_class_init(MprisWindowClass *klass)
{
	GSURF_WINDOW_CLASS(klass)->present = mpris_window_present;
}

static void
mpris_window_init(MprisWindow *self)
{
	(void)self;
}

/* ------------------------------------------------------------------ */
/* An echo area that remembers the last message                        */
/* ------------------------------------------------------------------ */

typedef struct {
	GObject  parent;
	gchar   *message;
} Echo;
typedef struct { GObjectClass parent; } EchoClass;

GType echo_get_type(void);
static void echo_iface_init(GsurfPromptProviderInterface *iface);
G_DEFINE_TYPE_WITH_CODE(Echo, echo, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, echo_iface_init))

static gboolean
echo_message(GsurfPromptProvider *provider, GsurfWindow *window, const gchar *text)
{
	Echo *self = (Echo *)provider;

	(void)window;
	g_free(self->message);
	self->message = g_strdup(text);
	return TRUE;
}

static void
echo_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->message = echo_message;
}

static void
echo_finalize(GObject *object)
{
	g_free(((Echo *)object)->message);
	G_OBJECT_CLASS(echo_parent_class)->finalize(object);
}

static void
echo_class_init(EchoClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = echo_finalize;
}

static void
echo_init(Echo *self)
{
	(void)self;
}

/* ------------------------------------------------------------------ */
/* The main loop                                                        */
/* ------------------------------------------------------------------ */

static gboolean
on_timeout(gpointer data)
{
	*(gboolean *)data = TRUE;
	return G_SOURCE_REMOVE;
}

/* Run the main loop for @ms milliseconds. */
static void
spin(guint ms)
{
	gboolean done = FALSE;
	guint id = g_timeout_add(ms, on_timeout, &done);

	while (!done)
		g_main_context_iteration(NULL, TRUE);
	(void)id;
}

/* Run what is ready (the module's flush is an idle source). */
static void
drain(void)
{
	guint i;

	for (i = 0; i < 50; i++) {
		while (g_main_context_iteration(NULL, FALSE))
			;
		g_usleep(1000);
	}
}

#define WAIT_UNTIL(cond) G_STMT_START { \
	guint wait_i_; \
	for (wait_i_ = 0; wait_i_ < 500 && !(cond); wait_i_++) \
		spin(10); \
	if (!(cond)) \
		g_error("%s:%d: timed out waiting for %s", __FILE__, __LINE__, #cond); \
} G_STMT_END

/* ------------------------------------------------------------------ */
/* The client side                                                      */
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

/*
 * call_full:
 * Calls @method of @iface on @dest at @path from the client connection,
 * running the main loop meanwhile (the module answers from this thread,
 * so a blocking call would never get its reply).
 */
static GVariant *
call_full(const gchar *dest, const gchar *path, const gchar *iface, const gchar *method,
          GVariant *params, GError **error)
{
	Call call = { FALSE, NULL, NULL };

	g_dbus_connection_call(client, dest, path, iface, method, params, NULL,
		G_DBUS_CALL_FLAGS_NONE, 5000, NULL, on_call_done, &call);
	while (!call.done)
		g_main_context_iteration(NULL, TRUE);
	if (call.error != NULL)
		g_propagate_error(error, call.error);
	return call.reply;
}

static GVariant *
call(const gchar *iface, const gchar *method, GVariant *params, GError **error)
{
	return call_full(bus_name, MPRIS_PATH, iface, method, params, error);
}

/* A method without a reply value that must succeed. */
static void
call_ok(const gchar *method, GVariant *params)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = call(PLAYER_IFACE, method, params, &error);

	g_assert_no_error(error);
	g_assert_nonnull(reply);
	drain();
}

static GVariant *
get_prop(const gchar *iface, const gchar *name)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = call("org.freedesktop.DBus.Properties", "Get",
		g_variant_new("(ss)", iface, name), &error);
	GVariant *value = NULL;

	g_assert_no_error(error);
	g_variant_get(reply, "(v)", &value);
	return value;
}

static void
set_prop(const gchar *iface, const gchar *name, GVariant *value)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GVariant) reply = call("org.freedesktop.DBus.Properties", "Set",
		g_variant_new("(ssv)", iface, name, value), &error);

	g_assert_no_error(error);
	drain();
}

static gchar *
status(void)
{
	g_autoptr(GVariant) value = get_prop(PLAYER_IFACE, "PlaybackStatus");

	return g_variant_dup_string(value, NULL);
}

static gboolean
prop_bool(const gchar *name)
{
	g_autoptr(GVariant) value = get_prop(PLAYER_IFACE, name);

	return g_variant_get_boolean(value);
}

static gboolean
name_has_owner(void)
{
	g_autoptr(GVariant) reply = call_full("org.freedesktop.DBus", "/org/freedesktop/DBus",
		"org.freedesktop.DBus", "NameHasOwner", g_variant_new("(s)", bus_name), NULL);
	gboolean owned = FALSE;

	g_variant_get(reply, "(b)", &owned);
	return owned;
}

/* PropertiesChanged and Seeked, as a client sees them. */
typedef struct {
	GPtrArray *changed;   /* GVariant a{sv} per PropertiesChanged */
	GArray    *seeked;    /* gint64 per Seeked */
	guint      changed_id;
	guint      seeked_id;
} Signals;

static void
on_signal(GDBusConnection *connection, const gchar *sender, const gchar *path,
          const gchar *iface, const gchar *signal, GVariant *params, gpointer data)
{
	Signals *signals = data;

	(void)connection;
	(void)sender;
	(void)path;
	(void)iface;
	if (g_strcmp0(signal, "PropertiesChanged") == 0) {
		const gchar *name = NULL;
		GVariant *changed = NULL;

		g_variant_get(params, "(&s@a{sv}@as)", &name, &changed, NULL);
		g_assert_cmpstr(name, ==, PLAYER_IFACE);
		g_ptr_array_add(signals->changed, changed);
	} else if (g_strcmp0(signal, "Seeked") == 0) {
		gint64 position = 0;

		g_variant_get(params, "(x)", &position);
		g_array_append_val(signals->seeked, position);
	}
}

static void
signals_init(Signals *signals)
{
	signals->changed = g_ptr_array_new_with_free_func((GDestroyNotify)g_variant_unref);
	signals->seeked = g_array_new(FALSE, FALSE, sizeof(gint64));
	signals->changed_id = g_dbus_connection_signal_subscribe(client, NULL,
		"org.freedesktop.DBus.Properties", "PropertiesChanged", MPRIS_PATH, NULL,
		G_DBUS_SIGNAL_FLAGS_NONE, on_signal, signals, NULL);
	signals->seeked_id = g_dbus_connection_signal_subscribe(client, NULL,
		PLAYER_IFACE, "Seeked", MPRIS_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, on_signal,
		signals, NULL);
	/* The match rules reach the bus before anything is reported. */
	g_assert_true(name_has_owner());
}

static void
signals_clear(Signals *signals)
{
	g_dbus_connection_signal_unsubscribe(client, signals->changed_id);
	g_dbus_connection_signal_unsubscribe(client, signals->seeked_id);
	g_ptr_array_unref(signals->changed);
	g_array_unref(signals->seeked);
}

/* The value of @name in the last PropertiesChanged, or NULL. */
static GVariant *
last_changed(Signals *signals, const gchar *name)
{
	GVariant *changed;

	if (signals->changed->len == 0)
		return NULL;
	changed = g_ptr_array_index(signals->changed, signals->changed->len - 1);
	return g_variant_lookup_value(changed, name, NULL);
}

/* ------------------------------------------------------------------ */
/* The host: application, window, module                               */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfWindow        *window;
	GsurfModuleManager *manager;
	GsurfModule        *module;
	Echo               *echo;
} Host;

static gchar *
module_so_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);

	return g_build_filename(dir, "modules", "mpris.so", NULL);
}

/*
 * host_init:
 * @options: (nullable): YAML lines under `modules: mpris:` (indented
 *   four spaces)
 *
 * An application with one model window on the default manager (the one
 * the module registers its commands on), the module loaded with @options
 * and activated, and its name owned on the private bus. FALSE (test
 * skipped) when mpris.so is not built.
 */
static gboolean
host_init(Host *host, const gchar *options, gboolean wait_for_bus)
{
	g_autofree gchar *so = module_so_path();
	g_autofree gchar *yaml = NULL;
	g_autoptr(GError) error = NULL;

	memset(host, 0, sizeof(*host));
	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("mpris.so is not built");
		return FALSE;
	}

	/* 1. The application and its window. */
	yaml = g_strdup_printf("modules:\n  mpris:\n    enabled: true\n%s",
		options != NULL ? options : "");
	host->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(host->config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(host->config);
	host->app = gsurf_application_new(host->config);
	host->window = g_object_new(mpris_window_get_type(), NULL);
	gsurf_application_add_window(host->app, host->window);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), host->app);
	host->echo = g_object_new(echo_get_type(), NULL);
	gsurf_prompt_set_provider(G_OBJECT(host->echo));

	/* 2. The module. */
	host->manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(host->manager, host->config);
	host->module = gsurf_module_manager_load_module(host->manager, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(host->module);
	gsurf_module_manager_activate_all(host->manager);
	g_assert_true(gsurf_module_is_active(host->module));
	if (wait_for_bus)
		WAIT_UNTIL(name_has_owner());
	return TRUE;
}

/* A model tab in the host's window, set up as main.c sets one up. */
static GsurfView *
host_view(Host *host, const gchar *uri, const gchar *title)
{
	GsurfView *view = g_object_new(mpris_view_get_type(), NULL);

	view_of(view)->uri = g_strdup(uri);
	view_of(view)->title = g_strdup(title);
	gsurf_window_add_view(host->window, view);
	gsurf_module_manager_dispatch_inject_scripts(host->manager, view, NULL);
	g_object_unref(view);   /* the window holds it */
	return view;
}

/* The module, the window and the application go; the name is free again. */
static void
host_free(Host *host, gboolean wait_for_bus)
{
	gpointer weak = host->module;

	if (host->manager == NULL)
		return;
	g_object_add_weak_pointer(G_OBJECT(host->module), &weak);
	g_clear_object(&host->manager);
	/* The bus connection's callback held the module until it ran. */
	WAIT_UNTIL(weak == NULL);
	if (wait_for_bus && client != NULL)
		WAIT_UNTIL(!name_has_owner());
	gsurf_prompt_set_provider(NULL);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	gsurf_config_set_default(NULL);
	g_clear_object(&host->echo);
	g_clear_object(&host->window);
	g_clear_object(&host->app);
	g_clear_object(&host->config);
}

/* ------------------------------------------------------------------ */
/* The page side, faked                                                */
/* ------------------------------------------------------------------ */

/* Post @json to the module as the page script of @view would. */
static void
report(GsurfView *view, const gchar *json)
{
	gsurf_view_emit_script_message(view, HANDLER, json);
	drain();
}

/* A report of frame @key: @state with mediaSession @title/@artist and
 * @actions (a JSON array). */
static void
report_frame(GsurfView *view, const gchar *key, const gchar *state, const gchar *title,
             const gchar *actions)
{
	g_autofree gchar *json = g_strdup_printf("{\"key\":\"%s\",\"top\":true,\"state\":\"%s\","
		"\"element\":true,\"title\":\"%s\",\"artist\":\"\",\"album\":\"\",\"art\":\"\","
		"\"duration\":200,\"position\":10,\"rate\":1,\"actions\":%s,\"seeked\":false}",
		key, state, title, actions);

	report(view, json);
}

/* The last command sent to @view's page: [key, action, arg]. NULL when
 * nothing was sent since @since commands. */
static JsonArray *
command_at(GsurfView *view, guint index, JsonParser *parser)
{
	GPtrArray *js = view_of(view)->js;
	const gchar *script;
	const gchar *args;
	g_autofree gchar *json = NULL;

	if (index >= js->len)
		return NULL;
	script = g_ptr_array_index(js, index);
	args = strstr(script, "window.__gsurf_mpris_command, ");
	g_assert_nonnull(args);
	args += strlen("window.__gsurf_mpris_command, ");
	g_assert_true(g_str_has_suffix(args, ")"));
	json = g_strndup(args, strlen(args) - 1);
	g_assert_true(json_parser_load_from_data(parser, json, -1, NULL));
	return json_node_get_array(json_parser_get_root(parser));
}

/* Assert the next command sent to @view (after *@seen) is @action for
 * frame @key with @arg, and step *@seen past it. */
static void
assert_command(GsurfView *view, guint *seen, const gchar *key, const gchar *action,
               gdouble arg)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonArray *command = command_at(view, *seen, parser);

	g_assert_nonnull(command);
	g_assert_cmpuint(json_array_get_length(command), ==, 3);
	g_assert_cmpstr(json_array_get_string_element(command, 0), ==, key);
	g_assert_cmpstr(json_array_get_string_element(command, 1), ==, action);
	g_assert_cmpfloat_with_epsilon(json_array_get_double_element(command, 2), arg, 1e-6);
	(*seen)++;
}

/* ------------------------------------------------------------------ */
/* 1. The bus                                                           */
/* ------------------------------------------------------------------ */

static void
test_name_and_root(void)
{
	Host host;
	g_autoptr(GVariant) identity = NULL;
	g_autoptr(GVariant) entry = NULL;
	g_autoptr(GVariant) schemes = NULL;
	g_autoptr(GVariant) mimes = NULL;
	g_autoptr(GVariant) can_quit = NULL;
	g_autoptr(GVariant) can_raise = NULL;
	g_autoptr(GVariant) track_list = NULL;
	g_autoptr(GVariant) reply = NULL;
	g_autoptr(GError) error = NULL;

	if (!host_init(&host, "    identity: 'gsurf (test)'\n", TRUE))
		return;

	/* 1. The name is the instance name of this process. */
	g_assert_true(g_str_has_prefix(bus_name, "org.mpris.MediaPlayer2.gsurf.instance"));
	g_assert_true(name_has_owner());

	/* 2. org.mpris.MediaPlayer2. */
	identity = get_prop(ROOT_IFACE, "Identity");
	g_assert_cmpstr(g_variant_get_string(identity, NULL), ==, "gsurf (test)");
	entry = get_prop(ROOT_IFACE, "DesktopEntry");
	g_assert_cmpstr(g_variant_get_string(entry, NULL), ==, "gsurf");
	can_quit = get_prop(ROOT_IFACE, "CanQuit");
	g_assert_false(g_variant_get_boolean(can_quit));
	can_raise = get_prop(ROOT_IFACE, "CanRaise");
	g_assert_true(g_variant_get_boolean(can_raise));
	track_list = get_prop(ROOT_IFACE, "HasTrackList");
	g_assert_false(g_variant_get_boolean(track_list));
	schemes = get_prop(ROOT_IFACE, "SupportedUriSchemes");
	g_assert_cmpuint(g_variant_n_children(schemes), ==, 0);
	mimes = get_prop(ROOT_IFACE, "SupportedMimeTypes");
	g_assert_cmpuint(g_variant_n_children(mimes), ==, 0);

	/* 3. Quit and OpenUri are refused with an error; CanControl holds. */
	reply = call(ROOT_IFACE, "Quit", NULL, &error);
	g_assert_null(reply);
	g_assert_error(error, G_DBUS_ERROR, G_DBUS_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);
	reply = call(PLAYER_IFACE, "OpenUri", g_variant_new("(s)", "https://example.com/a.ogg"),
		&error);
	g_assert_null(reply);
	g_assert_error(error, G_DBUS_ERROR, G_DBUS_ERROR_NOT_SUPPORTED);
	g_assert_true(prop_bool("CanControl"));

	host_free(&host, TRUE);
}

/* An empty identity is the default name. */
static void
test_default_identity(void)
{
	Host host;
	g_autoptr(GVariant) identity = NULL;

	if (!host_init(&host, "    identity: ''\n", TRUE))
		return;
	identity = get_prop(ROOT_IFACE, "Identity");
	g_assert_cmpstr(g_variant_get_string(identity, NULL), ==, "gsurf");
	host_free(&host, TRUE);
}

/* Raise shows the target tab in its window and presents the window. */
static void
test_raise(void)
{
	Host host;
	GsurfView *music;
	GsurfView *other;
	g_autoptr(GVariant) reply = NULL;
	g_autoptr(GError) error = NULL;

	if (!host_init(&host, NULL, TRUE))
		return;
	music = host_view(&host, "https://music.example/", "Music");
	other = host_view(&host, "https://other.example/", "Other");
	gsurf_window_set_active_view(host.window, other);
	report_frame(music, "t1", "playing", "Song", "[]");

	reply = call(ROOT_IFACE, "Raise", NULL, &error);
	g_assert_no_error(error);
	g_assert_true(gsurf_window_get_active_view(host.window) == music);
	g_assert_cmpuint(((MprisWindow *)host.window)->presented, ==, 1);
	host_free(&host, TRUE);
}

/* ------------------------------------------------------------------ */
/* 2. The page script                                                   */
/* ------------------------------------------------------------------ */

static void
test_page_script(void)
{
	Host host;
	GsurfView *view;
	const gchar *script;

	if (!host_init(&host, NULL, FALSE))
		return;
	view = host_view(&host, "https://a.example/", "A");
	gsurf_module_manager_dispatch_inject_scripts(host.manager, view, NULL);

	/* Once per view, at document start, with its handler in the main
	 * world (mediaSession handlers live there). */
	g_assert_cmpuint(view_of(view)->scripts->len, ==, 1);
	script = g_ptr_array_index(view_of(view)->scripts, 0);
	g_assert_true(g_str_has_prefix(script, "start:"));
	g_assert_nonnull(strstr(script, "__gsurf_mpris_command"));
	g_assert_nonnull(strstr(script, "setActionHandler"));
	g_assert_nonnull(strstr(script, "\"handler\":\"gsurf_mpris\""));
	g_assert_nonnull(strstr(script, "\"debounce\":100"));
	g_assert_cmpuint(view_of(view)->handlers->len, ==, 1);
	g_assert_cmpstr(g_ptr_array_index(view_of(view)->handlers, 0), ==, "gsurf_mpris@main");
	host_free(&host, TRUE);
}

/* ------------------------------------------------------------------ */
/* 3. Metadata, status and signals                                     */
/* ------------------------------------------------------------------ */

static void
test_metadata(void)
{
	Host host;
	GsurfView *view;
	g_autoptr(GVariant) metadata = NULL;
	g_autoptr(GVariant) empty = NULL;
	g_autoptr(GVariant) fallback = NULL;
	g_autofree gchar *track = NULL;
	g_autofree gchar *state = NULL;
	const gchar **artists;
	const gchar *text = NULL;
	gint64 length = 0;

	if (!host_init(&host, NULL, TRUE))
		return;
	view = host_view(&host, "https://music.example/album", "Music page");

	/* 1. Nothing reported: Stopped, the no-track id only, no controls. */
	state = status();
	g_assert_cmpstr(state, ==, "Stopped");
	empty = get_prop(PLAYER_IFACE, "Metadata");
	g_assert_cmpuint(g_variant_n_children(empty), ==, 1);
	g_assert_true(g_variant_lookup(empty, "mpris:trackid", "&o", &text));
	g_assert_cmpstr(text, ==, "/org/mpris/MediaPlayer2/TrackList/NoTrack");
	g_assert_false(prop_bool("CanPlay"));
	g_assert_false(prop_bool("CanGoNext"));

	/* 2. A mediaSession report: every field. */
	report(view, "{\"key\":\"t1\",\"top\":true,\"state\":\"playing\",\"element\":true,"
		"\"title\":\"Song\",\"artist\":\"Band\",\"album\":\"Record\","
		"\"art\":\"https://music.example/cover.jpg\",\"duration\":245.5,\"position\":3,"
		"\"rate\":1,\"actions\":[\"play\",\"pause\",\"nexttrack\",\"bogus\"],\"seeked\":false}");
	g_free(state);
	state = status();
	g_assert_cmpstr(state, ==, "Playing");
	metadata = get_prop(PLAYER_IFACE, "Metadata");
	track = g_strdup_printf("/org/gsurf/view/%" G_GUINT64_FORMAT, gsurf_view_get_id(view));
	g_assert_true(g_variant_lookup(metadata, "mpris:trackid", "&o", &text));
	g_assert_cmpstr(text, ==, track);
	g_assert_true(g_variant_lookup(metadata, "xesam:title", "&s", &text));
	g_assert_cmpstr(text, ==, "Song");
	g_assert_true(g_variant_lookup(metadata, "xesam:artist", "^a&s", &artists));
	g_assert_cmpstr(artists[0], ==, "Band");
	g_assert_null(artists[1]);
	g_free(artists);
	g_assert_true(g_variant_lookup(metadata, "xesam:album", "&s", &text));
	g_assert_cmpstr(text, ==, "Record");
	g_assert_true(g_variant_lookup(metadata, "mpris:artUrl", "&s", &text));
	g_assert_cmpstr(text, ==, "https://music.example/cover.jpg");
	g_assert_true(g_variant_lookup(metadata, "mpris:length", "x", &length));
	g_assert_cmpint(length, ==, 245500000);
	g_assert_true(g_variant_lookup(metadata, "xesam:url", "&s", &text));
	g_assert_cmpstr(text, ==, "https://music.example/album");
	g_assert_true(prop_bool("CanPlay"));
	g_assert_true(prop_bool("CanPause"));
	g_assert_true(prop_bool("CanGoNext"));
	g_assert_false(prop_bool("CanGoPrevious"));
	g_assert_true(prop_bool("CanSeek"));   /* an element of known length */

	/* 2b. A page's absurd length (1e308 s) is clamped, not cast out of
	 *     range (#557: undefined behaviour). */
	report(view, "{\"key\":\"t1\",\"top\":true,\"state\":\"playing\",\"element\":true,"
		"\"title\":\"Song\",\"duration\":1e308,\"position\":1e308,\"rate\":1,"
		"\"actions\":[],\"seeked\":false}");
	{
		g_autoptr(GVariant) huge = get_prop(PLAYER_IFACE, "Metadata");
		g_autoptr(GVariant) position = get_prop(PLAYER_IFACE, "Position");
		gint64 len = 0;

		g_assert_true(g_variant_lookup(huge, "mpris:length", "x", &len));
		g_assert_cmpint(len, ==, G_MAXINT64);
		g_assert_cmpint(g_variant_get_int64(position), ==, G_MAXINT64);
	}

	/* 3. No mediaSession title: the page's; a data: cover is not one;
	 *    an unknown length is left out. */
	report(view, "{\"key\":\"t1\",\"state\":\"paused\",\"element\":false,"
		"\"art\":\"data:image/png;base64,AAAA\",\"duration\":-1,\"actions\":[]}");
	fallback = get_prop(PLAYER_IFACE, "Metadata");
	g_assert_true(g_variant_lookup(fallback, "xesam:title", "&s", &text));
	g_assert_cmpstr(text, ==, "Music page");
	g_assert_false(g_variant_lookup(fallback, "mpris:artUrl", "&s", &text));
	g_assert_false(g_variant_lookup(fallback, "mpris:length", "x", &length));
	g_assert_false(g_variant_lookup(fallback, "xesam:artist", "^a&s", &artists));
	g_assert_false(prop_bool("CanSeek"));
	g_free(state);
	state = status();
	g_assert_cmpstr(state, ==, "Paused");
	host_free(&host, TRUE);
}

/* PlaybackStatus changes are announced once each; a report that changes
 * nothing announces nothing; a frame going away stops the player. */
static void
test_properties_changed(void)
{
	Host host;
	Signals signals;
	GsurfView *view;
	g_autoptr(GVariant) first = NULL;
	g_autoptr(GVariant) second = NULL;
	g_autoptr(GVariant) third = NULL;
	g_autoptr(GVariant) muted = NULL;
	guint count;

	if (!host_init(&host, NULL, TRUE))
		return;
	signals_init(&signals);
	view = host_view(&host, "https://music.example/", "Music");

	report_frame(view, "t1", "playing", "Song", "[]");
	WAIT_UNTIL(signals.changed->len >= 1);
	first = last_changed(&signals, "PlaybackStatus");
	g_assert_nonnull(first);
	g_assert_cmpstr(g_variant_get_string(first, NULL), ==, "Playing");
	g_assert_nonnull(last_changed(&signals, "Metadata"));
	g_assert_null(last_changed(&signals, "Position"));

	/* The same again: nothing to announce. */
	count = signals.changed->len;
	report_frame(view, "t1", "playing", "Song", "[]");
	spin(100);
	g_assert_cmpuint(signals.changed->len, ==, count);

	report_frame(view, "t1", "paused", "Song", "[]");
	WAIT_UNTIL(signals.changed->len > count);
	second = last_changed(&signals, "PlaybackStatus");
	g_assert_cmpstr(g_variant_get_string(second, NULL), ==, "Paused");
	g_assert_null(last_changed(&signals, "Metadata"));

	/* The tab's mute is the Volume. */
	count = signals.changed->len;
	gsurf_view_set_muted(view, TRUE);
	WAIT_UNTIL(signals.changed->len > count);
	muted = last_changed(&signals, "Volume");
	g_assert_nonnull(muted);
	g_assert_cmpfloat(g_variant_get_double(muted), ==, 0.0);

	/* The document goes: Stopped. */
	count = signals.changed->len;
	report(view, "{\"key\":\"t1\",\"state\":\"gone\"}");
	WAIT_UNTIL(signals.changed->len > count);
	third = last_changed(&signals, "PlaybackStatus");
	g_assert_cmpstr(g_variant_get_string(third, NULL), ==, "Stopped");

	signals_clear(&signals);
	host_free(&host, TRUE);
}

/* A seek in the page is a Seeked signal; Position runs on while playing
 * and stands still while paused. */
static void
test_seeked_and_position(void)
{
	Host host;
	Signals signals;
	GsurfView *view;
	g_autoptr(GVariant) paused = NULL;
	g_autoptr(GVariant) later = NULL;

	if (!host_init(&host, NULL, TRUE))
		return;
	signals_init(&signals);
	view = host_view(&host, "https://music.example/", "Music");

	report(view, "{\"key\":\"t1\",\"state\":\"paused\",\"element\":true,\"duration\":100,"
		"\"position\":42,\"rate\":1,\"actions\":[],\"seeked\":true}");
	WAIT_UNTIL(signals.seeked->len == 1);
	g_assert_cmpint(g_array_index(signals.seeked, gint64, 0), ==, 42000000);
	paused = get_prop(PLAYER_IFACE, "Position");
	g_assert_cmpint(g_variant_get_int64(paused), ==, 42000000);

	report(view, "{\"key\":\"t1\",\"state\":\"playing\",\"element\":true,\"duration\":100,"
		"\"position\":42,\"rate\":2,\"actions\":[]}");
	spin(150);
	later = get_prop(PLAYER_IFACE, "Position");
	/* At least 150 ms at twice the speed. */
	g_assert_cmpint(g_variant_get_int64(later), >=, 42000000 + 300000);
	g_assert_cmpint(g_variant_get_int64(later), <=, 100000000);
	g_assert_cmpuint(signals.seeked->len, ==, 1);

	signals_clear(&signals);
	host_free(&host, TRUE);
}

/* ------------------------------------------------------------------ */
/* 4. Methods reach the page                                           */
/* ------------------------------------------------------------------ */

static void
test_methods(void)
{
	Host host;
	GsurfView *view;
	g_autofree gchar *track = NULL;
	guint seen = 0;

	if (!host_init(&host, NULL, TRUE))
		return;
	view = host_view(&host, "https://music.example/", "Music");

	/* 1. Nothing to play: nothing is sent. */
	call_ok("PlayPause", NULL);
	g_assert_cmpuint(view_of(view)->js->len, ==, 0);

	/* 2. A frame (not the top one) with next but no previous track. */
	report_frame(view, "f-sub", "playing", "Song", "[\"nexttrack\",\"seekto\"]");
	call_ok("Play", NULL);
	assert_command(view, &seen, "f-sub", "play", 0);
	call_ok("Pause", NULL);
	assert_command(view, &seen, "f-sub", "pause", 0);
	call_ok("PlayPause", NULL);
	assert_command(view, &seen, "f-sub", "playpause", 0);
	call_ok("Stop", NULL);
	assert_command(view, &seen, "f-sub", "stop", 0);
	call_ok("Next", NULL);
	assert_command(view, &seen, "f-sub", "next", 0);
	call_ok("Previous", NULL);     /* no handler: not sent */
	g_assert_cmpuint(view_of(view)->js->len, ==, seen);

	/* 3. Seek is relative (µs -> s); SetPosition is absolute, for the
	 *    current track only, within its length. */
	call_ok("Seek", g_variant_new("(x)", (gint64)-5000000));
	assert_command(view, &seen, "f-sub", "seek", -5.0);
	track = g_strdup_printf("/org/gsurf/view/%" G_GUINT64_FORMAT, gsurf_view_get_id(view));
	call_ok("SetPosition", g_variant_new("(ox)", track, (gint64)90500000));
	assert_command(view, &seen, "f-sub", "setpos", 90.5);
	call_ok("SetPosition", g_variant_new("(ox)", "/org/gsurf/view/999999", (gint64)1000000));
	call_ok("SetPosition", g_variant_new("(ox)", track, (gint64)500000000));
	call_ok("SetPosition", g_variant_new("(ox)", track, (gint64)-1));
	g_assert_cmpuint(view_of(view)->js->len, ==, seen);

	/* 4. The command is one JSON array: a hostile key stays a string. */
	report(view, "{\"key\":\"x');alert(1);//\",\"state\":\"playing\",\"actions\":[]}");
	call_ok("Pause", NULL);
	assert_command(view, &seen, "x');alert(1);//", "pause", 0);
	host_free(&host, TRUE);
}

/* ------------------------------------------------------------------ */
/* 5. follow, Volume                                                   */
/* ------------------------------------------------------------------ */

static void
test_follow_last_playing(void)
{
	Host host;
	GsurfView *a;
	GsurfView *b;
	GsurfView *quiet;
	guint seen_a = 0;
	guint seen_b = 0;

	if (!host_init(&host, NULL, TRUE))
		return;
	a = host_view(&host, "https://a.example/", "A");
	b = host_view(&host, "https://b.example/", "B");
	quiet = host_view(&host, "https://quiet.example/", "Quiet");

	/* 1. A plays, then B: B is the player; pausing it keeps it. */
	report_frame(a, "ta", "playing", "Song A", "[]");
	report_frame(b, "tb", "playing", "Song B", "[]");
	call_ok("Pause", NULL);
	assert_command(b, &seen_b, "tb", "pause", 0);
	report_frame(b, "tb", "paused", "Song B", "[]");
	call_ok("Play", NULL);
	assert_command(b, &seen_b, "tb", "play", 0);

	/* 2. Switching tabs does not take it away. */
	gsurf_window_set_active_view(host.window, quiet);
	call_ok("PlayPause", NULL);
	assert_command(b, &seen_b, "tb", "playpause", 0);

	/* 3. A starting again takes it; B going away hands back to A. */
	report_frame(a, "ta", "paused", "Song A", "[]");
	report_frame(a, "ta", "playing", "Song A", "[]");
	call_ok("Pause", NULL);
	assert_command(a, &seen_a, "ta", "pause", 0);
	report_frame(a, "ta", "none", "", "[]");
	call_ok("Pause", NULL);
	assert_command(b, &seen_b, "tb", "pause", 0);
	g_assert_cmpuint(view_of(a)->js->len, ==, seen_a);
	g_assert_cmpuint(view_of(quiet)->js->len, ==, 0);
	host_free(&host, TRUE);
}

static void
test_follow_active(void)
{
	Host host;
	Signals signals;
	GsurfView *a;
	GsurfView *b;
	g_autofree gchar *state = NULL;
	guint seen_a = 0;
	guint count;

	if (!host_init(&host, "    follow: active\n", TRUE))
		return;
	signals_init(&signals);
	a = host_view(&host, "https://a.example/", "A");
	b = host_view(&host, "https://b.example/", "B");
	gsurf_window_set_active_view(host.window, a);

	/* 1. B plays in the background: the player is still A (nothing). */
	report_frame(b, "tb", "playing", "Song B", "[]");
	state = status();
	g_assert_cmpstr(state, ==, "Stopped");
	call_ok("Pause", NULL);
	g_assert_cmpuint(view_of(b)->js->len, ==, 0);

	/* 2. A plays: A answers. */
	report_frame(a, "ta", "paused", "Song A", "[]");
	call_ok("Play", NULL);
	assert_command(a, &seen_a, "ta", "play", 0);

	/* 3. Switching to B makes B the player, announced. */
	count = signals.changed->len;
	gsurf_window_set_active_view(host.window, b);
	WAIT_UNTIL(signals.changed->len > count);
	g_free(state);
	state = status();
	g_assert_cmpstr(state, ==, "Playing");
	call_ok("Pause", NULL);
	g_assert_cmpuint(view_of(b)->js->len, ==, 1);

	signals_clear(&signals);
	host_free(&host, TRUE);
}

static void
test_volume(void)
{
	Host host;
	GsurfView *view;
	g_autoptr(GVariant) loud = NULL;
	g_autoptr(GVariant) silent = NULL;

	if (!host_init(&host, NULL, TRUE))
		return;
	view = host_view(&host, "https://music.example/", "Music");
	report_frame(view, "t1", "playing", "Song", "[]");

	loud = get_prop(PLAYER_IFACE, "Volume");
	g_assert_cmpfloat(g_variant_get_double(loud), ==, 1.0);
	set_prop(PLAYER_IFACE, "Volume", g_variant_new_double(0.0));
	g_assert_true(gsurf_view_get_muted(view));
	silent = get_prop(PLAYER_IFACE, "Volume");
	g_assert_cmpfloat(g_variant_get_double(silent), ==, 0.0);
	set_prop(PLAYER_IFACE, "Volume", g_variant_new_double(0.4));
	g_assert_false(gsurf_view_get_muted(view));
	set_prop(PLAYER_IFACE, "Volume", g_variant_new_double(-1.0));
	g_assert_true(gsurf_view_get_muted(view));

	/* Rate is the page's; a client's Rate is ignored, not an error. */
	set_prop(PLAYER_IFACE, "Rate", g_variant_new_double(2.0));
	host_free(&host, TRUE);
}

/* ------------------------------------------------------------------ */
/* 6. The media-* commands                                             */
/* ------------------------------------------------------------------ */

static void
run_command(Host *host, const gchar *name)
{
	g_autoptr(GError) error = NULL;

	g_clear_pointer(&host->echo->message, g_free);
	g_assert_true(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		host->window, NULL, name, &error));
	g_assert_no_error(error);
}

static void
test_commands(void)
{
	static const gchar *const names[] = {
		"media-play-pause", "media-next", "media-previous", "media-stop", NULL
	};
	GsurfModuleManager *manager = gsurf_module_manager_get_default();
	Host host;
	GsurfView *view;
	guint seen = 0;
	guint i;

	if (!host_init(&host, NULL, FALSE))
		return;
	view = host_view(&host, "https://music.example/", "Music");

	/* 1. Registered, described. */
	for (i = 0; names[i] != NULL; i++) {
		g_assert_true(gsurf_module_manager_has_command(manager, names[i]));
		g_assert_nonnull(gsurf_module_manager_get_command_description(manager, names[i]));
	}

	/* 2. Nothing playing: said so, nothing sent. */
	run_command(&host, "media-play-pause");
	g_assert_cmpstr(host.echo->message, ==, "Nothing is playing");
	run_command(&host, "media-next");
	g_assert_cmpstr(host.echo->message, ==, "Nothing is playing");
	g_assert_cmpuint(view_of(view)->js->len, ==, 0);

	/* 3. Media without a track list. */
	report_frame(view, "t1", "playing", "Song", "[\"previoustrack\"]");
	run_command(&host, "media-play-pause");
	g_assert_null(host.echo->message);
	assert_command(view, &seen, "t1", "playpause", 0);
	run_command(&host, "media-next");
	g_assert_cmpstr(host.echo->message, ==, "No next track on this page");
	run_command(&host, "media-previous");
	g_assert_null(host.echo->message);
	assert_command(view, &seen, "t1", "previous", 0);
	run_command(&host, "media-stop");
	assert_command(view, &seen, "t1", "stop", 0);
	report_frame(view, "t1", "playing", "Song", "[]");
	run_command(&host, "media-previous");
	g_assert_cmpstr(host.echo->message, ==, "No previous track on this page");

	/* 4. Gone with the module. */
	host_free(&host, TRUE);
	for (i = 0; names[i] != NULL; i++)
		g_assert_false(gsurf_module_manager_has_command(manager, names[i]));
}

/* The shipped media keys name these commands and parse as keys. */
static void
test_media_keys(void)
{
	static const gchar *const keys[][2] = {
		{ "XF86AudioPlay", "media-play-pause" },
		{ "XF86AudioPause", "media-play-pause" },
		{ "XF86AudioNext", "media-next" },
		{ "XF86AudioPrev", "media-previous" },
		{ "XF86AudioStop", "media-stop" },
	};
	static const gchar *const files[] = {
		"data/default-config.yaml", "data/sensible-config.yaml", NULL
	};
	guint f, i;

	for (f = 0; files[f] != NULL; f++) {
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autoptr(GHashTable) commands = NULL;
		g_autoptr(GError) error = NULL;

		g_assert_true(gsurf_config_load_from_file(config, files[f], &error));
		g_assert_no_error(error);
		commands = gsurf_config_list_keybind_commands(config);
		for (i = 0; i < G_N_ELEMENTS(keys); i++) {
			g_autofree gchar *norm = gsurf_keys_normalize(keys[i][0]);
			g_autofree gchar *seq = gsurf_keyseq_normalize_key(keys[i][0], &error);
			guint keyval = 0, mods = 0;

			/* The core notation keeps the GDK name; the profile
			 * notation knows the key; an event of it matches. */
			g_assert_cmpstr(norm, ==, keys[i][0]);
			g_assert_no_error(error);
			g_assert_cmpstr(seq, ==, keys[i][0]);
			g_assert_true(gsurf_keyseq_key_to_event(keys[i][0], &keyval, &mods));
			g_assert_cmpuint(mods, ==, 0);
			g_assert_true(gsurf_keys_match(keyval, 0, keys[i][0]));
			g_assert_cmpstr(g_hash_table_lookup(commands, keys[i][0]), ==, keys[i][1]);
		}
	}

	/* GDK's own spelling ("AudioPlay") is the same key, spelled the X
	 * way everywhere: config strings, events, profile keys. */
	{
		g_autofree gchar *norm = gsurf_keys_normalize("ctrl+AudioPlay");
		g_autofree gchar *event = NULL;
		g_autofree gchar *name = NULL;
		g_autofree gchar *seq = NULL;
		guint keyval = 0, mods = 0;

		g_assert_cmpstr(norm, ==, "Ctrl+XF86AudioPlay");
		g_assert_true(gsurf_keyseq_key_to_event("C-AudioPlay", &keyval, &mods));
		event = gsurf_keys_to_string(keyval, mods);
		g_assert_cmpstr(event, ==, "Ctrl+XF86AudioPlay");
		name = gsurf_keys_keyval_name(keyval);
		g_assert_cmpstr(name, ==, "XF86AudioPlay");
		seq = gsurf_keyseq_key_from_event(keyval, mods);
		g_assert_cmpstr(seq, ==, "C-XF86AudioPlay");
		g_assert_true(gsurf_keys_match(keyval, mods, "Ctrl+XF86AudioPlay"));
	}
}

/* ------------------------------------------------------------------ */
/* 7. Hostile reports, closed tabs                                     */
/* ------------------------------------------------------------------ */

static void
test_bad_reports(void)
{
	Host host;
	GsurfView *view;
	g_autoptr(GVariant) metadata = NULL;
	g_autofree gchar *long_key = g_strnfill(65, 'k');
	g_autofree gchar *long_title = g_strnfill(1025, 't');
	g_autofree gchar *json = NULL;
	g_autofree gchar *state = NULL;
	const gchar *text = NULL;
	guint i;

	if (!host_init(&host, NULL, TRUE))
		return;
	view = host_view(&host, "https://bad.example/", "Bad page");

	/* 1. Not reports: ignored. */
	report(view, NULL);
	report(view, "not json");
	report(view, "[1, 2]");
	report(view, "{\"state\":\"playing\"}");
	report(view, "{\"key\":\"\",\"state\":\"playing\"}");
	report(view, "{\"key\":\"t\",\"state\":\"dancing\"}");
	report(view, "{\"key\":42,\"state\":\"playing\"}");
	json = g_strdup_printf("{\"key\":\"%s\",\"state\":\"playing\"}", long_key);
	report(view, json);
	state = status();
	g_assert_cmpstr(state, ==, "Stopped");

	/* 2. Bad fields: dropped one by one. */
	g_free(json);
	json = g_strdup_printf("{\"key\":\"t\",\"state\":\"playing\",\"title\":\"%s\","
		"\"duration\":\"long\",\"rate\":-3,\"position\":-9,\"actions\":\"play\","
		"\"art\":\"file:///etc/passwd\"}", long_title);
	report(view, json);
	metadata = get_prop(PLAYER_IFACE, "Metadata");
	g_assert_true(g_variant_lookup(metadata, "xesam:title", "&s", &text));
	g_assert_cmpstr(text, ==, "Bad page");
	g_assert_false(g_variant_lookup(metadata, "mpris:artUrl", "&s", &text));
	g_assert_false(prop_bool("CanGoNext"));

	/* 3. No more than 32 frames are kept per tab. */
	for (i = 0; i < 100; i++) {
		g_autofree gchar *frame = g_strdup_printf("{\"key\":\"f%u\",\"state\":\"paused\"}", i);

		gsurf_view_emit_script_message(view, HANDLER, frame);
	}
	drain();
	g_free(state);
	state = status();
	g_assert_cmpstr(state, ==, "Playing");
	host_free(&host, TRUE);
}

/* A closed tab (or a crashed page) is no player any more. */
static void
test_view_gone(void)
{
	Host host;
	Signals signals;
	GsurfView *view;
	g_autoptr(GVariant) stopped = NULL;
	g_autofree gchar *state = NULL;
	guint count;

	if (!host_init(&host, NULL, TRUE))
		return;
	signals_init(&signals);
	view = host_view(&host, "https://music.example/", "Music");

	/* 1. A web process crash. */
	report_frame(view, "t1", "playing", "Song", "[]");
	gsurf_view_emit_web_process_terminated(view);
	drain();
	state = status();
	g_assert_cmpstr(state, ==, "Stopped");

	/* 2. The tab closes. */
	report_frame(view, "t2", "playing", "Song", "[]");
	WAIT_UNTIL(last_changed(&signals, "PlaybackStatus") != NULL);
	count = signals.changed->len;
	gsurf_window_remove_view(host.window, view);
	WAIT_UNTIL(signals.changed->len > count);
	stopped = last_changed(&signals, "PlaybackStatus");
	g_assert_cmpstr(g_variant_get_string(stopped, NULL), ==, "Stopped");

	signals_clear(&signals);
	host_free(&host, TRUE);
}

/* ------------------------------------------------------------------ */
/* 8. No session bus                                                   */
/* ------------------------------------------------------------------ */

static void
test_no_bus(void)
{
	if (g_test_subprocess()) {
		g_autofree gchar *runtime = g_dir_make_tmp("gsurf-mpris-nobus-XXXXXX", NULL);
		Host host;
		GsurfView *view;

		/* No address, no $XDG_RUNTIME_DIR/bus, no X display to autolaunch
		 * one with: GIO finds no session bus. */
		g_unsetenv("DBUS_SESSION_BUS_ADDRESS");
		g_unsetenv("DISPLAY");
		g_setenv("XDG_RUNTIME_DIR", runtime, TRUE);
		if (!host_init(&host, NULL, FALSE))
			return;
		spin(300);
		view = host_view(&host, "https://music.example/", "Music");
		run_command(&host, "media-play-pause");
		g_assert_cmpstr(host.echo->message, ==, "Nothing is playing");
		report_frame(view, "t1", "playing", "Song", "[]");
		run_command(&host, "media-play-pause");
		g_assert_cmpuint(view_of(view)->js->len, ==, 1);
		host_free(&host, FALSE);
		gsurf_test_rmtree(runtime);
		return;
	}
	if (!g_file_test("modules/mpris.so", G_FILE_TEST_EXISTS)) {
		g_autofree gchar *so = module_so_path();

		if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
			g_test_skip("mpris.so is not built");
			return;
		}
	}
	g_test_trap_subprocess(NULL, 20 * G_USEC_PER_SEC, G_TEST_SUBPROCESS_DEFAULT);
	g_test_trap_assert_passed();
	g_test_trap_assert_stderr("*gsurf: mpris: no session bus*MPRIS is off*");
	g_test_trap_assert_stderr_unmatched("*CRITICAL*");
}

int
main(int argc, char *argv[])
{
	g_autoptr(GTestDBus) bus = NULL;
	g_autoptr(GError) error = NULL;
	gint result;

	g_test_init(&argc, &argv, NULL);
	bus_name = g_strdup_printf("org.mpris.MediaPlayer2.gsurf.instance%d", (gint)getpid());

	/* A private session bus for the whole run (never the user's), and
	 * the client's own connection to it. The no-bus case runs in a
	 * subprocess without either. */
	if (!g_test_subprocess()) {
		bus = g_test_dbus_new(G_TEST_DBUS_NONE);
		g_test_dbus_up(bus);
		client = g_dbus_connection_new_for_address_sync(g_test_dbus_get_bus_address(bus),
			G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT |
			G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION, NULL, NULL, &error);
		g_assert_no_error(error);
	}

	g_test_add_func("/gsurf/mpris/bus/name-and-root", test_name_and_root);
	g_test_add_func("/gsurf/mpris/bus/default-identity", test_default_identity);
	g_test_add_func("/gsurf/mpris/bus/raise", test_raise);
	g_test_add_func("/gsurf/mpris/page/script", test_page_script);
	g_test_add_func("/gsurf/mpris/player/metadata", test_metadata);
	g_test_add_func("/gsurf/mpris/player/properties-changed", test_properties_changed);
	g_test_add_func("/gsurf/mpris/player/seeked-and-position", test_seeked_and_position);
	g_test_add_func("/gsurf/mpris/player/methods", test_methods);
	g_test_add_func("/gsurf/mpris/follow/last-playing", test_follow_last_playing);
	g_test_add_func("/gsurf/mpris/follow/active", test_follow_active);
	g_test_add_func("/gsurf/mpris/player/volume", test_volume);
	g_test_add_func("/gsurf/mpris/commands/media", test_commands);
	g_test_add_func("/gsurf/mpris/commands/media-keys", test_media_keys);
	g_test_add_func("/gsurf/mpris/reports/bad", test_bad_reports);
	g_test_add_func("/gsurf/mpris/reports/view-gone", test_view_gone);
	g_test_add_func("/gsurf/mpris/bus/none", test_no_bus);
	result = g_test_run();

	if (client != NULL) {
		g_dbus_connection_close_sync(client, NULL, NULL);
		g_clear_object(&client);
	}
	if (bus != NULL)
		g_test_dbus_down(bus);
	g_free(bus_name);
	return result;
}
