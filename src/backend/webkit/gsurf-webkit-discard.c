/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * gsurf-webkit-discard.c - Tab memory: discard a WebKit page, keep its history
 *
 * Copyright (C) 2026 Zach Podbielniak
 *
 * See gsurf-webkit-discard.h and docs/tab-memory.org. What a discarded
 * web view keeps lives on the web view itself (object data), so the
 * GTK3 and GTK4 view classes only forward their vfuncs here.
 *
 * Why about:blank and not a new web view: the WebKitWebView is the
 * widget the window, wmux panes and the modules' signal handlers and
 * user scripts are attached to; replacing it would have to rebuild all
 * of that. Loading about:blank tears the document down (DOM, scripts,
 * images, media) while everything attached to the widget stays. The
 * back/forward cache would keep the old document alive in memory, so it
 * is switched off for that one navigation (the view's own
 * WebKitSettings) and switched back once the blank page has loaded.
 * about:blank stays in the page's web process: what the process frees
 * is the page; the process itself goes only when WebKit has nothing
 * left for it (see docs/tab-memory.org, "Memory").
 */

#include "backend/webkit/gsurf-webkit-discard.h"

#ifdef GSURF_BACKEND_GTK4
#include <gdk/gdk.h>
#else
#include <cairo.h>
#endif

/* The object-data key of what a discarded web view keeps. */
#define DISCARD_KEY "gsurf-webkit-discard"

/* What a discarded web view keeps until it is restored. */
typedef struct {
	WebKitWebViewSessionState *state;   /* the back/forward history */
	gpointer  favicon;     /* cairo_surface_t (GTK3) / GdkTexture (GTK4), or NULL */
	gboolean  page_cache;  /* the view's page-cache setting before the discard */
	gulong    settle_id;   /* load-changed handler until the blank page loaded */
} Discarded;

/* Release a native favicon of either toolkit. */
static void
favicon_unref(gpointer favicon)
{
	if (favicon == NULL)
		return;
#ifdef GSURF_BACKEND_GTK4
	g_object_unref(favicon);
#else
	cairo_surface_destroy(favicon);
#endif
}

/* Take a reference on a native favicon of either toolkit. */
static gpointer
favicon_ref(gpointer favicon)
{
	if (favicon == NULL)
		return NULL;
#ifdef GSURF_BACKEND_GTK4
	return g_object_ref(favicon);
#else
	return cairo_surface_reference(favicon);
#endif
}

static void
discarded_free(gpointer data)
{
	Discarded *kept = data;

	if (kept->state != NULL)
		webkit_web_view_session_state_unref(kept->state);
	favicon_unref(kept->favicon);
	g_free(kept);
}

/* Put the page-cache setting back and stop following the blank load. */
static void
settle(WebKitWebView *webview, Discarded *kept)
{
	if (kept->settle_id == 0)
		return;
	g_signal_handler_disconnect(webview, kept->settle_id);
	kept->settle_id = 0;
	webkit_settings_set_enable_page_cache(webkit_web_view_get_settings(webview),
		kept->page_cache);
}

/* The blank page finished loading: the old document is gone, the page
 * cache may be used again. */
static void
on_blank_load_changed(WebKitWebView *webview, WebKitLoadEvent event, gpointer user_data)
{
	if (event == WEBKIT_LOAD_FINISHED)
		settle(webview, user_data);
}

gboolean
gsurf_webkit_discard_page(WebKitWebView *webview, GError **error)
{
	Discarded *kept;
	WebKitSettings *settings;

	g_return_val_if_fail(WEBKIT_IS_WEB_VIEW(webview), FALSE);

	/* 1. Keep the history and the icon while the page is still there. */
	kept = g_new0(Discarded, 1);
	kept->state = webkit_web_view_get_session_state(webview);
	if (kept->state == NULL) {
		g_free(kept);
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"the web view has no session state to keep");
		return FALSE;
	}
	kept->favicon = favicon_ref(webkit_web_view_get_favicon(webview));

	/* 2. No back/forward cache for the navigation away: the old
	 *    document must be destroyed, not suspended in memory. */
	settings = webkit_web_view_get_settings(webview);
	kept->page_cache = webkit_settings_get_enable_page_cache(settings);
	webkit_settings_set_enable_page_cache(settings, FALSE);
	kept->settle_id = g_signal_connect(webview, "load-changed",
		G_CALLBACK(on_blank_load_changed), kept);
	g_object_set_data_full(G_OBJECT(webview), DISCARD_KEY, kept, discarded_free);

	/* 3. Replace the page. */
	webkit_web_view_stop_loading(webview);
	webkit_web_view_load_uri(webview, "about:blank");
	return TRUE;
}

gboolean
gsurf_webkit_discard_restore(WebKitWebView *webview, gboolean load)
{
	Discarded *kept;
	WebKitBackForwardListItem *item;
	gboolean started = FALSE;

	g_return_val_if_fail(WEBKIT_IS_WEB_VIEW(webview), FALSE);

	kept = g_object_get_data(G_OBJECT(webview), DISCARD_KEY);
	if (kept == NULL)
		return FALSE;

	/* 1. The blank load may still be under way: settle it first. */
	settle(webview, kept);

	/* 2. The history replaces the blank page's list; its current entry
	 *    is the page the tab showed. */
	webkit_web_view_restore_session_state(webview, kept->state);
	item = webkit_back_forward_list_get_current_item(
		webkit_web_view_get_back_forward_list(webview));
	if (load && item != NULL) {
		webkit_web_view_go_to_back_forward_list_item(webview, item);
		started = TRUE;
	}

	/* 3. Nothing is kept any more (the favicon comes with the page). */
	g_object_set_data(G_OBJECT(webview), DISCARD_KEY, NULL);
	return started;
}

gpointer
gsurf_webkit_discard_get_favicon(WebKitWebView *webview)
{
	Discarded *kept;

	g_return_val_if_fail(WEBKIT_IS_WEB_VIEW(webview), NULL);

	kept = g_object_get_data(G_OBJECT(webview), DISCARD_KEY);
	return kept != NULL ? kept->favicon : NULL;
}
