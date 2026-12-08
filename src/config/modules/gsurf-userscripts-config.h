/*
 * gsurf-userscripts-config.h - Typed options of the userscripts module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.userscripts:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.userscripts.enabled = TRUE;
 */

#ifndef GSURF_USERSCRIPTS_CONFIG_H
#define GSURF_USERSCRIPTS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfUserscriptsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the userscripts module (`modules.userscripts:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUserscriptsConfig
{
	gboolean enabled;
} GsurfUserscriptsConfig;

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_CONFIG_H */
