/*
 * gsurf-tabs-config.h - Typed options of the tabs module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.tabs:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.tabs.enabled = TRUE;
 */

#ifndef GSURF_TABS_CONFIG_H
#define GSURF_TABS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfTabsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the tabs module (`modules.tabs:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfTabsConfig
{
	gboolean enabled;
} GsurfTabsConfig;

G_END_DECLS

#endif /* GSURF_TABS_CONFIG_H */
