/*
 * gsurf-edit-field.h - Edit the focused page field in an external editor
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The edit-in-editor command (since 0.10.0, docs/edit-in-editor.org):
 * the page's focused text field (a text-like <input>, a <textarea> or a
 * contenteditable element, through open shadow roots and same-origin
 * frames) is read, its text edited in the user's editor (util/gsurf-editor.h)
 * and written back into the same element, with the input and change
 * events a page (and a framework such as React) listens for. The element
 * is remembered in an isolated script world, so the text goes back into
 * it even when the focus moved meanwhile; when it is gone the text is put
 * on the clipboard instead.
 */

#ifndef GSURF_EDIT_FIELD_H
#define GSURF_EDIT_FIELD_H

#include <gio/gio.h>

G_BEGIN_DECLS

typedef struct _GsurfView GsurfView;
typedef struct _GsurfWindow GsurfWindow;

/**
 * GSURF_EDIT_FIELD_WORLD:
 *
 * The script world edit-in-editor remembers fields in: the page cannot
 * read or change what is kept there.
 *
 * Since: 0.10.0
 */
#define GSURF_EDIT_FIELD_WORLD "gsurf-edit-in-editor"

/**
 * GSURF_EDIT_FIELD_ERROR:
 *
 * The error domain of gsurf_edit_field_in_editor_finish() for what is
 * wrong with the page's field (#GsurfEditFieldError). The editor's own
 * failures are #GSURF_EDITOR_ERROR.
 *
 * Since: 0.10.0
 */
#define GSURF_EDIT_FIELD_ERROR (gsurf_edit_field_error_quark())

/**
 * GsurfEditFieldError:
 * @GSURF_EDIT_FIELD_ERROR_NO_FIELD: no text field has the focus ("No text
 *   field focused")
 * @GSURF_EDIT_FIELD_ERROR_BUSY: the focused field is already open in an
 *   editor ("Already editing this field")
 * @GSURF_EDIT_FIELD_ERROR_CROSS_ORIGIN: the focus is inside a frame of
 *   another origin, which the browser's scripts cannot reach
 * @GSURF_EDIT_FIELD_ERROR_READ_ONLY: the focused field is read-only or
 *   disabled
 * @GSURF_EDIT_FIELD_ERROR_PAGE: the page could not be asked (no script
 *   support, the web process went away)
 * @GSURF_EDIT_FIELD_ERROR_LOST: the field is gone and the text could not
 *   be put on the clipboard either (the tab was closed)
 *
 * Errors of #GSURF_EDIT_FIELD_ERROR.
 *
 * Since: 0.10.0
 */
typedef enum {
	GSURF_EDIT_FIELD_ERROR_NO_FIELD,
	GSURF_EDIT_FIELD_ERROR_BUSY,
	GSURF_EDIT_FIELD_ERROR_CROSS_ORIGIN,
	GSURF_EDIT_FIELD_ERROR_READ_ONLY,
	GSURF_EDIT_FIELD_ERROR_PAGE,
	GSURF_EDIT_FIELD_ERROR_LOST
} GsurfEditFieldError;

/**
 * gsurf_edit_field_error_quark:
 *
 * Returns: the #GSURF_EDIT_FIELD_ERROR quark
 *
 * Since: 0.10.0
 */
GQuark gsurf_edit_field_error_quark(void);

/**
 * gsurf_edit_field_in_editor_async:
 * @view: the view whose focused field to edit
 * @window: (nullable): the window whose echo area reports (%NULL: the
 *   active window)
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (closure user_data) (nullable): called when the edit is over
 * @user_data: data for @callback
 *
 * Edits the focused text field of @view in the external editor (the
 * edit-in-editor command): reads its text, runs the editor on a private
 * draft (gsurf_editor_edit_async(), with the default #GsurfConfig's
 * `editor.command` and `editor.terminal`) without blocking, and writes
 * the edited text back into the same element: `<input>` and `<textarea>`
 * through the native value setter followed by `input` and `change`
 * events, contenteditable by selecting its contents and inserting the
 * text as typing would (execCommand("insertText"), which fires
 * `beforeinput`/`input` and keeps the page's undo). When the element is
 * gone the text goes to the clipboard. Every outcome is also reported in
 * @window's echo area (gsurf_prompt_message()).
 *
 * Since: 0.10.0
 */
void gsurf_edit_field_in_editor_async(GsurfView *view, GsurfWindow *window,
                                      GCancellable *cancellable, GAsyncReadyCallback callback,
                                      gpointer user_data);

/**
 * gsurf_edit_field_in_editor_finish:
 * @result: the #GAsyncResult
 * @copied: (out) (optional): set to %TRUE when the field was gone and the
 *   text was put on the clipboard instead of into it
 * @error: return location for a #GError
 *
 * Finishes gsurf_edit_field_in_editor_async().
 *
 * Returns: %TRUE when the edited text was written back (or, with
 *   @copied, put on the clipboard); %FALSE with @error set
 *   (#GSURF_EDIT_FIELD_ERROR or #GSURF_EDITOR_ERROR) otherwise
 *
 * Since: 0.10.0
 */
gboolean gsurf_edit_field_in_editor_finish(GAsyncResult *result, gboolean *copied,
                                           GError **error);

G_END_DECLS

#endif /* GSURF_EDIT_FIELD_H */
