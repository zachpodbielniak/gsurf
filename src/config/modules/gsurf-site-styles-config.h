/*
 * gsurf-site-styles-config.h - Typed options of the site_styles module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.site_styles:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.site_styles.enabled = TRUE;
 */

#ifndef GSURF_SITE_STYLES_CONFIG_H
#define GSURF_SITE_STYLES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSiteStylesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the site_styles module (`modules.site_styles:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSiteStylesConfig
{
	gboolean enabled;
} GsurfSiteStylesConfig;

G_END_DECLS

#endif /* GSURF_SITE_STYLES_CONFIG_H */
