/*
 * gsurf-view.c - Abstract web view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "util/gsurf-kiosk.h"
#include "util/gsurf-runtime-dir.h"
#include "core/gsurf-view.h"
#include "core/gsurf-view-frames.h"
#include "core/gsurf-view-automation.h"
#include "core/gsurf-remote.h"
#include "core/gsurf-prompt.h"
#include "core/gsurf-container-registry.h"
#include "core/gsurf-site-settings.h"
#include "config/gsurf-config.h"
#include "module/gsurf-module-manager.h"

#include <errno.h>
#include <math.h>
#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <pwd.h>
#include <string.h>

typedef struct {
	gboolean   editing;       /* an editable DOM element is focused in the page */
	gchar     *hovered_uri;   /* link URI under the pointer, or NULL */

	guint64    id;            /* process-unique, assigned in constructed() */
	GsurfView *opener;        /* weak pointer (cleared on finalize) */
	guint64    opener_id;     /* survives the opener */
	gchar     *requested;     /* construct: requested container id */
	gchar     *container_id;  /* resolved container, NULL = default */
	gboolean   related;       /* popup sharing the opener's session */
	gchar     *initial_uri;   /* construct: placement hint */
	GsurfView *link_source;   /* borrowed: only while gsurf_view_load_link() runs */
	gboolean   link_request;  /* gsurf_view_request_link_view() is emitting */
	gpointer   session;       /* native session acquired from the registry */
	gboolean   acquired;      /* whether release() is owed */
	gboolean   secret_hold;   /* a secret was typed into this document */
	gboolean   secret_text;   /* ... and it is part of the page's text */
	gboolean   page_fullscreen; /* the page holds an element fullscreen */
	/* Audio (since 0.9.0): the engine's mute flag and whether the page
	 * makes sound, kept in step by the backend (docs/media.org). */
	gboolean   muted;          /* the page's audio is muted */
	gboolean   playing_audio;  /* the page is playing audio */

	/* Whose settings are in force (since 0.11.3): normally the committed
	 * document's, the target's while a load the host asked for runs. */
	gchar     *committed_uri;  /* the document shown, NULL before the first */
	gchar     *settings_uri;   /* gsurf_view_apply_uri_settings()'s last one */

	/* Tab memory (since 0.10.0, docs/tab-memory.org). While discarded
	 * the backend shows a blank page, so the URI, title and history
	 * answers saved at discard time stand in for it; they stay until
	 * the restored page commits (waking). */
	gboolean   discarded;      /* the page is unloaded */
	gboolean   waking;         /* undiscarded, its page not committed yet */
	gchar     *saved_uri;      /* the URI at discard time */
	gchar     *saved_title;    /* the title at discard time */
	gboolean   saved_can_back; /* the history at discard time */
	gboolean   saved_can_forward;
	gdouble    saved_scroll_x; /* the scroll position to bring back */
	gdouble    saved_scroll_y;

	/* A scroll restore armed for the next load (gsurf_view_restore_scroll()). */
	gboolean   scroll_pending;
	gboolean   scroll_started; /* that load has started */
	gdouble    scroll_x;
	gdouble    scroll_y;
} GsurfViewPrivate;

G_DEFINE_ABSTRACT_TYPE_WITH_PRIVATE(GsurfView, gsurf_view, G_TYPE_OBJECT)

enum {
	PROP_0,
	PROP_ID,
	PROP_OPENER,
	PROP_CONTAINER_ID,
	PROP_RELATED,
	PROP_INITIAL_URI,
	PROP_OPENER_ID,
	PROP_EDITING,
	PROP_SECRET_HOLD,
	PROP_PAGE_FULLSCREEN,
	PROP_MUTED,          /* since 0.9.0 */
	PROP_PLAYING_AUDIO,  /* since 0.9.0 */
	PROP_DISCARDED,      /* since 0.10.0 */
	N_PROPS
};

static GParamSpec *props[N_PROPS];

/* id -> GsurfView* (borrowed). Views are main-thread objects, so a plain
 * table suffices; entries are removed in dispose. */
static GHashTable *views_by_id = NULL;
static guint64 next_view_id = 0;

