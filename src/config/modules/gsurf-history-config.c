/*
 * gsurf-history-config.c - The history module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfHistoryConfig, STRING, "file", file),
	GSURF_CONFIG_FIELD_ROW(GsurfHistoryConfig, BOOL,  "log_titles", log_titles),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
history_config_init(gpointer data)
{
	GsurfHistoryConfig *config = data;

	config->enabled = FALSE;
	config->file = NULL;
	config->log_titles = TRUE;
}

const GsurfModuleConfigClass gsurf_history_config_class = {
	.name = "history",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, history),
	.size = sizeof(GsurfHistoryConfig),
	.fields = fields,
	.init = history_config_init,
};
