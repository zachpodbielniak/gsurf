/*
 * gsurf-bookmarks-config.c - The bookmarks module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfBookmarksConfig, STRING, "file", file),
	GSURF_CONFIG_FIELD_ROW(GsurfBookmarksConfig, STRING, "dmenu_cmd", dmenu_cmd),
	GSURF_CONFIG_FIELD_ROW(GsurfBookmarksConfig, STRING, "key_add", key_add),
	GSURF_CONFIG_FIELD_ROW(GsurfBookmarksConfig, STRING, "key_open", key_open),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
bookmarks_config_init(gpointer data)
{
	GsurfBookmarksConfig *config = data;

	config->enabled = FALSE;
	config->file = NULL;
	config->dmenu_cmd = g_strdup("dmenu -l 20 -i");
	config->key_add = g_strdup("Ctrl+d");
	config->key_open = g_strdup("Ctrl+Shift+d");
}

const GsurfModuleConfigClass gsurf_bookmarks_config_class = {
	.name = "bookmarks",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, bookmarks),
	.size = sizeof(GsurfBookmarksConfig),
	.fields = fields,
	.init = bookmarks_config_init,
};
