/*
 * gsurf-view-source-config.h - Typed options of the view_source module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.view_source:` section as a plain C struct, the module's
 * member of #GsurfModuleConfigs (GsurfConfig::modules). A YAML config
 * overlays it; a C config assigns it:
 *
 *   config->modules.view_source.enabled = TRUE;
 *   config->modules.view_source.new_tab = FALSE;
 *   config->modules.view_source.max_bytes = 2 * 1024 * 1024;
 *   GSURF_CONFIG_SET_STRING(config->modules.view_source.theme, "catppuccin-latte");
 */

#ifndef GSURF_VIEW_SOURCE_CONFIG_H
#define GSURF_VIEW_SOURCE_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfViewSourceConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @new_tab: show the source in a new tab, a child of the page's tab
 *   (`new_tab`, default %TRUE); %FALSE replaces the current view's
 *   content (the source takes the page's history entry, so Back goes to
 *   the page before it)
 * @max_bytes: the most bytes shown (`max_bytes`, default 8388608, 8 MiB);
 *   a larger page shows its first @max_bytes with a notice. Must be
 *   positive
 * @wrap: wrap long lines (`wrap`, default %TRUE)
 * @line_numbers: show a line-number gutter (`line_numbers`, default %TRUE)
 * @theme: (nullable): the palette (`theme`, default "catppuccin-mocha";
 *   also "catppuccin-latte"; %NULL or "" is the default)
 *
 * The options of the view_source module (`modules.view_source:`).
 *
 * Since: 0.9.0
 */
typedef struct _GsurfViewSourceConfig
{
	gboolean  enabled;
	gboolean  new_tab;
	gint      max_bytes;
	gboolean  wrap;
	gboolean  line_numbers;
	gchar    *theme;
} GsurfViewSourceConfig;

G_END_DECLS

#endif /* GSURF_VIEW_SOURCE_CONFIG_H */
