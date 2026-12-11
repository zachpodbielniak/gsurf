/*
 * gsurf-history-config.c - The history module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Keys: file, log_titles, max_entries and exclude (the last two since
 * 0.9.0). See docs/history.org.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfHistoryConfig, STRING, "file",        file),
	GSURF_CONFIG_FIELD_ROW(GsurfHistoryConfig, BOOL,   "log_titles",  log_titles),
	GSURF_CONFIG_FIELD_ROW(GsurfHistoryConfig, INT,    "max_entries", max_entries),
	GSURF_CONFIG_FIELD_ROW(GsurfHistoryConfig, STRV,   "exclude",     exclude),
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
	config->max_entries = 10000;
	config->exclude = NULL;
}

const GsurfModuleConfigClass gsurf_history_config_class = {
	.name = "history",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, history),
	.size = sizeof(GsurfHistoryConfig),
	.fields = fields,
	.init = history_config_init,
};
