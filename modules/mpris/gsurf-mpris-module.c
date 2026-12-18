/*
 * gsurf-mpris-module.c - MPRIS D-Bus player and media keys
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfScriptInjector. Its options are config->modules.mpris
 * (#GsurfMprisConfig); see docs/mpris.org.
 *
 *   - The page side: a document-start script in every frame
 *     (gsurf-mpris-page.c) reports the frame's media state -- its media
 *     elements and navigator.mediaSession -- to the "gsurf_mpris" script
 *     message handler, and takes commands through
 *     window.__gsurf_mpris_command().
 *   - The bus side: the module owns org.mpris.MediaPlayer2.gsurf.instance<PID>
 *     on the session bus and exports org.mpris.MediaPlayer2 and
 *     org.mpris.MediaPlayer2.Player at /org/mpris/MediaPlayer2 for ONE
 *     tab: the target (`follow`: the active tab, or the tab that last
 *     started playing). Changes are announced with PropertiesChanged.
 *   - Commands: media-play-pause, media-next, media-previous and
 *     media-stop act on the same target; the shipped configs bind the
 *     XF86Audio* keys to them.
 *   - Without a session bus the module stays inert (one message); the
 *     commands still work.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <math.h>
#include <string.h>
#include <unistd.h>

#include "gsurf-mpris-module.h"

#define GSURF_TYPE_MPRIS_MODULE (gsurf_mpris_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfMprisModule, gsurf_mpris_module, GSURF, MPRIS_MODULE, GsurfModule)

/* The MPRIS object, interfaces and well-known values. */
#define MPRIS_PATH          "/org/mpris/MediaPlayer2"
#define MPRIS_ROOT_IFACE    "org.mpris.MediaPlayer2"
#define MPRIS_PLAYER_IFACE  "org.mpris.MediaPlayer2.Player"
#define MPRIS_NAME_PREFIX   "org.mpris.MediaPlayer2.gsurf"
#define MPRIS_NO_TRACK      "/org/mpris/MediaPlayer2/TrackList/NoTrack"
#define MPRIS_TRACK_PREFIX  "/org/gsurf/view/"

/* Bounds on what a page may make the module keep. */
#define MAX_FRAMES_PER_VIEW (32)
#define MAX_KEY_LENGTH      (64)
#define MAX_TEXT_LENGTH     (1024)
#define MAX_ART_LENGTH      (2048)

static const gchar introspection_xml[] =
	"<node>"
	"  <interface name='org.mpris.MediaPlayer2'>"
	"    <method name='Raise'/>"
	"    <method name='Quit'/>"
	"    <property name='CanQuit' type='b' access='read'/>"
	"    <property name='CanRaise' type='b' access='read'/>"
	"    <property name='HasTrackList' type='b' access='read'/>"
	"    <property name='Identity' type='s' access='read'/>"
	"    <property name='DesktopEntry' type='s' access='read'/>"
	"    <property name='SupportedUriSchemes' type='as' access='read'/>"
	"    <property name='SupportedMimeTypes' type='as' access='read'/>"
	"  </interface>"
	"  <interface name='org.mpris.MediaPlayer2.Player'>"
	"    <method name='Next'/>"
	"    <method name='Previous'/>"
	"    <method name='Pause'/>"
	"    <method name='PlayPause'/>"
	"    <method name='Stop'/>"
	"    <method name='Play'/>"
	"    <method name='Seek'>"
	"      <arg direction='in' name='Offset' type='x'/>"
	"    </method>"
	"    <method name='SetPosition'>"
	"      <arg direction='in' name='TrackId' type='o'/>"
	"      <arg direction='in' name='Position' type='x'/>"
	"    </method>"
	"    <method name='OpenUri'>"
	"      <arg direction='in' name='Uri' type='s'/>"
	"    </method>"
	"    <signal name='Seeked'>"
	"      <arg name='Position' type='x'/>"
	"    </signal>"
	"    <property name='PlaybackStatus' type='s' access='read'/>"
	"    <property name='Rate' type='d' access='readwrite'/>"
	"    <property name='Metadata' type='a{sv}' access='read'/>"
	"    <property name='Volume' type='d' access='readwrite'/>"
	"    <property name='Position' type='x' access='read'/>"
	"    <property name='MinimumRate' type='d' access='read'/>"
	"    <property name='MaximumRate' type='d' access='read'/>"
	"    <property name='CanGoNext' type='b' access='read'/>"
	"    <property name='CanGoPrevious' type='b' access='read'/>"
	"    <property name='CanPlay' type='b' access='read'/>"
	"    <property name='CanPause' type='b' access='read'/>"
	"    <property name='CanSeek' type='b' access='read'/>"
	"    <property name='CanControl' type='b' access='read'/>"
	"  </interface>"
	"</node>";

/* The Player properties announced by PropertiesChanged (Position never
 * is: clients extrapolate it from Rate and the Seeked signal). */
static const gchar *const player_props[] = {
	"PlaybackStatus", "Rate", "Metadata", "Volume", "MinimumRate", "MaximumRate",
	"CanGoNext", "CanGoPrevious", "CanPlay", "CanPause", "CanSeek", "CanControl",
	NULL
};

/* One frame's latest report (see the page script). */
typedef struct {
	gchar    *key;
	gboolean  top;
	gboolean  playing;
	gboolean  element;   /* the frame has a media element */
	gchar    *title;
	gchar    *artist;
	gchar    *album;
	gchar    *art;
	gdouble   duration;  /* seconds; < 0: unknown */
	gdouble   position;  /* seconds, at @at */
	gdouble   rate;
	gint64    at;        /* monotonic time of the report */
	gint64    started;   /* monotonic time it last started playing */
	GStrv     actions;   /* mediaSession actions with a handler */
} Frame;

struct _GsurfMprisModule;

/* What the module knows about one view. */
typedef struct {
	struct _GsurfMprisModule *self;
	GsurfView                *view;       /* not owned; weak-referenced */
	GHashTable               *frames;     /* key -> Frame */
	gint64                    played_at;  /* last start of playback; 0: never */
} Page;

struct _GsurfMprisModule
{
	GsurfModule      parent_instance;

