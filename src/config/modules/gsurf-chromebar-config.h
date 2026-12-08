/*
 * gsurf-chromebar-config.h - Typed options of the chromebar module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.chromebar:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.chromebar.enabled = TRUE;
 */

#ifndef GSURF_CHROMEBAR_CONFIG_H
#define GSURF_CHROMEBAR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfChromebarConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the chromebar module (`modules.chromebar:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfChromebarConfig
{
	gboolean enabled;
} GsurfChromebarConfig;

G_END_DECLS

#endif /* GSURF_CHROMEBAR_CONFIG_H */
