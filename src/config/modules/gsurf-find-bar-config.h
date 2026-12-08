/*
 * gsurf-find-bar-config.h - Typed options of the find_bar module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.find_bar:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.find_bar.enabled = TRUE;
 *   config->modules.find_bar.match_case = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.find_bar.key_open, "Ctrl+f");
 *
 * See docs/modules.org, "Chrome module options".
 */

#ifndef GSURF_FIND_BAR_CONFIG_H
#define GSURF_FIND_BAR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfFindBarConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @key_open: (nullable): the key that opens the bar (`key_open`, default
 *   "slash"; %NULL or "" unbinds it)
 * @key_next: (nullable): the next match, while the bar is closed and a
 *   search is set (`key_next`, default "n"; %NULL or "" unbinds it)
 * @key_prev: (nullable): the previous match (`key_prev`, default "N";
 *   %NULL or "" unbinds it)
 * @match_case: case-sensitive search (`match_case`, default %FALSE)
 *
 * The options of the find_bar module (`modules.find_bar:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFindBarConfig
{
	gboolean  enabled;
	gchar    *key_open;
	gchar    *key_next;
	gchar    *key_prev;
	gboolean  match_case;
} GsurfFindBarConfig;

G_END_DECLS

#endif /* GSURF_FIND_BAR_CONFIG_H */
