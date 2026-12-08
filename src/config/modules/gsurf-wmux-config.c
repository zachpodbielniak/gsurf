/*
 * gsurf-wmux-config.c - The wmux module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied), in docs/wmux.org's order. */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "prefix",              prefix),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "prefix_timeout",      prefix_timeout),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "repeat_time",         repeat_time),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "display_panes_time",  display_panes_time),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRMAP, "bindings",            bindings),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRMAP, "root_bindings",       root_bindings),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRV,   "repeatable",          repeatable),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "split_ratio",         split_ratio),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "on_pane_kill",        on_pane_kill),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "on_tab_close",        on_tab_close),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "select_background",   select_background),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "new_tab",             new_tab),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "confirm_kill",        confirm_kill),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "mouse",               mouse),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "remember_layout",     remember_layout),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "min_pane_pct",        min_pane_pct),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "gap",                 gap),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "border_width",        border_width),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "active_border_width", active_border_width),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "border_color",        border_color),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "active_border_color", active_border_color),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "container_colors",    container_colors),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, DOUBLE, "inactive_opacity",    inactive_opacity),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, DOUBLE, "active_brighten",     active_brighten),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "status",              status),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "status_position",     status_position),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "status_bg",           status_bg),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "status_fg",           status_fg),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "status_current_fg",   status_current_fg),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, INT,    "window_name_max",     window_name_max),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "mode_indicator",      mode_indicator),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, BOOL,   "mode_hide_normal",    mode_hide_normal),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "mode_normal_color",   mode_normal_color),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "mode_insert_color",   mode_insert_color),
	GSURF_CONFIG_FIELD_ROW(GsurfWmuxConfig, STRING, "mode_follow_color",   mode_follow_color),
	GSURF_CONFIG_FIELD_END
};

/* The defaults of docs/wmux.org's "Configuration reference" (the module's
 * GSURF_WMUX_DEFAULT_* values). */
static void
wmux_config_init(gpointer data)
{
	GsurfWmuxConfig *config = data;

	config->enabled = FALSE;
	config->prefix = g_strdup("C-b");
	config->prefix_timeout = 0;
	config->repeat_time = 500;
	config->display_panes_time = 1000;
	config->bindings = gsurf_config_strmap_new();
	config->root_bindings = gsurf_config_strmap_new();
	config->repeatable = g_new0(gchar *, 1);   /* [] */
	config->split_ratio = 50;
	config->on_pane_kill = g_strdup("close_tab");
	config->on_tab_close = g_strdup("close_pane");
	config->select_background = g_strdup("solo");
	config->new_tab = g_strdup("pane");
	config->confirm_kill = TRUE;
	config->mouse = TRUE;
	config->remember_layout = TRUE;
	config->min_pane_pct = 10;
	config->gap = 2;
	config->border_width = 1;
	config->active_border_width = 2;
	config->border_color = g_strdup("#45475a");
	config->active_border_color = g_strdup("#89b4fa");
	config->container_colors = TRUE;
	config->inactive_opacity = 0.55;
	config->active_brighten = 0.25;
	config->status = TRUE;
	config->status_position = g_strdup("bottom");
	config->status_bg = g_strdup("#181825");
	config->status_fg = g_strdup("#cdd6f4");
	config->status_current_fg = g_strdup("#89b4fa");
	config->window_name_max = 20;
	config->mode_indicator = TRUE;
	config->mode_hide_normal = FALSE;
	config->mode_normal_color = g_strdup("#89b4fa");
	config->mode_insert_color = g_strdup("#a6e3a1");
	config->mode_follow_color = g_strdup("#f9e2af");
}

const GsurfModuleConfigClass gsurf_wmux_config_class = {
	.name = "wmux",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, wmux),
	.size = sizeof(GsurfWmuxConfig),
	.fields = fields,
	.init = wmux_config_init,
};
