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
 */

#ifndef GSURF_SPACESEARCH_CONFIG_H
#define GSURF_SPACESEARCH_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSpacesearchConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the spacesearch module (`modules.spacesearch:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSpacesearchConfig
{
	gboolean enabled;
} GsurfSpacesearchConfig;

G_END_DECLS

#endif /* GSURF_SPACESEARCH_CONFIG_H */
