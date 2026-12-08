/*
 * gsurf-useragent-config.h - Typed options of the useragent module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.useragent:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.useragent.enabled = TRUE;
 */

#ifndef GSURF_USERAGENT_CONFIG_H
#define GSURF_USERAGENT_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfUseragentConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the useragent module (`modules.useragent:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUseragentConfig
{
	gboolean enabled;
} GsurfUseragentConfig;

G_END_DECLS

#endif /* GSURF_USERAGENT_CONFIG_H */
