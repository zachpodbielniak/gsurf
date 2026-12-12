/*
 * gsurf-userscripts-wrap.h - A user script's page-side source
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Builds the JavaScript WebKit injects for one script that has a metadata
 * block: the GM runtime (js/gm-runtime.js) called with the script's
 * configuration (GM_info, its stored values, its resources, its URL
 * rules, its message handler), and a function holding the @require
 * sources and the script itself, whose parameters are the GM API names.
 * GLib and json-glib only, so tests/test-userscripts.c compiles it in.
 * See docs/userscripts.org, "Worlds".
 */

#ifndef GSURF_USERSCRIPTS_WRAP_H
#define GSURF_USERSCRIPTS_WRAP_H

#include "gsurf-userscripts-meta.h"

G_BEGIN_DECLS

/**
 * GsurfUserscriptWrapResource:
 * @name: the @resource name
 * @mime: (nullable): its MIME type (for the data: URL)
 * @data: its bytes
 *
 * One downloaded @resource, for gsurf_userscript_wrap().
 *
 * Since: 0.11.0
 */
typedef struct {
	const gchar *name;
	const gchar *mime;
	GBytes      *data;
} GsurfUserscriptWrapResource;

/**
 * GsurfUserscriptWrapInput:
 * @meta: the script's metadata
 * @id: its id
 * @source: the script's text
 * @requires: (nullable) (element-type utf8): the @require sources, in order
 * @resources: (nullable) (element-type GsurfUserscriptWrapResource): the
 *   @resource data (embedded only when the script grants
 *   GM_getResourceText / GM_getResourceURL)
 * @values_json: (nullable): the script's stored values (a JSON object)
 * @handler: (nullable): the message handler name of the script's isolated
 *   world; %NULL for a script in the page's world (GM_info only)
 * @delivery: (nullable): the property the UI process calls to deliver
 *   replies (top frame), with @handler
 * @runtime_js: the GM runtime (js/gm-runtime.js)
 * @version: gsurf's version (GM_info.version)
 * @now: run at once (a `context-menu` script run from `userscript-menu`)
 *   instead of by @run-at
 *
 * What gsurf_userscript_wrap() needs.
 *
 * Since: 0.11.0
 */
typedef struct {
	const GsurfUserscriptMeta *meta;
	const gchar               *id;
	const gchar               *source;
	GPtrArray                 *requires;
	GPtrArray                 *resources;
	const gchar               *values_json;
	const gchar               *handler;
	const gchar               *delivery;
	const gchar               *runtime_js;
	const gchar               *version;
	gboolean                   now;
} GsurfUserscriptWrapInput;

/**
 * gsurf_userscript_wrap_api_names:
 *
 * Returns: (transfer none) (array zero-terminated=1): the names a script
 *   sees as its GM API (GM_info, GM, unsafeWindow, GM_getValue, ...); a
 *   name the script was not granted is `undefined` to it
 *
 * Since: 0.11.0
 */
const gchar *const *gsurf_userscript_wrap_api_names(void);

/**
 * gsurf_userscript_wrap:
 * @input: the script and its configuration
 *
 * Returns: (transfer full): the source to inject
 *
 * Since: 0.11.0
 */
gchar *gsurf_userscript_wrap(const GsurfUserscriptWrapInput *input);

/**
 * gsurf_userscript_grant_names:
 * @meta: metadata
 *
 * Returns: (transfer full) (array zero-terminated=1): the granted API
 *   base names ("setValue", "xmlhttpRequest", "window.focus"), without
 *   "none"
 *
 * Since: 0.11.0
 */
gchar **gsurf_userscript_grant_names(const GsurfUserscriptMeta *meta);

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_WRAP_H */
