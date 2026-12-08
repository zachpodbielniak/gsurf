/*
 * gsurf-config-binds.h - Bind a key or a mouse button to a C callback
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The one-call form of "register a command, bind a key to it": a C
 * config (or an embedder) ties a key or a button to its own function,
 * which can do anything, instead of a #GsurfAction:
 *
 *   gsurf_config_bind_key_func(config, "Ctrl+y", "yank-title",
 *       "Copy the page title", yank_title, NULL, NULL);
 *
 * The command is registered on the default module manager, so M-x and
 * keymap profiles can run it by name too ("yank-title"). See
 * docs/c-config.org, "Callbacks".
 */

#ifndef GSURF_CONFIG_BINDS_H
#define GSURF_CONFIG_BINDS_H

#include <glib.h>

#include "config/gsurf-config.h"
#include "module/gsurf-module-manager.h"

G_BEGIN_DECLS

/**
 * gsurf_config_bind_key_func:
 * @self: a #GsurfConfig
 * @keystring: a key ("Ctrl+y"; normalized like gsurf_config_set_keybind())
 * @name: the command's name ("yank-title"); it must not be an action's
 *   name, and registering a name again replaces the earlier function
 * @description: (nullable): a one-line description, for M-x and the
 *   keybind help (%NULL: @name)
 * @func: (scope notified) (closure user_data) (destroy destroy): what the
 *   key runs: it gets the window, the view (the active one) and no
 *   arguments
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data when the command is replaced or
 *   removed
 *
 * Registers @func as the command @name on the default module manager
 * (gsurf_module_manager_register_command()) and binds @keystring to it
 * (gsurf_config_set_keybind_command()). The key works like any core
 * binding: after the modules and keymap profiles had their turn.
 *
 * Returns: %TRUE when bound; %FALSE (reported) when @name is an action's
 *   name or @keystring is not a key
 *
 * Since: 0.8.1
 */
gboolean gsurf_config_bind_key_func(GsurfConfig *self, const gchar *keystring,
                                    const gchar *name, const gchar *description,
                                    GsurfCommandFunc func, gpointer user_data,
                                    GDestroyNotify destroy);

/**
 * gsurf_config_bind_mouse_func:
 * @self: a #GsurfConfig
 * @binding: a button ("Button8", "Ctrl+Button2")
 * @name: the command's name, as for gsurf_config_bind_key_func()
 * @description: (nullable): a one-line description (%NULL: @name)
 * @func: (scope notified) (closure user_data) (destroy destroy): what the
 *   button runs: it gets the window and the view under the pointer
 * @user_data: data for @func
 * @destroy: (nullable): frees @user_data
 *
 * gsurf_config_bind_key_func() for a mouse button.
 *
 * Returns: %TRUE when bound; %FALSE (reported) otherwise
 *
 * Since: 0.8.1
 */
gboolean gsurf_config_bind_mouse_func(GsurfConfig *self, const gchar *binding,
                                      const gchar *name, const gchar *description,
                                      GsurfCommandFunc func, gpointer user_data,
                                      GDestroyNotify destroy);

G_END_DECLS

#endif /* GSURF_CONFIG_BINDS_H */
