/*
 * gsurf-proxy-switch-config.h - Typed options of the proxy_switch module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.proxy_switch:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.proxy_switch.enabled = TRUE;
 *   g_ptr_array_add(config->modules.proxy_switch.presets,
 *       gsurf_proxy_switch_config_preset_new("direct", ""));
 *   g_ptr_array_add(config->modules.proxy_switch.presets,
 *       gsurf_proxy_switch_config_preset_new("tor", "socks5://127.0.0.1:9050"));
 *
 * `presets` is a list rather than a map because the key cycles through
 * them in order (YAML writes it as an ordered mapping NAME: URI).
 *
 * See docs/modules.org, "Proxy switch".
 */

#ifndef GSURF_PROXY_SWITCH_CONFIG_H
#define GSURF_PROXY_SWITCH_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfProxySwitchConfigPreset: (copy-func gsurf_proxy_switch_config_preset_copy) (free-func gsurf_proxy_switch_config_preset_free)
 * @name: (nullable): the preset's name (its YAML key)
 * @uri: (nullable): the proxy URI ("socks5://127.0.0.1:9050"); %NULL or
 *   "" means no proxy
 *
 * One proxy preset of the proxy_switch module.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfProxySwitchConfigPreset
{
	gchar *name;
	gchar *uri;
} GsurfProxySwitchConfigPreset;

/**
 * GsurfProxySwitchConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @key_cycle: (nullable): the key that switches to the next preset
 *   (`key_cycle`, default "Ctrl+Shift+p"; %NULL or "" unbinds it)
 * @presets: (element-type GsurfProxySwitchConfigPreset): the presets in
 *   cycle order (`presets`, a mapping NAME: URI, default empty: the key
 *   then only selects "no proxy"). Never %NULL; frees its elements
 *
 * The options of the proxy_switch module (`modules.proxy_switch:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfProxySwitchConfig
{
	gboolean   enabled;
	gchar     *key_cycle;
	GPtrArray *presets;
} GsurfProxySwitchConfig;

/**
 * gsurf_proxy_switch_config_preset_new:
 * @name: (nullable): the preset's name
 * @uri: (nullable): the proxy URI; %NULL or "" for no proxy
 *
 * Makes a preset for GsurfProxySwitchConfig::presets.
 *
 * Returns: (transfer full): a new preset; free with
 *   gsurf_proxy_switch_config_preset_free()
 *
 * Since: 0.8.0
 */
GsurfProxySwitchConfigPreset *gsurf_proxy_switch_config_preset_new  (const gchar *name,
                                                                      const gchar *uri);

/**
 * gsurf_proxy_switch_config_preset_copy:
 * @preset: a preset
 *
 * Returns: (transfer full): a copy of @preset
 *
 * Since: 0.8.0
 */
GsurfProxySwitchConfigPreset *gsurf_proxy_switch_config_preset_copy (const GsurfProxySwitchConfigPreset *preset);

/**
 * gsurf_proxy_switch_config_preset_free:
 * @preset: (nullable) (transfer full): a preset
 *
 * Frees a preset made by gsurf_proxy_switch_config_preset_new().
 *
 * Since: 0.8.0
 */
void                          gsurf_proxy_switch_config_preset_free (GsurfProxySwitchConfigPreset *preset);

G_END_DECLS

#endif /* GSURF_PROXY_SWITCH_CONFIG_H */
