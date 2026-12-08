/*
 * gsurf-dark-mode-config.h - Typed options of the dark_mode module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.dark_mode:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.dark_mode.enabled = TRUE;
 */

#ifndef GSURF_DARK_MODE_CONFIG_H
#define GSURF_DARK_MODE_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfDarkModeConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the dark_mode module (`modules.dark_mode:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfDarkModeConfig
{
	gboolean enabled;
} GsurfDarkModeConfig;

G_END_DECLS

#endif /* GSURF_DARK_MODE_CONFIG_H */
