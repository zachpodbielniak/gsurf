/*
 * gsurf-session-config.h - Typed options of the session module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.session:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.session.enabled = TRUE;
 *   config->modules.session.auto_restore = TRUE;
 *   config->modules.session.autosave_interval = 30;
 *   config->modules.session.restore_scroll = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.session.key_save, "Ctrl+Alt+s");
 *
 * See docs/configuration.org, "Session".
 */

#ifndef GSURF_SESSION_CONFIG_H
#define GSURF_SESSION_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSessionConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @auto_restore: restore the saved session at startup (`auto_restore`,
 *   default %FALSE)
 * @file: (nullable): the session file (`file`; %NULL: the default,
 *   `$XDG_DATA_HOME/gsurf/session.yaml`; `~/` is expanded; "" is
 *   reported and the default used)
 * @slots: one session file per running gsurf, `<stem>-N.yaml`
 *   (`slots`, default %TRUE)
 * @autosave_interval: seconds between autosaves, 0 = no timer
 *   (`autosave_interval`, default 30, at most 86400)
 * @key_save: (nullable): the key that saves now (`key_save`, default
 *   "Ctrl+Shift+s"; %NULL or "" unbinds it)
 * @restore_scroll: save each tab's scroll position with the session and
 *   restore it after the restored tab loads (`restore_scroll`, default
 *   %TRUE; since 0.10.0, docs/tab-memory.org)
 *
 * The options of the session module (`modules.session:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSessionConfig
{
	gboolean  enabled;
	gboolean  auto_restore;
	gchar    *file;
	gboolean  slots;
	gint      autosave_interval;
	gchar    *key_save;
	gboolean  restore_scroll;   /* since 0.10.0 */
} GsurfSessionConfig;

G_END_DECLS

#endif /* GSURF_SESSION_CONFIG_H */
