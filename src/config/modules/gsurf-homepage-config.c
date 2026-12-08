/*
 * gsurf-homepage-config.c - The homepage module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfHomepageConfig, STRING, "uri", uri),
	GSURF_CONFIG_FIELD_ROW(GsurfHomepageConfig, STRING, "key_home", key_home),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
homepage_config_init(gpointer data)
{
	GsurfHomepageConfig *config = data;

	config->enabled = FALSE;
	config->uri = g_strdup("about:blank");
	config->key_home = g_strdup("Ctrl+Home");
}

const GsurfModuleConfigClass gsurf_homepage_config_class = {
	.name = "homepage",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, homepage),
	.size = sizeof(GsurfHomepageConfig),
	.fields = fields,
	.init = homepage_config_init,
};
