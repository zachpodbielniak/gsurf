/*
 * gsurf-tab-discard-config.c - The tab_discard module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Plain fields; the module's configure() checks the ranges and compiles
 * the `exclude` expressions, so a C config is checked like YAML.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfTabDiscardConfig, INT,  "after_minutes", after_minutes),
	GSURF_CONFIG_FIELD_ROW(GsurfTabDiscardConfig, INT,  "max_loaded",    max_loaded),
	GSURF_CONFIG_FIELD_ROW(GsurfTabDiscardConfig, STRV, "exclude",       exclude),
	GSURF_CONFIG_FIELD_ROW(GsurfTabDiscardConfig, BOOL, "keep_playing",  keep_playing),
	GSURF_CONFIG_FIELD_END
};

/* The defaults, as docs/tab-memory.org lists them. */
static void
tab_discard_config_init(gpointer data)
{
	GsurfTabDiscardConfig *config = data;

	config->enabled = FALSE;
	config->after_minutes = 30;
	config->max_loaded = 0;
	config->exclude = NULL;
	config->keep_playing = TRUE;
}

const GsurfModuleConfigClass gsurf_tab_discard_config_class = {
	.name = "tab_discard",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, tab_discard),
	.size = sizeof(GsurfTabDiscardConfig),
	.fields = fields,
	.init = tab_discard_config_init,
};
