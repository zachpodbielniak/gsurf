/*
 * gsurf-chromebar-config.h - Typed options of the chromebar module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.chromebar:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.chromebar.enabled = TRUE;
 *   config->modules.chromebar.mode_hide_normal = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.chromebar.mode_insert_color, "#f38ba8");
 *
 * See docs/keybindings.org, "Modal / vim navigation" (the mode indicator).
 */

#ifndef GSURF_CHROMEBAR_CONFIG_H
#define GSURF_CHROMEBAR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfChromebarConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @key_focus: (nullable): the key that focuses the address bar
 *   (`key_focus`, default "Ctrl+l"; %NULL or "" unbinds it)
 * @mode_indicator: show the mode ("-- INSERT --") left of the bar
 *   (`mode_indicator`, default %TRUE)
 * @mode_hide_normal: hide the indicator in NORMAL mode
 *   (`mode_hide_normal`, default %FALSE)
 * @mode_normal_color: (nullable): the indicator's colour in NORMAL, any
 *   CSS colour (`mode_normal_color`, default "#89b4fa"; an invalid one
 *   is reported and the default used)
 * @mode_insert_color: (nullable): the same in INSERT
 *   (`mode_insert_color`, default "#a6e3a1")
 * @mode_follow_color: (nullable): the same in FOLLOW (link hints)
 *   (`mode_follow_color`, default "#f9e2af")
 *
 * The options of the chromebar module (`modules.chromebar:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfChromebarConfig
{
	gboolean  enabled;
	gchar    *key_focus;
	gboolean  mode_indicator;
	gboolean  mode_hide_normal;
	gchar    *mode_normal_color;
	gchar    *mode_insert_color;
	gchar    *mode_follow_color;
} GsurfChromebarConfig;

G_END_DECLS

#endif /* GSURF_CHROMEBAR_CONFIG_H */
