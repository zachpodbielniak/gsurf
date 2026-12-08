/*
 * gsurf-toggles-config.h - Typed options of the toggles module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.toggles:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.toggles.enabled = TRUE;
 */

#ifndef GSURF_TOGGLES_CONFIG_H
#define GSURF_TOGGLES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfTogglesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the toggles module (`modules.toggles:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfTogglesConfig
{
	gboolean enabled;
} GsurfTogglesConfig;

G_END_DECLS

#endif /* GSURF_TOGGLES_CONFIG_H */