	/* Options (configure()). */
	gchar           *identity;
	gboolean         follow_active;

	/* The page script with its configuration, and its message token. */
	gchar           *script;
	gchar           *token;

	/* Views: GsurfView* -> Page*. */
	GHashTable      *pages;

	/* The bus. */
	GCancellable    *cancellable;
	GDBusConnection *connection;
	GDBusNodeInfo   *node_info;
	guint            root_id;
	guint            player_id;
	guint            owner_id;
	gchar           *bus_name;
	gboolean         name_owned;

	/* PropertiesChanged: the values last announced, and the pending flush. */
	GHashTable      *announced;   /* property name -> GVariant */
	guint            flush_id;
	gboolean         pending_seeked;
};

static void gsurf_mpris_injector_init(GsurfScriptInjectorInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfMprisModule, gsurf_mpris_module, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_mpris_injector_init))

static void schedule_flush(GsurfMprisModule *self);

/* ------------------------------------------------------------------ */
/* Frames and pages                                                    */
/* ------------------------------------------------------------------ */

static void
frame_free(gpointer data)
{
	Frame *frame = data;

	g_free(frame->key);
	g_free(frame->title);
	g_free(frame->artist);
	g_free(frame->album);
	g_free(frame->art);
	g_strfreev(frame->actions);
	g_free(frame);
}

static gboolean
frame_has_action(const Frame *frame, const gchar *action)
{
	return frame != NULL && frame->actions != NULL &&
	       g_strv_contains((const gchar *const *)frame->actions, action);
}

/* The view went away: forget it (the weak reference is gone already). */
static void
on_view_finalized(gpointer data, GObject *where_the_object_was)
{
	GsurfMprisModule *self = data;

	g_hash_table_remove(self->pages, where_the_object_was);
	schedule_flush(self);
}

static void
page_free(gpointer data)
{
	Page *page = data;

	g_clear_pointer(&page->frames, g_hash_table_unref);
	g_free(page);
}

/*
 * page_frame:
 * @page: (nullable): a page
 *
 * The frame that speaks for @page: the one that most recently started
 * playing among those playing, else the one that reported last.
 *
 * Returns: (transfer none) (nullable): the frame, or %NULL without media
 */
static Frame *
page_frame(Page *page)
{
	GHashTableIter iter;
	gpointer value;
	Frame *playing = NULL;
	Frame *paused = NULL;

	if (page == NULL)
		return NULL;
	g_hash_table_iter_init(&iter, page->frames);
	while (g_hash_table_iter_next(&iter, NULL, &value)) {
		Frame *frame = value;

		if (frame->playing) {
			if (playing == NULL || frame->started > playing->started)
				playing = frame;
		} else if (paused == NULL || frame->at > paused->at) {
			paused = frame;
		}
	}
	return playing != NULL ? playing : paused;
}

/* ------------------------------------------------------------------ */
/* The target tab                                                      */
/* ------------------------------------------------------------------ */

/* The active tab of the active window, if the host has one. */
static GsurfView *
active_view(void)
{
	return gsurf_module_manager_get_active_view(gsurf_module_manager_get_default());
}

/*
 * target_view:
 * @self: the module
 * @page_out: (out) (optional): the target's #Page, or %NULL when the
 *   module has not seen the view
 *
 * The tab MPRIS and the media-* commands act on. `follow: active`: the
 * active tab. `follow: last-playing`: among the tabs with media, the one
 * that most recently started playing; with none, the active tab.
 *
 * Returns: (transfer none) (nullable): the view
 */
static GsurfView *
target_view(GsurfMprisModule *self, Page **page_out)
{
	GsurfView *view = NULL;
	Page *best = NULL;

	/* 1. The tab that played last (it must still have media). */
	if (!self->follow_active) {
		GHashTableIter iter;
		gpointer value;

		g_hash_table_iter_init(&iter, self->pages);
		while (g_hash_table_iter_next(&iter, NULL, &value)) {
			Page *page = value;

			if (page->played_at == 0 || page_frame(page) == NULL)
				continue;
			if (best == NULL || page->played_at > best->played_at)
				best = page;
		}
		if (best != NULL)
			view = best->view;
	}

	/* 2. Otherwise the active tab. */
	if (view == NULL) {
		view = active_view();
		best = view != NULL ? g_hash_table_lookup(self->pages, view) : NULL;
	}
	if (page_out != NULL)
		*page_out = best;
	return view;
}

/* The target's speaking frame, or NULL when it has no media. */
static Frame *
target_frame(GsurfMprisModule *self, GsurfView **view_out)
{
	Page *page = NULL;
	GsurfView *view = target_view(self, &page);

	if (view_out != NULL)
		*view_out = view;
	return page_frame(page);
}

