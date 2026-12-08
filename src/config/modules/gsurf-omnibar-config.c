/*
 * gsurf-omnibar-config.c - The omnibar module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfOmnibarConfig, STRING, "key", key),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent. */
static void
omnibar_config_init(gpointer data)
{
	GsurfOmnibarConfig *config = data;

	config->enabled = FALSE;
	config->key = g_strdup("Ctrl+Shift+o");
}

const GsurfModuleConfigClass gsurf_omnibar_config_class = {
	.name = "omnibar",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, omnibar),
	.size = sizeof(GsurfOmnibarConfig),
	.fields = fields,
	.init = omnibar_config_init,
};
