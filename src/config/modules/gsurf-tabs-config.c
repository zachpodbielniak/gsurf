/*
 * gsurf-tabs-config.c - The tabs module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

#define ROW(kind, key) GSURF_CONFIG_FIELD_ROW(GsurfTabsConfig, kind, #key, key)

/* One row per YAML key (`enabled` is implied), in data/default-config.yaml order. */
static const GsurfConfigField fields[] = {
	ROW(STRING, position),
	ROW(BOOL,   strip),
	ROW(BOOL,   show_single),
	ROW(STRING, key_new),
	ROW(STRING, key_close),
	ROW(STRING, key_next),
	ROW(STRING, key_prev),
	ROW(STRING, key_reopen),
	ROW(STRING, bg_color),
	ROW(STRING, active_color),
	ROW(STRING, fg_color),
	ROW(STRING, visible_color),
	ROW(BOOL,   sidebar),
	ROW(STRING, sidebar_position),
	ROW(INT,    sidebar_width),
	ROW(BOOL,   sidebar_hides_strip),
	ROW(INT,    indent),
	ROW(INT,    max_depth),
	ROW(STRING, on_close_parent),
	ROW(BOOL,   wmux_groups),
	ROW(STRING, background_label),
	ROW(STRING, key_sidebar),
	ROW(STRING, key_collapse),
	ROW(STRING, key_move_up),
	ROW(STRING, key_move_down),
	GSURF_CONFIG_FIELD_END
};

#undef ROW

/* The defaults the module used when a key was absent (docs/tabs.org). */
static void
tabs_config_init(gpointer data)
{
	GsurfTabsConfig *config = data;

	config->enabled = FALSE;
	config->position = g_strdup("top");
	config->strip = TRUE;
	config->show_single = FALSE;
	config->key_new = g_strdup("Ctrl+t");
	config->key_close = g_strdup("Ctrl+w");
	config->key_next = g_strdup("Ctrl+Tab");
	config->key_prev = g_strdup("Ctrl+Shift+Tab");
	config->key_reopen = g_strdup("Ctrl+Shift+t");
	config->bg_color = g_strdup("#181825");
	config->active_color = g_strdup("#313244");
	config->fg_color = g_strdup("#cdd6f4");
	config->visible_color = g_strdup("#1e1e2e");
	config->sidebar = FALSE;
	config->sidebar_position = g_strdup("left");
	config->sidebar_width = 240;
	config->sidebar_hides_strip = TRUE;
	config->indent = 14;
	config->max_depth = 8;
	config->on_close_parent = g_strdup("promote");
	config->wmux_groups = TRUE;
	config->background_label = g_strdup("Background");
	config->key_sidebar = g_strdup("Ctrl+Shift+greater");
	config->key_collapse = g_strdup("Ctrl+Shift+bracketleft");
	config->key_move_up = g_strdup("Ctrl+Shift+Page_Up");
	config->key_move_down = g_strdup("Ctrl+Shift+Page_Down");
}

const GsurfModuleConfigClass gsurf_tabs_config_class = {
	.name = "tabs",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, tabs),
	.size = sizeof(GsurfTabsConfig),
	.fields = fields,
	.init = tabs_config_init,
};
