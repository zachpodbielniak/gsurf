/*
 * gsurf-status-bar-config.h - Typed options of the status_bar module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.status_bar:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.status_bar.enabled = TRUE;
 *
 * The bar has no other options. See docs/modules.org, "Chrome module
 * options".
 */

#ifndef GSURF_STATUS_BAR_CONFIG_H
#define GSURF_STATUS_BAR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfStatusBarConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the status_bar module (`modules.status_bar:`): only
 * `enabled`; any other key is reported as unknown.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfStatusBarConfig
{
	gboolean enabled;
} GsurfStatusBarConfig;

G_END_DECLS

#endif /* GSURF_STATUS_BAR_CONFIG_H */
