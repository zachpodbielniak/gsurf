/*
 * gsurf-toggles-config.c - The toggles module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfTogglesConfig, BOOL,   "notify_on_toggle", notify_on_toggle),
	GSURF_CONFIG_FIELD_ROW(GsurfTogglesConfig, STRMAP, "keys",             keys),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent (no key is
 * bound; data/default-config.yaml binds the usual ones). */
static void
toggles_config_init(gpointer data)
{
	GsurfTogglesConfig *config = data;

	config->enabled = FALSE;
	config->notify_on_toggle = TRUE;
	config->keys = gsurf_config_strmap_new();
}

const GsurfModuleConfigClass gsurf_toggles_config_class = {
	.name = "toggles",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, toggles),
	.size = sizeof(GsurfTogglesConfig),
	.fields = fields,
	.init = toggles_config_init,
};
