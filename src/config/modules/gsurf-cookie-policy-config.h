/*
 * gsurf-cookie-policy-config.h - Typed options of the cookie_policy module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.cookie_policy:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.cookie_policy.enabled = TRUE;
 */

#ifndef GSURF_COOKIE_POLICY_CONFIG_H
#define GSURF_COOKIE_POLICY_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfCookiePolicyConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the cookie_policy module (`modules.cookie_policy:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfCookiePolicyConfig
{
	gboolean enabled;
} GsurfCookiePolicyConfig;

G_END_DECLS

#endif /* GSURF_COOKIE_POLICY_CONFIG_H */
