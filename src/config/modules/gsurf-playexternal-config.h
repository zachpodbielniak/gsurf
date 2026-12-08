/*
 * gsurf-playexternal-config.h - Typed options of the playexternal module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.playexternal:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.playexternal.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.playexternal.command, "mpv --no-terminal --");
 *   GSURF_CONFIG_SET_STRING(config->modules.playexternal.key, "Ctrl+Alt+m");
 */

#ifndef GSURF_PLAYEXTERNAL_CONFIG_H
#define GSURF_PLAYEXTERNAL_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfPlayexternalConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @command: (nullable): the player command, split at spaces, the URI
 *   appended as the last argument (`command`, default "mpv --"; %NULL
 *   or "" is the default)
 * @key: (nullable): the key that plays the current page (`key`,
 *   default "Ctrl+m"; %NULL or "" unbinds it)
 *
 * The options of the playexternal module (`modules.playexternal:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfPlayexternalConfig
{
	gboolean  enabled;
	gchar    *command;
	gchar    *key;
} GsurfPlayexternalConfig;

G_END_DECLS

#endif /* GSURF_PLAYEXTERNAL_CONFIG_H */
