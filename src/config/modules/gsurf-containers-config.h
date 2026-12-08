/*
 * gsurf-containers-config.h - Typed options of the containers module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.containers:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.containers.enabled = TRUE;
 */

#ifndef GSURF_CONTAINERS_CONFIG_H
#define GSURF_CONTAINERS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfContainersConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the containers module (`modules.containers:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfContainersConfig
{
	gboolean enabled;
} GsurfContainersConfig;

G_END_DECLS

#endif /* GSURF_CONTAINERS_CONFIG_H */
