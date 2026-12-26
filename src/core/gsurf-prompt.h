/*
 * gsurf-prompt.h - Minibuffer requests: completing-read for gsurf
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A #GsurfPromptRequest asks the user for one value, Emacs
 * completing-read style: a prompt ("Find file: "), initial text, and
 * candidates (a fixed list, or a completer that computes them from the
 * input, as file name completion does). Whoever shows it answers with
 * gsurf_prompt_request_finish() or gsurf_prompt_request_cancel(), and the
 * request emits #GsurfPromptRequest::finished once.
 *
 * gsurf_prompt_read() hands a request to the first prompt provider that
 * takes it: one an embedder set (gsurf_prompt_set_provider(): cmacs shows
 * its own minibuffer), then active modules implementing
 * #GsurfPromptProvider, then the core minibuffer (gsurf-minibuffer.h),
 * which every host has. The same chain shows the echo area (the keys of
 * a half-typed sequence and what may follow) and messages.
 *
 * See docs/minibuffer.org.
 */

#ifndef GSURF_PROMPT_H
#define GSURF_PROMPT_H

#include <glib-object.h>

G_BEGIN_DECLS

typedef struct _GsurfWindow GsurfWindow;

/* ------------------------------------------------------------------ */
/* Candidates                                                          */
/* ------------------------------------------------------------------ */

#define GSURF_TYPE_PROMPT_CANDIDATE (gsurf_prompt_candidate_get_type())

/**
 * GsurfPromptCandidate:
 * @label: what the list shows and matching looks at ("GNU Emacs")
 * @detail: (nullable): a second, dimmer column, also matched
 *   ("https://www.gnu.org/software/emacs/")
 * @value: what choosing it returns (a URI, a path, a view id)
 * @color: (nullable): an accent colour ("#89b4fa"; a container's)
 *
 * One completion candidate.
 */
typedef struct {
	gchar *label;
	gchar *detail;
	gchar *value;
	gchar *color;
} GsurfPromptCandidate;

GType gsurf_prompt_candidate_get_type(void) G_GNUC_CONST;

/**
 * gsurf_prompt_candidate_new:
 * @label: the label
 * @detail: (nullable): the detail
 * @value: (nullable): the value; %NULL: the label
 * @color: (nullable): an accent colour
 *
 * Returns: (transfer full): a new candidate
 */
GsurfPromptCandidate *gsurf_prompt_candidate_new(const gchar *label, const gchar *detail,
                                                 const gchar *value, const gchar *color);
GsurfPromptCandidate *gsurf_prompt_candidate_copy(const GsurfPromptCandidate *candidate);
void                  gsurf_prompt_candidate_free(GsurfPromptCandidate *candidate);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfPromptCandidate, gsurf_prompt_candidate_free)

/**
 * gsurf_prompt_fuzzy_match:
 * @text: (nullable): the text to search
 * @pattern: (nullable): the characters to find
 * @positions: (nullable) (element-type guint): appended with the
 *   character offsets in @text of the matched characters
 *
 * Fuzzy matching, as fzf: @pattern matches when its characters occur
 * in @text in order, ignoring case, with anything between them ("dl"
 * matches "Downloads", "gsr" matches "gsurf-prompt.c"). The score
 * rewards characters at the start of a word (the text's start, after a
 * separator such as "/", ".", "-", "_" or a space, a capital after a
 * lower-case letter) and runs of consecutive characters, and costs a
 * little per skipped character, so the tightest, most word-like match
 * scores highest.
 *
 * Returns: the score (above 0), 0 for an empty @pattern, or -1 when
 *   @pattern does not match (or @text is %NULL)
 */
gint gsurf_prompt_fuzzy_match(const gchar *text, const gchar *pattern, GArray *positions);

