/*
 * gsurf-bookmarks-config.h - Typed options of the bookmarks module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.bookmarks:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.bookmarks.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.bookmarks.file, "~/notes/bookmarks");
 *   GSURF_CONFIG_SET_STRING(config->modules.bookmarks.dmenu_cmd, "fzf");
 */

#ifndef GSURF_BOOKMARKS_CONFIG_H
#define GSURF_BOOKMARKS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfBookmarksConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @file: (nullable): the bookmarks file, one URI per line (`file`;
 *   %NULL: the default, `$XDG_DATA_HOME/gsurf/bookmarks`; `~/` is
 *   expanded, a relative path is relative to the launch directory; ""
 *   turns bookmarks off)
 * @dmenu_cmd: (nullable): the picker the file is piped into, run with
 *   `sh -c` (`dmenu_cmd`, default "dmenu -l 20 -i"; %NULL or "" is the
 *   default)
 * @key_add: (nullable): the key that bookmarks the page (`key_add`,
 *   default "Ctrl+d"; %NULL or "" unbinds it)
 * @key_open: (nullable): the key that picks and opens a bookmark
 *   (`key_open`, default "Ctrl+Shift+d"; %NULL or "" unbinds it)
 *
 * The options of the bookmarks module (`modules.bookmarks:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfBookmarksConfig
{
	gboolean  enabled;
	gchar    *file;
	gchar    *dmenu_cmd;
	gchar    *key_add;
	gchar    *key_open;
} GsurfBookmarksConfig;

G_END_DECLS

#endif /* GSURF_BOOKMARKS_CONFIG_H */
