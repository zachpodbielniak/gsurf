/*
 * gsurf-tabs-config.h - Typed options of the tabs module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.tabs:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.tabs.enabled = TRUE;
 *   config->modules.tabs.sidebar = TRUE;
 *   config->modules.tabs.sidebar_width = 280;
 *   GSURF_CONFIG_SET_STRING(config->modules.tabs.sidebar_position, "right");
 *   GSURF_CONFIG_SET_STRING(config->modules.tabs.key_sidebar, "Ctrl+Shift+period");
 *
 * Enumerations (`position`, `sidebar_position`, `on_close_parent`) are
 * the YAML words; the module checks them, the colours and the ranges in
 * configure(), so a value set from C is checked like one from YAML.
 *
 * See docs/tabs.org, "Configuration".
 */

#ifndef GSURF_TABS_CONFIG_H
#define GSURF_TABS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfTabsConfig:
 * @enabled: run the module (`enabled`, default %FALSE; the shipped
 *   configs turn it on)
 * @position: (nullable): where the strip is (`position`: "top" or
 *   "bottom", default "top")
 * @strip: show the strip at all (`strip`, default %TRUE)
 * @show_single: show the strip with a single tab (`show_single`,
 *   default %FALSE)
 * @key_new: (nullable): `tab-new` (`key_new`, default "Ctrl+t"; %NULL or
 *   "" unbinds it, as for every key below)
 * @key_close: (nullable): `tab-close` (`key_close`, default "Ctrl+w")
 * @key_next: (nullable): `tab-next` (`key_next`, default "Ctrl+Tab")
 * @key_prev: (nullable): `tab-prev` (`key_prev`, default "Ctrl+Shift+Tab")
 * @key_reopen: (nullable): `tab-reopen` (`key_reopen`, default
 *   "Ctrl+Shift+t")
 * @bg_color: (nullable): strip and sidebar background, a CSS colour
 *   (`bg_color`, default "#181825")
 * @active_color: (nullable): the active tab's background (`active_color`,
 *   default "#313244")
 * @fg_color: (nullable): tab text (`fg_color`, default "#cdd6f4")
 * @visible_color: (nullable): tabs shown in another pane (`visible_color`,
 *   default "#1e1e2e")
 * @sidebar: show the tree sidebar at startup (`sidebar`, default %FALSE)
 * @sidebar_position: (nullable): "left" or "right" (`sidebar_position`,
 *   default "left")
 * @sidebar_width: sidebar width in pixels, 60 to 2000 (`sidebar_width`,
 *   default 240)
 * @sidebar_hides_strip: hide the strip while the sidebar shows
 *   (`sidebar_hides_strip`, default %TRUE)
 * @indent: pixels per tree level, 0 to 64 (`indent`, default 14)
 * @max_depth: deepest indentation drawn, 0 to 64 (`max_depth`, default 8)
 * @on_close_parent: (nullable): "promote" or "close_children"
 *   (`on_close_parent`, default "promote")
 * @wmux_groups: group the sidebar by wmux window (`wmux_groups`, default
 *   %TRUE)
 * @background_label: (nullable): heading of the background-tabs group, a
 *   non-empty string (`background_label`, default "Background")
 * @key_sidebar: (nullable): `tab-sidebar-toggle` (`key_sidebar`, default
 *   "Ctrl+Shift+greater")
 * @key_collapse: (nullable): `tab-tree-collapse` (`key_collapse`, default
 *   "Ctrl+Shift+bracketleft")
 * @key_move_up: (nullable): `tab-move-up` (`key_move_up`, default
 *   "Ctrl+Shift+Page_Up")
 * @key_move_down: (nullable): `tab-move-down` (`key_move_down`, default
 *   "Ctrl+Shift+Page_Down")
 *
 * The options of the tabs module (`modules.tabs:`). Out-of-range numbers,
 * unknown words and colours GdkRGBA cannot parse are reported by the
 * module and the default used.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfTabsConfig
{
	gboolean  enabled;
	gchar    *position;
	gboolean  strip;
	gboolean  show_single;
	gchar    *key_new;
	gchar    *key_close;
	gchar    *key_next;
	gchar    *key_prev;
	gchar    *key_reopen;
	gchar    *bg_color;
	gchar    *active_color;
	gchar    *fg_color;
	gchar    *visible_color;
	gboolean  sidebar;
	gchar    *sidebar_position;
	gint      sidebar_width;
	gboolean  sidebar_hides_strip;
	gint      indent;
	gint      max_depth;
	gchar    *on_close_parent;
	gboolean  wmux_groups;
	gchar    *background_label;
	gchar    *key_sidebar;
	gchar    *key_collapse;
	gchar    *key_move_up;
	gchar    *key_move_down;
} GsurfTabsConfig;

G_END_DECLS

#endif /* GSURF_TABS_CONFIG_H */
