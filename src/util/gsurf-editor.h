/*
 * gsurf-editor.h - Edit text in an external editor
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The text of a page field (the edit-in-editor command, see
 * docs/edit-in-editor.org) is written to a draft file in a private
 * directory, the user's editor runs on it without blocking the browser,
 * and the edited text is read back. A port of lattice's composer editor
 * (lattice-editor.h): the same command resolution, terminal fallback and
 * draft privacy.
 *
 *   - the editor is `editor.command`, else $VISUAL, else $EDITOR, split
 *     with g_shell_parse_argv() and run directly (never a shell);
 *   - an editor that fails within GSURF_EDITOR_TERMINAL_RETRY_US of
 *     starting is a terminal editor without a terminal (vi, nano,
 *     `emacsclient -t`): it runs again inside `editor.terminal`, else
 *     $TERMINAL -e, else the first known terminal on PATH;
 *   - the draft lives in a fresh 0700 directory under $XDG_RUNTIME_DIR
 *     (else the temporary directory), created exclusively with mode 0600
 *     and without following links; every file in that directory (the
 *     draft, swap and backup files) is overwritten with zeros, synced and
 *     removed, then the directory, on every path.
 */

#ifndef GSURF_EDITOR_H
#define GSURF_EDITOR_H

#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct _GsurfConfig GsurfConfig;

/**
 * GSURF_EDITOR_MAX_TEXT:
 *
 * The largest draft read back from the editor, in bytes (1 MiB). A
 * bigger file is refused with %GSURF_EDITOR_ERROR_TOO_LARGE.
 *
 * Since: 0.10.0
 */
#define GSURF_EDITOR_MAX_TEXT (1024 * 1024)

/**
 * GSURF_EDITOR_TERMINAL_RETRY_US:
 *
 * An editor that fails within this many microseconds (2 s) of starting is
 * run again inside a terminal by gsurf_editor_edit_async(): that is what
 * a terminal editor does without one. One that fails later was used, and
 * is not run again.
 *
 * Since: 0.10.0
 */
#define GSURF_EDITOR_TERMINAL_RETRY_US (2 * G_USEC_PER_SEC)

/**
 * GSURF_EDITOR_ERROR:
 *
 * The error domain of gsurf_editor_edit_async() and the command helpers
 * (#GsurfEditorError).
 *
 * Since: 0.10.0
 */
#define GSURF_EDITOR_ERROR (gsurf_editor_error_quark())

/**
 * GsurfEditorError:
 * @GSURF_EDITOR_ERROR_NOT_FOUND: no editor or terminal is configured or
 *   found, or the editor left no draft
 * @GSURF_EDITOR_ERROR_CONFIG: `editor.command` / `editor.terminal` (or
 *   $VISUAL, $EDITOR) cannot be parsed
 * @GSURF_EDITOR_ERROR_IO: the private directory or the draft cannot be
 *   written
 * @GSURF_EDITOR_ERROR_INVALID: the draft is not a regular file or not
 *   UTF-8 text
 * @GSURF_EDITOR_ERROR_TOO_LARGE: the draft is larger than
 *   %GSURF_EDITOR_MAX_TEXT
 * @GSURF_EDITOR_ERROR_FAILED: the editor could not start or exited with
 *   a failure status
 *
 * Errors of #GSURF_EDITOR_ERROR.
 *
 * Since: 0.10.0
 */
typedef enum {
	GSURF_EDITOR_ERROR_NOT_FOUND,
	GSURF_EDITOR_ERROR_CONFIG,
	GSURF_EDITOR_ERROR_IO,
	GSURF_EDITOR_ERROR_INVALID,
	GSURF_EDITOR_ERROR_TOO_LARGE,
	GSURF_EDITOR_ERROR_FAILED
} GsurfEditorError;

/**
 * gsurf_editor_error_quark:
 *
 * Returns: the #GSURF_EDITOR_ERROR quark
 *
 * Since: 0.10.0
 */
GQuark gsurf_editor_error_quark(void);

/**
 * gsurf_editor_get_argv:
 * @config: (nullable): the configuration (`editor.command`)
 * @error: return location for a #GError
 *
 * The editor command as an argument vector: `editor.command`, else
 * $VISUAL, else $EDITOR, parsed with g_shell_parse_argv() (quotes as a
 * shell reads them; nothing else of a shell: `;`, `$(...)` and `|` are
 * plain text). %GSURF_EDITOR_ERROR_NOT_FOUND when none is set,
 * %GSURF_EDITOR_ERROR_CONFIG when the command cannot be parsed.
 *
 * Returns: (transfer full) (array zero-terminated=1) (nullable): the
 *   argument vector (the draft's path is appended when it runs)
 *
 * Since: 0.10.0
 */
gchar **gsurf_editor_get_argv(GsurfConfig *config, GError **error);

