/*
 * gsurf-wmux-config.h - Typed options of the wmux module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.wmux:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   static const gchar *repeat[] = { "H", "L", NULL };
 *
 *   config->modules.wmux.enabled = TRUE;
 *   config->modules.wmux.gap = 4;
 *   GSURF_CONFIG_SET_STRING(config->modules.wmux.prefix, "C-a");
 *   GSURF_CONFIG_SET_STRING(config->modules.wmux.status_position, "top");
 *   g_hash_table_replace(config->modules.wmux.bindings,
 *                        g_strdup("|"), g_strdup("split-window -h"));
 *   g_hash_table_replace(config->modules.wmux.root_bindings,
 *                        g_strdup("C-l"), NULL);
 *   GSURF_CONFIG_SET_STRV(config->modules.wmux.repeatable, repeat);
 *
 * Choices (on_pane_kill, new_tab, status_position, ...) are strings, as
 * in YAML. The binding tables are flat key -> command maps (the shape
 * the YAML and the docs use), not structs: a value of %NULL or ""
 * unbinds the key. A keymap profile's `modules.wmux:` (prefix,
 * bindings, root_bindings, repeatable) is laid over a copy of this
 * struct while the profile is active. See docs/wmux.org, "Configuration
 * reference".
 */

#ifndef GSURF_WMUX_CONFIG_H
#define GSURF_WMUX_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfWmuxConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @prefix: (nullable): the prefix key, tmux or gsurf notation (`prefix`,
 *   default "C-b")
 * @prefix_timeout: ms to wait for the key after the prefix, 0 = forever
 *   (`prefix_timeout`, 0-60000, default 0)
 * @repeat_time: ms a repeatable key works without the prefix
 *   (`repeat_time`, 0-10000, default 500)
 * @display_panes_time: ms the pane numbers stay (`display_panes_time`,
 *   100-60000, default 1000)
 * @bindings: (element-type utf8 utf8): prefix-table overrides, key ->
 *   command, merged over the defaults; a %NULL or "" command unbinds
 *   the key (`bindings`, default empty; never %NULL)
 * @root_bindings: (element-type utf8 utf8): the same for the root table
 *   (`root_bindings`, default empty; never %NULL)
 * @repeatable: (array zero-terminated=1) (nullable): more prefix-table
 *   keys that repeat (`repeatable`, default empty; %NULL is empty too)
 * @split_ratio: % of the old pane a new pane gets (`split_ratio`, 1-99,
 *   default 50)
 * @on_pane_kill: (nullable): "close_tab" or "keep_tab" (`on_pane_kill`,
 *   default "close_tab")
 * @on_tab_close: (nullable): "close_pane" or "keep_pane"
 *   (`on_tab_close`, default "close_pane")
 * @select_background: (nullable): "solo" or "active_pane"
 *   (`select_background`, default "solo")
 * @new_tab: (nullable): "pane", "solo", "split" or "window" (`new_tab`,
 *   default "pane")
 * @confirm_kill: kill-pane and kill-window ask first (`confirm_kill`,
 *   default %TRUE)
 * @mouse: drag the gaps between panes, drop tabs on panes (`mouse`,
 *   default %TRUE)
 * @remember_layout: the session module saves the layout
 *   (`remember_layout`, default %TRUE)
 * @min_pane_pct: the smallest pane, % of the window (`min_pane_pct`,
 *   0-50, default 10)
 * @gap: px between panes (`gap`, 0-64, default 2)
 * @border_width: px, inactive panes (`border_width`, 0-32, default 1)
 * @active_border_width: px, the active pane (`active_border_width`,
 *   0-32, default 2)
 * @border_color: (nullable): CSS colour (`border_color`, default "#45475a")
 * @active_border_color: (nullable): CSS colour (`active_border_color`,
 *   default "#89b4fa")
 * @container_colors: borders in the tab's container colour
 *   (`container_colors`, default %TRUE)
 * @inactive_opacity: border alpha of inactive panes
 *   (`inactive_opacity`, 0-1, default 0.55)
 * @active_brighten: container colour mixed toward white for the active
 *   pane (`active_brighten`, 0-1, default 0.25)
 * @status: show the status line (`status`, default %TRUE)
 * @status_position: (nullable): "bottom" or "top" (`status_position`,
 *   default "bottom")
 * @status_bg: (nullable): CSS colour (`status_bg`, default "#181825")
 * @status_fg: (nullable): CSS colour (`status_fg`, default "#cdd6f4")
 * @status_current_fg: (nullable): CSS colour (`status_current_fg`,
 *   default "#89b4fa")
 * @window_name_max: characters of a window name (`window_name_max`,
 *   1-200, default 20)
 * @mode_indicator: the vim mode in the status line (`mode_indicator`,
 *   default %TRUE)
 * @mode_hide_normal: hide it in NORMAL (`mode_hide_normal`, default
 *   %FALSE)
 * @mode_normal_color: (nullable): CSS colour (`mode_normal_color`,
 *   default "#89b4fa")
 * @mode_insert_color: (nullable): CSS colour (`mode_insert_color`,
 *   default "#a6e3a1")
 * @mode_follow_color: (nullable): CSS colour (`mode_follow_color`,
 *   default "#f9e2af")
 *
 * The options of the wmux module (`modules.wmux:`). A value out of its
 * range, an unknown choice, a colour GTK cannot parse or a key or
 * command that does not parse is reported by the module and the
 * default kept.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfWmuxConfig
{
	gboolean     enabled;
	gchar       *prefix;
	gint         prefix_timeout;
	gint         repeat_time;
	gint         display_panes_time;
	GHashTable  *bindings;
	GHashTable  *root_bindings;
	gchar      **repeatable;
	gint         split_ratio;
	gchar       *on_pane_kill;
	gchar       *on_tab_close;
	gchar       *select_background;
	gchar       *new_tab;
	gboolean     confirm_kill;
	gboolean     mouse;
	gboolean     remember_layout;
	gint         min_pane_pct;
	gint         gap;
	gint         border_width;
	gint         active_border_width;
	gchar       *border_color;
	gchar       *active_border_color;
	gboolean     container_colors;
	gdouble      inactive_opacity;
	gdouble      active_brighten;
	gboolean     status;
	gchar       *status_position;
	gchar       *status_bg;
	gchar       *status_fg;
	gchar       *status_current_fg;
	gint         window_name_max;
	gboolean     mode_indicator;
	gboolean     mode_hide_normal;
	gchar       *mode_normal_color;
	gchar       *mode_insert_color;
	gchar       *mode_follow_color;
} GsurfWmuxConfig;

G_END_DECLS

#endif /* GSURF_WMUX_CONFIG_H */