/* The window holding @view, or NULL. */
static GsurfWindow *
window_of(GsurfView *view)
{
	GsurfApplication *app = gsurf_module_manager_get_application(
		gsurf_module_manager_get_default());
	GPtrArray *windows;
	guint i;

	if (app == NULL || view == NULL)
		return NULL;
	windows = gsurf_application_get_windows(app);
	for (i = 0; windows != NULL && i < windows->len; i++) {
		GsurfWindow *window = g_ptr_array_index(windows, i);

		if (gsurf_window_get_view_index(window, view) >= 0)
			return window;
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* Commands to the page                                                */
/* ------------------------------------------------------------------ */

/*
 * send_command:
 * @view: the target view
 * @frame: the frame to act in
 * @action: play, pause, playpause, stop, next, previous, seek, setpos
 * @arg: seconds for seek (relative) and setpos (absolute), else 0
 *
 * Runs window.__gsurf_mpris_command(key, action, arg) in @view's main
 * frame, which acts itself or hands the command to the frame @frame is.
 * The arguments travel as one JSON array, so nothing the page reported
 * is ever spliced into script text unquoted.
 */
static void
send_command(GsurfView *view, Frame *frame, const gchar *action, gdouble arg)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *args = NULL;
	g_autofree gchar *script = NULL;

	/* 1. [key, action, arg] as JSON. */
	json_builder_begin_array(b);
	json_builder_add_string_value(b, frame->key);
	json_builder_add_string_value(b, action);
	json_builder_add_double_value(b, isfinite(arg) ? arg : 0.0);
	json_builder_end_array(b);
	root = json_builder_get_root(b);
	args = json_to_string(root, FALSE);

	/* 2. The call; a page without the script (it was loaded before the
	 *    module, or JavaScript is off) evaluates to "". */
	script = g_strdup_printf("(function (f, a) { return typeof f === 'function' ? "
		"f(a[0], a[1], a[2]) : ''; })(window.__gsurf_mpris_command, %s)", args);
	gsurf_view_run_javascript_async(view, script, NULL, NULL, NULL);
}

/* ------------------------------------------------------------------ */
/* Property values                                                     */
/* ------------------------------------------------------------------ */

static gchar *
track_id(GsurfView *view)
{
	return g_strdup_printf(MPRIS_TRACK_PREFIX "%" G_GUINT64_FORMAT, gsurf_view_get_id(view));
}

/* Seconds from a page (any double: NaN, 1e308) as MPRIS microseconds:
 * clamped to 0 .. G_MAXINT64, since converting an out-of-range double
 * to gint64 is undefined behaviour. */
static gint64
seconds_to_usec(gdouble seconds)
{
	gdouble usec = seconds * G_USEC_PER_SEC;

	if (isnan(usec) || usec <= 0)
		return 0;
	if (usec >= 9223372036854775807.0)   /* +inf included */
		return G_MAXINT64;
	return (gint64)usec;
}

/* The extrapolated position of @frame in microseconds. */
static gint64
frame_position_us(const Frame *frame)
{
	gdouble seconds;

	if (frame == NULL)
		return 0;
	seconds = frame->position;
	if (frame->playing)
		seconds += (gdouble)(g_get_monotonic_time() - frame->at) / G_USEC_PER_SEC * frame->rate;
	if (frame->duration > 0 && seconds > frame->duration)
		seconds = frame->duration;
	if (seconds < 0)
		seconds = 0;
	return seconds_to_usec(seconds);
}

static GVariant *
build_metadata(GsurfView *view, Frame *frame)
{
	GVariantBuilder b;
	g_autofree gchar *id = NULL;
	const gchar *title;
	const gchar *uri;

	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));

	/* 1. Nothing to play: only the "no track" id. */
	if (view == NULL || frame == NULL) {
		g_variant_builder_add(&b, "{sv}", "mpris:trackid",
			g_variant_new_object_path(MPRIS_NO_TRACK));
		return g_variant_builder_end(&b);
	}

	/* 2. The track: the view, titled by mediaSession, else the page. */
	id = track_id(view);
	g_variant_builder_add(&b, "{sv}", "mpris:trackid", g_variant_new_object_path(id));
	uri = gsurf_view_get_uri(view);
	title = frame->title != NULL && *frame->title != '\0' ? frame->title
		: gsurf_view_get_title(view);
	if (title == NULL || *title == '\0')
		title = uri;
	if (title != NULL && g_utf8_validate(title, -1, NULL))
		g_variant_builder_add(&b, "{sv}", "xesam:title", g_variant_new_string(title));
	if (frame->artist != NULL && *frame->artist != '\0') {
		const gchar *artists[] = { frame->artist, NULL };

		g_variant_builder_add(&b, "{sv}", "xesam:artist", g_variant_new_strv(artists, -1));
	}
	if (frame->album != NULL && *frame->album != '\0')
		g_variant_builder_add(&b, "{sv}", "xesam:album", g_variant_new_string(frame->album));
	if (frame->art != NULL && *frame->art != '\0')
		g_variant_builder_add(&b, "{sv}", "mpris:artUrl", g_variant_new_string(frame->art));
	if (frame->duration > 0)
		g_variant_builder_add(&b, "{sv}", "mpris:length",
			g_variant_new_int64(seconds_to_usec(frame->duration)));
	if (uri != NULL && g_utf8_validate(uri, -1, NULL))
		g_variant_builder_add(&b, "{sv}", "xesam:url", g_variant_new_string(uri));
	return g_variant_builder_end(&b);
}

/*
 * player_property:
 * @self: the module
 * @name: an org.mpris.MediaPlayer2.Player property
 *
 * The property's current value, for the current target.
 *
 * Returns: (transfer floating) (nullable): the value, or %NULL for an
 *   unknown name
 */
static GVariant *
player_property(GsurfMprisModule *self, const gchar *name)
{
	GsurfView *view = NULL;
	Frame *frame = target_frame(self, &view);
	gdouble rate = frame != NULL && frame->rate > 0 ? frame->rate : 1.0;

	if (g_strcmp0(name, "PlaybackStatus") == 0)
		return g_variant_new_string(frame == NULL ? "Stopped"
			: frame->playing ? "Playing" : "Paused");
	if (g_strcmp0(name, "Metadata") == 0)
		return build_metadata(view, frame);
	if (g_strcmp0(name, "Volume") == 0)
		return g_variant_new_double(view != NULL && gsurf_view_get_muted(view) ? 0.0 : 1.0);
	if (g_strcmp0(name, "Position") == 0)
		return g_variant_new_int64(frame_position_us(frame));
	if (g_strcmp0(name, "Rate") == 0)
		return g_variant_new_double(rate);
	if (g_strcmp0(name, "MinimumRate") == 0)
		return g_variant_new_double(MIN(rate, 1.0));
	if (g_strcmp0(name, "MaximumRate") == 0)
		return g_variant_new_double(MAX(rate, 1.0));
	if (g_strcmp0(name, "CanGoNext") == 0)
		return g_variant_new_boolean(frame_has_action(frame, "nexttrack"));
	if (g_strcmp0(name, "CanGoPrevious") == 0)
		return g_variant_new_boolean(frame_has_action(frame, "previoustrack"));
	if (g_strcmp0(name, "CanPlay") == 0 || g_strcmp0(name, "CanPause") == 0)
		return g_variant_new_boolean(frame != NULL);
	if (g_strcmp0(name, "CanSeek") == 0)
		return g_variant_new_boolean(frame_has_action(frame, "seekto") ||
			(frame != NULL && frame->element && frame->duration > 0));
	if (g_strcmp0(name, "CanControl") == 0)
		return g_variant_new_boolean(TRUE);
	return NULL;
}

