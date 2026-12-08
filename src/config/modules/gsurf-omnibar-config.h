/*
 * gsurf-omnibar-config.h - Typed options of the omnibar module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.omnibar:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.omnibar.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.omnibar.key, "Ctrl+Shift+h");
 *
 * The history file is the history module's `file`. See docs/modules.org,
 * "Chrome module options".
 */

#ifndef GSURF_OMNIBAR_CONFIG_H
#define GSURF_OMNIBAR_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfOmnibarConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @key: (nullable): the key that opens the history popup (`key`, default
 *   "Ctrl+Shift+o"; %NULL or "" unbinds it)
 *
 * The options of the omnibar module (`modules.omnibar:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfOmnibarConfig
{
	gboolean  enabled;
	gchar    *key;
} GsurfOmnibarConfig;

G_END_DECLS

#endif /* GSURF_OMNIBAR_CONFIG_H */
