/*
 * gsurf-find-bar-config.c - The find_bar module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfFindBarConfig, STRING, "key_open",   key_open),
	GSURF_CONFIG_FIELD_ROW(GsurfFindBarConfig, STRING, "key_next",   key_next),
	GSURF_CONFIG_FIELD_ROW(GsurfFindBarConfig, STRING, "key_prev",   key_prev),
	GSURF_CONFIG_FIELD_ROW(GsurfFindBarConfig, BOOL,   "match_case", match_case),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent. */
static void
find_bar_config_init(gpointer data)
{
	GsurfFindBarConfig *config = data;

	config->enabled = FALSE;
	config->key_open = g_strdup("slash");
	config->key_next = g_strdup("n");
	config->key_prev = g_strdup("N");
	config->match_case = FALSE;
}

const GsurfModuleConfigClass gsurf_find_bar_config_class = {
	.name = "find_bar",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, find_bar),
	.size = sizeof(GsurfFindBarConfig),
	.fields = fields,
	.init = find_bar_config_init,
};