static GVariant *
root_property(GsurfMprisModule *self, const gchar *name)
{
	if (g_strcmp0(name, "CanQuit") == 0 || g_strcmp0(name, "HasTrackList") == 0)
		return g_variant_new_boolean(FALSE);
	if (g_strcmp0(name, "CanRaise") == 0)
		return g_variant_new_boolean(TRUE);
	if (g_strcmp0(name, "Identity") == 0)
		return g_variant_new_string(self->identity);
	if (g_strcmp0(name, "DesktopEntry") == 0)
		return g_variant_new_string("gsurf");
	if (g_strcmp0(name, "SupportedUriSchemes") == 0 ||
	    g_strcmp0(name, "SupportedMimeTypes") == 0)
		return g_variant_new_strv(NULL, 0);
	return NULL;
}

/* ------------------------------------------------------------------ */
/* PropertiesChanged                                                   */
/* ------------------------------------------------------------------ */

/*
 * flush:
 * @self: the module
 * @announce: emit the signals (%FALSE: only remember the values, as on
 *   registration)
 *
 * Compares every Player property with the value last announced and emits
 * one PropertiesChanged with those that differ, then Seeked when the
 * target's page reported a seek.
 */
static void
flush(GsurfMprisModule *self, gboolean announce)
{
	GVariantBuilder changed;
	gboolean any = FALSE;
	guint i;

	/* 1. The properties that changed since the last announcement. */
	g_variant_builder_init(&changed, G_VARIANT_TYPE("a{sv}"));
	for (i = 0; player_props[i] != NULL; i++) {
		GVariant *value = g_variant_ref_sink(player_property(self, player_props[i]));
		GVariant *old = g_hash_table_lookup(self->announced, player_props[i]);

		if (old == NULL || !g_variant_equal(old, value)) {
			g_variant_builder_add(&changed, "{sv}", player_props[i], value);
			g_hash_table_replace(self->announced, (gpointer)player_props[i],
				g_variant_ref(value));
			any = TRUE;
		}
		g_variant_unref(value);
	}

	/* 2. Announce them, and a seek. */
	if (announce && any && self->connection != NULL)
		g_dbus_connection_emit_signal(self->connection, NULL, MPRIS_PATH,
			"org.freedesktop.DBus.Properties", "PropertiesChanged",
			g_variant_new("(sa{sv}as)", MPRIS_PLAYER_IFACE, &changed, NULL), NULL);
	else
		g_variant_builder_clear(&changed);
	if (announce && self->pending_seeked && self->connection != NULL)
		g_dbus_connection_emit_signal(self->connection, NULL, MPRIS_PATH,
			MPRIS_PLAYER_IFACE, "Seeked",
			g_variant_new("(x)", frame_position_us(target_frame(self, NULL))), NULL);
	self->pending_seeked = FALSE;
}

static gboolean
flush_cb(gpointer data)
{
	GsurfMprisModule *self = data;

	self->flush_id = 0;
	flush(self, TRUE);
	return G_SOURCE_REMOVE;
}

/* Gather changes for one PropertiesChanged at the next idle moment. */
static void
schedule_flush(GsurfMprisModule *self)
{
	if (self->flush_id == 0)
		self->flush_id = g_idle_add(flush_cb, self);
}

/* ------------------------------------------------------------------ */
/* Page reports                                                        */
/* ------------------------------------------------------------------ */

/* A string member, or NULL when absent, not a string, too long or not
 * UTF-8. */
static gchar *
member_text(JsonObject *obj, const gchar *name, gsize max)
{
	JsonNode *node = json_object_get_member(obj, name);
	const gchar *text;

	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node) ||
	    json_node_get_value_type(node) != G_TYPE_STRING)
		return NULL;
	text = json_node_get_string(node);
	if (text == NULL || strlen(text) > max || !g_utf8_validate(text, -1, NULL))
		return NULL;
	return g_strdup(text);
}

/* A finite number member, or @fallback. */
static gdouble
member_number(JsonObject *obj, const gchar *name, gdouble fallback)
{
	JsonNode *node = json_object_get_member(obj, name);
	gdouble value;

	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node))
		return fallback;
	value = json_node_get_double(node);
	return isfinite(value) ? value : fallback;
}

/* The known mediaSession actions in member "actions". */
static GStrv
member_actions(JsonObject *obj)
{
	static const gchar *const known[] = {
		"play", "pause", "stop", "nexttrack", "previoustrack", "seekto",
		"seekforward", "seekbackward", NULL
	};
	JsonNode *node = json_object_get_member(obj, "actions");
	g_autoptr(GStrvBuilder) b = g_strv_builder_new();
	JsonArray *array;
	guint i, n;

	if (node == NULL || !JSON_NODE_HOLDS_ARRAY(node))
		return g_strv_builder_end(b);
	array = json_node_get_array(node);
	n = json_array_get_length(array);
	for (i = 0; i < n; i++) {
		JsonNode *element = json_array_get_element(array, i);
		const gchar *action;

		if (!JSON_NODE_HOLDS_VALUE(element) ||
		    json_node_get_value_type(element) != G_TYPE_STRING)
			continue;
		action = json_node_get_string(element);
		if (g_strv_contains(known, action))
			g_strv_builder_add(b, action);
	}
	return g_strv_builder_end(b);
}

/* Only web addresses become mpris:artUrl (no data: blobs, no files). */
static gchar *
art_url(JsonObject *obj)
{
	g_autofree gchar *art = member_text(obj, "art", MAX_ART_LENGTH);

	if (art == NULL || (!g_str_has_prefix(art, "https://") && !g_str_has_prefix(art, "http://")))
		return NULL;
	return g_steal_pointer(&art);
}

/*
 * on_script_message:
 * @view: the view the report comes from
 * @json: the report (see gsurf-mpris-page.c)
 *
 * Records one frame's report. The page's main world can post here too,
 * so everything is checked and bounded: a key of at most 64 characters,
 * a known state, strings of at most 1 KiB, finite numbers, known
 * actions, at most 32 frames per view.
 */
