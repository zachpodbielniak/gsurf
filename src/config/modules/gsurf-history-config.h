/*
 * gsurf-history-config.h - Typed options of the history module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.history:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.history.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.history.file, "~/notes/history");
 *   config->modules.history.log_titles = FALSE;
 *   config->modules.history.max_entries = 5000;
 *   GSURF_CONFIG_SET_STRV(config->modules.history.exclude, private_sites);
 *
 * See docs/history.org.
 */

#ifndef GSURF_HISTORY_CONFIG_H
#define GSURF_HISTORY_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfHistoryConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @file: (nullable): the history file (`file`; %NULL: the default,
 *   `$XDG_DATA_HOME/gsurf/history`; `~/` is expanded, a relative path is
 *   relative to the launch directory; "" turns logging off)
 * @log_titles: write the page title into each record (`log_titles`,
 *   default %TRUE; off leaves the title field empty)
 * @max_entries: how many of the newest records the `history` and
 *   `history-list` prompts read (`max_entries`, default 10000; 0 or less
 *   reads every record). Since 0.9.0.
 * @exclude: (nullable) (array zero-terminated=1): regular expressions
 *   (GRegex syntax, unanchored); a visit whose URI matches any of them is
 *   never logged (`exclude`, default %NULL: none). Since 0.9.0.
 *
 * The options of the history module (`modules.history:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfHistoryConfig
{
	gboolean   enabled;
	gchar     *file;
	gboolean   log_titles;
	gint       max_entries;
	gchar    **exclude;
} GsurfHistoryConfig;

G_END_DECLS

#endif /* GSURF_HISTORY_CONFIG_H */
