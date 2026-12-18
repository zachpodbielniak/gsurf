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
 *   describe-bindings   search every key binding in effect and run one (0.9.0)
 *   edit-in-editor      edit the focused text field in $EDITOR (0.10.0)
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

typedef struct _GsurfWindow GsurfWindow;
typedef struct _GsurfView GsurfView;

/**
 * gsurf_commands_perform_action: (skip)
 * @window: (nullable): the window
 * @view: (nullable): its active view
 * @action: a #GsurfAction
 *
 * Performs the minibuffer actions of the core (find-file,
 * find-file-new-tab, switch-buffer, list-buffers, kill-buffer, save-page,
 * print-pdf, print, execute-command). Hosts call it after the modules had
 * their turn, so a module can replace one.
 *
 * Returns: %TRUE when @action is one of them (it ran)
 */
gboolean gsurf_commands_perform_action(GsurfWindow *window, GsurfView *view, gint action);

/**
 * gsurf_commands_parse_history_line: (skip)
 * @line: one record of the history file, without its newline
 * @length: the length of @line in bytes, or -1 when it is nul-terminated
 * @uri: (out) (optional) (transfer full): the URI (field 1)
 * @title: (out) (optional) (nullable) (transfer full): the title (field
 *   2), %NULL when the record has none or it is empty
 * @epoch: (out) (optional): the visit time in seconds since the Unix epoch
 *   (field 3), 0 when the record has none
 *
 * Parses one record of the history module's file: "URI", "URI TAB TITLE"
 * (the formats before 0.9.0) or "URI TAB TITLE TAB EPOCH" (since 0.9.0;
 * the title may be empty). A blank line, an empty URI, more than three
 * fields, an epoch that is not a non-negative decimal number, a nul byte
 * or text that is not UTF-8 make the record corrupt; nothing is stored
 * then. A trailing carriage return is ignored.
 *
 * Returns: %TRUE when @line is a record
 *
 * Since: 0.9.0
 */
gboolean gsurf_commands_parse_history_line(const gchar *line, gssize length, gchar **uri,
                                           gchar **title, gint64 *epoch);

/**
 * gsurf_commands_read_history: (skip)
 * @path: (nullable): the history file (the history module's format, see
 *   gsurf_commands_parse_history_line()), %NULL for the default one
 * @limit: the most entries to keep
 *
 * The history, newest first, one candidate per URI (the label is the
 * last title seen, the detail the URI). Corrupt records are skipped. Used
 * by find-file.
 *
 * Returns: (transfer full) (element-type GsurfPromptCandidate): the entries
 */
GPtrArray *gsurf_commands_read_history(const gchar *path, guint limit);

/**
 * gsurf_commands_complete_file: (skip)
 * @input: a path as typed ("~/Down", "/etc/", "./a")
 *
 * File name completion: the entries of the directory @input names whose
 * names start with its last component (ignoring case; hidden ones only
 * when that starts with "."), directories first and ending in "/". The
 * values keep @input's spelling of the directory ("~/Downloads/").
 *
 * Returns: (transfer full) (element-type GsurfPromptCandidate): the entries
 */
GPtrArray *gsurf_commands_complete_file(const gchar *input);

/**
 * gsurf_commands_is_path: (skip)
 * @input: what was typed
 *
 * Returns: whether find-file reads @input as a file: it starts with "/",
 *   "~", "./", "../" or "file://"
 */
gboolean gsurf_commands_is_path(const gchar *input);

/**
 * gsurf_commands_default_file: (skip)
 * @title: (nullable): the page's title
 * @extension: the file name extension ("pdf", "mhtml")
 *
 * The file save-page and print-pdf offer: the title (or "page") made
 * safe for a file name and cut to at most 80 bytes at a character
 * boundary, in the Downloads directory (written with "~" when it is
 * under the home directory).
 *
 * Returns: (transfer full): the path
 *
 * Since: 0.11.2
 */
gchar *gsurf_commands_default_file(const gchar *title, const gchar *extension);

G_END_DECLS

#endif /* GSURF_COMMANDS_H */