static void
on_script_message(GsurfView *view, const gchar *name, const gchar *json, gpointer user_data)
{
	GsurfMprisModule *self = user_data;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *key = NULL;
	g_autofree gchar *state = NULL;
	JsonObject *obj;
	Page *page;
	Frame *frame;
	gboolean was_playing;

	(void)name;
	page = g_hash_table_lookup(self->pages, view);
	if (page == NULL || json == NULL || !json_parser_load_from_data(parser, json, -1, NULL) ||
	    !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		return;
	obj = json_node_get_object(json_parser_get_root(parser));

	/* 1. Who and what. */
	key = member_text(obj, "key", MAX_KEY_LENGTH);
	state = member_text(obj, "state", 16);
	if (key == NULL || *key == '\0' || state == NULL)
		return;

	/* 2. A frame without media (any more), or a document going away. */
	if (g_strcmp0(state, "none") == 0 || g_strcmp0(state, "gone") == 0) {
		if (g_hash_table_remove(page->frames, key))
			schedule_flush(self);
		return;
	}
	if (g_strcmp0(state, "playing") != 0 && g_strcmp0(state, "paused") != 0)
		return;

	/* 3. The frame's record, new or updated. */
	frame = g_hash_table_lookup(page->frames, key);
	if (frame == NULL) {
		if (g_hash_table_size(page->frames) >= MAX_FRAMES_PER_VIEW)
			return;
		frame = g_new0(Frame, 1);
		frame->key = g_strdup(key);
		g_hash_table_replace(page->frames, frame->key, frame);
	}
	was_playing = frame->playing;
	frame->playing = g_strcmp0(state, "playing") == 0;
	frame->top = json_object_get_boolean_member_with_default(obj, "top", FALSE);
	frame->element = json_object_get_boolean_member_with_default(obj, "element", FALSE);
	g_free(frame->title);
	frame->title = member_text(obj, "title", MAX_TEXT_LENGTH);
	g_free(frame->artist);
	frame->artist = member_text(obj, "artist", MAX_TEXT_LENGTH);
	g_free(frame->album);
	frame->album = member_text(obj, "album", MAX_TEXT_LENGTH);
	g_free(frame->art);
	frame->art = art_url(obj);
	frame->duration = member_number(obj, "duration", -1.0);
	frame->position = MAX(member_number(obj, "position", 0.0), 0.0);
	frame->rate = member_number(obj, "rate", 1.0);
	if (frame->rate <= 0)
		frame->rate = 1.0;
	g_strfreev(frame->actions);
	frame->actions = member_actions(obj);
	frame->at = g_get_monotonic_time();

	/* 4. Playback that (re)started makes this the tab that played last. */
	if (frame->playing && !was_playing) {
		frame->started = frame->at;
		page->played_at = frame->at;
	}
	if (json_object_get_boolean_member_with_default(obj, "seeked", FALSE) &&
	    view == target_view(self, NULL))
		self->pending_seeked = TRUE;
	schedule_flush(self);
}

/* A crashed web process takes every frame's media with it. */
static void
on_web_process_terminated(GsurfView *view, gpointer user_data)
{
	GsurfMprisModule *self = user_data;
	Page *page = g_hash_table_lookup(self->pages, view);

	if (page != NULL)
		g_hash_table_remove_all(page->frames);
	schedule_flush(self);
}

/* Mute, title or active-tab changes: re-check what clients see. */
static void
on_view_changed(GObject *object, gpointer arg, gpointer user_data)
{
	(void)object;
	(void)arg;
	schedule_flush(user_data);
}

/* ------------------------------------------------------------------ */
/* Windows                                                             */
/* ------------------------------------------------------------------ */

/* Follow @window's active tab (once per window, for the module's life). */
static void
watch_window(GsurfMprisModule *self, GsurfWindow *window)
{
	if (g_signal_handler_find(window, G_SIGNAL_MATCH_FUNC | G_SIGNAL_MATCH_DATA, 0, 0, NULL,
			(gpointer)on_view_changed, self) != 0)
		return;
	g_signal_connect_object(window, "active-view-changed", G_CALLBACK(on_view_changed),
		self, 0);
}

static void
on_window_added(GsurfApplication *app, GsurfWindow *window, gpointer user_data)
{
	(void)app;
	watch_window(user_data, window);
	schedule_flush(user_data);
}

/* Hook the host's application, when there is one, and its windows. */
static void
watch_application(GsurfMprisModule *self)
{
	GsurfApplication *app = gsurf_module_manager_get_application(
		gsurf_module_manager_get_default());
	GPtrArray *windows;
	guint i;

	if (app == NULL)
		return;
	if (g_signal_handler_find(app, G_SIGNAL_MATCH_FUNC | G_SIGNAL_MATCH_DATA, 0, 0, NULL,
			(gpointer)on_window_added, self) == 0)
		g_signal_connect_object(app, "window-added", G_CALLBACK(on_window_added), self, 0);
	windows = gsurf_application_get_windows(app);
	for (i = 0; windows != NULL && i < windows->len; i++)
		watch_window(self, g_ptr_array_index(windows, i));
}

/* ------------------------------------------------------------------ */
/* Actions on the target                                               */
/* ------------------------------------------------------------------ */

typedef enum {
	ACT_OK,         /* sent to the page */
	ACT_NO_MEDIA,   /* the target has nothing to play */
	ACT_UNSUPPORTED /* the page has no handler for it */
} ActResult;

/*
 * act:
 * @self: the module
 * @action: a page command (see send_command())
 * @arg: its argument
 *
 * Sends @action to the target's speaking frame. next and previous need
 * the page's own handler (an element has no next track).
 */
static ActResult
act(GsurfMprisModule *self, const gchar *action, gdouble arg)
{
	GsurfView *view = NULL;
	Frame *frame = target_frame(self, &view);

	if (frame == NULL)
		return ACT_NO_MEDIA;
	if ((g_strcmp0(action, "next") == 0 && !frame_has_action(frame, "nexttrack")) ||
	    (g_strcmp0(action, "previous") == 0 && !frame_has_action(frame, "previoustrack")))
		return ACT_UNSUPPORTED;
	send_command(view, frame, action, arg);
	return ACT_OK;
}

/* Raise: show the target tab in its window and give it the focus. */
static void
raise_target(GsurfMprisModule *self)
{
	GsurfView *view = target_view(self, NULL);
	GsurfWindow *window = window_of(view);

	if (window == NULL)
		window = gsurf_module_manager_get_active_window(gsurf_module_manager_get_default());
	if (window == NULL)
		return;
	if (view != NULL && gsurf_window_get_view_index(window, view) >= 0)
		gsurf_window_set_active_view(window, view);
	gsurf_window_present(window);
	if (view != NULL)
		gsurf_view_focus(view);
}

/* Volume: 0 (or less) mutes the target tab, anything above unmutes it. */
static void
set_volume(GsurfMprisModule *self, gdouble volume)
{
	GsurfView *view = target_view(self, NULL);

	if (view == NULL || !isfinite(volume))
		return;
	gsurf_view_set_muted(view, volume <= 0.0);
	schedule_flush(self);
}

/* ------------------------------------------------------------------ */
/* D-Bus                                                               */
/* ------------------------------------------------------------------ */

static void
handle_method_call(GDBusConnection *connection, const gchar *sender,
                   const gchar *object_path, const gchar *interface_name,
                   const gchar *method_name, GVariant *parameters,
                   GDBusMethodInvocation *invocation, gpointer user_data)
{
	GsurfMprisModule *self = user_data;

	(void)connection;
	(void)sender;
	(void)object_path;

	/* 1. org.mpris.MediaPlayer2. */
	if (g_strcmp0(interface_name, MPRIS_ROOT_IFACE) == 0) {
		if (g_strcmp0(method_name, "Raise") == 0) {
			raise_target(self);
			g_dbus_method_invocation_return_value(invocation, NULL);
		} else {
			g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
				G_DBUS_ERROR_NOT_SUPPORTED, "gsurf does not quit over MPRIS (CanQuit is false)");
		}
		return;
	}

	/* 2. org.mpris.MediaPlayer2.Player: the simple ones. */
	if (g_strcmp0(method_name, "Play") == 0)
		act(self, "play", 0);
	else if (g_strcmp0(method_name, "Pause") == 0)
		act(self, "pause", 0);
	else if (g_strcmp0(method_name, "PlayPause") == 0)
		act(self, "playpause", 0);
	else if (g_strcmp0(method_name, "Stop") == 0)
		act(self, "stop", 0);
	else if (g_strcmp0(method_name, "Next") == 0)
		act(self, "next", 0);
	else if (g_strcmp0(method_name, "Previous") == 0)
		act(self, "previous", 0);
	else if (g_strcmp0(method_name, "Seek") == 0) {
		gint64 offset = 0;

		g_variant_get(parameters, "(x)", &offset);
		act(self, "seek", (gdouble)offset / G_USEC_PER_SEC);
	} else if (g_strcmp0(method_name, "SetPosition") == 0) {
		/* 3. SetPosition: only for the current track, within it. */
		GsurfView *view = NULL;
		Frame *frame = target_frame(self, &view);
		const gchar *track = NULL;
		gint64 position = 0;

		g_variant_get(parameters, "(&ox)", &track, &position);
		if (frame != NULL && position >= 0 &&
		    (frame->duration <= 0 || position <= seconds_to_usec(frame->duration))) {
			g_autofree gchar *id = track_id(view);

			if (g_strcmp0(id, track) == 0)
				act(self, "setpos", (gdouble)position / G_USEC_PER_SEC);
		}
	} else if (g_strcmp0(method_name, "OpenUri") == 0) {
		g_dbus_method_invocation_return_error_literal(invocation, G_DBUS_ERROR,
			G_DBUS_ERROR_NOT_SUPPORTED, "gsurf opens no URIs over MPRIS");
		return;
	}
	g_dbus_method_invocation_return_value(invocation, NULL);
}

