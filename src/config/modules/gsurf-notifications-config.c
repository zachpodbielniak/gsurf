/*
 * gsurf-notifications-config.c - The notifications module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfNotificationsConfig, STRING, "allow_web_notifications", allow_web_notifications),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent. */
static void
notifications_config_init(gpointer data)
{
	GsurfNotificationsConfig *config = data;

	config->enabled = FALSE;
	config->allow_web_notifications = g_strdup("ask");
}

const GsurfModuleConfigClass gsurf_notifications_config_class = {
	.name = "notifications",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, notifications),
	.size = sizeof(GsurfNotificationsConfig),
	.fields = fields,
	.init = notifications_config_init,
};
