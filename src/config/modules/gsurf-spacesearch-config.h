/*
 * gsurf-spacesearch-config.h - Typed options of the spacesearch module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.spacesearch:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.spacesearch.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.spacesearch.url,
 *       "https://search.example/?q=%s");
 */

#ifndef GSURF_SPACESEARCH_CONFIG_H
#define GSURF_SPACESEARCH_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSpacesearchConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @url: (nullable): the search URL for input that starts with a
 *   space (`url`, default "https://duckduckgo.com/?q=%s"; the escaped
 *   query replaces the first `%s`, or is appended when there is none;
 *   %NULL or "" turns the module's rewriting off)
 *
 * The options of the spacesearch module (`modules.spacesearch:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSpacesearchConfig
{
	gboolean  enabled;
	gchar    *url;
} GsurfSpacesearchConfig;

G_END_DECLS

#endif /* GSURF_SPACESEARCH_CONFIG_H */