static GVariant *
handle_get_property(GDBusConnection *connection, const gchar *sender,
                    const gchar *object_path, const gchar *interface_name,
                    const gchar *property_name, GError **error, gpointer user_data)
{
	GsurfMprisModule *self = user_data;
	GVariant *value;

	(void)connection;
	(void)sender;
	(void)object_path;
	value = g_strcmp0(interface_name, MPRIS_ROOT_IFACE) == 0
		? root_property(self, property_name)
		: player_property(self, property_name);
	if (value == NULL)
		g_set_error(error, G_DBUS_ERROR, G_DBUS_ERROR_UNKNOWN_PROPERTY,
			"no property %s", property_name);
	return value;
}

static gboolean
handle_set_property(GDBusConnection *connection, const gchar *sender,
                    const gchar *object_path, const gchar *interface_name,
                    const gchar *property_name, GVariant *value, GError **error,
                    gpointer user_data)
{
	GsurfMprisModule *self = user_data;

	(void)connection;
	(void)sender;
	(void)object_path;
	(void)interface_name;
	(void)error;
	/* Volume mutes and unmutes; Rate stays the page's (MinimumRate and
	 * MaximumRate say so), as the spec lets a player ignore it. */
	if (g_strcmp0(property_name, "Volume") == 0)
		set_volume(self, g_variant_get_double(value));
	return TRUE;
}

static const GDBusInterfaceVTable vtable = {
	handle_method_call,
	handle_get_property,
	handle_set_property,
	{ 0 }
};

static void
on_name_acquired(GDBusConnection *connection, const gchar *name, gpointer user_data)
{
	GsurfMprisModule *self = user_data;

	(void)connection;
	self->name_owned = TRUE;
	g_debug("gsurf: mpris: owns %s", name);
}

static void
on_name_lost(GDBusConnection *connection, const gchar *name, gpointer user_data)
{
	GsurfMprisModule *self = user_data;

	/* A lost connection, or someone else has the name: say so once. */
	if (self->name_owned || connection == NULL)
		g_message("gsurf: mpris: %s is not ours (%s); MPRIS clients cannot see this "
			"gsurf", name, connection == NULL ? "no bus connection" : "name taken");
	self->name_owned = FALSE;
}

