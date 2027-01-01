/*
 * gsurf-view-automation.h - Drive a page from a program: async scripts,
 * the cookie jar, the page's requests
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#ifndef GSURF_VIEW_AUTOMATION_H
#define GSURF_VIEW_AUTOMATION_H

#include "gsurf-view.h"

G_BEGIN_DECLS

/**
 * gsurf_view_call_javascript_async:
 * @self: a #GsurfView
 * @frame: (nullable): the frame, as
 *   gsurf_view_run_javascript_in_frame_async() takes it; %NULL is the
 *   main frame
 * @require: (nullable): a CSS selector the frame must contain, as there
 * @body: the body of an async function: `await` works in it and `return`
 *   gives the value
 * @world: (nullable): the script world to run in; %NULL is the page's own.
 *   Only for the main frame
 * @flags: how to run it
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (nullable) (closure user_data): completion callback
 * @user_data: data for @callback
 *
 * Runs @body as an async function and completes once what it returned has
 * settled. Unlike gsurf_view_run_javascript_async() nothing goes through
 * the page's `eval()`, so a page whose content security policy forbids
 * that runs it all the same. A body that does not compile fails with a
 * message starting "SyntaxError" and has run nothing.
 *
 * %GSURF_JAVASCRIPT_IGNORE_CORS excludes @frame. Finish with
 * gsurf_view_call_javascript_finish().
 *
 * Since: 0.12.0
 */
void gsurf_view_call_javascript_async(GsurfView *self, const gchar *frame,
                                      const gchar *require, const gchar *body,
                                      const gchar *world, GsurfJavascriptFlags flags,
                                      GCancellable *cancellable,
                                      GAsyncReadyCallback callback, gpointer user_data);

/**
 * gsurf_view_call_javascript_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult passed to the callback
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_call_javascript_async().
 *
 * Returns: (transfer full) (nullable): the value (strings as they are,
 *   anything else as JSON, `undefined` as "null"), or %NULL with @error set
 *
 * Since: 0.12.0
 */
gchar *gsurf_view_call_javascript_finish(GsurfView *self, GAsyncResult *result,
                                         GError **error);

/**
 * gsurf_view_list_cookies_async:
 * @self: a #GsurfView
 * @uri: (nullable): only the cookies a request for this address would
 *   carry; %NULL lists the whole jar
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (nullable) (closure user_data): completion callback
 * @user_data: data for @callback
 *
 * Reads the cookie jar of the view's session (its container's), HttpOnly
 * cookies included. Finish with gsurf_view_list_cookies_finish().
 *
 * Since: 0.12.0
 */
void gsurf_view_list_cookies_async(GsurfView *self, const gchar *uri,
                                   GCancellable *cancellable,
                                   GAsyncReadyCallback callback, gpointer user_data);

/**
 * gsurf_view_list_cookies_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult passed to the callback
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_list_cookies_async().
 *
 * Returns: (transfer full) (nullable): a JSON array of {name, value,
 *   domain, path, expires (Unix seconds, or null for a session cookie),
 *   secure, http_only, same_site ("none", "lax" or "strict")}, or %NULL
 *   with @error set
 *
 * Since: 0.12.0
 */
gchar *gsurf_view_list_cookies_finish(GsurfView *self, GAsyncResult *result, GError **error);

/**
 * gsurf_view_reload_ignoring_cors:
 * @self: a #GsurfView
 * @bypass_cache: also bypass the cache
 *
 * Reloads the page with the engine's web security off, so its own scripts
 * may read answers CORS would refuse them: a way to tell whether CORS is
 * what breaks a page. It holds for the document this load makes (going
 * back to that document included) and its frames; the next navigation is
 * under CORS again. Meanwhile any script of that page can read any site
 * the session is signed in to, so use it only on pages you trust.
 *
 * Returns: %TRUE when the reload started
 *
 * Since: 0.12.0
 */
gboolean gsurf_view_reload_ignoring_cors(GsurfView *self, gboolean bypass_cache);

/**
 * gsurf_view_start_network_capture:
 * @self: a #GsurfView
 * @bodies: also report the bodies of the page's fetch() and
 *   XMLHttpRequest calls (`body` events)
 *
 * Starts #GsurfView::network-event for the requests made from now on.
 * Calls nest: each needs a gsurf_view_stop_network_capture() with the
 * same @bodies.
 *
 * The engine does not hand out bodies, so @bodies wraps fetch() and
 * XMLHttpRequest in the page's own world: the page can notice, and can
 * report what it likes. The engine's own events need nothing in the page.
 *
 * Since: 0.12.0
 */
void gsurf_view_start_network_capture(GsurfView *self, gboolean bodies);

/**
 * gsurf_view_stop_network_capture:
 * @self: a #GsurfView
 * @bodies: as given to gsurf_view_start_network_capture()
 *
 * Ends one gsurf_view_start_network_capture().
 *
 * Since: 0.12.0
 */
void gsurf_view_stop_network_capture(GsurfView *self, gboolean bodies);

/**
 * gsurf_view_get_network_capture:
 * @self: a #GsurfView
 *
 * Returns: whether the page's requests are being reported
 *
 * Since: 0.12.0
 */
gboolean gsurf_view_get_network_capture(GsurfView *self);

/**
 * gsurf_view_emit_network_event:
 * @self: a #GsurfView
 * @event: the event's name
 * @json: its data, a JSON object
 *
 * Backend helper: emits #GsurfView::network-event, unless the capture is
 * off or the page is under a secret hold.
 *
 * Since: 0.12.0
 */
void gsurf_view_emit_network_event(GsurfView *self, const gchar *event, const gchar *json);

G_END_DECLS

#endif /* GSURF_VIEW_AUTOMATION_H */
