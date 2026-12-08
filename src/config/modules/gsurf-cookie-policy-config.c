/*
 * gsurf-cookie-policy-config.c - The cookie_policy module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfCookiePolicyConfig, STRING, "policy",     policy),
	GSURF_CONFIG_FIELD_ROW(GsurfCookiePolicyConfig, STRING, "key_toggle", key_toggle),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent. */
static void
cookie_policy_config_init(gpointer data)
{
	GsurfCookiePolicyConfig *config = data;

	config->enabled = FALSE;
	config->policy = g_strdup("no-third-party");
	config->key_toggle = g_strdup("Ctrl+Shift+at");
}

const GsurfModuleConfigClass gsurf_cookie_policy_config_class = {
	.name = "cookie_policy",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, cookie_policy),
	.size = sizeof(GsurfCookiePolicyConfig),
	.fields = fields,
	.init = cookie_policy_config_init,
};