/* Undo everything the bus side set up (deactivate, finalize). */
static void
bus_down(GsurfMprisModule *self)
{
	if (self->cancellable != NULL) {
		g_cancellable_cancel(self->cancellable);
		g_clear_object(&self->cancellable);
	}
	if (self->owner_id != 0) {
		g_bus_unown_name(self->owner_id);
		self->owner_id = 0;
	}
	if (self->connection != NULL) {
		if (self->root_id != 0)
			g_dbus_connection_unregister_object(self->connection, self->root_id);
		if (self->player_id != 0)
			g_dbus_connection_unregister_object(self->connection, self->player_id);
	}
	self->root_id = 0;
	self->player_id = 0;
	self->name_owned = FALSE;
	g_clear_object(&self->connection);
}

/*
 * on_bus_ready:
 * @source: unused
 * @result: the g_bus_get() result
 * @user_data: (transfer full): the module
 *
 * Exports both interfaces and asks for the name; without a bus, says
 * so once and leaves the module inert.
 */
static void
on_bus_ready(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GsurfMprisModule) self = user_data;
	g_autoptr(GError) error = NULL;
	GDBusConnection *connection;

	(void)source;
	connection = g_bus_get_finish(result, &error);

	/* 1. Deactivated meanwhile, or no bus at all. */
	if (connection == NULL) {
		if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			g_message("gsurf: mpris: no session bus (%s); MPRIS is off", error->message);
		return;
	}
	if (self->cancellable == NULL || g_cancellable_is_cancelled(self->cancellable)) {
		g_object_unref(connection);
		return;
	}
	self->connection = connection;

	/* 2. The object, then the name (clients find a complete player). */
	self->root_id = g_dbus_connection_register_object(connection, MPRIS_PATH,
		self->node_info->interfaces[0], &vtable, self, NULL, &error);
	if (self->root_id != 0)
		self->player_id = g_dbus_connection_register_object(connection, MPRIS_PATH,
			self->node_info->interfaces[1], &vtable, self, NULL, &error);
	if (self->root_id == 0 || self->player_id == 0) {
		g_message("gsurf: mpris: cannot export %s (%s); MPRIS is off", MPRIS_PATH,
			error != NULL ? error->message : "unknown error");
		bus_down(self);
		return;
	}
	flush(self, FALSE);
	self->owner_id = g_bus_own_name_on_connection(connection, self->bus_name,
		G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE, on_name_acquired, on_name_lost, self, NULL);
}

/* ------------------------------------------------------------------ */
/* The media-* commands                                                */
/* ------------------------------------------------------------------ */

/* Echo @text in @window, else in the target's or the active window. */
static void
echo(GsurfMprisModule *self, GsurfWindow *window, const gchar *text)
{
	if (window == NULL)
		window = window_of(target_view(self, NULL));
	if (window == NULL)
		window = gsurf_module_manager_get_active_window(gsurf_module_manager_get_default());
	gsurf_prompt_message(window, text);
}

/* One command: the page action it sends, and what to say when the
 * page has no handler for it. */
typedef struct {
	const gchar *name;
	const gchar *description;
	const gchar *action;
	const gchar *unsupported;
} MediaCommand;

static const MediaCommand media_commands[] = {
	{ "media-play-pause", "Play or pause the media tab (MPRIS target)", "playpause", NULL },
	{ "media-next", "Next track in the media tab (the page's own next-track handler)",
	  "next", "No next track on this page" },
	{ "media-previous",
	  "Previous track in the media tab (the page's own previous-track handler)",
	  "previous", "No previous track on this page" },
	{ "media-stop", "Stop the media in the media tab", "stop", NULL },
};

/* What a registered command runs: the module and its row. */
typedef struct {
	GsurfMprisModule   *self;
	const MediaCommand *row;
} CommandData;

/*
 * cmd_media:
 * @window: (nullable): the window the command runs in
 * @user_data: the #CommandData
 *
 * Sends the row's action to the target tab, and says why nothing
 * happened when nothing does ("Nothing is playing", "No next track on
 * this page"). Never fails: a key press has nowhere to show an error.
 */
static gboolean
cmd_media(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
          GError **error)
{
	CommandData *data = user_data;
	ActResult result;

	(void)view;
	(void)args;
	(void)error;
	result = act(data->self, data->row->action, 0);
	if (result == ACT_NO_MEDIA)
		echo(data->self, window, "Nothing is playing");
	else if (result == ACT_UNSUPPORTED)
		echo(data->self, window, data->row->unsupported);
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* Script injection                                                    */
/* ------------------------------------------------------------------ */

/*
 * gsurf_mpris_inject:
 * @injector: the module
 * @view: a view being set up
 * @uri: unused
 *
 * Once per view: track it, register the "gsurf_mpris" handler in the
 * page's main world and add the page script at document start in every
 * frame. A view keeps the script it was made with.
 */
static void
gsurf_mpris_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfMprisModule *self = GSURF_MPRIS_MODULE(injector);
	Page *page;

	(void)uri;
	watch_application(self);
	if (view == NULL || g_hash_table_contains(self->pages, view))
		return;

	/* 1. The view's record, dropped with the view. */
	page = g_new0(Page, 1);
	page->self = self;
	page->view = view;
	page->frames = g_hash_table_new_full(g_str_hash, g_str_equal, NULL, frame_free);
	g_hash_table_replace(self->pages, view, page);
	g_object_weak_ref(G_OBJECT(view), on_view_finalized, self);

	/* 2. Its reports and the changes clients see. */
	gsurf_view_register_script_message(view, GSURF_MPRIS_HANDLER, NULL);
	g_signal_connect_object(view, "script-message::" GSURF_MPRIS_HANDLER,
		G_CALLBACK(on_script_message), self, 0);
	g_signal_connect_object(view, "web-process-terminated",
		G_CALLBACK(on_web_process_terminated), self, 0);
	g_signal_connect_object(view, "notify::muted", G_CALLBACK(on_view_changed), self, 0);
	g_signal_connect_object(view, "title-changed", G_CALLBACK(on_view_changed), self, 0);
	g_signal_connect_object(view, "uri-changed", G_CALLBACK(on_view_changed), self, 0);

	/* 3. The page script, in every frame. */
	gsurf_view_add_user_script(view, self->script, FALSE);
}

