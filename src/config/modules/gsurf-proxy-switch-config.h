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
 */

#ifndef GSURF_PROXY_SWITCH_CONFIG_H
#define GSURF_PROXY_SWITCH_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfProxySwitchConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the proxy_switch module (`modules.proxy_switch:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfProxySwitchConfig
{
	gboolean enabled;
} GsurfProxySwitchConfig;

G_END_DECLS

#endif /* GSURF_PROXY_SWITCH_CONFIG_H */
