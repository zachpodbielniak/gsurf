/*
 * gsurf-chromebar-config.c - The chromebar module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfChromebarConfig, STRING, "key_focus",         key_focus),
	GSURF_CONFIG_FIELD_ROW(GsurfChromebarConfig, BOOL,   "mode_indicator",    mode_indicator),
	GSURF_CONFIG_FIELD_ROW(GsurfChromebarConfig, BOOL,   "mode_hide_normal",  mode_hide_normal),
	GSURF_CONFIG_FIELD_ROW(GsurfChromebarConfig, STRING, "mode_normal_color", mode_normal_color),
	GSURF_CONFIG_FIELD_ROW(GsurfChromebarConfig, STRING, "mode_insert_color", mode_insert_color),
	GSURF_CONFIG_FIELD_ROW(GsurfChromebarConfig, STRING, "mode_follow_color", mode_follow_color),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent. */
static void
chromebar_config_init(gpointer data)
{
	GsurfChromebarConfig *config = data;

	config->enabled = FALSE;
	config->key_focus = g_strdup("Ctrl+l");
	config->mode_indicator = TRUE;
	config->mode_hide_normal = FALSE;
	config->mode_normal_color = g_strdup("#89b4fa");
	config->mode_insert_color = g_strdup("#a6e3a1");
	config->mode_follow_color = g_strdup("#f9e2af");
}

const GsurfModuleConfigClass gsurf_chromebar_config_class = {
	.name = "chromebar",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, chromebar),
	.size = sizeof(GsurfChromebarConfig),
	.fields = fields,
	.init = chromebar_config_init,
};