enum {
	SIG_LOAD_CHANGED,
	SIG_URI_CHANGED,
	SIG_TITLE_CHANGED,
	SIG_PROGRESS_CHANGED,
	SIG_WEB_PROCESS_TERMINATED,
	SIG_HOVERED_URI_CHANGED,
	SIG_FAVICON_CHANGED,
	SIG_CREATE_VIEW,
	SIG_SCRIPT_MESSAGE,
	SIG_NETWORK_EVENT,
	SIG_NEW_VIEW_REQUESTED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

/* Assign the id, then place the view in a container and acquire that
 * container's session before the backend subclass (which chains up first
 * in its own constructed()) creates the native web view. */
static void
gsurf_view_constructed(GObject *object)
{
	GsurfView *self = GSURF_VIEW(object);
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(self);
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();

	G_OBJECT_CLASS(gsurf_view_parent_class)->constructed(object);

	priv->id = ++next_view_id;
	if (views_by_id == NULL)
		views_by_id = g_hash_table_new(g_int64_hash, g_int64_equal);
	g_hash_table_insert(views_by_id, &priv->id, self);

	/* A related view without an opener has nothing to relate to. */
	if (priv->opener == NULL)
		priv->related = FALSE;

	priv->container_id = gsurf_container_registry_resolve(registry, priv->opener,
		priv->requested, priv->initial_uri, priv->related);
	priv->session = gsurf_container_registry_acquire(registry, priv->container_id);
	priv->acquired = TRUE;
}

static void
gsurf_view_dispose(GObject *object)
{
	GsurfView *self = GSURF_VIEW(object);
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(self);

	/* Dispose may run more than once; the release must not. The backend
	 * subclass has already dropped its native view (it disposes before
	 * chaining up), so the session can go away now. */
	if (priv->acquired) {
		priv->acquired = FALSE;
		gsurf_container_registry_release(gsurf_container_registry_get_default(),
			priv->container_id);
		priv->session = NULL;
	}
	if (views_by_id != NULL && priv->id != 0)
		g_hash_table_remove(views_by_id, &priv->id);
	if (priv->opener != NULL)
		g_object_remove_weak_pointer(G_OBJECT(priv->opener), (gpointer *)&priv->opener);
	priv->opener = NULL;

	G_OBJECT_CLASS(gsurf_view_parent_class)->dispose(object);
}

static void
gsurf_view_finalize(GObject *object)
{
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(GSURF_VIEW(object));
	g_clear_pointer(&priv->hovered_uri, g_free);
	g_clear_pointer(&priv->requested, g_free);
	g_clear_pointer(&priv->container_id, g_free);
	g_clear_pointer(&priv->initial_uri, g_free);
	g_clear_pointer(&priv->saved_uri, g_free);
	g_clear_pointer(&priv->saved_title, g_free);
	g_clear_pointer(&priv->committed_uri, g_free);
	g_clear_pointer(&priv->settings_uri, g_free);
	G_OBJECT_CLASS(gsurf_view_parent_class)->finalize(object);
}

static void
gsurf_view_set_property(GObject *object, guint prop_id,
                        const GValue *value, GParamSpec *pspec)
{
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(GSURF_VIEW(object));

	switch (prop_id) {
	case PROP_OPENER: {
		GsurfView *opener = g_value_get_object(value);

		/* Weak: the opener may close long before its children. */
		priv->opener = opener;
		if (opener != NULL) {
			GsurfViewPrivate *opener_priv = gsurf_view_get_instance_private(opener);

			priv->opener_id = opener_priv->id;
			g_object_add_weak_pointer(G_OBJECT(opener), (gpointer *)&priv->opener);
		}
		break;
	}
	case PROP_CONTAINER_ID:
		g_free(priv->requested);
		priv->requested = g_value_dup_string(value);
		break;
	case PROP_RELATED:
		priv->related = g_value_get_boolean(value);
		break;
	case PROP_INITIAL_URI:
		g_free(priv->initial_uri);
		priv->initial_uri = g_value_dup_string(value);
		break;
	case PROP_MUTED:
		gsurf_view_set_muted(GSURF_VIEW(object), g_value_get_boolean(value));
		break;
	case PROP_OPENER_ID:
		/* Only a fallback: a live #GsurfView:opener names its own id
		 * (whichever of the two construct properties is set first). */
		if (priv->opener == NULL && g_value_get_uint64(value) != 0)
			priv->opener_id = g_value_get_uint64(value);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
gsurf_view_get_property(GObject *object, guint prop_id,
                        GValue *value, GParamSpec *pspec)
{
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(GSURF_VIEW(object));

	switch (prop_id) {
	case PROP_ID:           g_value_set_uint64(value, priv->id); break;
	case PROP_OPENER:       g_value_set_object(value, priv->opener); break;
	case PROP_CONTAINER_ID: g_value_set_string(value, priv->container_id); break;
	case PROP_RELATED:      g_value_set_boolean(value, priv->related); break;
	case PROP_INITIAL_URI:  g_value_set_string(value, priv->initial_uri); break;
	case PROP_OPENER_ID:    g_value_set_uint64(value, priv->opener_id); break;
	case PROP_EDITING:      g_value_set_boolean(value, priv->editing); break;
	case PROP_SECRET_HOLD:  g_value_set_boolean(value, priv->secret_hold); break;
	case PROP_PAGE_FULLSCREEN: g_value_set_boolean(value, priv->page_fullscreen); break;
	case PROP_MUTED:        g_value_set_boolean(value, priv->muted); break;
	case PROP_PLAYING_AUDIO: g_value_set_boolean(value, priv->playing_audio); break;
	case PROP_DISCARDED:    g_value_set_boolean(value, priv->discarded); break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
gsurf_view_class_init(GsurfViewClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);

	object_class->constructed = gsurf_view_constructed;
	object_class->dispose = gsurf_view_dispose;
	object_class->finalize = gsurf_view_finalize;
	object_class->set_property = gsurf_view_set_property;
	object_class->get_property = gsurf_view_get_property;

	/**
	 * GsurfView:id:
	 *
	 * Process-unique view id, assigned at construction.
	 */
	props[PROP_ID] = g_param_spec_uint64("id", NULL, NULL,
		0, G_MAXUINT64, 0, G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:opener:
	 *
	 * The view this one was opened from (weak), or %NULL.
	 */
	props[PROP_OPENER] = g_param_spec_object("opener", NULL, NULL,
		GSURF_TYPE_VIEW,
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:container-id:
	 *
	 * On construction, the requested container id (or
	 * #GSURF_CONTAINER_TEMPORARY); when read, the container actually
	 * chosen by the registry (%NULL = default).
	 */
	props[PROP_CONTAINER_ID] = g_param_spec_string("container-id", NULL, NULL,
		NULL, G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:related:
	 *
	 * Whether the view is a popup that shares its opener's web process
	 * and session (WebKit's related view). Requires #GsurfView:opener.
	 */
	props[PROP_RELATED] = g_param_spec_boolean("related", NULL, NULL,
		FALSE, G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:initial-uri:
	 *
	 * The first URI the creator intends to load, used only as a hint for
	 * container placement.
	 */
	props[PROP_INITIAL_URI] = g_param_spec_string("initial-uri", NULL, NULL,
		NULL, G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:opener-id:
	 *
	 * The id of the view this one was opened from (0 for none). Kept
	 * after the opener closes. On construction it is a fallback for a
	 * view whose opener is already gone (a tab reopened in another
	 * container keeps its place in the tab tree): a live
	 * #GsurfView:opener always wins.
	 *
	 * Since: 0.4.2
	 */
	props[PROP_OPENER_ID] = g_param_spec_uint64("opener-id", NULL, NULL,
		0, G_MAXUINT64, 0,
		G_PARAM_READWRITE | G_PARAM_CONSTRUCT_ONLY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:editing:
	 *
	 * Whether an editable element (a text field, textarea, select or
	 * contenteditable) has focus in the page, so bare keys type into it
	 * (gsurf_view_get_editing()). Notified only when it changes; the
	 * window's #GsurfWindow:typing and the published input mode
	 * (gsurf_module_manager_get_mode()) follow it.
	 *
	 * Since: 0.5.9
	 */
	props[PROP_EDITING] = g_param_spec_boolean("editing", NULL, NULL,
		FALSE, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:secret-hold:
	 *
	 * Whether a secret (a password, a one-time code) has been typed into
	 * the current document (gsurf_view_set_secret_hold()).  While it is
	 * set, the control socket and the mcp module refuse screenshots and
	 * scripts that could read the page back.  Only a committed main-frame
	 * navigation (a new document) clears it.
	 *
	 * Since: 0.5.13
	 */
	props[PROP_SECRET_HOLD] = g_param_spec_boolean("secret-hold", NULL, NULL,
		FALSE, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:page-fullscreen:
	 *
	 * Whether the page holds an element fullscreen (a video's fullscreen
	 * button, element.requestFullscreen()), as the engine reports it
	 * (gsurf_view_get_page_fullscreen()). This is the page's own state,
	 * not the window's #GsurfWindow fullscreen toggle: Escape and the
	 * toggle-fullscreen action leave it first
	 * (gsurf_view_exit_page_fullscreen()).
	 *
	 * Since: 0.8.5
	 */
	props[PROP_PAGE_FULLSCREEN] = g_param_spec_boolean("page-fullscreen", NULL, NULL,
		FALSE, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:muted:
	 *
	 * Whether the page's audio is muted (gsurf_view_get_muted(),
	 * gsurf_view_set_muted()). Setting it mutes or unmutes the engine's
	 * page; the backend also reports a change the engine makes itself.
	 * Notified only when the value changes.
	 *
	 * Since: 0.9.0
	 */
	props[PROP_MUTED] = g_param_spec_boolean("muted", NULL, NULL,
		FALSE, G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:playing-audio:
	 *
	 * Whether the page is playing audio, as the engine reports it
	 * (gsurf_view_get_playing_audio()): a playing media element or Web
	 * Audio with sound. A muted page that plays still counts. Cleared
	 * when the web process dies. Notified only when the value changes.
	 *
	 * Since: 0.9.0
	 */
	props[PROP_PLAYING_AUDIO] = g_param_spec_boolean("playing-audio", NULL, NULL,
		FALSE, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfView:discarded:
	 *
	 * Whether the view's page is unloaded to save memory
	 * (gsurf_view_discard()); gsurf_view_undiscard() and the navigation
	 * calls bring it back. Notified only when the value changes.
	 *
	 * Since: 0.10.0
	 */
	props[PROP_DISCARDED] = g_param_spec_boolean("discarded", NULL, NULL,
		FALSE, G_PARAM_READABLE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);

	/**
	 * GsurfView::load-changed:
	 * @view: the view
	 * @event: the #GsurfLoadEvent
	 *
	 * Emitted as the load state of @view transitions.
	 */
	signals[SIG_LOAD_CHANGED] = g_signal_new(
		"load-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, GSURF_TYPE_LOAD_EVENT);

	/**
	 * GsurfView::uri-changed:
	 * @view: the view
	 * @uri: the new URI
	 */
	signals[SIG_URI_CHANGED] = g_signal_new(
		"uri-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, G_TYPE_STRING);

	/**
	 * GsurfView::title-changed:
	 * @view: the view
	 * @title: the new title
	 */
	signals[SIG_TITLE_CHANGED] = g_signal_new(
		"title-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, G_TYPE_STRING);

	/**
	 * GsurfView::progress-changed:
	 * @view: the view
	 * @progress: estimated load progress (0.0-1.0)
	 */
	signals[SIG_PROGRESS_CHANGED] = g_signal_new(
		"progress-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, G_TYPE_DOUBLE);

	/**
	 * GsurfView::web-process-terminated:
	 * @view: the view
	 *
	 * Emitted when the web content process crashes or is killed.
	 */
	signals[SIG_WEB_PROCESS_TERMINATED] = g_signal_new(
		"web-process-terminated", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 0);

	/**
	 * GsurfView::hovered-uri-changed:
	 * @view: the view
	 * @uri: the link URI under the pointer, or %NULL
	 */
	signals[SIG_HOVERED_URI_CHANGED] = g_signal_new(
		"hovered-uri-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, G_TYPE_STRING);

	/**
	 * GsurfView::favicon-changed:
	 * @view: the view
	 */
	signals[SIG_FAVICON_CHANGED] = g_signal_new(
		"favicon-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 0);

	/**
	 * GsurfView::create-view:
	 * @view: the view
	 * @uri: the requested URI (may be empty)
	 *
	 * Emitted to host a popup / new-window request. A handler returns a
	 * new #GsurfView to use, or %NULL to block it.
	 *
	 * Returns: (transfer none) (nullable): the new view, or %NULL
	 */
	signals[SIG_CREATE_VIEW] = g_signal_new(
		"create-view", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, g_signal_accumulator_first_wins, NULL, NULL,
		GSURF_TYPE_VIEW, 1, G_TYPE_STRING);

	/**
	 * GsurfView::script-message:
	 * @view: the view
	 * @name: the message handler name (also the signal detail)
	 * @json: (nullable): the posted value serialized as JSON
	 *
	 * Emitted when a page or isolated-world script posts to a handler
	 * registered with gsurf_view_register_script_message(). Connect to
	 * `script-message::<name>` to receive one handler's messages.
	 */
	signals[SIG_SCRIPT_MESSAGE] = g_signal_new(
		"script-message", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST | G_SIGNAL_DETAILED, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);

	/**
	 * GsurfView::network-event:
	 * @view: the view
	 * @event: what happened (also the signal detail): `request`,
	 *   `redirect`, `response`, `failed` or `body`
	 * @json: the event's data, a JSON object
	 *
	 * A request of the page, while gsurf_view_start_network_capture() is
	 * on. The data is as the engine has it, credentials included:
	 * whoever passes it on decides what to hide. Nothing is emitted for a
	 * page under a secret hold (gsurf_view_set_secret_hold()).
	 *
	 * Since: 0.12.0
	 */
	signals[SIG_NETWORK_EVENT] = g_signal_new(
		"network-event", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST | G_SIGNAL_DETAILED, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRING);

	/**
	 * GsurfView::new-view-requested:
	 * @view: the view the request comes from
	 * @uri: the address to open
	 * @background: %TRUE to keep @view the active view, %FALSE to
	 *   activate the new one
	 *
	 * Emitted by gsurf_view_request_new_view() (the page context menu's
	 * "Open Link in New Tab"): the host opens @uri in a new, unrelated
	 * view whose opener is @view, so tab chrome shows it as @view's
	 * child.
	 *
	 * Returns: %TRUE when a handler opened the view
	 *
	 * Since: 0.4.2
	 */
	signals[SIG_NEW_VIEW_REQUESTED] = g_signal_new(
		"new-view-requested", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, g_signal_accumulator_true_handled, NULL, NULL,
		G_TYPE_BOOLEAN, 2, G_TYPE_STRING, G_TYPE_BOOLEAN);
}

static void
gsurf_view_init(GsurfView *self)
{
}

/* --- Navigation --- */

/* Tab memory: brings a discarded view back before a navigation call
 * acts on it (defined with the rest of the tab memory code below). */
static gboolean view_wake(GsurfView *self, gboolean load);

/* TRUE if S begins with a real URI scheme ("http:", "about:", "file:", …).
 * Rejects host:port forms ("duckduckgo.com:8080", "localhost:8080") so they
 * are treated as bare addresses: a scheme has no '.' in it and is not followed
 * by a digit (which would be a port). "error: foo bar" is text to search for:
 * no address starts with a blank after its scheme, except the JavaScript of
 * a javascript: URI. */
static gboolean
gsurf_uri_has_scheme(const gchar *s)
{
	const gchar *p = s;

	if (!g_ascii_isalpha((guchar)*p))
		return FALSE;
	while (*p != '\0'
	       && (g_ascii_isalnum((guchar)*p) || *p == '+' || *p == '-'
	           || *p == '.'))
		p++;
	if (*p != ':')
		return FALSE;                    /* no ':' -> no scheme */
	if (memchr(s, '.', (gsize)(p - s)) != NULL)
		return FALSE;                    /* "host.tld:port" */
	if (g_ascii_isdigit((guchar)p[1]))
		return FALSE;                    /* "host:port" */
	if (g_ascii_isspace((guchar)p[1]) && g_ascii_strncasecmp(s, "javascript:", 11) != 0)
		return FALSE;                    /* "error: foo bar" */
	return TRUE;
}

/* Authority is the text before the first path, query, or fragment marker.
 * A dot there is a domain or IPv4 address. "localhost" is special so it does
 * not need a dot. Dots later in the path ("docs/readme.org") are not a host. */
static gboolean
gsurf_uri_authority_is_host(const gchar *s)
{
	const gchar *end;
	gsize len;

	end = s;
	while (*end != '\0' && *end != '/' && *end != '?' && *end != '#')
		end++;
	len = (gsize)(end - s);
	if (len == 0)
		return FALSE;
	/* An IPv6 literal: "[::1]", "[::1]:8080" (it has no dot) */
	if (s[0] == '[' && memchr(s, ']', len) != NULL)
		return TRUE;
	if (memchr(s, '.', len) != NULL)
		return TRUE;
	if (len >= 9 && strncmp(s, "localhost", 9) == 0
	    && (len == 9 || s[9] == ':'))
		return TRUE;
	return FALSE;
}

/* TRUE if S (already known to be scheme-less) looks like a host we should
 * load over https rather than a free-text search term. */
static gboolean
gsurf_uri_looks_like_host(const gchar *s)
{
	if (*s == '\0')
		return FALSE;
	if (strchr(s, ' ') != NULL || strchr(s, '\t') != NULL)
		return FALSE;                    /* a search phrase */
	return gsurf_uri_authority_is_host(s);
}

/* TRUE when a file URI names this machine. A foreign host is left intact so
 * it is not silently remapped onto a local path. */
static gboolean
gsurf_uri_file_host_is_local(const gchar *host)
{
	if (host == NULL || *host == '\0')
		return TRUE;
	return g_ascii_strcasecmp(host, "localhost") == 0;
}

/* Canonical file URI. Local forms gain a decoded, dot-segment-free path and
 * percent-encoding, while query and fragment survive as they are written
 * (GFile drops both; decoded, "?u=a%26b" would become another query).
 * Userinfo, a port, or a non-local host is only encoding-normalized. */
static gchar *
gsurf_uri_canonicalize_file(const gchar *input)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GUri) parsed = NULL;
	g_autoptr(GFile) file = NULL;
	g_autoptr(GUri) built = NULL;
	g_autofree gchar *local = NULL;
	const GUriFlags flags = G_URI_FLAGS_ENCODED_QUERY | G_URI_FLAGS_ENCODED_FRAGMENT;
	const gchar *host;
	const gchar *path;
	gint port;

	parsed = g_uri_parse(input, flags, &error);
	if (parsed == NULL || g_uri_get_scheme(parsed) == NULL
	    || g_ascii_strcasecmp(g_uri_get_scheme(parsed), "file") != 0)
		return g_strdup(input);

	host = g_uri_get_host(parsed);
	port = g_uri_get_port(parsed);
	path = g_uri_get_path(parsed);
	if (g_uri_get_userinfo(parsed) != NULL || port >= 0
	    || !gsurf_uri_file_host_is_local(host)
	    || path == NULL || !g_path_is_absolute(path))
		return g_uri_to_string(parsed);

	file = g_file_new_for_path(path);
	local = g_file_get_path(file);
	if (local == NULL)
		return g_uri_to_string(parsed);

	/* An empty host is what produces the three-slash form, file:///path. */
	built = g_uri_build(flags, "file", NULL, "", -1, local,
		g_uri_get_query(parsed), g_uri_get_fragment(parsed));
	return g_uri_to_string(built);
}

/* Expand a leading ~, ~/path, or ~user/path. Unknown users return NULL so
 * the caller can keep the text as a search or address. */
static gchar *
gsurf_uri_expand_tilde(const gchar *path)
{
	const gchar *slash;
	const gchar *rest;
	g_autofree gchar *user = NULL;
	struct passwd pwd;
	struct passwd *result;
	gchar *buf;
	gchar *full;
	gsize bufsize;
	gint rc;

	if (path[0] != '~')
		return NULL;
	if (g_get_home_dir() == NULL)
		return NULL;
	if (path[1] == '\0')
		return g_strdup(g_get_home_dir());
	if (path[1] == '/')
		return g_build_filename(g_get_home_dir(), path + 2, NULL);

	slash = strchr(path + 1, '/');
	if (slash == NULL) {
		user = g_strdup(path + 1);
		rest = NULL;
	} else {
		user = g_strndup(path + 1, (gsize)(slash - (path + 1)));
		rest = slash + 1;
	}
	if (user[0] == '\0')
		return NULL;

	bufsize = 16384;
	buf = g_malloc(bufsize);
	result = NULL;
	rc = getpwnam_r(user, &pwd, buf, bufsize, &result);
	while (rc == ERANGE && bufsize < (1u << 20)) {
		bufsize *= 2;
		buf = g_realloc(buf, bufsize);
		rc = getpwnam_r(user, &pwd, buf, bufsize, &result);
	}
	if (rc != 0 || result == NULL || pwd.pw_dir == NULL) {
		g_free(buf);
		return NULL;
	}
	if (rest == NULL || rest[0] == '\0')
		full = g_strdup(pwd.pw_dir);
	else
		full = g_build_filename(pwd.pw_dir, rest, NULL);
	g_free(buf);
	return full;
}

/* Turn an absolute or relative filesystem location into a file URI. A
 * relative path is resolved against the launch directory (the gsurf
 * binary itself works in its runtime directory). */
static gchar *
gsurf_uri_from_local_path(const gchar *path)
{
	g_autoptr(GFile) file = NULL;
	g_autofree gchar *launch = gsurf_get_launch_dir();

	file = g_file_new_for_commandline_arg_and_cwd(path, launch);
	return g_file_get_uri(file);
}

/* Scheme-less text that should be opened as a file rather than https or a
 * search. An existing relative file wins even when its name contains a dot,
 * so "gsurf index.html" opens that file. A missing relative path needs a
 * slash, or an explicit ./ or ../, and must not look like a host. Whitespace
 * keeps a missing relative path as a search phrase. */
static gboolean
gsurf_uri_is_filesystem_path(const gchar *s)
{
	if (g_path_is_absolute(s))
		return TRUE;
	if (g_strcmp0(s, ".") == 0 || g_strcmp0(s, "..") == 0)
		return TRUE;
	if (g_str_has_prefix(s, "./") || g_str_has_prefix(s, "../"))
		return TRUE;
	/* An existing file. A bare word (no '.' or '/') counts only as a
	 * regular file ("Makefile"): every caller, the address bar too, comes
	 * through here, and typing "Documents" or "news" from a launch
	 * directory that holds such a directory is a search, not a listing
	 * of it. */
	{
		g_autofree gchar *resolved = gsurf_resolve_path(s);
		gboolean bare = strchr(s, '.') == NULL && strchr(s, '/') == NULL;

		if (g_file_test(resolved, bare ? G_FILE_TEST_IS_REGULAR : G_FILE_TEST_EXISTS))
			return TRUE;
	}
	if (strchr(s, '/') != NULL && strchr(s, ' ') == NULL && strchr(s, '\t') == NULL
	    && !gsurf_uri_authority_is_host(s))
		return TRUE;
	return FALSE;
}

gchar *
gsurf_view_normalize_uri(const gchar *input)
{
	g_autofree gchar *trimmed = NULL;
	g_autofree gchar *expanded = NULL;

	if (input == NULL)
		return NULL;

	trimmed = g_strstrip(g_strdup(input));
	if (trimmed[0] == '\0')
		return g_steal_pointer(&trimmed);

	/* file: is rewritten into a canonical file URI. Every other scheme
	 * (https, about, data, mailto, gopher, gemini, view-source, …) is
	 * preserved, including its original spelling. */
	if (gsurf_uri_has_scheme(trimmed)) {
		if (g_ascii_strncasecmp(trimmed, "file:", 5) == 0)
			return gsurf_uri_canonicalize_file(trimmed);
		return g_steal_pointer(&trimmed);
	}

	if (trimmed[0] == '~') {
		expanded = gsurf_uri_expand_tilde(trimmed);
		if (expanded != NULL)
			return gsurf_uri_from_local_path(expanded);
	} else if (gsurf_uri_is_filesystem_path(trimmed)) {
		return gsurf_uri_from_local_path(trimmed);
	}

	if (!gsurf_uri_looks_like_host(trimmed))
		return g_steal_pointer(&trimmed);

	return g_strconcat("https://", trimmed, NULL);
}

void
gsurf_view_load_uri(GsurfView *self, const gchar *uri)
{
	g_autoptr(GError) held = NULL;
	GsurfViewClass *klass;
	gchar *normalized;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(uri != NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->load_uri == NULL)
		return;
	if (!gsurf_remote_check_uri(self, uri, &held)) {
		g_message("gsurf: %s", held->message);
		return;
	}

	/* A discarded tab gets its history back first, so Back returns to
	 * the page it showed. */
	view_wake(self, FALSE);

	/* Supply a missing scheme, and turn filesystem paths into file URIs. */
	normalized = gsurf_view_normalize_uri(uri);
	klass->load_uri(self, normalized);
	g_free(normalized);
}

void
gsurf_view_load_link(GsurfView *self, GsurfView *source, const gchar *uri)
{
	GsurfViewPrivate *priv;
	GsurfView *before;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(GSURF_IS_VIEW(source));
	g_return_if_fail(uri != NULL);

	priv = gsurf_view_get_instance_private(self);
	g_object_ref(self);
	g_object_ref(source);
	before = priv->link_source;
	priv->link_source = source;
	gsurf_view_load_uri(self, uri);
	priv->link_source = before;
	g_object_unref(source);
	g_object_unref(self);
}

gboolean
gsurf_view_may_open_link(GsurfView *source, const gchar *uri)
{
	static const gchar *const web[] = {
		"http", "https", "ftp", "gopher", "gemini", "data", "blob",
		"mailto", "magnet", "tel", NULL
	};
	const gchar *page;
	const gchar *scheme;
	guint i;

	g_return_val_if_fail(GSURF_IS_VIEW(source), FALSE);

	scheme = uri != NULL ? g_uri_peek_scheme(uri) : NULL;
	if (scheme == NULL)
		return FALSE;
	/* 1. A local page is the user's own. */
	page = gsurf_view_get_uri(source);
	if (page != NULL && g_ascii_strncasecmp(page, "file:", 5) == 0)
		return TRUE;
	/* 2. The rest: what is known to be harmless, not all but file:. The
	 *    engine and the host have local schemes of their own. */
	for (i = 0; web[i] != NULL; i++)
		if (g_ascii_strcasecmp(scheme, web[i]) == 0)
			return TRUE;
	return g_ascii_strcasecmp(uri, "about:blank") == 0;
}

GsurfView *
gsurf_view_get_link_source(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	priv = gsurf_view_get_instance_private(self);
	if (priv->link_source != NULL)
		return priv->link_source;
	/* The host answers a request for a link with a plain load in the view
	 * it made for it. */
	if (priv->opener != NULL) {
		GsurfViewPrivate *opener = gsurf_view_get_instance_private(priv->opener);

		if (opener->link_request)
			return priv->opener;
	}
	return NULL;
}

void
gsurf_view_load_html(GsurfView *self, const gchar *html, const gchar *base_uri)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(html != NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	view_wake(self, FALSE);
	if (klass->load_html != NULL)
		klass->load_html(self, html, base_uri);
}

void
gsurf_view_reload(GsurfView *self, gboolean bypass_cache)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	/* Reloading a discarded tab is restoring it: one load, not two. */
	if (view_wake(self, TRUE))
		return;
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->reload != NULL)
		klass->reload(self, bypass_cache);
}

void
gsurf_view_stop_loading(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	/* A discarded tab loads nothing (its blank page is its own business). */
	if (gsurf_view_get_discarded(self))
		return;
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->stop_loading != NULL)
		klass->stop_loading(self);
}

void
gsurf_view_go_back(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	view_wake(self, FALSE);
	if (klass->go_back != NULL)
		klass->go_back(self);
}

void
gsurf_view_go_forward(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	view_wake(self, FALSE);
	if (klass->go_forward != NULL)
		klass->go_forward(self);
}

gboolean
gsurf_view_can_go_back(GsurfView *self)
{
	GsurfViewPrivate *priv;
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	/* Discarded: the history as it was (the blank page is not in it). */
	priv = gsurf_view_get_instance_private(self);
	if (priv->discarded)
		return priv->saved_can_back;
	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->can_go_back != NULL ? klass->can_go_back(self) : FALSE;
}

gboolean
gsurf_view_can_go_forward(GsurfView *self)
{
	GsurfViewPrivate *priv;
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	if (priv->discarded)
		return priv->saved_can_forward;
	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->can_go_forward != NULL ? klass->can_go_forward(self) : FALSE;
}

/* --- State --- */

const gchar *
gsurf_view_get_uri(GsurfView *self)
{
	GsurfViewPrivate *priv;
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	/* Discarded (or waking up): the page it showed, not the blank one. */
	priv = gsurf_view_get_instance_private(self);
	if ((priv->discarded || priv->waking) && priv->saved_uri != NULL)
		return priv->saved_uri;
	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->get_uri != NULL ? klass->get_uri(self) : NULL;
}

const gchar *
gsurf_view_get_committed_uri(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	priv = gsurf_view_get_instance_private(self);
	return priv->committed_uri;
}

const gchar *
gsurf_view_get_title(GsurfView *self)
{
	GsurfViewPrivate *priv;
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	priv = gsurf_view_get_instance_private(self);
	if (priv->discarded || priv->waking)
		return priv->saved_title;
	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->get_title != NULL ? klass->get_title(self) : NULL;
}

gdouble
gsurf_view_get_estimated_load_progress(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), 0.0);

	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->get_estimated_load_progress != NULL
		? klass->get_estimated_load_progress(self) : 0.0;
}

/* --- Zoom --- */

void
gsurf_view_set_zoom_level(GsurfView *self, gdouble level)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->set_zoom_level != NULL)
		klass->set_zoom_level(self, level);
}

gdouble
gsurf_view_get_zoom_level(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), 1.0);

	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->get_zoom_level != NULL ? klass->get_zoom_level(self) : 1.0;
}

/* --- Settings --- */

const gchar *
gsurf_view_get_container_user_agent(GsurfView *self)
{
	GsurfContainer *container;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	container = gsurf_container_registry_lookup(gsurf_container_registry_get_default(),
		gsurf_view_get_container_id(self));
	return container != NULL ? gsurf_container_get_user_agent(container) : NULL;
}

/* NULL and "" both mean "the engine's default user agent". */
static gboolean
same_user_agent(const gchar *a, const gchar *b)
{
	return g_strcmp0((a != NULL && *a != '\0') ? a : NULL,
	                 (b != NULL && *b != '\0') ? b : NULL) == 0;
}

void
gsurf_view_apply_settings(GsurfView *self, GsurfSettings *settings)
{
	GsurfViewClass *klass;
	g_autoptr(GsurfSettings) own = NULL;
	const gchar *container_ua;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(GSURF_IS_SETTINGS(settings));

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->apply_settings == NULL)
		return;

	/* A container's user agent replaces the GLOBAL one: when @settings
	 * still carries the configured user agent (every caller that applies
	 * the config as is, and navigations no per-site rule matched), the
	 * view sends its container's instead.  A per-site rule's user agent
	 * (the useragent module) differs from the global one and is kept. */
	container_ua = gsurf_view_get_container_user_agent(self);
	if (container_ua != NULL) {
		GsurfConfig *cfg = gsurf_config_get_default();
		const gchar *global_ua = (cfg != NULL && cfg->settings != NULL)
			? cfg->settings->user_agent : NULL;

		if (same_user_agent(settings->user_agent, global_ua) &&
		    !same_user_agent(settings->user_agent, container_ua)) {
			own = gsurf_settings_copy(settings);
			gsurf_settings_set_user_agent(own, container_ua);
			settings = own;
		}
	}
	klass->apply_settings(self, settings);
}

GsurfSettings *
gsurf_view_compose_settings(GsurfView *self, const gchar *uri)
{
	GsurfConfig *cfg = gsurf_config_get_default();
	GsurfSiteSettings *sites = gsurf_site_settings_get_default();
	GsurfSettings *s;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	if (cfg == NULL || cfg->settings == NULL)
		return NULL;
	s = gsurf_settings_copy(cfg->settings);
	gsurf_module_manager_dispatch_apply_settings(gsurf_module_manager_get_default(), self, s,
		uri);
	/* Per-site settings win over the modules' rules (since 0.11.0). */
	if (sites != NULL)
		gsurf_site_settings_apply_settings(sites, s, uri);
	return s;
}

void
gsurf_view_apply_uri_settings(GsurfView *self, const gchar *uri)
{
	GsurfViewPrivate *priv;
	g_autoptr(GsurfSettings) s = NULL;
	g_autofree gchar *target = g_strdup(uri);   /* @uri may be settings_uri */

	g_return_if_fail(GSURF_IS_VIEW(self));

	s = gsurf_view_compose_settings(self, target);
	if (s == NULL)
		return;
	gsurf_view_apply_settings(self, s);
	priv = gsurf_view_get_instance_private(self);
	g_free(priv->settings_uri);
	priv->settings_uri = g_steal_pointer(&target);
}

void
gsurf_view_reapply_settings(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	/* A view that has not loaded anything yet (a restored tab waiting to
	 * be shown) answers with the page it will load. */
	priv = gsurf_view_get_instance_private(self);
	gsurf_view_apply_uri_settings(self,
		priv->settings_uri != NULL ? priv->settings_uri : gsurf_view_get_uri(self));
}

/* --- Scripting / capture --- */

void
gsurf_view_run_javascript_async(GsurfView *self, const gchar *script,
                                GCancellable *cancellable,
                                GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(script != NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->run_javascript_async != NULL)
		klass->run_javascript_async(self, script, cancellable, callback, user_data);
}

gchar *
gsurf_view_run_javascript_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->run_javascript_finish != NULL)
		return klass->run_javascript_finish(self, result, error);

	g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
		"JavaScript evaluation not supported by this backend");
	return NULL;
}

void
gsurf_view_get_snapshot_async(GsurfView *self, GCancellable *cancellable,
                              GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->get_snapshot_async != NULL)
		klass->get_snapshot_async(self, cancellable, callback, user_data);
}

GBytes *
gsurf_view_get_snapshot_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->get_snapshot_finish != NULL)
		return klass->get_snapshot_finish(self, result, error);

	g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
		"Snapshots not supported by this backend");
	return NULL;
}

/* --- Input --- */

/*
 * Key names, the DOM's (KeyboardEvent.key) and the X ones, to keysyms.
 * The DOM name is what an agent reading a page will reach for; the X
 * name is what somebody who knows GTK will.
 */
static const struct {
	const gchar *name;
	guint        keyval;
	const gchar *dom;   /* KeyboardEvent.key, for the JavaScript fallback */
} key_names[] = {
	{ "enter",      0xff0d, "Enter" },
	{ "return",     0xff0d, "Enter" },
	{ "tab",        0xff09, "Tab" },
	{ "escape",     0xff1b, "Escape" },
	{ "esc",        0xff1b, "Escape" },
	{ "backspace",  0xff08, "Backspace" },
	{ "delete",     0xffff, "Delete" },
	{ "space",      0x0020, " " },
	{ "arrowleft",  0xff51, "ArrowLeft" },
	{ "left",       0xff51, "ArrowLeft" },
	{ "arrowup",    0xff52, "ArrowUp" },
	{ "up",         0xff52, "ArrowUp" },
	{ "arrowright", 0xff53, "ArrowRight" },
	{ "right",      0xff53, "ArrowRight" },
	{ "arrowdown",  0xff54, "ArrowDown" },
	{ "down",       0xff54, "ArrowDown" },
	{ "home",       0xff50, "Home" },
	{ "end",        0xff57, "End" },
	{ "pageup",     0xff55, "PageUp" },
	{ "page_up",    0xff55, "PageUp" },
	{ "pagedown",   0xff56, "PageDown" },
	{ "page_down",  0xff56, "PageDown" }
};

/* The keysym for one Unicode character: Latin-1 maps to itself. */
static guint
keyval_for_unichar(gunichar c)
{
	if (c == '\n' || c == '\r')
		return 0xff0d;
	if (c == '\t')
		return 0xff09;
	if ((c >= 0x20 && c <= 0x7e) || (c >= 0xa0 && c <= 0xff))
		return c;
	return 0x01000000 | c;
}

guint
gsurf_view_keyval_from_name(const gchar *name)
{
	gsize i;

	if (name == NULL || *name == '\0')
		return 0;

	for (i = 0; i < G_N_ELEMENTS(key_names); i++)
		if (g_ascii_strcasecmp(name, key_names[i].name) == 0)
			return key_names[i].keyval;

	/* exactly one character is that character's key */
	if (g_utf8_validate(name, -1, NULL) && g_utf8_strlen(name, -1) == 1)
		return keyval_for_unichar(g_utf8_get_char(name));

	return 0;
}

/* The DOM's name for a keysym, for the JavaScript fallback. */
static gchar *
dom_key_for_keyval(guint keyval)
{
	gsize i;
	gunichar c;

	for (i = 0; i < G_N_ELEMENTS(key_names); i++)
		if (key_names[i].keyval == keyval)
			return g_strdup(key_names[i].dom);

	c = (keyval & 0xff000000) == 0x01000000 ? (gunichar)(keyval & 0x00ffffff)
	                                         : (gunichar)keyval;
	return g_ucs4_to_utf8(&c, 1, NULL, NULL, NULL);
}

/* A JavaScript string literal for @text (JSON's quoting is JavaScript's). */
static gchar *
js_literal(const gchar *text)
{
	g_autoptr(JsonNode) node = json_node_new(JSON_NODE_VALUE);

	json_node_set_string(node, text != NULL ? text : "");
	return json_to_string(node, FALSE);
}

gchar *
gsurf_view_locate_script(const gchar *selector)
{
	g_autofree gchar *sel = js_literal(selector);

	return g_strdup_printf(
		"(function(){var e=document.querySelector(%s);if(!e)return null;"
		"if(e.scrollIntoView)e.scrollIntoView({block:'center',inline:'center'});"
		"if(e.focus)e.focus({preventScroll:true});"
		"var r=e.getBoundingClientRect();"
		"return [Math.round(r.left+r.width/2),Math.round(r.top+r.height/2)];})()",
		sel);
}

/* Whether @node is a JSON number (an int or a double, not null). */
static gboolean
json_is_number(JsonNode *node)
{
	GType type;

	if (node == NULL || !JSON_NODE_HOLDS_VALUE(node))
		return FALSE;
	type = json_node_get_value_type(node);
	return type == G_TYPE_INT64 || type == G_TYPE_DOUBLE;
}

GsurfViewLocated
gsurf_view_parse_located(const gchar *json, gdouble *x, gdouble *y)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonNode *root;
	JsonArray *xy;

	g_return_val_if_fail(x != NULL && y != NULL, GSURF_VIEW_LOCATED_NOTHING);

	/* null, or anything but a pair: nothing matched. */
	if (json == NULL || !json_parser_load_from_data(parser, json, -1, NULL) ||
	    (root = json_parser_get_root(parser)) == NULL || !JSON_NODE_HOLDS_ARRAY(root) ||
	    json_array_get_length(xy = json_node_get_array(root)) != 2)
		return GSURF_VIEW_LOCATED_NOTHING;

	/* A pair of non-numbers: matched, but NaN/Infinity became null. */
	if (!json_is_number(json_array_get_element(xy, 0)) ||
	    !json_is_number(json_array_get_element(xy, 1)))
		return GSURF_VIEW_LOCATED_NO_POSITION;
	*x = json_array_get_double_element(xy, 0);
	*y = json_array_get_double_element(xy, 1);
	return GSURF_VIEW_LOCATED_POINT;
}

/*
 * The JavaScript fallback: DOM events dispatched from the page itself,
 * for a backend with no native input.  Not trusted (isTrusted is false),
 * which a page can check; said in the docs rather than hidden.
 */
static gchar *
fallback_script(GsurfViewInput kind, gdouble x, gdouble y, guint code,
                guint modifiers, const gchar *text)
{
	g_autofree gchar *mods = g_strdup_printf(
		"{shiftKey:%s,ctrlKey:%s,altKey:%s,metaKey:%s}",
		(modifiers & GSURF_MOD_SHIFT) ? "true" : "false",
		(modifiers & GSURF_MOD_CTRL) ? "true" : "false",
		(modifiers & GSURF_MOD_ALT) ? "true" : "false",
		(modifiers & GSURF_MOD_SUPER) ? "true" : "false");

	switch (kind) {
	case GSURF_VIEW_INPUT_CLICK:
		return g_strdup_printf(
			"(function(x,y,b,m){var e=document.elementFromPoint(x,y);if(!e)return false;"
			"var o=Object.assign({bubbles:true,cancelable:true,view:window,clientX:x,"
			"clientY:y,button:b},m);"
			"e.dispatchEvent(new MouseEvent('mousedown',o));if(e.focus)e.focus();"
			"e.dispatchEvent(new MouseEvent('mouseup',o));"
			"if(b===0)e.click();return true;})(%d,%d,%u,%s)",
			(gint)x, (gint)y, code > 0 ? code - 1 : 0, mods);
	case GSURF_VIEW_INPUT_KEY: {
		g_autofree gchar *dom = dom_key_for_keyval(code);
		g_autofree gchar *key = js_literal(dom);

		return g_strdup_printf(
			"(function(k,m){var e=document.activeElement||document.body;"
			"var o=Object.assign({key:k,bubbles:true,cancelable:true},m);"
			"var go=e.dispatchEvent(new KeyboardEvent('keydown',o));"
			"if(go){if(k==='Enter'&&e.form&&e.tagName!=='TEXTAREA'){"
			"if(e.form.requestSubmit)e.form.requestSubmit();else e.form.submit();}"
			"else if(k==='Backspace')document.execCommand('delete');"
			"else if(k.length===1)document.execCommand('insertText',false,k);}"
			"e.dispatchEvent(new KeyboardEvent('keyup',o));return true;})(%s,%s)",
			key, mods);
	}
	case GSURF_VIEW_INPUT_TEXT: {
		g_autofree gchar *literal = js_literal(text);

		return g_strdup_printf(
			"(function(t){var e=document.activeElement;if(!e)return false;"
			"if(document.execCommand('insertText',false,t))return true;"
			"if('value' in e){e.value+=t;"
			"e.dispatchEvent(new Event('input',{bubbles:true}));return true;}"
			"return false;})(%s)", literal);
	}
	}

	return NULL;
}

static gboolean
send_input(GsurfView *self, GsurfViewInput kind, gdouble x, gdouble y, guint code,
           guint modifiers, const gchar *text, GError **error)
{
	GsurfViewClass *klass = GSURF_VIEW_GET_CLASS(self);
	g_autofree gchar *script = NULL;

	/* Synthetic input comes from a program: a key binding it triggers on
	 * its way through the window runs in the remote scope. */
	if (klass->send_input != NULL) {
		gboolean sent;

		gsurf_remote_enter();
		sent = klass->send_input(self, kind, x, y, code, modifiers, text, error);
		gsurf_remote_leave();
		return sent;
	}

	script = fallback_script(kind, x, y, code, modifiers, text);
	if (script == NULL || klass->run_javascript_async == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"this view cannot take input");
		return FALSE;
	}
	gsurf_view_run_javascript_async(self, script, NULL, NULL, NULL);
	return TRUE;
}

/* Whether a synthetic key copies or cuts the selection. A secret on the
 * clipboard could be pasted into another page and read there. */
static gboolean
is_copy_key(guint keyval, guint modifiers)
{
	gboolean ctrl = (modifiers & GSURF_MOD_CTRL) != 0;
	gboolean shift = (modifiers & GSURF_MOD_SHIFT) != 0;

	switch (keyval) {
	case 'c': case 'C': case 'x': case 'X':
	case 0xff63: case 0xff9e:       /* Insert, KP_Insert */
		return ctrl;
	case 0xffff: case 0xff9f:       /* Delete, KP_Delete */
		return shift;
	case 0x1008ff57: case 0x1008ff58:   /* XF86Copy, XF86Cut */
		return TRUE;
	default:
		return FALSE;
	}
}

gboolean
gsurf_view_send_key(GsurfView *self, guint keyval, guint modifiers, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	if (keyval == 0) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"no key");
		return FALSE;
	}
	if (is_copy_key(keyval, modifiers) &&
	    !gsurf_view_check_secret_hold(self, "copying from the page", error))
		return FALSE;
	return send_input(self, GSURF_VIEW_INPUT_KEY, 0, 0, keyval, modifiers, NULL, error);
}

