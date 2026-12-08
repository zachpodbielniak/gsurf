/*
 * gsurf-inspector-config.h - Typed options of the inspector module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.inspector:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.inspector.enabled = TRUE;
 */

#ifndef GSURF_INSPECTOR_CONFIG_H
#define GSURF_INSPECTOR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfInspectorConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the inspector module (`modules.inspector:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfInspectorConfig
{
	gboolean enabled;
} GsurfInspectorConfig;

G_END_DECLS

#endif /* GSURF_INSPECTOR_CONFIG_H */
