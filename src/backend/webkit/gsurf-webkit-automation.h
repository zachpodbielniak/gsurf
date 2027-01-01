/*
 * gsurf-webkit-automation.h - Async scripts, the cookie jar, the page's
 * requests and CORS, for every WebKit backend
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The bodies of four GsurfView vfuncs (gsurf-view-automation.h), shared
 * by the GTK3, GTK4 and LRG views. Each takes the view and its web view.
 */

#ifndef GSURF_WEBKIT_AUTOMATION_H
#define GSURF_WEBKIT_AUTOMATION_H

#include "core/gsurf-view-automation.h"
#include "backend/webkit/gsurf-webkit-common.h"

G_BEGIN_DECLS

/* GsurfViewClass.call_javascript: consumes @task. */
void     gsurf_webkit_automation_call_javascript(WebKitWebView *webview, const gchar *body,
                                                 const gchar *world,
                                                 GsurfJavascriptFlags flags, GTask *task);

/* GsurfViewClass.list_cookies: consumes @task. */
void     gsurf_webkit_automation_list_cookies(WebKitWebView *webview, const gchar *uri,
                                              GTask *task);

/* GsurfViewClass.capture_network. */
void     gsurf_webkit_automation_capture_network(GsurfView *view, WebKitWebView *webview,
                                                 gboolean enabled);

/* GsurfViewClass.reload_ignoring_cors. */
gboolean gsurf_webkit_automation_reload_ignoring_cors(WebKitWebView *webview,
                                                      gboolean bypass_cache);

G_END_DECLS

#endif /* GSURF_WEBKIT_AUTOMATION_H */