/**
 * gsurf_prompt_filter:
 * @candidates: (element-type GsurfPromptCandidate): the candidates
 * @input: (nullable): what the user typed
 *
 * Orderless fuzzy matching: @input is split on spaces into terms, and a
 * candidate matches when every term matches fuzzily (see
 * gsurf_prompt_fuzzy_match()) its label or its detail, in any order. An
 * empty input matches everything, in order. Otherwise the matches are
 * ranked: the label equal to the input first, then labels starting with
 * it, then candidates whose label matches every term, then those that
 * match only through their detail; by score within each rank (a match
 * in the detail counts half), then the shorter label, then the original
 * order.
 *
 * Returns: (transfer full) (element-type guint): indices into
 *   @candidates of the matches
 */
GArray *gsurf_prompt_filter(GPtrArray *candidates, const gchar *input);

/**
 * gsurf_prompt_match_positions:
 * @text: (nullable): a label or a detail
 * @input: (nullable): what the user typed
 *
 * The characters of @text that @input matched, for highlighting: each
 * space-separated term of @input that matches @text fuzzily marks its
 * characters; a term that does not, but holds a "/", is tried again
 * from after its last "/" (how file names complete: "~/dl" against
 * "Downloads/").
 *
 * Returns: (transfer full) (element-type guint): the character offsets,
 *   ascending, without repeats; empty when nothing matched
 */
GArray *gsurf_prompt_match_positions(const gchar *text, const gchar *input);

/* ------------------------------------------------------------------ */
/* Requests                                                            */
/* ------------------------------------------------------------------ */

/**
 * GsurfPromptCategory:
 * @GSURF_PROMPT_CATEGORY_TEXT: free text
 * @GSURF_PROMPT_CATEGORY_URL: a URL or words to search for (find-file)
 * @GSURF_PROMPT_CATEGORY_FILE: a file name (save-page, print-pdf)
 * @GSURF_PROMPT_CATEGORY_BUFFER: a tab (switch-buffer, kill-buffer)
 * @GSURF_PROMPT_CATEGORY_COMMAND: a command (M-x)
 *
 * What a request asks for; an embedder picks its completion style by it
 * (cmacs: read-file-name for FILE, read-buffer for BUFFER).
 */
typedef enum {
	GSURF_PROMPT_CATEGORY_TEXT,
	GSURF_PROMPT_CATEGORY_URL,
	GSURF_PROMPT_CATEGORY_FILE,
	GSURF_PROMPT_CATEGORY_BUFFER,
	GSURF_PROMPT_CATEGORY_COMMAND
} GsurfPromptCategory;

GType gsurf_prompt_category_get_type(void) G_GNUC_CONST;
#define GSURF_TYPE_PROMPT_CATEGORY (gsurf_prompt_category_get_type())

/**
 * GsurfPromptCompleter:
 * @input: what the user typed
 * @user_data: (closure): data given to gsurf_prompt_request_set_completer()
 *
 * Computes the candidates for @input (a file name completer lists the
 * directory @input names). Called on every change of the input.
 *
 * Returns: (transfer full) (element-type GsurfPromptCandidate): the
 *   candidates
 */
typedef GPtrArray *(*GsurfPromptCompleter) (const gchar *input, gpointer user_data);

#define GSURF_TYPE_PROMPT_REQUEST (gsurf_prompt_request_get_type())

G_DECLARE_FINAL_TYPE(GsurfPromptRequest, gsurf_prompt_request, GSURF, PROMPT_REQUEST, GObject)

/**
 * gsurf_prompt_request_new:
 * @prompt: the prompt ("Find file: ")
 * @category: what is asked for
 *
 * Returns: (transfer full): a new request with no candidates
 */
GsurfPromptRequest *gsurf_prompt_request_new(const gchar *prompt, GsurfPromptCategory category);