gboolean
gsurf_view_send_click(GsurfView *self, gdouble x, gdouble y, guint button,
                      guint modifiers, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	if (x < 0 || y < 0 || button < 1 || button > 3) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"a click needs x, y >= 0 and a button of 1, 2 or 3 (got %g, %g, %u)",
			x, y, button);
		return FALSE;
	}
	return send_input(self, GSURF_VIEW_INPUT_CLICK, x, y, button, modifiers, NULL, error);
}

gboolean
gsurf_view_send_text(GsurfView *self, const gchar *text, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	if (text == NULL || !g_utf8_validate(text, -1, NULL)) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"text must be UTF-8");
		return FALSE;
	}
	if (*text == '\0')
		return TRUE;
	return send_input(self, GSURF_VIEW_INPUT_TEXT, 0, 0, 0, 0, text, error);
}

/* --- Input into a frame (gsurf-view-frames.h) --- */

gboolean
gsurf_view_send_click_in_frame(GsurfView *self, const gchar *frame, gdouble x, gdouble y,
                               gdouble frame_x, gdouble frame_y, guint button,
                               guint modifiers, GError **error)
{
	g_autofree gchar *script = NULL;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	if (frame == NULL || GSURF_VIEW_GET_CLASS(self)->send_input != NULL)
		return gsurf_view_send_click(self, x, y, button, modifiers, error);
	if (x < frame_x || y < frame_y || button < 1 || button > 3) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"a click needs a point inside the frame and a button of 1, 2 or 3 "
			"(got %g, %g, %u)", x, y, button);
		return FALSE;
	}
	script = fallback_script(GSURF_VIEW_INPUT_CLICK, x - frame_x, y - frame_y, button,
		modifiers, NULL);
	gsurf_view_run_javascript_in_frame_async(self, frame, NULL, script, NULL, NULL, NULL);
	return TRUE;
}

