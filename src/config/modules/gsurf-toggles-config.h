/*
 * gsurf-toggles-config.h - Typed options of the toggles module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.toggles:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.toggles.enabled = TRUE;
 *   config->modules.toggles.notify_on_toggle = FALSE;
 *   g_hash_table_replace(config->modules.toggles.keys,
 *       g_strdup("javascript"), g_strdup("Ctrl+Shift+s"));
 *   g_hash_table_remove(config->modules.toggles.keys, "images");
 *
 * `keys` maps a setting to its key, as the YAML mapping does: the
 * setting is the key of the table because a setting has one key, and a
 * YAML mapping replaces the whole table (a list of pairs would read no
 * better from C).
 */

#ifndef GSURF_TOGGLES_CONFIG_H
#define GSURF_TOGGLES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfTogglesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @notify_on_toggle: log each toggle's new state (`notify_on_toggle`,
 *   default %TRUE)
 * @keys: (element-type utf8 utf8): the setting each key flips, setting
 *   name -> key (`keys`; never %NULL, default empty: the shipped config
 *   binds javascript, images, caret_browsing, strict_tls, geolocation and
 *   webgl). Settings: javascript, images, webgl, webaudio, media_stream,
 *   webrtc, plugins, smooth_scrolling, caret_browsing, site_quirks,
 *   developer_extras, and dark_mode (the dark_mode module's global
 *   toggle); a key bound to another name is passed on. A %NULL or ""
 *   key (YAML `~`) binds nothing. A YAML `keys:` replaces the whole table.
 *
 * The options of the toggles module (`modules.toggles:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfTogglesConfig
{
	gboolean    enabled;
	gboolean    notify_on_toggle;
	GHashTable *keys;
} GsurfTogglesConfig;

G_END_DECLS

#endif /* GSURF_TOGGLES_CONFIG_H */
