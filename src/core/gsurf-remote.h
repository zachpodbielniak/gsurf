/*
 * gsurf-remote.h - What runs on behalf of a program, not of the user
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A program drives gsurf through the control socket and the mcp module:
 * it calls methods, presses keys, answers prompts. While a view holds a
 * secret (gsurf_view_set_secret_hold()) such a program must not run a
 * command that reads the page back, but the person at the keyboard may.
 * The remote scope tells the two apart:
 *
 *   - whoever runs something for a program does it inside
 *     gsurf_remote_enter() / gsurf_remote_leave(). The control server
 *     does so around every method, the mcp module around every tool and
 *     the view around synthetic input, so a new method or tool is covered
 *     without doing anything;
 *   - a nested main loop inside the scope dispatches the user's own keys
 *     too: gsurf_remote_suspend() / gsurf_remote_resume() around it;
 *   - a #GsurfPromptRequest opened or typed into inside the scope is
 *     remote from then on, whoever answers it;
 *   - the module manager's and the core's command doors call
 *     gsurf_remote_check_command() before they run anything.
 *
 * Main thread only.
 */
#ifndef GSURF_REMOTE_H
#define GSURF_REMOTE_H

#include "gsurf-view.h"

G_BEGIN_DECLS

/**
 * gsurf_remote_enter:
 *
 * Starts running something on behalf of a program. Nests; each call
 * needs a gsurf_remote_leave().
 *
 * Since: 0.11.3
 */
void     gsurf_remote_enter(void);

/**
 * gsurf_remote_leave:
 *
 * Ends the innermost gsurf_remote_enter().
 *
 * Since: 0.11.3
 */
void     gsurf_remote_leave(void);

/**
 * gsurf_remote_is_active:
 *
 * Returns: whether what runs now runs on behalf of a program
 *
 * Since: 0.11.3
 */
gboolean gsurf_remote_is_active(void);

/**
 * gsurf_remote_suspend:
 *
 * Leaves the scope for a nested main loop, which dispatches the user's
 * own input as well.
 *
 * Returns: what to give gsurf_remote_resume() after the loop
 *
 * Since: 0.11.3
 */
guint    gsurf_remote_suspend(void);

/**
 * gsurf_remote_resume:
 * @depth: what gsurf_remote_suspend() returned
 *
 * Restores the scope after a nested main loop.
 *
 * Since: 0.11.3
 */
void     gsurf_remote_resume(guint depth);

/**
 * gsurf_remote_mark_command:
 * @command: a command line a program bound to a key ("js ...")
 *
 * Remembers @command as a program's own words: gsurf_remote_check_command()
 * treats it as remote even when the user presses the key. A command
 * without arguments ("inspector") says nothing of the program's and is
 * not marked.
 *
 * Since: 0.11.3
 */
void     gsurf_remote_mark_command(const gchar *command);

/**
 * gsurf_remote_is_marked:
 * @command: (nullable): a command line
 *
 * Returns: whether gsurf_remote_mark_command() was told of @command
 *
 * Since: 0.11.3
 */
gboolean gsurf_remote_is_marked(const gchar *command);

/**
 * gsurf_remote_check_command:
 * @view: (nullable): the view the command acts on
 * @command: an action name or a command line
 * @error: (out) (optional): return location for a #GError
 *
 * The secret hold for a command about to run: a remote one that reads
 * the page back (gsurf_view_check_secret_hold_run()) is refused while
 * @view holds a secret. The user's own commands always pass.
 *
 * Returns: %TRUE when @command may run; %FALSE with
 *   %G_IO_ERROR_PERMISSION_DENIED otherwise
 *
 * Since: 0.11.3
 */
gboolean gsurf_remote_check_command(GsurfView *view, const gchar *command, GError **error);

/**
 * gsurf_remote_check_uri:
 * @view: (nullable): the view @uri is to be loaded in
 * @uri: (nullable): the address
 * @error: (out) (optional): return location for a #GError
 *
 * The secret hold for a navigation: the engine runs a javascript:
 * address in the page that is showing, which makes it a script. A remote
 * one is refused while @view holds a secret.
 *
 * Returns: %TRUE when @uri may be loaded; %FALSE with
 *   %G_IO_ERROR_PERMISSION_DENIED otherwise
 *
 * Since: 0.11.3
 */
gboolean gsurf_remote_check_uri(GsurfView *view, const gchar *uri, GError **error);

G_END_DECLS

#endif /* GSURF_REMOTE_H */
