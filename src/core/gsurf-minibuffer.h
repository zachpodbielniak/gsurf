/*
 * gsurf-minibuffer.h - The core minibuffer and echo area of a window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every window has one #GsurfMinibuffer (gsurf_minibuffer_get_for_window()):
 * the state and the keys of the bottom line Emacs users know.
 *
 *   - PROMPT: a #GsurfPromptRequest is open; the minibuffer owns every key
 *     (gsurf_minibuffer_handle_key()), edits the input, completes against
 *     the candidates (orderless matching), moves the selection and
 *     answers the request. In list mode (the buffer list) it moves, marks
 *     and acts instead of editing.
 *   - ECHO: a key sequence is half typed; the keys so far and, for
 *     which-key, every key that may follow with what it does.
 *   - MESSAGE: a short message ("Quit") for a few seconds.
 *   - HIDDEN: nothing to show.
 *
 * The minibuffer does not draw. A renderer follows
 * #GsurfMinibuffer::changed and the getters: the minibuffer module draws
 * GTK widgets and claims the window (gsurf_minibuffer_set_claimed());
 * any window no renderer claims (the --lrg backends, a bare embedder)
 * gets the built-in HTML overlay in its active page. Keys reach the
 * minibuffer from the host's key handler, before anything else (the
 * gsurf binary's on_key_press()). See docs/minibuffer.org.
 */

#ifndef GSURF_MINIBUFFER_H
#define GSURF_MINIBUFFER_H

#include <glib-object.h>

#include "core/gsurf-prompt.h"

G_BEGIN_DECLS

/**
 * GsurfMinibufferState:
 * @GSURF_MINIBUFFER_HIDDEN: nothing shown
 * @GSURF_MINIBUFFER_ECHO: a half-typed key sequence (which-key)
 * @GSURF_MINIBUFFER_MESSAGE: a message
 * @GSURF_MINIBUFFER_PROMPT: a request is open
 *
 * What the minibuffer shows.
 */
typedef enum {
	GSURF_MINIBUFFER_HIDDEN,
	GSURF_MINIBUFFER_ECHO,
	GSURF_MINIBUFFER_MESSAGE,
	GSURF_MINIBUFFER_PROMPT
} GsurfMinibufferState;

/**
 * GSURF_MINIBUFFER_MESSAGE_MS:
 *
 * How long a message stays.
 */
#define GSURF_MINIBUFFER_MESSAGE_MS 3000

/**
 * GSURF_MINIBUFFER_ROWS:
 *
 * How many matches a minibuffer shows at once by default, as szzl's
 * completion box (the minibuffer module's max_rows option changes it).
 */
#define GSURF_MINIBUFFER_ROWS 8

/**
 * GSURF_MINIBUFFER_LABEL_CHARS:
 *
 * The most cells the label column of the matches takes by default. The
 * column is as wide as the longest label shown (vertico + marginalia),
 * at most this and half the window; the detail follows it, dimmed. A
 * fixed width of 32 before 0.9.0.
 */
#define GSURF_MINIBUFFER_LABEL_CHARS 48

/**
 * GSURF_MINIBUFFER_WHICH_KEY_DESC_CHARS:
 *
 * The most cells a which-key description takes by default before it is
 * cut with an ellipsis, so one long description cannot take a column of
 * its own.
 *
 * Since: 0.9.0
 */
#define GSURF_MINIBUFFER_WHICH_KEY_DESC_CHARS 32

/**
 * GSURF_MINIBUFFER_COLUMN_GAP:
 *
 * The cells between two which-key columns by default.
 *
 * Since: 0.9.0
 */
#define GSURF_MINIBUFFER_COLUMN_GAP 3

#define GSURF_TYPE_MINIBUFFER (gsurf_minibuffer_get_type())

G_DECLARE_FINAL_TYPE(GsurfMinibuffer, gsurf_minibuffer, GSURF, MINIBUFFER, GObject)

/**
 * gsurf_minibuffer_new:
 * @window: (nullable): the window it belongs to (weak); %NULL for a
 *   minibuffer of its own (tests)
 *
 * Returns: (transfer full): a new, hidden minibuffer
 */
GsurfMinibuffer *gsurf_minibuffer_new(GsurfWindow *window);

/**
 * gsurf_minibuffer_get_for_window:
 * @window: a window
 *
 * Returns: (transfer none): @window's minibuffer, created on first use
 */
GsurfMinibuffer *gsurf_minibuffer_get_for_window(GsurfWindow *window);

/**
 * gsurf_minibuffer_lookup:
 * @window: a window
 *
 * Returns: (transfer none) (nullable): @window's minibuffer if it has one
 */
GsurfMinibuffer *gsurf_minibuffer_lookup(GsurfWindow *window);

/**
 * gsurf_minibuffer_get_window:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none) (nullable): its window
 */
