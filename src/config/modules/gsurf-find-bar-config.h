/*
 * gsurf-find-bar-config.h - Typed options of the find_bar module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.find_bar:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.find_bar.enabled = TRUE;
 */

#ifndef GSURF_FIND_BAR_CONFIG_H
#define GSURF_FIND_BAR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfFindBarConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the find_bar module (`modules.find_bar:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFindBarConfig
{
	gboolean enabled;
} GsurfFindBarConfig;

G_END_DECLS

#endif /* GSURF_FIND_BAR_CONFIG_H */
