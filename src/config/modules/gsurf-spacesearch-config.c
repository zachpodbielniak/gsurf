/*
 * gsurf-spacesearch-config.c - The spacesearch module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfSpacesearchConfig, STRING, "url", url),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
spacesearch_config_init(gpointer data)
{
	GsurfSpacesearchConfig *config = data;

	config->enabled = FALSE;
	config->url = g_strdup("https://duckduckgo.com/?q=%s");
}

const GsurfModuleConfigClass gsurf_spacesearch_config_class = {
	.name = "spacesearch",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, spacesearch),
	.size = sizeof(GsurfSpacesearchConfig),
	.fields = fields,
	.init = spacesearch_config_init,
};
