/*
 * gsurf-geolocation-config.c - The geolocation module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfGeolocationConfig, STRING, "default", default_policy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
geolocation_config_init(gpointer data)
{
	GsurfGeolocationConfig *config = data;

	config->enabled = FALSE;
	config->default_policy = g_strdup("deny");
}

const GsurfModuleConfigClass gsurf_geolocation_config_class = {
	.name = "geolocation",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, geolocation),
	.size = sizeof(GsurfGeolocationConfig),
	.fields = fields,
	.init = geolocation_config_init,
};
