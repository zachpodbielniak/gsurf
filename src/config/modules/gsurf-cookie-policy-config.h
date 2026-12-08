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
 *   GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.policy, "never");
 *   GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.key_toggle, "Ctrl+Alt+k");
 *
 * See docs/modules.org, "Cookie policy".
 */

#ifndef GSURF_COOKIE_POLICY_CONFIG_H
#define GSURF_COOKIE_POLICY_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfCookiePolicyConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @policy: (nullable): the cookie accept policy applied at activation
 *   (`policy`: "always", "never" or "no-third-party", default
 *   "no-third-party"; anything else, %NULL or "" is reported and the
 *   default used)
 * @key_toggle: (nullable): the key that cycles the policy (`key_toggle`,
 *   default "Ctrl+Shift+at"; %NULL or "" unbinds it)
 *
 * The options of the cookie_policy module (`modules.cookie_policy:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfCookiePolicyConfig
{
	gboolean  enabled;
	gchar    *policy;
	gchar    *key_toggle;
} GsurfCookiePolicyConfig;

G_END_DECLS

#endif /* GSURF_COOKIE_POLICY_CONFIG_H */