/* Typing into a frame: the field's focus, polled after the click. */
#define FRAME_FOCUS_POLL_MS (15)
#define FRAME_FOCUS_WAIT_MS (2000)

typedef struct {
	gchar  *frame;
	gchar  *selector;
	gchar  *focused;    /* the script: does the field have the focus? */
	gchar  *text;
	gint64  deadline;   /* monotonic */
} FrameTyping;

static void
frame_typing_free(gpointer data)
{
	FrameTyping *typing = data;

	g_free(typing->frame);
	g_free(typing->selector);
	g_free(typing->focused);
	g_free(typing->text);
	g_free(typing);
}

static gboolean frame_typing_poll(gpointer user_data);

static void
frame_typing_checked(GObject *source, GAsyncResult *result, gpointer user_data)
{
	GTask *task = user_data;
	GsurfView *self = g_task_get_source_object(task);
	FrameTyping *typing = g_task_get_task_data(task);
	g_autofree gchar *answer = NULL;
	GError *error = NULL;

	(void)source;
	answer = gsurf_view_run_javascript_in_frame_finish(self, result, NULL, NULL, NULL, NULL);
	if (g_strcmp0(answer, "true") != 0 && g_get_monotonic_time() < typing->deadline) {
		g_timeout_add(FRAME_FOCUS_POLL_MS, frame_typing_poll, task);
		return;
	}
	/* The check and the keys are one step of this callback: nothing of
	 * gsurf's runs between them. */
	if (g_strcmp0(answer, "true") != 0)
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
			"the focus is not on '%s' inside frame '%s'; nothing was typed",
			typing->selector, typing->frame);
	else if (gsurf_view_send_text(self, typing->text, &error))
		g_task_return_boolean(task, TRUE);
	else
		g_task_return_error(task, error);
	g_object_unref(task);
}