GsurfWindow *gsurf_minibuffer_get_window(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_read:
 * @self: a #GsurfMinibuffer
 * @request: the request to show
 *
 * Opens @request (an open one is cancelled first), takes the window's
 * key grab, and shows its prompt, initial input and candidates.
 */
void gsurf_minibuffer_read(GsurfMinibuffer *self, GsurfPromptRequest *request);

/**
 * gsurf_minibuffer_echo:
 * @self: a #GsurfMinibuffer
 * @sequence: (nullable): the keys so far, %NULL to close the echo area
 * @continuations: (nullable) (element-type GsurfKeymapEntry): what may follow
 *
 * Shows a half-typed key sequence. Ignored while a prompt is open.
 */
void gsurf_minibuffer_echo(GsurfMinibuffer *self, const gchar *sequence,
                           GPtrArray *continuations);

/**
 * gsurf_minibuffer_message:
 * @self: a #GsurfMinibuffer
 * @text: the message
 *
 * Shows @text for %GSURF_MINIBUFFER_MESSAGE_MS. With a prompt open it
 * shows beside the input ("[No match]") instead.
 */
void gsurf_minibuffer_message(GsurfMinibuffer *self, const gchar *text);

/**
 * gsurf_minibuffer_handle_key:
 * @self: a #GsurfMinibuffer
 * @keyval: a GDK keyval
 * @state: a #GsurfKeyMod mask
 *
 * Feeds a key to an open prompt. Every key is the prompt's while it is
 * open (unknown modified keys are ignored).
 *
 *   - editing: printable keys, DEL, Delete / C-d, Left / C-b, Right / C-f,
 *     Home / C-a, End / C-e, C-k (to end), C-u (whole line), C-w / M-DEL
 *     (word back), C-y (yank: paste the clipboard)
 *   - completion: TAB (the longest common prefix of the matches, or the
 *     only match), C-n / Down, C-p / Up, M-< / M->, Page_Down / Page_Up
 *   - answer: RET (the selected match, or the input when nothing
 *     matches and no match is required), M-RET / C-j (the input as
 *     typed), C-g / ESC (cancel)
 *   - list mode: n / j / C-n / Down, p / k / C-p / Up, d (mark), u
 *     (unmark), x (act on the marks: "kill"), RET / o (choose), q / C-g /
 *     ESC (close)
 *
 * Returns: %TRUE when a prompt is open (the key was the minibuffer's)
 */
gboolean gsurf_minibuffer_handle_key(GsurfMinibuffer *self, guint keyval, guint state);

/**
 * gsurf_minibuffer_cancel:
 * @self: a #GsurfMinibuffer
 *
 * Cancels an open prompt (a click in the page, the window closing).
 */
void gsurf_minibuffer_cancel(GsurfMinibuffer *self);

/* --- State, for renderers and tests --- */

GsurfMinibufferState gsurf_minibuffer_get_state(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_request:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none) (nullable): the open request
 */
GsurfPromptRequest *gsurf_minibuffer_get_request(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_input:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none): the input typed so far
 */
const gchar *gsurf_minibuffer_get_input(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_set_input:
 * @self: a #GsurfMinibuffer
 * @input: the new input; the cursor goes to its end
 */
void gsurf_minibuffer_set_input(GsurfMinibuffer *self, const gchar *input);

/**
 * gsurf_minibuffer_get_cursor:
 * @self: a #GsurfMinibuffer
 *
 * Returns: the cursor position in characters
 */
guint gsurf_minibuffer_get_cursor(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_matches:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none) (element-type GsurfPromptCandidate): the
 *   candidates matching the input, in order
 */
GPtrArray *gsurf_minibuffer_get_matches(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_selected:
 * @self: a #GsurfMinibuffer
 *
 * Returns: the selected match, -1 when nothing matches
 */
gint gsurf_minibuffer_get_selected(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_is_marked:
 * @self: a #GsurfMinibuffer
 * @index: a match
 *
 * Returns: whether the match is marked (list mode)
 */
gboolean gsurf_minibuffer_is_marked(GsurfMinibuffer *self, guint index);

/**
 * gsurf_minibuffer_get_echo_sequence:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none) (nullable): the keys of a half-typed sequence
 */
const gchar *gsurf_minibuffer_get_echo_sequence(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_echo_entries:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none) (nullable) (element-type GsurfKeymapEntry):
 *   what may follow (which-key), %NULL while only the keys are echoed
 */
GPtrArray *gsurf_minibuffer_get_echo_entries(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_hints:
 * @self: a #GsurfMinibuffer
 *
 * The key hints a renderer draws under the status line, szzl style
 * ("key what-it-does" pairs): in a prompt its keys (RET, TAB, C-j/C-k,
 * M-RET, C-g), in a buffer list the list's keys, and while a key
 * sequence is half typed the keys that may follow it (the echo entries,
 * each labelled tersely by its binding's label, else the command it
 * runs, else "+prefix", as which-key does). Empty otherwise. Each
 * entry's label (gsurf_keymap_entry_describe()) is what the key does.
 *
 * Returns: (transfer none) (element-type GsurfKeymapEntry): the hints,
 *   valid until the next #GsurfMinibuffer::changed
 */
GPtrArray *gsurf_minibuffer_get_hints(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_get_message:
 * @self: a #GsurfMinibuffer
 *
 * Returns: (transfer none) (nullable): the message shown
 */
const gchar *gsurf_minibuffer_get_message(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_set_claimed:
 * @self: a #GsurfMinibuffer
 * @claimed: whether a renderer draws this minibuffer
 *
 * A renderer (the minibuffer module) claims the minibuffers it draws;
 * the others get the HTML overlay.
 */
void     gsurf_minibuffer_set_claimed(GsurfMinibuffer *self, gboolean claimed);
gboolean gsurf_minibuffer_get_claimed(GsurfMinibuffer *self);

/**
 * gsurf_minibuffer_render_json:
 * @self: a #GsurfMinibuffer
 *
 * The state as JSON, what the HTML overlay draws (and what a renderer in
 * another process may use): {state, prompt, input, cursor, matches:
 * [{label, detail, color, marked, label_hl, detail_hl}], selected, list, sequence, entries:
 * [{key, description, prefix}], hints: [{key, description, prefix}],
 * message}.
 *
 * Returns: (transfer full): the JSON text
 */
gchar *gsurf_minibuffer_render_json(GsurfMinibuffer *self);

G_END_DECLS

#endif /* GSURF_MINIBUFFER_H */
