/*
 * gsurf-session-config.c - The session module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, BOOL,   "auto_restore",      auto_restore),
	GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, BOOL,   "restore_scroll",    restore_scroll),
	GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, STRING, "file",              file),
	GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, BOOL,   "slots",             slots),
	GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, INT,    "autosave_interval", autosave_interval),
	GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, STRING, "key_save",          key_save),
	GSURF_CONFIG_FIELD_END
};

/* The defaults, as docs/configuration.org lists them. */
static void
session_config_init(gpointer data)
{
	GsurfSessionConfig *config = data;

	config->enabled = FALSE;
	config->auto_restore = FALSE;
	config->file = NULL;
	config->restore_scroll = TRUE;
	config->slots = TRUE;
	config->autosave_interval = 30;
	config->key_save = g_strdup("Ctrl+Shift+s");
}

const GsurfModuleConfigClass gsurf_session_config_class = {
	.name = "session",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, session),
	.size = sizeof(GsurfSessionConfig),
	.fields = fields,
	.init = session_config_init,
};