static gboolean
frame_typing_poll(gpointer user_data)
{
	GTask *task = user_data;
	FrameTyping *typing = g_task_get_task_data(task);

	gsurf_view_run_javascript_in_frame_async(g_task_get_source_object(task), typing->frame,
		NULL, typing->focused, g_task_get_cancellable(task), frame_typing_checked, task);
	return G_SOURCE_REMOVE;
}

void
gsurf_view_type_in_frame_async(GsurfView *self, const gchar *frame, const gchar *selector,
                               gdouble x, gdouble y, gdouble frame_x, gdouble frame_y,
                               const gchar *text, GCancellable *cancellable,
                               GAsyncReadyCallback callback, gpointer user_data)
{
	GTask *task;
	FrameTyping *typing;
	GError *error = NULL;
	g_autofree gchar *sel = NULL;
	g_autofree gchar *literal = NULL;
	g_autofree gchar *script = NULL;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(frame != NULL && selector != NULL);

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_type_in_frame_async);
	if (text == NULL || !g_utf8_validate(text, -1, NULL)) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"text must be UTF-8");
		g_object_unref(task);
		return;
	}
	sel = js_literal(selector);

	/* 1. Native input: the click gives the field the focus; the keys
	 *    follow once it has it. */
	if (GSURF_VIEW_GET_CLASS(self)->send_input != NULL) {
		if (!gsurf_view_send_click_in_frame(self, frame, x, y, frame_x, frame_y, 1, 0,
		                                    &error)) {
			g_task_return_error(task, error);
			g_object_unref(task);
			return;
		}
		typing = g_new0(FrameTyping, 1);
		typing->frame = g_strdup(frame);
		typing->selector = g_strdup(selector);
		/* Native keys go to whatever has the focus in the view, not to a
		 * frame: they are sent only once this frame's document has the
		 * focus (hasFocus() is false while the parent, or another frame,
		 * holds it) and its focused element is the field. */
		typing->focused = g_strdup_printf(
			"(function(s){var e=document.querySelector(s);"
			"return e!==null&&document.hasFocus()&&document.activeElement===e;})(%s)", sel);
		typing->text = g_strdup(text);
		typing->deadline = g_get_monotonic_time() + (gint64)FRAME_FOCUS_WAIT_MS * 1000;
		g_task_set_task_data(task, typing, frame_typing_free);
		frame_typing_poll(task);
		return;
	}

	/* 2. Otherwise the field itself, inside the frame. */
	literal = js_literal(text);
	script = g_strdup_printf(
		"(function(s,t){var e=document.querySelector(s);if(!e)return false;"
		"try{e.focus();}catch(x){}"
		"if(document.activeElement===e&&document.execCommand('insertText',false,t))return true;"
		"if('value' in e){e.value+=t;e.dispatchEvent(new Event('input',{bubbles:true}));"
		"return true;}return false;})(%s,%s)", sel, literal);
	gsurf_view_run_javascript_in_frame_async(self, frame, NULL, script, NULL, NULL, NULL);
	g_task_return_boolean(task, TRUE);
	g_object_unref(task);
}

gboolean
gsurf_view_type_in_frame_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);

	return g_task_propagate_boolean(G_TASK(result), error);
}

/* --- Embedding --- */

gpointer
gsurf_view_get_native_widget(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->get_native_widget != NULL ? klass->get_native_widget(self) : NULL;
}

/* --- Editing state --- */

gboolean
gsurf_view_get_editing(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	return priv->editing;
}

void
gsurf_view_set_editing(GsurfView *self, gboolean editing)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	priv = gsurf_view_get_instance_private(self);
	editing = editing != FALSE;
	if (priv->editing == editing)
		return;
	priv->editing = editing;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_EDITING]);
}

void
gsurf_view_blur_editable(GsurfView *self)
{
	g_return_if_fail(GSURF_IS_VIEW(self));

	/* Blur the deepest active element of the top document: through open
	 * shadow roots (document.activeElement is only the shadow host), and
	 * an <iframe> element, whose blur also drops focus out of the frame. */
	gsurf_view_run_javascript_async(self,
		"(function(){var a=document.activeElement;"
		"while(a&&a.shadowRoot&&a.shadowRoot.activeElement)a=a.shadowRoot.activeElement;"
		"if(a&&a.blur)a.blur();})()",
		NULL, NULL, NULL);
	gsurf_view_set_editing(self, FALSE);
}

/* --- Page fullscreen --- */

gboolean
gsurf_view_get_page_fullscreen(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	return priv->page_fullscreen;
}

void
gsurf_view_set_page_fullscreen(GsurfView *self, gboolean fullscreen)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	priv = gsurf_view_get_instance_private(self);
	fullscreen = fullscreen != FALSE;
	if (priv->page_fullscreen == fullscreen)
		return;
	priv->page_fullscreen = fullscreen;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_PAGE_FULLSCREEN]);
}

void
gsurf_view_exit_page_fullscreen(GsurfView *self)
{
	g_return_if_fail(GSURF_IS_VIEW(self));

	/* The engines have no API to leave the page's fullscreen, so ask the
	 * document, as the page's own exit button does: the standard call,
	 * else the prefixed one (older WebKit, a video element's own
	 * webkitEnterFullscreen()). A rejected promise (nothing fullscreen
	 * any more) is swallowed. The engine's leave-fullscreen report then
	 * clears #GsurfView:page-fullscreen. */
	gsurf_view_run_javascript_async(self,
		"(function(){var d=document;"
		"if(d.fullscreenElement&&d.exitFullscreen)"
		"{d.exitFullscreen().catch(function(){});return;}"
		"if(d.webkitFullscreenElement&&d.webkitExitFullscreen)d.webkitExitFullscreen();})()",
		NULL, NULL, NULL);
}

