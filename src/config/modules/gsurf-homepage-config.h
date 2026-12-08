/*
 * gsurf-homepage-config.h - Typed options of the homepage module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.homepage:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.homepage.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.homepage.uri, "https://example.org/");
 *   GSURF_CONFIG_SET_STRING(config->modules.homepage.key_home, "Alt+Home");
 */

#ifndef GSURF_HOMEPAGE_CONFIG_H
#define GSURF_HOMEPAGE_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfHomepageConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @uri: (nullable): the page the go-home key loads (`uri`, default
 *   "about:blank"; %NULL or "" is "about:blank")
 * @key_home: (nullable): the go-home key (`key_home`, default
 *   "Ctrl+Home"; %NULL or "" unbinds it)
 *
 * The options of the homepage module (`modules.homepage:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfHomepageConfig
{
	gboolean  enabled;
	gchar    *uri;
	gchar    *key_home;
} GsurfHomepageConfig;

G_END_DECLS

#endif /* GSURF_HOMEPAGE_CONFIG_H */
