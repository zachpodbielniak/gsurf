/*
 * gsurf-playexternal-config.h - Typed options of the playexternal module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.playexternal:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.playexternal.enabled = TRUE;
 */

#ifndef GSURF_PLAYEXTERNAL_CONFIG_H
#define GSURF_PLAYEXTERNAL_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfPlayexternalConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the playexternal module (`modules.playexternal:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfPlayexternalConfig
{
	gboolean enabled;
} GsurfPlayexternalConfig;

G_END_DECLS

#endif /* GSURF_PLAYEXTERNAL_CONFIG_H */