/* --- Audio: mute and playing-audio (since 0.9.0) --- */

gboolean
gsurf_view_get_muted(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	return priv->muted;
}

void
gsurf_view_set_muted(GsurfView *self, gboolean muted)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	/* The flag lives here, backend-neutral; a WebKit backend follows
	 * notify::muted into the engine (gsurf_webkit_common_track_audio())
	 * and reports the engine's own changes back through this setter,
	 * which stops at an unchanged value, so the two cannot loop. */
	priv = gsurf_view_get_instance_private(self);
	muted = muted != FALSE;
	if (priv->muted == muted)
		return;
	priv->muted = muted;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_MUTED]);
}

gboolean
gsurf_view_toggle_muted(GsurfView *self)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	gsurf_view_set_muted(self, !gsurf_view_get_muted(self));
	return gsurf_view_get_muted(self);
}

gboolean
gsurf_view_get_playing_audio(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	return priv->playing_audio;
}

void
gsurf_view_set_playing_audio(GsurfView *self, gboolean playing)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	priv = gsurf_view_get_instance_private(self);
	playing = playing != FALSE;
	if (priv->playing_audio == playing)
		return;
	priv->playing_audio = playing;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_PLAYING_AUDIO]);
}

/* --- Tab memory: discard and scroll restore (since 0.10.0) ---
 *
 * See docs/tab-memory.org. The core keeps what a tab shows while its
 * page is gone (URI, title, history answers, scroll position) and
 * silences the backend's blank page; the backend (the discard and
 * undiscard vfuncs) frees the page and brings its history back. The
 * scroll restore is shared with session restore: a script in an
 * isolated world, run when the armed load finishes. */

#define SCROLL_WORLD "gsurf-scroll"

/* Scrolls the top document to (x, y) now, and once more after the
 * page's load event and a short delay (content laid out late: images,
 * web fonts, a script-built page). The first wheel, key, pointer or
 * touch input stops it: the user has taken over. */
#define SCROLL_RESTORE_JS \
	"(function(x,y){" \
	"var w=window,user=false;" \
	"var stop=function(){user=true;};" \
	"['wheel','keydown','mousedown','touchstart'].forEach(function(t){" \
	"w.addEventListener(t,stop,{capture:true,passive:true,once:true});});" \
	"var apply=function(){if(!user)w.scrollTo(x,y);};" \
	"var late=function(){w.setTimeout(apply,300);};" \
	"apply();" \
	"if(document.readyState==='complete')late();" \
	"else w.addEventListener('load',late,{once:true});" \
	"return true;})(%s,%s)"

/* Runs the scroll restore script in the page (isolated world). */
static void
scroll_restore_run(GsurfView *self, gdouble x, gdouble y)
{
	gchar xs[G_ASCII_DTOSTR_BUF_SIZE];
	gchar ys[G_ASCII_DTOSTR_BUF_SIZE];
	g_autofree gchar *script = NULL;

	/* Locale-independent numbers ("1.5", never "1,5"). */
	g_ascii_dtostr(xs, sizeof(xs), x);
	g_ascii_dtostr(ys, sizeof(ys), y);
	script = g_strdup_printf(SCROLL_RESTORE_JS, xs, ys);
	gsurf_view_run_javascript_in_world_async(self, script, SCROLL_WORLD, NULL, NULL, NULL);
}

/*
 * scroll_restore_on_load:
 * @self: the view
 * @event: the load event just emitted
 *
 * Follows the load an armed scroll restore waits for: its start, then
 * its end, where the script runs. A second start before the end is
 * another navigation (the user's): the restore is dropped. An end
 * without a start (a load that was already under way) or on a blank
 * page waits for the next load.
 */
static void
scroll_restore_on_load(GsurfView *self, GsurfLoadEvent event)
{
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(self);
	const gchar *uri;

	if (!priv->scroll_pending)
		return;

	/* 1. The start: the first is ours, a second is someone else's. */
	if (event == GSURF_LOAD_STARTED) {
		if (priv->scroll_started)
			priv->scroll_pending = FALSE;
		priv->scroll_started = TRUE;
		return;
	}

	/* 2. The end of our load, on a real page: scroll. */
	if (event != GSURF_LOAD_FINISHED || !priv->scroll_started)
		return;
	uri = gsurf_view_get_uri(self);
	if (uri == NULL || *uri == '\0' || g_strcmp0(uri, "about:blank") == 0)
		return;
	priv->scroll_pending = FALSE;
	scroll_restore_run(self, priv->scroll_x, priv->scroll_y);
}

void
gsurf_view_restore_scroll(GsurfView *self, gdouble scroll_x, gdouble scroll_y)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	/* A page starts at the top anyway; a nonsense offset is not kept. */
	priv = gsurf_view_get_instance_private(self);
	priv->scroll_pending = FALSE;
	if (!isfinite(scroll_x) || !isfinite(scroll_y) ||
	    (scroll_x <= 0.0 && scroll_y <= 0.0))
		return;
	priv->scroll_pending = TRUE;
	priv->scroll_started = FALSE;
	priv->scroll_x = MAX(scroll_x, 0.0);
	priv->scroll_y = MAX(scroll_y, 0.0);
}

gboolean
gsurf_view_get_discarded(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	return priv->discarded;
}

gboolean
gsurf_view_get_waking(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	return priv->waking;
}

gboolean
gsurf_view_get_discarded_scroll(GsurfView *self, gdouble *scroll_x, gdouble *scroll_y)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	priv = gsurf_view_get_instance_private(self);
	if (scroll_x != NULL)
		*scroll_x = priv->discarded ? priv->saved_scroll_x : 0.0;
	if (scroll_y != NULL)
		*scroll_y = priv->discarded ? priv->saved_scroll_y : 0.0;
	return priv->discarded;
}

gboolean
gsurf_view_discard(GsurfView *self, gdouble scroll_x, gdouble scroll_y, GError **error)
{
	GsurfViewPrivate *priv;
	GsurfViewClass *klass;
	const gchar *uri;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	g_return_val_if_fail(error == NULL || *error == NULL, FALSE);

	priv = gsurf_view_get_instance_private(self);
	klass = GSURF_VIEW_GET_CLASS(self);

	/* 1. Already discarded: nothing to do. A backend without the vfunc
	 *    cannot, and a blank tab has nothing worth freeing. */
	if (priv->discarded)
		return TRUE;
	if (klass->discard == NULL || klass->undiscard == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"this backend cannot discard a page");
		return FALSE;
	}
	uri = gsurf_view_get_uri(self);
	if (uri == NULL || *uri == '\0' || g_strcmp0(uri, "about:blank") == 0) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"the view shows no page to discard");
		return FALSE;
	}

	/* 2. What the tab goes on showing: saved before the backend blanks
	 *    the page (a restore half-way through, waking, still has them). */
	if (!priv->waking) {
		g_free(priv->saved_uri);
		priv->saved_uri = g_strdup(uri);
		g_free(priv->saved_title);
		priv->saved_title = g_strdup(gsurf_view_get_title(self));
	}
	priv->saved_can_back = gsurf_view_can_go_back(self);
	priv->saved_can_forward = gsurf_view_can_go_forward(self);

	/* 3. Silence the view first: the blank page's load, URI and title
	 *    must reach no one. A backend failure undoes it. */
	priv->discarded = TRUE;
	priv->waking = FALSE;
	if (!klass->discard(self, error)) {
		priv->discarded = FALSE;
		g_clear_pointer(&priv->saved_uri, g_free);
		g_clear_pointer(&priv->saved_title, g_free);
		return FALSE;
	}

	/* 4. The page and its state are gone: no focused field, no
	 *    fullscreen, no sound, no pending scroll for it. */
	priv->scroll_pending = FALSE;
	priv->saved_scroll_x = (isfinite(scroll_x) && scroll_x > 0.0) ? scroll_x : 0.0;
	priv->saved_scroll_y = (isfinite(scroll_y) && scroll_y > 0.0) ? scroll_y : 0.0;
	gsurf_view_set_editing(self, FALSE);
	gsurf_view_set_page_fullscreen(self, FALSE);
	gsurf_view_set_playing_audio(self, FALSE);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_DISCARDED]);
	return TRUE;
}

/*
 * view_wake:
 * @self: the view
 * @load: load the page it showed (%FALSE: only its history comes back,
 *   the caller navigates)
 *
 * Ends a discard. With @load the saved URI and title stand in until the
 * page commits (waking); without, they are dropped at once. With @load the saved scroll position is armed for
 * that load, and when the backend cannot load the history's current
 * entry the saved URI is loaded instead.
 *
 * Returns: %TRUE when the view was discarded
 */
static gboolean
view_wake(GsurfView *self, gboolean load)
{
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(self);
	GsurfViewClass *klass = GSURF_VIEW_GET_CLASS(self);
	g_autofree gchar *uri = NULL;

	if (!priv->discarded) {
		/* Navigating while the page is still on its way back: this load
		 * replaces that one, so the saved URI and title no longer stand
		 * in for what comes, nor is its scroll position wanted. */
		if (priv->waking && !load) {
			priv->waking = FALSE;
			priv->scroll_pending = FALSE;
			g_clear_pointer(&priv->saved_uri, g_free);
			g_clear_pointer(&priv->saved_title, g_free);
		}
		return FALSE;
	}

	/* 1. Signals flow again: the restore load is the user's business.
	 *    Restoring the page, the saved URI and title stand in until it
	 *    commits; navigating elsewhere, they have nothing to stand for. */
	priv->discarded = FALSE;
	uri = g_strdup(priv->saved_uri);
	priv->waking = load;
	if (!load) {
		g_clear_pointer(&priv->saved_uri, g_free);
		g_clear_pointer(&priv->saved_title, g_free);
	}
	if (load)
		gsurf_view_restore_scroll(self, priv->saved_scroll_x, priv->saved_scroll_y);
	priv->saved_scroll_x = 0.0;
	priv->saved_scroll_y = 0.0;

	/* 2. The backend restores the history (and loads its entry). */
	if (!klass->undiscard(self, load) && load && uri != NULL && klass->load_uri != NULL)
		klass->load_uri(self, uri);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_DISCARDED]);
	return TRUE;
}

gboolean
gsurf_view_undiscard(GsurfView *self)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	return view_wake(self, TRUE);
}

/* --- Keyboard focus --- */

void
gsurf_view_focus(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->focus != NULL)
		klass->focus(self);
}

/* --- Extended API --- */

#define GSURF_VIEW_VOID_VFUNC(name) \
	GsurfViewClass *klass; \
	g_return_if_fail(GSURF_IS_VIEW(self)); \
	klass = GSURF_VIEW_GET_CLASS(self); \
	if (klass->name != NULL)

void
gsurf_view_show_inspector(GsurfView *self)
{
	if (gsurf_kiosk_is_enabled())
		return;
	if (!gsurf_remote_check_command(self, "inspector", NULL))
		return;
	GSURF_VIEW_VOID_VFUNC(show_inspector) klass->show_inspector(self);
}

void
gsurf_view_add_user_script(GsurfView *self, const gchar *source, gboolean at_end)
{
	GSURF_VIEW_VOID_VFUNC(add_user_script_full) klass->add_user_script_full(self, source, at_end, NULL);
}

void
gsurf_view_add_user_script_for(GsurfView *self, const gchar *source, gboolean at_end,
                               const gchar *const *allow)
{
	GSURF_VIEW_VOID_VFUNC(add_user_script_full) klass->add_user_script_full(self, source, at_end, allow);
}

void
gsurf_view_add_user_style(GsurfView *self, const gchar *css)
{
	GSURF_VIEW_VOID_VFUNC(add_user_style_full) klass->add_user_style_full(self, css, NULL);
}

