/*
 * gsurf-geolocation-config.h - Typed options of the geolocation module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.geolocation:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.geolocation.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.geolocation.default_policy, "ask");
 */

#ifndef GSURF_GEOLOCATION_CONFIG_H
#define GSURF_GEOLOCATION_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfGeolocationConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @default_policy: (nullable): the answer to every geolocation request (YAML key
 *   `default`, a C keyword: "allow", "deny" or "ask"; default "deny";
 *   %NULL or "" is "deny", anything else is reported and denied)
 *
 * The options of the geolocation module (`modules.geolocation:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfGeolocationConfig
{
	gboolean  enabled;
	gchar    *default_policy;
} GsurfGeolocationConfig;

G_END_DECLS

#endif /* GSURF_GEOLOCATION_CONFIG_H */
