/*
 * gsurf-inspector-config.c - The inspector module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfInspectorConfig, STRING, "key", key),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
inspector_config_init(gpointer data)
{
	GsurfInspectorConfig *config = data;

	config->enabled = FALSE;
	config->key = g_strdup("Ctrl+Shift+i");
}

const GsurfModuleConfigClass gsurf_inspector_config_class = {
	.name = "inspector",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, inspector),
	.size = sizeof(GsurfInspectorConfig),
	.fields = fields,
	.init = inspector_config_init,
};
