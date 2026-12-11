/*
 * gsurf-downloads-config.h - Typed options of the downloads module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.downloads:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.downloads.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.downloads.dir, "~/Downloads/web");
 *   config->modules.downloads.persist = TRUE;
 *   config->modules.downloads.max_entries = 500;
 *   config->modules.downloads.notify = FALSE;
 */

#ifndef GSURF_DOWNLOADS_CONFIG_H
#define GSURF_DOWNLOADS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfDownloadsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @dir: (nullable): where downloads are saved (`dir`, default
 *   "~/Downloads"; `~/` is expanded, a relative directory is relative to
 *   the launch directory; %NULL or "" is the default)
 * @persist: keep finished, failed and cancelled downloads in
 *   $XDG_DATA_HOME/gsurf/downloads and reload them at start-up, so the
 *   downloads list survives restarts (`persist`, default %TRUE; since 0.9.0)
 * @max_entries: how many downloads the list and the file keep, oldest
 *   dropped first; active ones are never dropped (`max_entries`, default
 *   200, at least 1; since 0.9.0)
 * @notify: echo-area messages when a download starts, finishes, fails or
 *   is cancelled (`notify`, default %TRUE; since 0.9.0)
 *
 * The options of the downloads module (`modules.downloads:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfDownloadsConfig
{
	gboolean  enabled;
	gchar    *dir;
	gboolean  persist;
	gint      max_entries;
	gboolean  notify;
} GsurfDownloadsConfig;

G_END_DECLS

#endif /* GSURF_DOWNLOADS_CONFIG_H */