const gchar         *gsurf_prompt_request_get_prompt(GsurfPromptRequest *self);
GsurfPromptCategory  gsurf_prompt_request_get_category(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_set_initial:
 * @self: a #GsurfPromptRequest
 * @initial: (nullable): text the input starts with ("~/Downloads/")
 */
void         gsurf_prompt_request_set_initial(GsurfPromptRequest *self, const gchar *initial);
const gchar *gsurf_prompt_request_get_initial(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_set_require_match:
 * @self: a #GsurfPromptRequest
 * @require_match: whether only a candidate is an answer (kill-buffer);
 *   otherwise the typed text is one too (find-file)
 */
void     gsurf_prompt_request_set_require_match(GsurfPromptRequest *self, gboolean require_match);
gboolean gsurf_prompt_request_get_require_match(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_set_prefer_input:
 * @self: a #GsurfPromptRequest
 * @prefer_input: whether RET answers with the text as it is written
 *   until the user selects a candidate (the name of a file to write);
 *   %FALSE by default: RET answers with the best match
 *
 * With it no candidate is selected at first or after an edit; C-n and
 * C-p select one (and C-p above the first goes back to the text), TAB
 * completes the text as ever. An embedder that asks with a completing
 * read of its own should not let a match replace the text either.
 *
 * Since: 0.11.3
 */
void     gsurf_prompt_request_set_prefer_input(GsurfPromptRequest *self, gboolean prefer_input);

/**
 * gsurf_prompt_request_get_prefer_input:
 * @self: a #GsurfPromptRequest
 *
 * Returns: whether RET answers with the written text unless a candidate
 *   was selected (gsurf_prompt_request_set_prefer_input())
 *
 * Since: 0.11.3
 */
gboolean gsurf_prompt_request_get_prefer_input(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_set_list_mode:
 * @self: a #GsurfPromptRequest
 * @list_mode: whether this is a buffer list (ibuffer): no input line;
 *   keys move, mark (d) and act on the marked candidates (x), and
 *   RET chooses
 */
void     gsurf_prompt_request_set_list_mode(GsurfPromptRequest *self, gboolean list_mode);
gboolean gsurf_prompt_request_get_list_mode(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_set_list_marks:
 * @self: a #GsurfPromptRequest
 * @marks: whether the buffer list marks rows (d marks, u and U unmark,
 *   x kills the marked rows); %TRUE by default
 *
 * A list whose rows cannot be marked (the site-settings list) turns
 * marking off: d, u, U and x then do nothing unless the request binds
 * them (gsurf_prompt_request_add_list_key()), and the hint line does not
 * name them.
 *
 * Since: 0.11.0
 */
void gsurf_prompt_request_set_list_marks(GsurfPromptRequest *self, gboolean marks);

/**
 * gsurf_prompt_request_get_list_marks:
 * @self: a #GsurfPromptRequest
 *
 * Returns: whether the buffer list marks rows
 *   (gsurf_prompt_request_set_list_marks())
 *
 * Since: 0.11.0
 */
gboolean gsurf_prompt_request_get_list_marks(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_add_candidate:
 * @self: a #GsurfPromptRequest
 * @candidate: (transfer full): a candidate
 *
 * Appends a fixed candidate.
 */
void gsurf_prompt_request_add_candidate(GsurfPromptRequest *self, GsurfPromptCandidate *candidate);

/**
 * gsurf_prompt_request_set_candidates:
 * @self: a #GsurfPromptRequest
 * @candidates: (transfer none) (element-type GsurfPromptCandidate): the
 *   candidates; copied
 *
 * Replaces the fixed candidates (a buffer list after a kill, a download
 * list as the downloads progress) and emits
 * #GsurfPromptRequest::candidates-changed, so an open minibuffer shows
 * them at once (since 0.9.0).
 */
void gsurf_prompt_request_set_candidates(GsurfPromptRequest *self, GPtrArray *candidates);

/**
 * gsurf_prompt_request_set_selected:
 * @self: a #GsurfPromptRequest
 * @index: the fixed candidate selected at first (the current buffer)
 */
void  gsurf_prompt_request_set_selected(GsurfPromptRequest *self, guint index);
guint gsurf_prompt_request_get_selected(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_set_completer:
 * @self: a #GsurfPromptRequest
 * @completer: (scope notified) (closure user_data) (destroy destroy): computes
 *   candidates from the input; replaces the fixed ones while it is set
 * @user_data: data for @completer
 * @destroy: (nullable): frees @user_data
 */
void gsurf_prompt_request_set_completer(GsurfPromptRequest *self, GsurfPromptCompleter completer,
                                        gpointer user_data, GDestroyNotify destroy);

/**
 * gsurf_prompt_request_get_candidates:
 * @self: a #GsurfPromptRequest
 * @input: (nullable): the input, for a completer
 *
 * The candidates for @input: the completer's, or the fixed ones.
 *
 * Returns: (transfer full) (element-type GsurfPromptCandidate): the
 *   candidates (not filtered by @input; see gsurf_prompt_filter())
 */
GPtrArray *gsurf_prompt_request_get_candidates(GsurfPromptRequest *self, const gchar *input);

/**
 * gsurf_prompt_request_has_completer:
 * @self: a #GsurfPromptRequest
 *
 * Returns: whether candidates come from a completer (they then follow the
 *   input as a whole: no filtering by gsurf_prompt_filter())
 */
gboolean gsurf_prompt_request_has_completer(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_finish:
 * @self: a #GsurfPromptRequest
 * @value: the answer
 *
 * Answers the request: emits #GsurfPromptRequest::finished with @value.
 * Only the first finish or cancel counts.
 */
void gsurf_prompt_request_finish(GsurfPromptRequest *self, const gchar *value);

/**
 * gsurf_prompt_request_cancel:
 * @self: a #GsurfPromptRequest
 *
 * Gives up (C-g): emits #GsurfPromptRequest::finished with %NULL.
 */
void gsurf_prompt_request_cancel(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_is_finished:
 * @self: a #GsurfPromptRequest
 *
 * Returns: whether it was answered or cancelled
 */
gboolean gsurf_prompt_request_is_finished(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_touch:
 * @self: a #GsurfPromptRequest
 *
 * To be called by whoever feeds @self keys or text. Inside the remote
 * scope (gsurf_remote_enter()) it marks the request as a program's: its
 * answer runs in the remote scope from then on, whoever gives it, so a
 * command it runs obeys the secret hold. Creating and reading a request
 * inside the scope marks it too.
 *
 * Since: 0.11.3
 */
void gsurf_prompt_request_touch(GsurfPromptRequest *self);

/**
 * gsurf_prompt_request_act:
 * @self: a #GsurfPromptRequest
 * @action: the action ("kill")
 * @values: (array zero-terminated=1): the values of the marked candidates
 *
 * A buffer list's action on marked candidates (x): emits
 * #GsurfPromptRequest::action. The request stays open.
 */
void gsurf_prompt_request_act(GsurfPromptRequest *self, const gchar *action,
                              const gchar *const *values);

/* ------------------------------------------------------------------ */
/* Showing requests                                                    */
/* ------------------------------------------------------------------ */

/**
 * gsurf_prompt_request_add_list_key:
 * @self: a #GsurfPromptRequest
 * @key: a key as gsurf names it ("e", "RET", "C-d")
 * @action: (nullable): the action #GsurfPromptRequest::action reports
 *   ("edit"), or %NULL to unbind @key (it gets its built-in meaning back)
 * @label: (nullable): its hint ("edit"); %NULL: @action
 *
 * Binds @key in a list-mode request (gsurf_prompt_request_set_list_mode())
 * to @action: pressing it emits #GsurfPromptRequest::action with @action
 * and the values of the marked candidates, or of the selected one when
 * none is marked, and the list stays open. It takes precedence over the
 * list's own keys (RET, d, u, x, ...), and the hint line shows it. A
 * provider that has no list keys (an embedder's) ignores it. Binding a
 * key again replaces its action. The site-settings list binds RET and
 * SPC to "cycle" and d to "reset" this way; the userscripts list binds
 * RET, e, x and u.
 *
 * Since: 0.11.0
 */
void gsurf_prompt_request_add_list_key(GsurfPromptRequest *self, const gchar *key,
                                       const gchar *action, const gchar *label);

/**
 * gsurf_prompt_request_get_list_key_action:
 * @self: a #GsurfPromptRequest
 * @key: (nullable): a key
 *
 * Returns: (transfer none) (nullable): the action gsurf_prompt_request_add_list_key()
 *   bound to @key, or %NULL
 *
 * Since: 0.11.0
 */
const gchar *gsurf_prompt_request_get_list_key_action(GsurfPromptRequest *self,
                                                      const gchar *key);

/**
 * gsurf_prompt_request_get_list_key_label:
 * @self: a #GsurfPromptRequest
 * @key: (nullable): a key
 *
 * Returns: (transfer none) (nullable): the hint of the key bound with
 *   gsurf_prompt_request_add_list_key(), or %NULL
 *
 * Since: 0.11.0
 */
const gchar *gsurf_prompt_request_get_list_key_label(GsurfPromptRequest *self,
                                                     const gchar *key);

/**
 * gsurf_prompt_request_dup_list_keys:
 * @self: a #GsurfPromptRequest
 *
 * Returns: (transfer full) (array zero-terminated=1): the keys bound with
 *   gsurf_prompt_request_add_list_key(), in the order they were first bound
 *
 * Since: 0.11.0
 */
gchar **gsurf_prompt_request_dup_list_keys(GsurfPromptRequest *self);

/**
 * gsurf_prompt_set_provider:
 * @provider: (nullable): an object implementing #GsurfPromptProvider, or
 *   %NULL to go back to the modules and the core minibuffer
 *
 * The embedder's prompt provider, asked before any module and the core
 * minibuffer: an embedder with its own minibuffer (cmacs) sets it once.
 * A reference is kept.
 */
void gsurf_prompt_set_provider(GObject *provider);

/**
 * gsurf_prompt_get_provider:
 *
 * Returns: (transfer none) (nullable): the embedder's provider
 */
GObject *gsurf_prompt_get_provider(void);

/**
 * gsurf_prompt_read:
 * @window: (nullable): the window to ask in; %NULL for the active one
 * @request: the request
 *
 * Shows @request with the first provider that takes it. The answer comes
 * through #GsurfPromptRequest::finished; a request no provider takes
 * (no window) is cancelled at once.
 */
void gsurf_prompt_read(GsurfWindow *window, GsurfPromptRequest *request);

/**
 * gsurf_prompt_echo:
 * @window: (nullable): the window
 * @sequence: (nullable): the keys typed so far ("C-x"), %NULL to close
 *   the echo area
 * @continuations: (nullable) (element-type GsurfKeymapEntry): what may
 *   follow; %NULL: echo only @sequence
 *
 * Shows the echo area of a half-typed key sequence (which-key).
 */
void gsurf_prompt_echo(GsurfWindow *window, const gchar *sequence, GPtrArray *continuations);

/**
 * gsurf_prompt_message:
 * @window: (nullable): the window
 * @text: a short message ("Quit", "Saved ~/page.mhtml")
 *
 * Shows @text in the echo area for a few seconds.
 */
void gsurf_prompt_message(GsurfWindow *window, const gchar *text);

/**
 * gsurf_prompt_follow_keymap: (skip)
 * @keymaps: (type GsurfKeymapManager): a keymap manager
 *
 * Shows @keymaps' pending sequences and messages through
 * gsurf_prompt_echo() and gsurf_prompt_message(). The module manager
 * does this for the default keymap manager when it is created.
 */
void gsurf_prompt_follow_keymap(gpointer keymaps);

G_END_DECLS

#endif /* GSURF_PROMPT_H */