static void
gsurf_mpris_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_mpris_inject;
}

/* ------------------------------------------------------------------ */
/* GsurfModule                                                         */
/* ------------------------------------------------------------------ */

static const gchar *
gsurf_mpris_get_name(GsurfModule *module)
{
	(void)module;
	return "mpris";
}

static const gchar *
gsurf_mpris_get_description(GsurfModule *module)
{
	(void)module;
	return "MPRIS player on the session bus and media keys for the playing tab";
}

/**
 * gsurf_mpris_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Reads config->modules.mpris (#GsurfMprisConfig, YAML and C configs
 * alike): an empty identity becomes "gsurf", an unknown follow is
 * reported and "last-playing" used. Without a config the defaults hold.
 *
 * Since: 0.10.0
 */
static void
gsurf_mpris_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfMprisModule *self = GSURF_MPRIS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfMprisConfig *opts = config != NULL ? &config->modules.mpris : NULL;
	const gchar *identity = opts != NULL ? opts->identity : NULL;
	const gchar *follow = opts != NULL ? opts->follow : NULL;

	/* 1. The name clients show. */
	g_free(self->identity);
	self->identity = g_strdup(identity != NULL && *identity != '\0'
		&& g_utf8_validate(identity, -1, NULL) ? identity : GSURF_MPRIS_DEFAULT_IDENTITY);

	/* 2. The tab the player follows. */
	self->follow_active = FALSE;
	if (follow != NULL && *follow != '\0') {
		if (!gsurf_mpris_config_follow_is_valid(follow))
			g_warning("gsurf: mpris: follow \"%s\" is not active or last-playing; "
				"using last-playing", follow);
		else
			self->follow_active = g_strcmp0(follow, GSURF_MPRIS_FOLLOW_ACTIVE) == 0;
	}
	schedule_flush(self);
}

/*
 * gsurf_mpris_activate:
 *
 * Registers the media-* commands and connects to the session bus in the
 * background (on_bus_ready() exports the player and takes the name).
 */
static gboolean
gsurf_mpris_activate(GsurfModule *module)
{
	GsurfMprisModule *self = GSURF_MPRIS_MODULE(module);
	GsurfModuleManager *manager = gsurf_module_manager_get_default();
	guint i;

	/* 1. The commands, on the manager that runs key bindings and M-x. */
	for (i = 0; i < G_N_ELEMENTS(media_commands); i++) {
		CommandData *data = g_new0(CommandData, 1);

		data->self = self;
		data->row = &media_commands[i];
		gsurf_module_manager_register_command(manager, media_commands[i].name,
			media_commands[i].description, GSURF_COMMAND_NONE, cmd_media, data, g_free);
	}
	watch_application(self);

	/* 2. The bus, without blocking start-up. */
	bus_down(self);
	self->cancellable = g_cancellable_new();
	g_bus_get(G_BUS_TYPE_SESSION, self->cancellable, on_bus_ready, g_object_ref(self));
	return TRUE;
}

static void
gsurf_mpris_deactivate(GsurfModule *module)
{
	GsurfMprisModule *self = GSURF_MPRIS_MODULE(module);
	GsurfModuleManager *manager = gsurf_module_manager_get_default();
	guint i;

	for (i = 0; i < G_N_ELEMENTS(media_commands); i++)
		gsurf_module_manager_unregister_command(manager, media_commands[i].name);
	bus_down(self);
	g_clear_handle_id(&self->flush_id, g_source_remove);
}

/* Drop the weak references the module still holds on live views. */
static void
forget_views(GsurfMprisModule *self)
{
	GHashTableIter iter;
	gpointer key;

	g_hash_table_iter_init(&iter, self->pages);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_object_weak_unref(G_OBJECT(key), on_view_finalized, self);
	g_hash_table_remove_all(self->pages);
}

static void
gsurf_mpris_module_finalize(GObject *object)
{
	GsurfMprisModule *self = GSURF_MPRIS_MODULE(object);

	bus_down(self);
	g_clear_handle_id(&self->flush_id, g_source_remove);
	forget_views(self);
	g_clear_pointer(&self->pages, g_hash_table_unref);
	g_clear_pointer(&self->announced, g_hash_table_unref);
	g_clear_pointer(&self->node_info, g_dbus_node_info_unref);
	g_clear_pointer(&self->identity, g_free);
	g_clear_pointer(&self->script, g_free);
	g_clear_pointer(&self->token, g_free);
	g_clear_pointer(&self->bus_name, g_free);
	G_OBJECT_CLASS(gsurf_mpris_module_parent_class)->finalize(object);
}

static void
gsurf_mpris_module_class_init(GsurfMprisModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_mpris_module_finalize;
	module_class->activate = gsurf_mpris_activate;
	module_class->deactivate = gsurf_mpris_deactivate;
	module_class->get_name = gsurf_mpris_get_name;
	module_class->get_description = gsurf_mpris_get_description;
	module_class->configure = gsurf_mpris_configure;
}

static void
gsurf_mpris_module_init(GsurfMprisModule *self)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *uuid = g_uuid_string_random();

	/* 1. State. */
	self->identity = g_strdup(GSURF_MPRIS_DEFAULT_IDENTITY);
	self->pages = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, page_free);
	self->announced = g_hash_table_new_full(g_str_hash, g_str_equal, NULL,
		(GDestroyNotify)g_variant_unref);
	self->bus_name = g_strdup_printf(MPRIS_NAME_PREFIX ".instance%d", (gint)getpid());

	/* 2. The interfaces (the XML is ours: it parses). */
	self->node_info = g_dbus_node_info_new_for_xml(introspection_xml, &error);
	g_assert_no_error(error);

	/* 3. The page script and the token its frames trust each other by. */
	self->token = g_strdup(uuid);
	self->script = g_strdup_printf("%s{\"handler\":\"%s\",\"token\":\"%s\",\"debounce\":%d});",
		gsurf_mpris_page_js, GSURF_MPRIS_HANDLER, self->token, GSURF_MPRIS_DEBOUNCE_MS);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MPRIS_MODULE;
}