void
gsurf_view_add_user_style_for(GsurfView *self, const gchar *css, const gchar *const *allow)
{
	GSURF_VIEW_VOID_VFUNC(add_user_style_full) klass->add_user_style_full(self, css, allow);
}

void
gsurf_view_add_content_filter(GsurfView *self, const gchar *identifier, const gchar *json_rules)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(identifier != NULL && json_rules != NULL);
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->add_content_filter != NULL)
		klass->add_content_filter(self, identifier, json_rules);
}

/* The chrome world refused (no script worlds): the main world, once. */
static void
on_chrome_js_done(GObject *source, GAsyncResult *res, gpointer user_data)
{
	g_autofree gchar *script = user_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *value = NULL;

	value = gsurf_view_run_javascript_in_world_finish(GSURF_VIEW(source), res, &error);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED))
		gsurf_view_run_javascript_async(GSURF_VIEW(source), script, NULL, NULL, NULL);
}

void
gsurf_view_run_chrome_javascript(GsurfView *self, const gchar *script)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(script != NULL);
	/* WebKit keeps a named world's state between evaluations only once
	 * the world exists in the user content manager: register it with a
	 * no-op user script, once per view. */
	if (g_object_get_data(G_OBJECT(self), "gsurf-chrome-world") == NULL) {
		g_object_set_data(G_OBJECT(self), "gsurf-chrome-world", GINT_TO_POINTER(1));
		gsurf_view_add_user_script_in_world(self, ";", TRUE, NULL, GSURF_VIEW_CHROME_WORLD);
	}
	gsurf_view_run_javascript_in_world_async(self, script, GSURF_VIEW_CHROME_WORLD, NULL,
		on_chrome_js_done, g_strdup(script));
}

void
gsurf_view_remove_content_filter(GsurfView *self, const gchar *identifier)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(identifier != NULL);
	klass = GSURF_VIEW_GET_CLASS(self);
	/* NULL rules mean "remove" to the backend */
	if (klass->add_content_filter != NULL)
		klass->add_content_filter(self, identifier, NULL);
}

void
gsurf_view_copy_uri(GsurfView *self)
{
	GSURF_VIEW_VOID_VFUNC(copy_uri) klass->copy_uri(self);
}

gchar *
gsurf_view_read_clipboard_text(GsurfView *self)
{
	GsurfViewClass *klass;
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->read_clipboard_text != NULL ? klass->read_clipboard_text(self) : NULL;
}

void
gsurf_view_copy_text(GsurfView *self, const gchar *text)
{
	GSURF_VIEW_VOID_VFUNC(copy_text) {
		g_return_if_fail(text != NULL);
		klass->copy_text(self, text);
	}
}

gboolean
gsurf_view_can_copy_text(GsurfView *self)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	return GSURF_VIEW_GET_CLASS(self)->copy_text != NULL;
}

void
gsurf_view_clear_user_content(GsurfView *self)
{
	GSURF_VIEW_VOID_VFUNC(clear_user_content) klass->clear_user_content(self);
}

void
gsurf_view_find(GsurfView *self, const gchar *text, gboolean case_sensitive, gboolean forward)
{
	GSURF_VIEW_VOID_VFUNC(find) klass->find(self, text, case_sensitive, forward);
}

void
gsurf_view_find_next(GsurfView *self)
{
	GSURF_VIEW_VOID_VFUNC(find_next) klass->find_next(self);
}

void
gsurf_view_find_previous(GsurfView *self)
{
	GSURF_VIEW_VOID_VFUNC(find_previous) klass->find_previous(self);
}

void
gsurf_view_add_cookie_async(GsurfView *self, const GsurfCookie *cookie,
                            GCancellable *cancellable,
                            GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(cookie != NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->add_cookie_async != NULL) {
		klass->add_cookie_async(self, cookie, cancellable, callback, user_data);
		return;
	}
	g_task_report_new_error(self, callback, user_data, gsurf_view_add_cookie_async,
		G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED, "Cookies not supported by this backend");
}

/*
 * gsurf_view_add_cookie_finish:
 *
 * Both the "not supported" report above and every backend's
 * add_cookie_async complete a #GTask whose source object is @self, so
 * finishing is a plain boolean propagation; no finish vfunc is needed.
 */
void
gsurf_view_export_async(GsurfView *self, GsurfViewExport kind, const gchar *path,
                        GCancellable *cancellable, GAsyncReadyCallback callback,
                        gpointer user_data)
{
	GsurfViewClass *klass;
	g_autofree gchar *expanded = NULL;
	GTask *task;

	g_return_if_fail(GSURF_IS_VIEW(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_export_async);

	/* Also asked here: the file prompt may be older than the hold. */
	if (gsurf_remote_is_active()) {
		GError *held = NULL;

		if (!gsurf_view_check_secret_hold(self, "saving or printing the page", &held)) {
			g_task_return_error(task, held);
			g_object_unref(task);
			return;
		}
	}

	/* A file to write is needed for MHTML and PDF; "~/" is the home. */
	if (kind != GSURF_VIEW_EXPORT_PRINT) {
		if (path == NULL || *path == '\0') {
			g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"no file to save to");
			g_object_unref(task);
			return;
		}
		expanded = (path[0] == '~' && (path[1] == '/' || path[1] == '\0'))
			? g_build_filename(g_get_home_dir(), path + 1, NULL) : g_strdup(path);
		if (!g_path_is_absolute(expanded)) {
			g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"'%s' is not an absolute path", path);
			g_object_unref(task);
			return;
		}
	}

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->export_page == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"saving and printing are not supported by this backend");
		g_object_unref(task);
		return;
	}
	klass->export_page(self, kind, expanded, task);   /* takes the task */
}

gboolean
gsurf_view_export_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);

	return g_task_propagate_boolean(G_TASK(result), error);
}

/* ===================================================================
 * View source (since 0.9.0)
 *
 * The original bytes of the main resource, for the view_source module and
 * embedders. The backend's get_source vfunc completes the task made here
 * with a #GBytes and leaves the MIME type in the task data.
 * =================================================================== */

void
gsurf_view_get_source_async(GsurfView *self, GCancellable *cancellable,
                            GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;
	GTask *task;

	g_return_if_fail(GSURF_IS_VIEW(self));

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_get_source_async);

	/* A backend without the vfunc (one that renders no web resources of
	 * its own) cannot give the bytes. */
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->get_source == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"reading the page source is not supported by this backend");
		g_object_unref(task);
		return;
	}
	klass->get_source(self, task);   /* takes the task */
}

GBytes *
gsurf_view_get_source_finish(GsurfView *self, GAsyncResult *result, gchar **mime_type,
                             GError **error)
{
	GBytes *bytes;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	/* The MIME type rides in the task data (set by the backend before it
	 * returned the bytes); it is only meaningful on success. */
	bytes = g_task_propagate_pointer(G_TASK(result), error);
	if (mime_type != NULL)
		*mime_type = bytes != NULL ? g_strdup(g_task_get_task_data(G_TASK(result))) : NULL;
	return bytes;
}

gboolean
gsurf_view_add_cookie_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->add_cookie_finish != NULL)
		return klass->add_cookie_finish(self, result, error);
	g_return_val_if_fail(g_task_is_valid(result, self), FALSE);

	return g_task_propagate_boolean(G_TASK(result), error);
}

void
gsurf_view_send_page_message_async(GsurfView *self, const gchar *name, GVariant *params,
                                   GCancellable *cancellable,
                                   GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;
	g_autoptr(GVariant) owned = NULL;
	GTask *task;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(name != NULL && *name != '\0');

	if (params != NULL)
		owned = g_variant_ref_sink(params);
	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_send_page_message_async);
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->send_page_message != NULL) {
		klass->send_page_message(self, name, owned, task);
		return;
	}
	g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
		"this backend has no web processes to message");
	g_object_unref(task);
}

/* Every path completes the #GTask made above (source object @self). */
GVariant *
gsurf_view_send_page_message_finish(GsurfView *self, GAsyncResult *result, GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

void
gsurf_view_set_cookie_accept_policy(GsurfView *self, gint policy)
{
	GSURF_VIEW_VOID_VFUNC(set_cookie_accept_policy) klass->set_cookie_accept_policy(self, policy);
}

void
gsurf_view_set_proxy(GsurfView *self, const gchar *uri)
{
	GSURF_VIEW_VOID_VFUNC(set_proxy) klass->set_proxy(self, uri);
}

#undef GSURF_VIEW_VOID_VFUNC

const gchar *
gsurf_view_get_hovered_uri(GsurfView *self)
{
	GsurfViewPrivate *priv;
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	priv = gsurf_view_get_instance_private(self);
	return priv->hovered_uri;
}

void
gsurf_view_set_hovered_uri(GsurfView *self, const gchar *uri)
{
	GsurfViewPrivate *priv;
	g_return_if_fail(GSURF_IS_VIEW(self));
	priv = gsurf_view_get_instance_private(self);
	if (g_strcmp0(priv->hovered_uri, uri) == 0)
		return;
	g_free(priv->hovered_uri);
	priv->hovered_uri = g_strdup(uri);
	g_signal_emit(self, signals[SIG_HOVERED_URI_CHANGED], 0, priv->hovered_uri);
}

void
gsurf_view_emit_favicon_changed(GsurfView *self)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	if (gsurf_view_get_discarded(self))
		return;   /* the blank page's; the backend keeps the old icon */
	g_signal_emit(self, signals[SIG_FAVICON_CHANGED], 0);
}

GsurfView *
gsurf_view_emit_create_view(GsurfView *self, const gchar *uri)
{
	GsurfView *result = NULL;
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	if (gsurf_kiosk_is_enabled())
		return NULL;
	g_signal_emit(self, signals[SIG_CREATE_VIEW], 0, uri ? uri : "", &result);
	return result;
}

gboolean
gsurf_view_request_new_view(GsurfView *self, const gchar *uri, gboolean background)
{
	gboolean handled = FALSE;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	if (uri == NULL || *uri == '\0' || gsurf_kiosk_is_enabled())
		return FALSE;
	g_signal_emit(self, signals[SIG_NEW_VIEW_REQUESTED], 0, uri, background != FALSE, &handled);
	return handled;
}

gboolean
gsurf_view_request_link_view(GsurfView *self, const gchar *uri, gboolean background)
{
	GsurfViewPrivate *priv;
	gboolean before, handled;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	if (!gsurf_view_may_open_link(self, uri)) {
		gsurf_prompt_message(NULL, "A page may not open this kind of link");
		return FALSE;
	}
	priv = gsurf_view_get_instance_private(self);
	g_object_ref(self);
	before = priv->link_request;
	priv->link_request = TRUE;
	handled = gsurf_view_request_new_view(self, uri, background);
	priv->link_request = before;
	g_object_unref(self);
	return handled;
}

gboolean
gsurf_view_has_new_view_handler(GsurfView *self)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);

	return g_signal_has_handler_pending(self, signals[SIG_NEW_VIEW_REQUESTED], 0, FALSE);
}

/* --- Secret hold --- */

/* Sets the hold and notifies when it changes. */
static void
set_secret_hold(GsurfView *self, gboolean hold)
{
	GsurfViewPrivate *priv = gsurf_view_get_instance_private(self);

	hold = hold != FALSE;
	if (!hold)
		priv->secret_text = FALSE;
	if (priv->secret_hold == hold)
		return;
	priv->secret_hold = hold;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_SECRET_HOLD]);
}

void
gsurf_view_set_secret_hold(GsurfView *self)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	set_secret_hold(self, TRUE);
}

void
gsurf_view_set_secret_hold_text(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	priv = gsurf_view_get_instance_private(self);
	priv->secret_text = TRUE;
	set_secret_hold(self, TRUE);
}

