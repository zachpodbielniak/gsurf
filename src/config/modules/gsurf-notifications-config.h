/*
 * gsurf-notifications-config.h - Typed options of the notifications module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.notifications:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.notifications.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.notifications.allow_web_notifications, "deny");
 */

#ifndef GSURF_NOTIFICATIONS_CONFIG_H
#define GSURF_NOTIFICATIONS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfNotificationsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @allow_web_notifications: (nullable): the answer to a page's
 *   Web Notification permission request (`allow_web_notifications`:
 *   "allow", "deny" or "ask"; default "ask"; %NULL or "" is "ask",
 *   anything else is reported and asked)
 *
 * The options of the notifications module (`modules.notifications:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfNotificationsConfig
{
	gboolean  enabled;
	gchar    *allow_web_notifications;
} GsurfNotificationsConfig;

G_END_DECLS

#endif /* GSURF_NOTIFICATIONS_CONFIG_H */
