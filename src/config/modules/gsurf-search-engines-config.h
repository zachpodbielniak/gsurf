/*
 * gsurf-search-engines-config.h - Typed options of the search_engines module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.search_engines:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.search_engines.enabled = TRUE;
 */

#ifndef GSURF_SEARCH_ENGINES_CONFIG_H
#define GSURF_SEARCH_ENGINES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSearchEnginesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the search_engines module (`modules.search_engines:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSearchEnginesConfig
{
	gboolean enabled;
} GsurfSearchEnginesConfig;

G_END_DECLS

#endif /* GSURF_SEARCH_ENGINES_CONFIG_H */
