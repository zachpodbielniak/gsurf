/*
 * gsurf-view-source-config.c - The view_source module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every option is a generic scalar field. Values the types allow but the
 * module does not (an unknown theme, a max_bytes below 1) are reported by
 * the module's configure(), so a C config is checked as YAML is.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfViewSourceConfig, BOOL, "new_tab", new_tab),
	GSURF_CONFIG_FIELD_ROW(GsurfViewSourceConfig, INT, "max_bytes", max_bytes),
	GSURF_CONFIG_FIELD_ROW(GsurfViewSourceConfig, BOOL, "wrap", wrap),
	GSURF_CONFIG_FIELD_ROW(GsurfViewSourceConfig, BOOL, "line_numbers", line_numbers),
	GSURF_CONFIG_FIELD_ROW(GsurfViewSourceConfig, STRING, "theme", theme),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
view_source_config_init(gpointer data)
{
	GsurfViewSourceConfig *config = data;

	config->enabled = FALSE;
	config->new_tab = TRUE;
	config->max_bytes = 8 * 1024 * 1024;
	config->wrap = TRUE;
	config->line_numbers = TRUE;
	config->theme = g_strdup("catppuccin-mocha");
}

const GsurfModuleConfigClass gsurf_view_source_config_class = {
	.name = "view_source",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, view_source),
	.size = sizeof(GsurfViewSourceConfig),
	.fields = fields,
	.init = view_source_config_init,
};
