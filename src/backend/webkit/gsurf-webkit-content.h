/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * gsurf-webkit-content.h - Shared WebKit user-content helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 *
 * Used by every WebKit-based backend (GTK3, GTK4, offscreen LRG):
 *   - content-blocker rulesets are compiled once per process (and reloaded
 *     from WebKit's on-disk store when unchanged) instead of once per view;
 *   - registered web-process extensions (core/gsurf-web-process.h) are
 *     handed to every web process the context launches.
 */
#ifndef GSURF_WEBKIT_CONTENT_H
#define GSURF_WEBKIT_CONTENT_H
#ifdef GSURF_BACKEND_GTK4
#include <webkit/webkit.h>
#else
#include <webkit2/webkit2.h>
#endif

/* Apply a content-blocker ruleset to @view's user content manager. The
 * compiled form is shared by every view that applies the same identifier
 * and JSON; an identifier whose JSON changes is recompiled. %NULL
 * @json_rules removes the filter @identifier from @view instead (and
 * cancels its pending application there). */
void gsurf_webkit_content_add_filter(WebKitWebView *view, const gchar *identifier,
                                     const gchar *json_rules);

/* Connect the web-process extension registry to @context and set up its
 * web-process sandbox (browser.sandbox on WebKitGTK 4.1, always on 6; the
 * per-process extension directory is exposed read-only). Call on the
 * context's first use, before anything can start one of its subprocesses;
 * repeated calls are no-ops. */
void gsurf_webkit_content_attach_context(WebKitWebContext *context);

#endif
