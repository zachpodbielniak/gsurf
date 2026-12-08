/*
 * gsurf-wmux-config.h - Typed options of the wmux module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.wmux:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.wmux.enabled = TRUE;
 */

#ifndef GSURF_WMUX_CONFIG_H
#define GSURF_WMUX_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfWmuxConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the wmux module (`modules.wmux:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfWmuxConfig
{
	gboolean enabled;
} GsurfWmuxConfig;

G_END_DECLS

#endif /* GSURF_WMUX_CONFIG_H */
