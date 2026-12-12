/*
 * gsurf-site-commands.h - The per-site settings commands (internal)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * site-settings, site-settings-reset, site-toggle-javascript,
 * site-toggle-images and site-settings-list, registered with the core
 * commands on every module manager. See docs/site-settings.org.
 */

#ifndef GSURF_SITE_COMMANDS_H
#define GSURF_SITE_COMMANDS_H

#include <glib-object.h>

G_BEGIN_DECLS

typedef struct _GsurfModuleManager GsurfModuleManager;

/**
 * gsurf_site_commands_register: (skip)
 * @manager: a module manager
 *
 * Registers the per-site settings commands on @manager. Called by
 * gsurf_commands_register_core().
 *
 * Since: 0.11.0
 */
G_GNUC_INTERNAL void gsurf_site_commands_register(GsurfModuleManager *manager);

G_END_DECLS

#endif /* GSURF_SITE_COMMANDS_H */