gboolean
gsurf_view_check_secret_hold_text(GsurfView *self, const gchar *what, GError **error)
{
	if (GSURF_IS_VIEW(self)) {
		GsurfViewPrivate *priv = gsurf_view_get_instance_private(self);

		if (!priv->secret_text)
			return TRUE;
	}
	return gsurf_view_check_secret_hold(self, what, error);
}

gboolean
gsurf_view_get_secret_hold(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), TRUE);

	priv = gsurf_view_get_instance_private(self);
	return priv->secret_hold;
}

gboolean
gsurf_view_check_secret_hold(GsurfView *self, const gchar *what, GError **error)
{
	/* Fail closed: a view we cannot even ask is treated as held. */
	if (!GSURF_IS_VIEW(self) || gsurf_view_get_secret_hold(self)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"%s refused: a secret was typed into this page "
			"(the hold lasts until the view navigates away)",
			what != NULL ? what : "reading the page");
		return FALSE;
	}
	return TRUE;
}

gboolean
gsurf_view_check_secret_hold_run(GsurfView *self, const gchar *name, GError **error)
{
	/* the commands and actions that hand page content (field values
	 * included) to whoever asked: a script (a userscript run from its
	 * menu too), an editor, the inspector, a saved or printed copy */
	static const gchar *const reads_page[] = {
		"js", "edit-in-editor", "inspector", "print-pdf", "save-page", "print",
		"userscript-menu", NULL
	};
	g_autofree gchar *word = NULL;
	const gchar *end;

	if (name == NULL)
		return TRUE;
	/* the first word of a command line is the command */
	while (g_ascii_isspace(*name))
		name++;
	end = strpbrk(name, " \t\r\n\v\f");
	word = end != NULL ? g_strndup(name, (gsize)(end - name)) : g_strdup(name);
	if (!g_strv_contains(reads_page, word))
		return TRUE;
	return gsurf_view_check_secret_hold(self, word, error);
}

/* --- Signal emission helpers --- */

/* Forward declaration: the scroll restore follows the load events. */
static void scroll_restore_on_load(GsurfView *self, GsurfLoadEvent event);

void
gsurf_view_emit_load_changed(GsurfView *self, GsurfLoadEvent event)
{
	GsurfViewPrivate *priv;

	g_return_if_fail(GSURF_IS_VIEW(self));

	/* The document changed: whatever judges the current page (permission
	 * requests, form filling) judges this one from now on. The engine's
	 * own answer, also for a discarded view's blank page; when it is not
	 * the page the settings in force are for (a page out of the
	 * back/forward cache, about:blank), they follow. */
	if (event == GSURF_LOAD_COMMITTED) {
		GsurfViewClass *klass = GSURF_VIEW_GET_CLASS(self);

		priv = gsurf_view_get_instance_private(self);
		g_free(priv->committed_uri);
		priv->committed_uri = g_strdup(klass->get_uri != NULL ? klass->get_uri(self) : NULL);
		if (g_strcmp0(priv->committed_uri, priv->settings_uri) != 0)
			gsurf_view_apply_uri_settings(self, priv->committed_uri);
	}

	/* Tab memory: a discarded view's blank page is nobody's business
	 * (no history entry, no session save, no address bar). A restored
	 * page's commit ends the saved URI and title standing in for it. */
	priv = gsurf_view_get_instance_private(self);
	if (priv->discarded)
		return;
	if (priv->waking && event == GSURF_LOAD_COMMITTED) {
		priv->waking = FALSE;
		g_clear_pointer(&priv->saved_uri, g_free);
		g_clear_pointer(&priv->saved_title, g_free);
	}

	/* A committed load replaced the document, and with it any focused
	 * field: the old page can no longer report its focusout, and a page
	 * the focus tracker cannot run in (an error page, a plain-text or
	 * image document) would never report at all. The new document's
	 * own reports (an autofocused field) arrive after the commit. */
	if (event == GSURF_LOAD_COMMITTED)
		gsurf_view_set_editing(self, FALSE);

	/* The same commit is what ends a secret hold: the document the
	 * secret was typed into is gone.  Nothing else (a redirect, a
	 * same-document URI change, a finished load) clears it. */
	if (event == GSURF_LOAD_COMMITTED)
		set_secret_hold(self, FALSE);
	g_signal_emit(self, signals[SIG_LOAD_CHANGED], 0, event);
	scroll_restore_on_load(self, event);
}

void
gsurf_view_emit_uri_changed(GsurfView *self, const gchar *uri)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	if (gsurf_view_get_discarded(self))
		return;
	g_signal_emit(self, signals[SIG_URI_CHANGED], 0, uri);
}

void
gsurf_view_emit_title_changed(GsurfView *self, const gchar *title)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	if (gsurf_view_get_discarded(self))
		return;
	g_signal_emit(self, signals[SIG_TITLE_CHANGED], 0, title);
}

void
gsurf_view_emit_progress_changed(GsurfView *self, gdouble progress)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	if (gsurf_view_get_discarded(self))
		return;
	g_signal_emit(self, signals[SIG_PROGRESS_CHANGED], 0, progress);
}

void
gsurf_view_emit_web_process_terminated(GsurfView *self)
{
	g_return_if_fail(GSURF_IS_VIEW(self));

	/* A discarded view has no page to lose: nothing to report (a host
	 * would otherwise reload it, undoing the discard). */
	if (gsurf_view_get_discarded(self))
		return;

	/* The page is gone, and its focused field, fullscreen and sound
	 * with it. The mute flag stays: it belongs to the tab, not the
	 * document, and the engine keeps it for the next web process. */
	gsurf_view_set_editing(self, FALSE);
	gsurf_view_set_page_fullscreen(self, FALSE);
	gsurf_view_set_playing_audio(self, FALSE);
	g_signal_emit(self, signals[SIG_WEB_PROCESS_TERMINATED], 0);
}

/* --- Identity, opener and container --- */

guint64
gsurf_view_get_id(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), 0);
	priv = gsurf_view_get_instance_private(self);
	return priv->id;
}

GsurfView *
gsurf_view_lookup(guint64 id)
{
	if (views_by_id == NULL || id == 0)
		return NULL;
	return g_hash_table_lookup(views_by_id, &id);
}

GsurfView *
gsurf_view_get_opener(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	priv = gsurf_view_get_instance_private(self);
	return priv->opener;
}

guint64
gsurf_view_get_opener_id(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), 0);
	priv = gsurf_view_get_instance_private(self);
	return priv->opener_id;
}

const gchar *
gsurf_view_get_container_id(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	priv = gsurf_view_get_instance_private(self);
	return priv->container_id;
}

gboolean
gsurf_view_get_related(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), FALSE);
	priv = gsurf_view_get_instance_private(self);
	return priv->related;
}

gpointer
gsurf_view_get_session(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	priv = gsurf_view_get_instance_private(self);
	return priv->session;
}

const gchar *
gsurf_view_get_initial_uri(GsurfView *self)
{
	GsurfViewPrivate *priv;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	priv = gsurf_view_get_instance_private(self);
	return priv->initial_uri;
}

gpointer
gsurf_view_get_favicon(GsurfView *self)
{
	GsurfViewClass *klass;

	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	klass = GSURF_VIEW_GET_CLASS(self);
	return klass->get_favicon != NULL ? klass->get_favicon(self) : NULL;
}

/* --- Script worlds and messages --- */

void
gsurf_view_register_script_message(GsurfView *self, const gchar *name, const gchar *world)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(name != NULL && *name != '\0');

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->register_script_message != NULL)
		klass->register_script_message(self, name, world);
}

void
gsurf_view_add_user_script_in_world(GsurfView *self, const gchar *source,
                                    gboolean at_end, const gchar *const *allow,
                                    const gchar *world)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(source != NULL);

	/* The main world is the existing allow-list path. */
	if (world == NULL) {
		gsurf_view_add_user_script_for(self, source, at_end, allow);
		return;
	}
	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->add_user_script_in_world != NULL)
		klass->add_user_script_in_world(self, source, at_end, allow, world);
}

void
gsurf_view_add_tagged_user_script(GsurfView *self, const gchar *tag, const gchar *source,
                                  GsurfUserScriptFlags flags, const gchar *const *allow,
                                  const gchar *const *block, const gchar *world)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(tag != NULL);
	g_return_if_fail(source != NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->tagged_user_script != NULL) {
		klass->tagged_user_script(self, tag, source, flags, allow, block, world);
		return;
	}
	/* No tagged scripts in this backend: a plain one (kept for good). */
	gsurf_view_add_user_script_in_world(self, source, (flags & GSURF_USER_SCRIPT_AT_END) != 0,
		allow, world);
}

void
gsurf_view_remove_tagged_user_scripts(GsurfView *self, const gchar *tag)
{
	GsurfViewClass *klass;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(tag != NULL);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (klass->tagged_user_script != NULL)
		klass->tagged_user_script(self, tag, NULL, GSURF_USER_SCRIPT_NONE, NULL, NULL, NULL);
}

/* The backend's evaluation finished: finish it through the backend and
 * complete the caller's task, whose source object is the GsurfView (the
 * backend's own result has the native web view as its source). */
static void
on_in_world_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	GTask *task = user_data;
	GsurfView *self = g_task_get_source_object(task);
	GsurfViewClass *klass = GSURF_VIEW_GET_CLASS(self);
	GError *error = NULL;
	gchar *value;

	(void)source;
	value = (klass->run_javascript_in_world_finish != NULL)
		? klass->run_javascript_in_world_finish(self, result, &error)
		: klass->run_javascript_finish(self, result, &error);
	if (error != NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, value, g_free);
	g_object_unref(task);
}

void
gsurf_view_run_javascript_in_world_async(GsurfView *self, const gchar *script,
                                         const gchar *world, GCancellable *cancellable,
                                         GAsyncReadyCallback callback, gpointer user_data)
{
	GsurfViewClass *klass;
	GTask *task;

	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(script != NULL);

	task = g_task_new(self, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_view_run_javascript_in_world_async);

	klass = GSURF_VIEW_GET_CLASS(self);
	if (world == NULL && klass->run_javascript_async != NULL &&
	    klass->run_javascript_finish != NULL) {
		klass->run_javascript_async(self, script, cancellable, on_in_world_done, task);
		return;
	}
	if (world != NULL && klass->run_javascript_in_world_async != NULL &&
	    (klass->run_javascript_in_world_finish != NULL || klass->run_javascript_finish != NULL)) {
		klass->run_javascript_in_world_async(self, script, world, cancellable,
			on_in_world_done, task);
		return;
	}
	/* No support: report it rather than leaving the caller waiting. */
	g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
		world != NULL ? "script worlds are not supported by this backend"
		              : "JavaScript evaluation not supported by this backend");
	g_object_unref(task);
}

gchar *
gsurf_view_run_javascript_in_world_finish(GsurfView *self, GAsyncResult *result,
                                          GError **error)
{
	g_return_val_if_fail(GSURF_IS_VIEW(self), NULL);
	g_return_val_if_fail(g_task_is_valid(result, self), NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

void
gsurf_view_emit_script_message(GsurfView *self, const gchar *name, const gchar *json)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(name != NULL);

	g_signal_emit(self, signals[SIG_SCRIPT_MESSAGE], g_quark_from_string(name), name, json);
}

/* --- Automation: the signal (the rest is in gsurf-view-automation.c) --- */

void
gsurf_view_emit_network_event(GsurfView *self, const gchar *event, const gchar *json)
{
	g_return_if_fail(GSURF_IS_VIEW(self));
	g_return_if_fail(event != NULL && json != NULL);

	/* A page holding a secret may be sending it: nothing is reported. */
	if (gsurf_view_get_secret_hold(self) || !gsurf_view_get_network_capture(self))
		return;
	g_signal_emit(self, signals[SIG_NETWORK_EVENT], g_quark_from_string(event), event, json);
}
