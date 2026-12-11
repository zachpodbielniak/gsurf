/*
 * gsurf-downloads-config.c - The downloads module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfDownloadsConfig, STRING, "dir",         dir),
	GSURF_CONFIG_FIELD_ROW(GsurfDownloadsConfig, BOOL,   "persist",     persist),
	GSURF_CONFIG_FIELD_ROW(GsurfDownloadsConfig, INT,    "max_entries", max_entries),
	GSURF_CONFIG_FIELD_ROW(GsurfDownloadsConfig, BOOL,   "notify",      notify),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
downloads_config_init(gpointer data)
{
	GsurfDownloadsConfig *config = data;

	config->enabled = FALSE;
	config->dir = g_strdup("~/Downloads");
	config->persist = TRUE;
	config->max_entries = 200;
	config->notify = TRUE;
}

const GsurfModuleConfigClass gsurf_downloads_config_class = {
	.name = "downloads",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, downloads),
	.size = sizeof(GsurfDownloadsConfig),
	.fields = fields,
	.init = downloads_config_init,
};
