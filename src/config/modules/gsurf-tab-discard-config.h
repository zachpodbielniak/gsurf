/*
 * gsurf-tab-discard-config.h - Typed options of the tab_discard module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.tab_discard:` section as a plain C struct, the module's
 * member of #GsurfModuleConfigs (GsurfConfig::modules). A YAML config
 * overlays it; a C config assigns it:
 *
 *   config->modules.tab_discard.enabled = TRUE;
 *   config->modules.tab_discard.after_minutes = 60;
 *   config->modules.tab_discard.max_loaded = 12;
 *   config->modules.tab_discard.keep_playing = TRUE;
 *   GSURF_CONFIG_SET_STRV(config->modules.tab_discard.exclude,
 *       ((const gchar *[]){ "^https://mail\\.example\\.org/", NULL }));
 *
 * See docs/tab-memory.org.
 */

#ifndef GSURF_TAB_DISCARD_CONFIG_H
#define GSURF_TAB_DISCARD_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_TAB_DISCARD_MAX_MINUTES:
 *
 * The largest `after_minutes` the tab_discard module accepts: a week.
 *
 * Since: 0.10.0
 */
#define GSURF_TAB_DISCARD_MAX_MINUTES (10080)

/**
 * GSURF_TAB_DISCARD_MAX_LOADED:
 *
 * The largest `max_loaded` the tab_discard module accepts.
 *
 * Since: 0.10.0
 */
#define GSURF_TAB_DISCARD_MAX_LOADED (10000)

/**
 * GsurfTabDiscardConfig:
 * @enabled: run the module (`enabled`, default %FALSE; the shipped
 *   configs turn it on)
 * @after_minutes: discard a background tab nobody looked at for this
 *   many minutes (`after_minutes`, default 30; 0 = never by time; at
 *   most #GSURF_TAB_DISCARD_MAX_MINUTES, a negative or larger value is
 *   reported and the default used)
 * @max_loaded: keep at most this many tabs loaded, discarding the least
 *   recently used background tabs beyond it (`max_loaded`, default 0 =
 *   no cap; at most #GSURF_TAB_DISCARD_MAX_LOADED)
 * @exclude: (nullable) (array zero-terminated=1): regular expressions
 *   searched in a tab's URI; a matching tab is never discarded
 *   (`exclude`, default none; an invalid expression is reported and
 *   skipped)
 * @keep_playing: never discard a tab playing audio (`keep_playing`,
 *   default %TRUE)
 *
 * The options of the tab_discard module (`modules.tab_discard:`).
 *
 * Since: 0.10.0
 */
typedef struct _GsurfTabDiscardConfig
{
	gboolean   enabled;
	gint       after_minutes;
	gint       max_loaded;
	gchar    **exclude;
	gboolean   keep_playing;
} GsurfTabDiscardConfig;

G_END_DECLS

#endif /* GSURF_TAB_DISCARD_CONFIG_H */
