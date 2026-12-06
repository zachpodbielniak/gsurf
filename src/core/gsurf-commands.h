/*
 * gsurf-commands.h - The core commands of keymap profiles and M-x
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The commands every host has, registered on each module manager when it
 * is created (gsurf_module_manager_register_command()):
 *
 *   open URL            load URL (or a search) in the view
 *   tab-open URL        open URL in a new tab, through the host
 *   layout-command CMD  run CMD in the window layout (wmux: "split-window -h")
 *   keymap-profile NAME switch keymap profiles
 *   js CODE             run CODE in the page
 *
 * Input that is not a URI goes through the URI handler modules (search
 * engines) exactly as the address bar does.
 */

#ifndef GSURF_COMMANDS_H
#define GSURF_COMMANDS_H

#include <glib-object.h>

G_BEGIN_DECLS

typedef struct _GsurfModuleManager GsurfModuleManager;

/**
 * gsurf_commands_register_core: (skip)
 * @manager: a #GsurfModuleManager
 *
 * Registers the core commands on @manager. Called by the module manager
 * itself; hosts do not need to.
 */
void gsurf_commands_register_core(GsurfModuleManager *manager);

G_END_DECLS

#endif /* GSURF_COMMANDS_H */
