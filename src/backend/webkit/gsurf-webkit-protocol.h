/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef GSURF_WEBKIT_PROTOCOL_H
#define GSURF_WEBKIT_PROTOCOL_H
#ifdef GSURF_BACKEND_GTK4
#include <webkit/webkit.h>
#else
#include <webkit2/webkit2.h>
#endif

/* Install once per context, and attach per-view navigation/cancellation. */
void gsurf_webkit_protocol_attach(WebKitWebView *view);
/* Owners call before releasing a native view retained by an embedder. */
void gsurf_webkit_protocol_cancel(WebKitWebView *view);
/* Load @uri for the user or the host (typed, bookmarked, gsurfctl ...).
 * Every such load of a gopher or gemini address goes through here: one the
 * adapter did not see requested counts as the page's own navigation and
 * reaches only public hosts on the standard port (docs/protocols.org). */
void gsurf_webkit_protocol_load_uri(WebKitWebView *view, const gchar *uri);
/* Load @uri, which the page in @source supplied (a link opened in a new
 * tab) or was loading, with the rights it had there. */
void gsurf_webkit_protocol_load_link(WebKitWebView *view, WebKitWebView *source,
	const gchar *uri);
/* @popup was created for a navigation @source's page asked for. */
void gsurf_webkit_protocol_popup(WebKitWebView *source, WebKitWebView *popup,
	WebKitNavigationAction *action);
/* The user pressed a key for @view that its widget never saw (a window's
 * key handling consumed it: link hints). */
void gsurf_webkit_protocol_note_input(WebKitWebView *view);
/* Mirror the native backend's shared proxy policy for GIO transports. */
void gsurf_webkit_protocol_set_proxy(WebKitWebView *view, const gchar *uri);
/* A container's own proxy for gopher/gemini fetches in its session (the
 * GTK3 web context or GTK4 network session, @owner); %NULL drops it.
 * It wins over the global proxy set by gsurf_webkit_protocol_set_proxy(). */
void gsurf_webkit_protocol_set_session_proxy(GObject *owner, const gchar *uri);
#endif