/**
 * gsurf_editor_get_terminal_argv:
 * @config: (nullable): the configuration (`editor.terminal`)
 * @error: return location for a #GError
 *
 * The terminal a terminal editor runs in, as the arguments that come
 * before the editor's own: `editor.terminal` taken whole (the program and
 * the flag that precedes the command, e.g. `gst -e`), else $TERMINAL
 * followed by `-e`, else the first of gst, foot, kitty, alacritty,
 * wezterm, gnome-terminal, xterm and xdg-terminal-exec found on PATH,
 * with the arguments it needs to run a command and wait for it. Parsed
 * with g_shell_parse_argv(), never run through a shell.
 * %GSURF_EDITOR_ERROR_NOT_FOUND when there is none,
 * %GSURF_EDITOR_ERROR_CONFIG when `editor.terminal` cannot be parsed.
 *
 * Returns: (transfer full) (array zero-terminated=1) (nullable): the
 *   terminal's argument vector
 *
 * Since: 0.10.0
 */
gchar **gsurf_editor_get_terminal_argv(GsurfConfig *config, GError **error);

/**
 * gsurf_editor_draft_name:
 * @uri: (nullable): the page's URI
 *
 * The draft file's name: the page's host with ".txt" ("github.com.txt"),
 * so the editor's buffer list says where the text comes from. Characters
 * other than ASCII letters, digits, '.', '-' and '_' become '_'; a page
 * without a host (about:blank, file:) gives "draft.txt".
 *
 * Returns: (transfer full): the file name
 *
 * Since: 0.10.0
 */
gchar *gsurf_editor_draft_name(const gchar *uri);

/**
 * gsurf_editor_edit_async:
 * @config: (nullable): the configuration (`editor.command`,
 *   `editor.terminal`)
 * @text: (nullable): the text to edit
 * @draft_name: (nullable): the draft's file name (see
 *   gsurf_editor_draft_name()), %NULL for "draft.txt"; a name with a
 *   '/' or starting with '.' is replaced by "draft.txt"
 * @cancellable: (nullable): a #GCancellable (the editor is not killed;
 *   the draft is still wiped)
 * @callback: (scope async) (closure user_data): completed with gsurf_editor_edit_finish()
 * @user_data: data for @callback
 *
 * Writes @text to a private draft, spawns the editor on it and waits for
 * it to exit without blocking (a #GSubprocess). An editor that fails
 * within %GSURF_EDITOR_TERMINAL_RETRY_US runs again inside a terminal
 * (gsurf_editor_get_terminal_argv()). Once it exited successfully the
 * draft is read back (a regular file, UTF-8, at most
 * %GSURF_EDITOR_MAX_TEXT bytes; exactly one final newline, "\n" or
 * "\r\n", is dropped: the one editors add). The private directory is
 * wiped (every file zeroed, synced and removed) before @callback runs,
 * whatever the outcome.
 *
 * Since: 0.10.0
 */
void gsurf_editor_edit_async(GsurfConfig *config, const gchar *text, const gchar *draft_name,
                             GCancellable *cancellable, GAsyncReadyCallback callback,
                             gpointer user_data);

/**
 * gsurf_editor_edit_finish:
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Finishes gsurf_editor_edit_async().
 *
 * Returns: (transfer full) (nullable): the edited text, or %NULL with
 *   @error set (#GSURF_EDITOR_ERROR)
 *
 * Since: 0.10.0
 */
gchar *gsurf_editor_edit_finish(GAsyncResult *result, GError **error);

/**
 * gsurf_editor_open_file_async:
 * @config: (nullable): the configuration (`editor.command`,
 *   `editor.terminal`)
 * @path: the file to edit in place
 * @cancellable: (nullable): a #GCancellable (the editor is not killed)
 * @callback: (scope async) (closure user_data): completed with gsurf_editor_open_file_finish()
 * @user_data: data for @callback
 *
 * Runs the editor of gsurf_editor_edit_async() (the same command, and the
 * same retry inside a terminal) on @path itself, without blocking, and
 * completes once it exited: no draft, no copy, nothing read back or
 * wiped. The userscripts module edits a script file with it.
 *
 * Since: 0.11.0
 */
void gsurf_editor_open_file_async(GsurfConfig *config, const gchar *path,
                                  GCancellable *cancellable, GAsyncReadyCallback callback,
                                  gpointer user_data);

/**
 * gsurf_editor_open_file_finish:
 * @result: the #GAsyncResult
 * @error: return location for a #GError
 *
 * Finishes gsurf_editor_open_file_async().
 *
 * Returns: %TRUE when the editor exited successfully, %FALSE with @error
 *   set (#GSURF_EDITOR_ERROR) otherwise
 *
 * Since: 0.11.0
 */
gboolean gsurf_editor_open_file_finish(GAsyncResult *result, GError **error);

/**
 * gsurf_editor_strip_final_newline:
 * @text: (inout): a NUL-terminated string, changed in place
 *
 * Drops exactly one final newline ("\n" or "\r\n") from @text: the one
 * most editors add when they save. Further blank lines are kept, since a
 * text field may end with them on purpose.
 *
 * Since: 0.10.0
 */
void gsurf_editor_strip_final_newline(gchar *text);

G_END_DECLS

#endif /* GSURF_EDITOR_H */
