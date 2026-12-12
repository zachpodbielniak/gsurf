/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * gsurf-webkit-discard.h - Tab memory: discard a WebKit page, keep its history
 *
 * Copyright (C) 2026 Zach Podbielniak
 *
 * The WebKit half of gsurf_view_discard() / gsurf_view_undiscard()
 * (since 0.10.0, docs/tab-memory.org), shared by the GTK3 and GTK4
 * backends. Discarding keeps the web view's session state (the
 * back/forward history, WebKitWebViewSessionState) and its favicon, and
 * replaces the page with about:blank with the page cache off for that
 * navigation, so the old document is torn down instead of kept in the
 * back/forward cache. Restoring puts the session state back and loads
 * its current entry.
 */
#ifndef GSURF_WEBKIT_DISCARD_H
#define GSURF_WEBKIT_DISCARD_H

#ifdef GSURF_BACKEND_GTK4
#include <webkit/webkit.h>
#else
#include <webkit2/webkit2.h>
#endif

G_BEGIN_DECLS

/* Free @webview's page, keeping its history and favicon (on the web
 * view). Returns %FALSE with @error set when there is nothing to keep. */
gboolean gsurf_webkit_discard_page(WebKitWebView *webview, GError **error);

/* Put the kept history back into @webview and, with @load, load its
 * current entry. Returns whether that load started. Forgets what
 * gsurf_webkit_discard_page() kept, so the favicon goes too. */
gboolean gsurf_webkit_discard_restore(WebKitWebView *webview, gboolean load);

/* The favicon kept while @webview is discarded (a cairo_surface_t on
 * GTK3, a GdkTexture on GTK4), or %NULL. */
gpointer gsurf_webkit_discard_get_favicon(WebKitWebView *webview);

G_END_DECLS

#endif /* GSURF_WEBKIT_DISCARD_H */
