/*
 * gsurf-downloads-config.h - Typed options of the downloads module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.downloads:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.downloads.enabled = TRUE;
 */

#ifndef GSURF_DOWNLOADS_CONFIG_H
#define GSURF_DOWNLOADS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfDownloadsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the downloads module (`modules.downloads:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfDownloadsConfig
{
	gboolean enabled;
} GsurfDownloadsConfig;

G_END_DECLS

#endif /* GSURF_DOWNLOADS_CONFIG_H */
