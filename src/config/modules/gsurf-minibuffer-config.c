/*
 * gsurf-minibuffer-config.c - The minibuffer module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"
#include "core/gsurf-minibuffer.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfMinibufferConfig, INT, "max_rows",    max_rows),
	GSURF_CONFIG_FIELD_ROW(GsurfMinibufferConfig, INT, "label_width", label_width),
	GSURF_CONFIG_FIELD_ROW(GsurfMinibufferConfig, INT, "columns",     columns),
	GSURF_CONFIG_FIELD_ROW(GsurfMinibufferConfig, INT, "which_key_max_desc", which_key_max_desc),
	GSURF_CONFIG_FIELD_ROW(GsurfMinibufferConfig, INT, "column_gap",  column_gap),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent: the core
 * overlay's own sizes. */
static void
minibuffer_config_init(gpointer data)
{
	GsurfMinibufferConfig *config = data;

	config->enabled = FALSE;
	config->max_rows = GSURF_MINIBUFFER_ROWS;
	config->label_width = GSURF_MINIBUFFER_LABEL_CHARS;
	config->which_key_max_desc = GSURF_MINIBUFFER_WHICH_KEY_DESC_CHARS;
	config->column_gap = GSURF_MINIBUFFER_COLUMN_GAP;
	config->columns = 0;
}

const GsurfModuleConfigClass gsurf_minibuffer_config_class = {
	.name = "minibuffer",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, minibuffer),
	.size = sizeof(GsurfMinibufferConfig),
	.fields = fields,
	.init = minibuffer_config_init,
};
