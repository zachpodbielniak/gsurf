/*
 * gsurf-minibuffer.c - The core minibuffer and echo area of a window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Layout of this file:
 *   1. the object, its window and the state getters;
 *   2. the input line (UTF-8 aware editing) and the matches;
 *   3. opening and answering requests, echo and messages;
 *   4. keys (by their canonical names, gsurf-keyseq.h);
 *   5. JSON for renderers, and the HTML overlay for windows no renderer
 *      claims.
 */

#include "core/gsurf-minibuffer.h"

#include "gsurf-enums.h"
#include "config/gsurf-keymap.h"
#include "core/gsurf-view.h"
#include "util/gsurf-columns.h"
#include "util/gsurf-keyseq.h"
#include "window/gsurf-window.h"

#include <json-glib/json-glib.h>
#include <string.h>

/* How many matches Page_Down / Page_Up move by. */
#define PAGE_STEP 10

#define WINDOW_DATA_KEY "gsurf-minibuffer"

/* ================================================================== */
/* 1. The object                                                       */
/* ================================================================== */

struct _GsurfMinibuffer
{
	GObject             parent_instance;

	GsurfWindow        *window;      /* weak */
	gboolean            claimed;
	GsurfMinibufferState state;

	/* PROMPT */
	GsurfPromptRequest *request;
	gulong              finished_handler;
	gulong              candidates_handler; /* "candidates-changed" (0.9.0) */
	GString            *input;
	guint               cursor;      /* characters */
	GPtrArray          *matches;     /* GsurfPromptCandidate*, owned */
	gint                selected;
	GHashTable         *marks;       /* candidate value (gchar*) set */

	/* ECHO */
	gchar              *sequence;
	GPtrArray          *entries;     /* GsurfKeymapEntry*, owned, or NULL */

	/* The key hints under the status line: the prompt's keys, or the
	 * keys that may follow a half-typed sequence (szzl's hint line). */
	GPtrArray          *hints;       /* GsurfKeymapEntry*, owned */

	/* MESSAGE (also beside an open prompt) */
	gchar              *message;
	guint               message_id;

	/* The HTML overlay: the view it was last drawn in. */
	GsurfView          *overlay_view; /* weak */
};

G_DEFINE_FINAL_TYPE(GsurfMinibuffer, gsurf_minibuffer, G_TYPE_OBJECT)

enum {
	SIG_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

static void render_overlay(GsurfMinibuffer *self);

/* The keys of a prompt and of a buffer list, as the hint line names them:
 * { key, what it does }. */
static const gchar *const prompt_hints[][2] = {
	{ "RET",     "accept" },
	{ "TAB",     "complete" },
	{ "C-j/C-k", "move" },
	{ "M-RET",   "as typed" },
	{ "C-g",     "cancel" },
};

static const gchar *const list_hints[][2] = {
	{ "RET", "choose" },
	{ "j/k", "move" },
	{ "d",   "mark" },
	{ "u",   "unmark" },
	{ "x",   "kill marked" },
	{ "q",   "quit" },
};

/* A hint: a keymap entry with only a key and a label. */
static GsurfKeymapEntry *
hint_new(const gchar *key, const gchar *label)
{
	GsurfKeymapEntry *e = g_new0(GsurfKeymapEntry, 1);

	e->sequence = g_strdup(key);
	e->key = g_strdup(key);
	e->label = g_strdup(label);
	return e;
}

/* which-key's order of two hints (gsurf_columns_key_compare()). */
static gint
compare_hints(gconstpointer a, gconstpointer b)
{
	return gsurf_columns_key_compare(((const GsurfKeymapEntry *)a)->key,
		((const GsurfKeymapEntry *)b)->key);
}

/* Rebuild the hint line for the state: the prompt's or the list's keys,
 * the continuations of a half-typed sequence, or nothing. */
static void
update_hints(GsurfMinibuffer *self)
{
	guint i;

	g_ptr_array_set_size(self->hints, 0);
	if (self->state == GSURF_MINIBUFFER_PROMPT) {
		gboolean list = gsurf_prompt_request_get_list_mode(self->request);
		const gchar *const (*table)[2] = list ? list_hints : prompt_hints;
		guint n = list ? G_N_ELEMENTS(list_hints) : G_N_ELEMENTS(prompt_hints);

		g_auto(GStrv) own = list ? gsurf_prompt_request_dup_list_keys(self->request) : NULL;
		gboolean marks = !list || gsurf_prompt_request_get_list_marks(self->request);

		/* The list's keys, then the ones the request binds itself (which
		 * replace a built-in key of the same name); a list without
		 * marking does not name d, u and x. */
		for (i = 0; i < n; i++) {
			if (gsurf_prompt_request_get_list_key_action(self->request, table[i][0]) != NULL)
				continue;
			if (!marks && (g_strcmp0(table[i][0], "d") == 0 ||
			               g_strcmp0(table[i][0], "u") == 0 ||
			               g_strcmp0(table[i][0], "x") == 0))
				continue;
			g_ptr_array_add(self->hints, hint_new(table[i][0], table[i][1]));
		}
		for (i = 0; own != NULL && own[i] != NULL; i++)
			g_ptr_array_add(self->hints, hint_new(own[i],
				gsurf_prompt_request_get_list_key_label(self->request, own[i])));
	} else if (self->state == GSURF_MINIBUFFER_ECHO && self->entries != NULL) {
		/* Terse, as which-key and szzl's hint line: the binding's label,
		 * else the command it runs ("find-file", "layout-command
		 * split-window -h"), else "+prefix". */
		for (i = 0; i < self->entries->len; i++) {
			GsurfKeymapEntry *e = gsurf_keymap_entry_copy(
				g_ptr_array_index(self->entries, i));

			if (e->label == NULL || *e->label == '\0') {
				g_free(e->label);
				e->label = g_strdup(e->is_prefix || e->command == NULL
					? "+prefix" : e->command);
			}
			g_ptr_array_add(self->hints, e);
		}
		/* In which-key's order, so every renderer lists them alike. */
		g_ptr_array_sort_values(self->hints, (GCompareFunc)compare_hints);
	}
}

/* Recompute the state and tell renderers. */
static void
changed(GsurfMinibuffer *self)
{
	if (self->request != NULL)
		self->state = GSURF_MINIBUFFER_PROMPT;
	else if (self->sequence != NULL)
		self->state = GSURF_MINIBUFFER_ECHO;
	else if (self->message != NULL)
		self->state = GSURF_MINIBUFFER_MESSAGE;
	else
		self->state = GSURF_MINIBUFFER_HIDDEN;
	update_hints(self);
	g_signal_emit(self, signals[SIG_CHANGED], 0);
	if (!self->claimed)
		render_overlay(self);
}

static void close_request(GsurfMinibuffer *self);

static void
gsurf_minibuffer_dispose(GObject *object)
{
	GsurfMinibuffer *self = GSURF_MINIBUFFER(object);

	if (self->request != NULL) {
		g_autoptr(GsurfPromptRequest) request = g_object_ref(self->request);

		close_request(self);
		gsurf_prompt_request_cancel(request);
	}
	if (self->message_id != 0) {
		g_source_remove(self->message_id);
		self->message_id = 0;
	}
	if (self->window != NULL) {
		g_object_remove_weak_pointer(G_OBJECT(self->window), (gpointer *)&self->window);
		self->window = NULL;
	}
	if (self->overlay_view != NULL) {
		g_object_remove_weak_pointer(G_OBJECT(self->overlay_view),
			(gpointer *)&self->overlay_view);
		self->overlay_view = NULL;
	}
	G_OBJECT_CLASS(gsurf_minibuffer_parent_class)->dispose(object);
}

static void
gsurf_minibuffer_finalize(GObject *object)
{
	GsurfMinibuffer *self = GSURF_MINIBUFFER(object);

	g_string_free(self->input, TRUE);
	g_clear_pointer(&self->matches, g_ptr_array_unref);
	g_clear_pointer(&self->marks, g_hash_table_unref);
	g_free(self->sequence);
	g_clear_pointer(&self->entries, g_ptr_array_unref);
	g_clear_pointer(&self->hints, g_ptr_array_unref);
	g_free(self->message);
	G_OBJECT_CLASS(gsurf_minibuffer_parent_class)->finalize(object);
}

static void
gsurf_minibuffer_class_init(GsurfMinibufferClass *klass)
{
	G_OBJECT_CLASS(klass)->dispose = gsurf_minibuffer_dispose;
	G_OBJECT_CLASS(klass)->finalize = gsurf_minibuffer_finalize;

	/**
	 * GsurfMinibuffer::changed:
	 * @self: the minibuffer
	 *
	 * Something a renderer shows changed (the state, the input, the
	 * matches, the selection, the echo area or the message).
	 */
	signals[SIG_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
gsurf_minibuffer_init(GsurfMinibuffer *self)
{
	self->input = g_string_new(NULL);
	self->matches = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	self->marks = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->hints = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_keymap_entry_free);
	self->selected = -1;
}

GsurfMinibuffer *
gsurf_minibuffer_new(GsurfWindow *window)
{
	GsurfMinibuffer *self = g_object_new(GSURF_TYPE_MINIBUFFER, NULL);

	self->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&self->window);
	return self;
}

GsurfMinibuffer *
gsurf_minibuffer_get_for_window(GsurfWindow *window)
{
	GsurfMinibuffer *self;

	g_return_val_if_fail(window != NULL, NULL);

	self = g_object_get_data(G_OBJECT(window), WINDOW_DATA_KEY);
	if (self == NULL) {
		self = gsurf_minibuffer_new(window);
		g_object_set_data_full(G_OBJECT(window), WINDOW_DATA_KEY, self, g_object_unref);
	}
	return self;
}

GsurfMinibuffer *
gsurf_minibuffer_lookup(GsurfWindow *window)
{
	return window != NULL ? g_object_get_data(G_OBJECT(window), WINDOW_DATA_KEY) : NULL;
}

GsurfWindow *
gsurf_minibuffer_get_window(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->window;
}

GsurfMinibufferState
gsurf_minibuffer_get_state(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), GSURF_MINIBUFFER_HIDDEN);
	return self->state;
}

GsurfPromptRequest *
gsurf_minibuffer_get_request(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->request;
}

const gchar *
gsurf_minibuffer_get_input(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->input->str;
}

guint
gsurf_minibuffer_get_cursor(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), 0);
	return self->cursor;
}

GPtrArray *
gsurf_minibuffer_get_matches(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->matches;
}

gint
gsurf_minibuffer_get_selected(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), -1);
	return self->selected;
}

gboolean
gsurf_minibuffer_is_marked(GsurfMinibuffer *self, guint index)
{
	GsurfPromptCandidate *c;

	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), FALSE);

	if (index >= self->matches->len)
		return FALSE;
	c = g_ptr_array_index(self->matches, index);
	return g_hash_table_contains(self->marks, c->value);
}

const gchar *
gsurf_minibuffer_get_echo_sequence(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->sequence;
}

GPtrArray *
gsurf_minibuffer_get_echo_entries(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->entries;
}

GPtrArray *
gsurf_minibuffer_get_hints(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->hints;
}

const gchar *
gsurf_minibuffer_get_message(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);
	return self->message;
}

void
gsurf_minibuffer_set_claimed(GsurfMinibuffer *self, gboolean claimed)
{
	g_return_if_fail(GSURF_IS_MINIBUFFER(self));

	if (self->claimed == claimed)
		return;
	self->claimed = claimed;
	/* A renderer leaving hands the drawing back to the overlay. */
	if (!claimed)
		render_overlay(self);
}

gboolean
gsurf_minibuffer_get_claimed(GsurfMinibuffer *self)
{
	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), FALSE);
	return self->claimed;
}

/* ================================================================== */
/* 2. The input and the matches                                        */
/* ================================================================== */

/* Byte offset of character @pos in the input. */
static gsize
byte_at(GsurfMinibuffer *self, guint pos)
{
	return (gsize)(g_utf8_offset_to_pointer(self->input->str, pos) - self->input->str);
}

static guint
n_chars(GsurfMinibuffer *self)
{
	return (guint)g_utf8_strlen(self->input->str, -1);
}

/* Recompute the matches for the input, keeping the selected candidate
 * selected when it still matches. */
static void
update_matches(GsurfMinibuffer *self, gboolean keep_selection)
{
	g_autofree gchar *was = NULL;
	g_autoptr(GPtrArray) all = NULL;
	guint i;

	if (self->request == NULL)
		return;
	if (keep_selection && self->selected >= 0 && (guint)self->selected < self->matches->len)
		was = g_strdup(((GsurfPromptCandidate *)g_ptr_array_index(self->matches,
			self->selected))->value);

	all = gsurf_prompt_request_get_candidates(self->request, self->input->str);
	g_ptr_array_set_size(self->matches, 0);
	if (gsurf_prompt_request_has_completer(self->request) ||
	    gsurf_prompt_request_get_list_mode(self->request)) {
		/* A completer's candidates already follow the input. */
		for (i = 0; i < all->len; i++)
			g_ptr_array_add(self->matches,
				gsurf_prompt_candidate_copy(g_ptr_array_index(all, i)));
	} else {
		g_autoptr(GArray) hits = gsurf_prompt_filter(all, self->input->str);

		for (i = 0; i < hits->len; i++)
			g_ptr_array_add(self->matches, gsurf_prompt_candidate_copy(
				g_ptr_array_index(all, g_array_index(hits, guint, i))));
	}

	/* Where the text itself is the answer (a file to write), no match is
	 * selected before the user moves to one. */
	self->selected = self->matches->len > 0 &&
		!gsurf_prompt_request_get_prefer_input(self->request) ? 0 : -1;
	for (i = 0; was != NULL && i < self->matches->len; i++) {
		if (g_strcmp0(((GsurfPromptCandidate *)g_ptr_array_index(self->matches, i))->value,
		              was) == 0) {
			self->selected = (gint)i;
			break;
		}
	}
}

/* Replace the input, cursor at the end, matches recomputed. */
static void
set_input(GsurfMinibuffer *self, const gchar *text)
{
	g_string_assign(self->input, text != NULL ? text : "");
	self->cursor = n_chars(self);
	update_matches(self, FALSE);
}

void
gsurf_minibuffer_set_input(GsurfMinibuffer *self, const gchar *input)
{
	g_return_if_fail(GSURF_IS_MINIBUFFER(self));
	if (self->request != NULL)
		gsurf_prompt_request_touch(self->request);
	set_input(self, input);
	changed(self);
}

/* Insert @text at the cursor. */
static void
insert_text(GsurfMinibuffer *self, const gchar *text)
{
	g_string_insert(self->input, (gssize)byte_at(self, self->cursor), text);
	self->cursor += (guint)g_utf8_strlen(text, -1);
	update_matches(self, FALSE);
}

/* Delete characters [@from, @to). */
static void
delete_range(GsurfMinibuffer *self, guint from, guint to)
{
	gsize a, b;

	if (from >= to)
		return;
	a = byte_at(self, from);
	b = byte_at(self, to);
	g_string_erase(self->input, (gssize)a, (gssize)(b - a));
	self->cursor = from;
	update_matches(self, FALSE);
}

/* The start of the word before the cursor (spaces, then non-spaces; a
 * slash also ends a word, as in a path). */
static guint
word_start(GsurfMinibuffer *self)
{
	guint pos = self->cursor;

	while (pos > 0) {
		gunichar c = g_utf8_get_char(g_utf8_offset_to_pointer(self->input->str, pos - 1));

		if (!g_unichar_isspace(c) && c != '/')
			break;
		pos--;
	}
	while (pos > 0) {
		gunichar c = g_utf8_get_char(g_utf8_offset_to_pointer(self->input->str, pos - 1));

		if (g_unichar_isspace(c) || c == '/')
			break;
		pos--;
	}
	return pos;
}

/* ================================================================== */
/* 3. Requests, echo, messages                                         */
/* ================================================================== */

/* Detach the open request (no signal to it). */
static void
close_request(GsurfMinibuffer *self)
{
	if (self->request == NULL)
		return;
	g_clear_signal_handler(&self->finished_handler, self->request);
	g_clear_signal_handler(&self->candidates_handler, self->request);
	g_clear_object(&self->request);
	g_string_truncate(self->input, 0);
	self->cursor = 0;
	g_ptr_array_set_size(self->matches, 0);
	g_hash_table_remove_all(self->marks);
	self->selected = -1;
	if (self->window != NULL)
		gsurf_window_set_key_grab(self->window, FALSE);
}

/* The request's candidates were replaced while it is open: match the
 * input against them again, the selected candidate kept selected. */
static void
on_candidates_changed(GsurfPromptRequest *request, gpointer user_data)
{
	GsurfMinibuffer *self = GSURF_MINIBUFFER(user_data);

	(void)request;
	update_matches(self, TRUE);
	changed(self);
}

/* The request was answered elsewhere (an embedder, a test): close. */
static void
on_request_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	GsurfMinibuffer *self = GSURF_MINIBUFFER(user_data);

	(void)request;
	(void)value;
	close_request(self);
	changed(self);
}

void
gsurf_minibuffer_read(GsurfMinibuffer *self, GsurfPromptRequest *request)
{
	g_return_if_fail(GSURF_IS_MINIBUFFER(self));
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(request));

	/* 1. One prompt at a time: the old one is cancelled. */
	if (self->request != NULL) {
		g_autoptr(GsurfPromptRequest) old = g_object_ref(self->request);

		close_request(self);
		gsurf_prompt_request_cancel(old);
	}
	g_clear_pointer(&self->sequence, g_free);
	g_clear_pointer(&self->entries, g_ptr_array_unref);

	/* 2. Open it: input, matches, the first selection. */
	self->request = g_object_ref(request);
	self->finished_handler = g_signal_connect(request, "finished",
		G_CALLBACK(on_request_finished), self);
	self->candidates_handler = g_signal_connect(request, "candidates-changed",
		G_CALLBACK(on_candidates_changed), self);
	set_input(self, gsurf_prompt_request_get_initial(request));
	if (self->matches->len > 0 && !gsurf_prompt_request_get_prefer_input(request))
		self->selected = (gint)MIN(gsurf_prompt_request_get_selected(request),
			self->matches->len - 1);

	/* 3. Every key is the prompt's, even with a field focused. */
	if (self->window != NULL)
		gsurf_window_set_key_grab(self->window, TRUE);
	changed(self);
}

void
gsurf_minibuffer_echo(GsurfMinibuffer *self, const gchar *sequence, GPtrArray *continuations)
{
	guint i;

	g_return_if_fail(GSURF_IS_MINIBUFFER(self));

	g_clear_pointer(&self->sequence, g_free);
	g_clear_pointer(&self->entries, g_ptr_array_unref);
	if (sequence != NULL) {
		self->sequence = g_strdup(sequence);
		/* A new sequence replaces a message, as in Emacs. */
		g_clear_pointer(&self->message, g_free);
		if (continuations != NULL) {
			self->entries = g_ptr_array_new_with_free_func(
				(GDestroyNotify)gsurf_keymap_entry_free);
			for (i = 0; i < continuations->len; i++)
				g_ptr_array_add(self->entries,
					gsurf_keymap_entry_copy(g_ptr_array_index(continuations, i)));
		}
	}
	changed(self);
}

static gboolean
on_message_timeout(gpointer user_data)
{
	GsurfMinibuffer *self = GSURF_MINIBUFFER(user_data);

	self->message_id = 0;
	g_clear_pointer(&self->message, g_free);
	changed(self);
	return G_SOURCE_REMOVE;
}

void
gsurf_minibuffer_message(GsurfMinibuffer *self, const gchar *text)
{
	g_return_if_fail(GSURF_IS_MINIBUFFER(self));
	g_return_if_fail(text != NULL);

	g_free(self->message);
	self->message = g_strdup(text);
	if (self->message_id != 0)
		g_source_remove(self->message_id);
	self->message_id = g_timeout_add(GSURF_MINIBUFFER_MESSAGE_MS, on_message_timeout, self);
	changed(self);
}

/* Answer the request with @value and close. */
static void
answer(GsurfMinibuffer *self, const gchar *value)
{
	g_autoptr(GsurfPromptRequest) request = g_object_ref(self->request);
	g_autofree gchar *copy = g_strdup(value);

	close_request(self);
	changed(self);
	gsurf_prompt_request_finish(request, copy);
}

void
gsurf_minibuffer_cancel(GsurfMinibuffer *self)
{
	g_autoptr(GsurfPromptRequest) request = NULL;

	g_return_if_fail(GSURF_IS_MINIBUFFER(self));

	if (self->request == NULL)
		return;
	request = g_object_ref(self->request);
	close_request(self);
	changed(self);
	gsurf_prompt_request_cancel(request);
}

/* ================================================================== */
/* 4. Keys                                                             */
/* ================================================================== */

static GsurfPromptCandidate *
selected_match(GsurfMinibuffer *self)
{
	if (self->selected < 0 || (guint)self->selected >= self->matches->len)
		return NULL;
	return g_ptr_array_index(self->matches, self->selected);
}

static void
move_selection(GsurfMinibuffer *self, gint delta)
{
	gint n = (gint)self->matches->len;
	gint first = gsurf_prompt_request_get_prefer_input(self->request) ? -1 : 0;

	if (n == 0)
		return;
	self->selected = CLAMP(self->selected + delta, first, n - 1);
}

/* TAB: the only match; else the longest common prefix of the matches'
 * values when it extends the input; else (fuzzy matches rarely share
 * one) the selected match (the first one when none is selected), as
 * vertico's insert: TAB on a directory in find-file descends into it. */
static void
complete(GsurfMinibuffer *self)
{
	g_autofree gchar *prefix = NULL;
	GsurfPromptCandidate *c;
	guint i;

	if (self->matches->len == 0) {
		gsurf_minibuffer_message(self, "[No match]");
		return;
	}
	if (self->matches->len == 1) {
		set_input(self, ((GsurfPromptCandidate *)g_ptr_array_index(self->matches, 0))->value);
		return;
	}
	prefix = g_strdup(((GsurfPromptCandidate *)g_ptr_array_index(self->matches, 0))->value);
	for (i = 1; i < self->matches->len; i++) {
		const gchar *v = ((GsurfPromptCandidate *)g_ptr_array_index(self->matches, i))->value;
		gsize n = 0;

		while (prefix[n] != '\0' && prefix[n] == v[n])
			n++;
		/* Never cut a UTF-8 sequence in half. */
		while (n > 0 && (prefix[n] & 0xC0) == 0x80)
			n--;
		prefix[n] = '\0';
	}
	if (strlen(prefix) > self->input->len && g_str_has_prefix(prefix, self->input->str)) {
		set_input(self, prefix);
		return;
	}
	c = selected_match(self) != NULL ? selected_match(self)
	                                 : g_ptr_array_index(self->matches, 0);
	if (g_strcmp0(c->value, self->input->str) != 0)
		set_input(self, c->value);
}

/* RET in a prompt: the selected match, else the input when allowed. */
static void
accept(GsurfMinibuffer *self)
{
	GsurfPromptCandidate *c = selected_match(self);

	if (c != NULL) {
		answer(self, c->value);
		return;
	}
	if (gsurf_prompt_request_get_require_match(self->request)) {
		gsurf_minibuffer_message(self, "[No match]");
		return;
	}
	answer(self, self->input->str);
}

/* x in list mode: act on the marks (or the selection, with none). */
static void
act_on_marks(GsurfMinibuffer *self, const gchar *action)
{
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	g_auto(GStrv) values = NULL;
	guint i;

	for (i = 0; i < self->matches->len; i++)
		if (gsurf_minibuffer_is_marked(self, i))
			g_strv_builder_add(builder,
				((GsurfPromptCandidate *)g_ptr_array_index(self->matches, i))->value);
	values = g_strv_builder_end(builder);
	if (values[0] == NULL) {
		gsurf_minibuffer_message(self, "No marks (d marks, u unmarks)");
		return;
	}
	g_hash_table_remove_all(self->marks);
	gsurf_prompt_request_act(self->request, action, (const gchar *const *)values);
	/* The handler may have changed the candidates (killed tabs). */
	if (self->request != NULL)
		update_matches(self, TRUE);
}

/* A key the request bound itself (since 0.11.0): its action on the
 * marks, else on the selected candidate. The list stays open. */
static void
act_on_own_key(GsurfMinibuffer *self, const gchar *action)
{
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	g_autoptr(GsurfPromptRequest) request = g_object_ref(self->request);
	g_auto(GStrv) values = NULL;
	GsurfPromptCandidate *c;
	guint i;

	for (i = 0; i < self->matches->len; i++)
		if (gsurf_minibuffer_is_marked(self, i))
			g_strv_builder_add(builder,
				((GsurfPromptCandidate *)g_ptr_array_index(self->matches, i))->value);
	values = g_strv_builder_end(builder);
	if (values[0] == NULL && (c = selected_match(self)) != NULL) {
		g_strfreev(values);
		values = g_new0(gchar *, 2);
		values[0] = g_strdup(c->value);
	}
	g_hash_table_remove_all(self->marks);
	/* The handler may answer the request (closing the list) or change
	 * its candidates; @request stays alive meanwhile. */
	gsurf_prompt_request_act(request, action, (const gchar *const *)values);
	if (self->request != NULL)
		update_matches(self, TRUE);
}

/* Keys of a buffer list. */
static void
list_key(GsurfMinibuffer *self, const gchar *key)
{
	GsurfPromptCandidate *c = selected_match(self);
	const gchar *own = gsurf_prompt_request_get_list_key_action(self->request, key);

	if (own != NULL) {
		act_on_own_key(self, own);
		if (self->request != NULL)
			changed(self);
		return;
	}

	if (g_strcmp0(key, "n") == 0 || g_strcmp0(key, "j") == 0 ||
	    g_strcmp0(key, "C-n") == 0 || g_strcmp0(key, "C-j") == 0 ||
	    g_strcmp0(key, "Down") == 0)
		move_selection(self, 1);
	else if (g_strcmp0(key, "p") == 0 || g_strcmp0(key, "k") == 0 ||
	         g_strcmp0(key, "C-p") == 0 || g_strcmp0(key, "C-k") == 0 ||
	         g_strcmp0(key, "Up") == 0)
		move_selection(self, -1);
	else if (g_strcmp0(key, "M-<") == 0 || g_strcmp0(key, "g") == 0)
		move_selection(self, -(gint)self->matches->len);
	else if (g_strcmp0(key, "M->") == 0 || g_strcmp0(key, "G") == 0)
		move_selection(self, (gint)self->matches->len);
	else if (!gsurf_prompt_request_get_list_marks(self->request) &&
	         (g_strcmp0(key, "d") == 0 || g_strcmp0(key, "u") == 0 ||
	          g_strcmp0(key, "U") == 0 || g_strcmp0(key, "x") == 0))
		; /* a list without marking (site-settings): nothing */
	else if (g_strcmp0(key, "d") == 0 && c != NULL) {
		g_hash_table_add(self->marks, g_strdup(c->value));
		move_selection(self, 1);
	} else if (g_strcmp0(key, "u") == 0 && c != NULL) {
		g_hash_table_remove(self->marks, c->value);
		move_selection(self, 1);
	} else if (g_strcmp0(key, "U") == 0)
		g_hash_table_remove_all(self->marks);
	else if (g_strcmp0(key, "x") == 0)
		act_on_marks(self, "kill");
	else if ((g_strcmp0(key, "RET") == 0 || g_strcmp0(key, "o") == 0) && c != NULL) {
		answer(self, c->value);
		return;
	} else if (g_strcmp0(key, "q") == 0) {
		gsurf_minibuffer_cancel(self);
		return;
	}
	if (self->request != NULL)
		changed(self);
}

gboolean
gsurf_minibuffer_handle_key(GsurfMinibuffer *self, guint keyval, guint state)
{
	g_autofree gchar *key = NULL;
	guint len;

	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), FALSE);

	if (self->request == NULL)
		return FALSE;
	key = gsurf_keyseq_key_from_event(keyval, state);
	if (key == NULL)
		return TRUE;   /* a bare modifier */
	gsurf_prompt_request_touch(self->request);

	/* 1. Quit, everywhere. */
	if (g_strcmp0(key, "C-g") == 0 || g_strcmp0(key, "ESC") == 0) {
		gsurf_minibuffer_cancel(self);
		if (self->window != NULL)
			gsurf_minibuffer_message(self, "Quit");
		return TRUE;
	}

	/* 2. The buffer list has its own keys. */
	if (gsurf_prompt_request_get_list_mode(self->request)) {
		list_key(self, key);
		return TRUE;
	}

	/* 3. Answers and completion. */
	len = n_chars(self);
	if (g_strcmp0(key, "RET") == 0) {
		accept(self);
		return TRUE;
	}
	if (g_strcmp0(key, "M-RET") == 0) {
		answer(self, self->input->str);
		return TRUE;
	}
	if (g_strcmp0(key, "TAB") == 0)
		complete(self);
	/* C-j / C-k move as in Doom Emacs's vertico (so kill-line is C-K,
	 * and C-j no longer answers as typed: M-RET does) */
	else if (g_strcmp0(key, "C-n") == 0 || g_strcmp0(key, "C-j") == 0 ||
	         g_strcmp0(key, "Down") == 0)
		move_selection(self, 1);
	else if (g_strcmp0(key, "C-p") == 0 || g_strcmp0(key, "C-k") == 0 ||
	         g_strcmp0(key, "Up") == 0)
		move_selection(self, -1);
	else if (g_strcmp0(key, "Page_Down") == 0 || g_strcmp0(key, "C-v") == 0)
		move_selection(self, PAGE_STEP);
	else if (g_strcmp0(key, "Page_Up") == 0 || g_strcmp0(key, "M-v") == 0)
		move_selection(self, -PAGE_STEP);
	else if (g_strcmp0(key, "M-<") == 0)
		move_selection(self, -(gint)self->matches->len);
	else if (g_strcmp0(key, "M->") == 0)
		move_selection(self, (gint)self->matches->len);
	/* 4. Editing. */
	else if (g_strcmp0(key, "DEL") == 0) {
		if (self->cursor > 0)
			delete_range(self, self->cursor - 1, self->cursor);
	} else if (g_strcmp0(key, "Delete") == 0 || g_strcmp0(key, "C-d") == 0) {
		if (self->cursor < len)
			delete_range(self, self->cursor, self->cursor + 1);
	} else if (g_strcmp0(key, "Left") == 0 || g_strcmp0(key, "C-b") == 0) {
		if (self->cursor > 0)
			self->cursor--;
	} else if (g_strcmp0(key, "Right") == 0 || g_strcmp0(key, "C-f") == 0) {
		if (self->cursor < len)
			self->cursor++;
	} else if (g_strcmp0(key, "Home") == 0 || g_strcmp0(key, "C-a") == 0) {
		self->cursor = 0;
	} else if (g_strcmp0(key, "End") == 0 || g_strcmp0(key, "C-e") == 0) {
		self->cursor = len;
	} else if (g_strcmp0(key, "C-K") == 0) {
		delete_range(self, self->cursor, len);
	} else if (g_strcmp0(key, "C-u") == 0) {
		set_input(self, "");
	} else if (g_strcmp0(key, "C-w") == 0 || g_strcmp0(key, "M-DEL") == 0) {
		delete_range(self, word_start(self), self->cursor);
	} else if (g_strcmp0(key, "C-y") == 0) {
		GsurfView *view = self->window != NULL ? gsurf_window_get_active_view(self->window)
		                                       : NULL;
		g_autofree gchar *text = view != NULL ? gsurf_view_read_clipboard_text(view) : NULL;

		if (text != NULL) {
			g_strdelimit(text, "\n\r\t", ' ');
			insert_text(self, text);
		}
	} else if (g_strcmp0(key, "SPC") == 0) {
		insert_text(self, " ");
	} else if (g_utf8_strlen(key, -1) == 1) {
		/* A printable character (modifiers would have prefixed it). */
		insert_text(self, key);
	}
	/* Anything else (an unknown modified key) is swallowed. */
	if (self->request != NULL)
		changed(self);
	return TRUE;
}

/* ================================================================== */
/* 5. JSON and the HTML overlay                                        */
/* ================================================================== */

static const gchar *const state_names[] = { "hidden", "echo", "message", "prompt" };

/* Member @name: the character offsets of @text the input matched (see
 * gsurf_prompt_match_positions()), for the renderers to highlight. */
static void
add_positions(JsonBuilder *b, const gchar *name, const gchar *text, const gchar *input)
{
	g_autoptr(GArray) pos = gsurf_prompt_match_positions(text, input);
	guint i;

	json_builder_set_member_name(b, name);
	json_builder_begin_array(b);
	for (i = 0; i < pos->len; i++)
		json_builder_add_int_value(b, g_array_index(pos, guint, i));
	json_builder_end_array(b);
}

gchar *
gsurf_minibuffer_render_json(GsurfMinibuffer *self)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonGenerator) gen = json_generator_new();
	g_autoptr(JsonNode) root = NULL;
	guint i;

	g_return_val_if_fail(GSURF_IS_MINIBUFFER(self), NULL);

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "state");
	json_builder_add_string_value(b, state_names[self->state]);
	json_builder_set_member_name(b, "prompt");
	json_builder_add_string_value(b, self->request != NULL
		? gsurf_prompt_request_get_prompt(self->request) : "");
	json_builder_set_member_name(b, "input");
	json_builder_add_string_value(b, self->input->str);
	json_builder_set_member_name(b, "cursor");
	json_builder_add_int_value(b, self->cursor);
	json_builder_set_member_name(b, "list");
	json_builder_add_boolean_value(b, self->request != NULL &&
		gsurf_prompt_request_get_list_mode(self->request));
	json_builder_set_member_name(b, "selected");
	json_builder_add_int_value(b, self->selected);
	json_builder_set_member_name(b, "matches");
	json_builder_begin_array(b);
	for (i = 0; i < self->matches->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(self->matches, i);

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "label");
		json_builder_add_string_value(b, c->label);
		json_builder_set_member_name(b, "detail");
		json_builder_add_string_value(b, c->detail != NULL ? c->detail : "");
		json_builder_set_member_name(b, "color");
		json_builder_add_string_value(b, c->color != NULL ? c->color : "");
		json_builder_set_member_name(b, "marked");
		json_builder_add_boolean_value(b, gsurf_minibuffer_is_marked(self, i));
		add_positions(b, "label_hl", c->label, self->input->str);
		add_positions(b, "detail_hl", c->detail, self->input->str);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "sequence");
	json_builder_add_string_value(b, self->sequence != NULL ? self->sequence : "");
	json_builder_set_member_name(b, "entries");
	json_builder_begin_array(b);
	for (i = 0; self->entries != NULL && i < self->entries->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(self->entries, i);
		g_autofree gchar *description = gsurf_keymap_entry_describe(e);

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "key");
		json_builder_add_string_value(b, e->key);
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, description);
		json_builder_set_member_name(b, "prefix");
		json_builder_add_boolean_value(b, e->is_prefix);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "hints");
	json_builder_begin_array(b);
	for (i = 0; i < self->hints->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(self->hints, i);
		g_autofree gchar *description = gsurf_keymap_entry_describe(e);

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "key");
		json_builder_add_string_value(b, e->key);
		json_builder_set_member_name(b, "description");
		json_builder_add_string_value(b, description);
		json_builder_set_member_name(b, "prefix");
		json_builder_add_boolean_value(b, e->is_prefix);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "message");
	json_builder_add_string_value(b, self->message != NULL ? self->message : "");
	json_builder_end_object(b);

	root = json_builder_get_root(b);
	json_generator_set_root(gen, root);
	return json_generator_to_data(gen, NULL);
}

/* The overlay: a host element with a closed shadow root at the bottom of
 * the page, redrawn from the JSON state; removed when hidden. It runs in
 * gsurf's chrome script world (gsurf_view_run_chrome_javascript()). The
 * host element, its shadow root and the state (typed input, candidates)
 * are kept in that world, under a symbol of its global object. They are
 * never looked up in the document: a page can hold an element with any
 * id, and a string property of the global object may name an element of
 * the page (<form id=...>), whose own named children then look like
 * properties. A host the page moved or removed is put back. It is laid
 * out as the minibuffer module's widgets (Emacs with vertico, marginalia
 * and which-key), with the same arithmetic as src/util/gsurf-columns.c:
 *   - the matches in a box above the status line, at most
 *     GSURF_MINIBUFFER_ROWS of them around the selection: the label in
 *     the accent colour in one column as wide as the longest label shown
 *     (at most GSURF_MINIBUFFER_LABEL_CHARS and half the width), the
 *     detail dimmed after it, the selected row lighter and bold;
 *   - the status line: vertico's "2/97" counter, "Prompt: input" with a
 *     thin caret at the cursor, the keys of a half-typed sequence
 *     ("C-x-"), or a message;
 *   - the which-key grid: "key : description" cells, keys right-aligned,
 *     filled column by column in as few rows as the page's width allows
 *     (descriptions cut at GSURF_MINIBUFFER_WHICH_KEY_DESC_CHARS), laid
 *     out again when the page is resized.
 * Catppuccin Mocha colours, as gsurf's chrome. */
static const gchar overlay_js[] =
	"(function(s){"
	"var K=Symbol.for('gsurf.minibuffer'),S=window[K];"
	"if(s.state==='hidden'){if(S)S.host.remove();return;}"
	"if(!S){S={};Object.defineProperty(window,K,{value:S});"
	"var host=S.host=document.createElement('div');host.id='__gsurf_minibuffer__';host.setAttribute('data-gsurf-ui','minibuffer');"
	"host.style.cssText='all:initial;position:fixed;left:0;right:0;bottom:0;"
	"z-index:2147483647;';"
	"S.root=host.attachShadow({mode:'closed'});"
	/* A resize lays the last state out again for the new width. */
	"window.addEventListener('resize',function(){if(S.host.isConnected)"
	"S.draw(S.s);});}"
	"var top=document.documentElement||document.body;"
	"if(S.host.parentNode!==top)top.appendChild(S.host);"
	"S.s=s;"
	"S.draw=function(s){"
	"var r=S.root;"
	"function e(t,c,x){var n=document.createElement(t);if(c)n.className=c;"
	"if(x!==undefined)n.textContent=x;return n;}"
	/* hl(): t into n, the characters at offsets p (code points, as the
	 * core counts them) in runs of class fz */
	"function hl(n,t,p){var c=Array.from(t),on={},i,run='',f=false;"
	"(p||[]).forEach(function(k){on[k]=1;});"
	"for(i=0;i<=c.length;i++){var h=i<c.length&&!!on[i];"
	"if(i===c.length||h!==f){if(run)n.appendChild(f?e('span','fz',run):"
	"document.createTextNode(run));run='';f=h;}if(i<c.length)run+=c[i];}"
	"return n;}"
	/* w(): cells of a string; fit(): pad or cut to n cells */
	"function w(t){return Array.from(t).length;}"
	"function fit(t,n,right){var c=Array.from(t);if(n<=0)return '';"
	"if(c.length>n)return c.slice(0,n-1).join('')+'\\u2026';"
	"var pad=' '.repeat(n-c.length);return right?pad+t:t+pad;}"
	"r.textContent='';"
	"var st=e('style');st.textContent="
	"'.mb{font:13px/1.45 monospace;color:#cdd6f4}"
	".list{background:#313244;padding:2px 0;overflow:hidden}"
	".row{display:flex;white-space:pre;padding:0 16px;overflow:hidden}"
	".sel{background:#45475a;font-weight:bold}"
	".name{color:#cba6f7;flex:none;overflow:hidden;text-overflow:ellipsis}"
	".solo{flex:1 1 auto}"
	".det{color:#a6adc8;margin-left:2ch;flex:1 1 auto;min-width:0;overflow:hidden;"
	"text-overflow:ellipsis}"
	".mark{color:#f38ba8}.sw{margin-right:1ch}.fz{color:#f38ba8;font-weight:bold}"
	".status{background:#181825;padding:0 8px;white-space:pre;overflow:hidden;"
	"text-overflow:ellipsis}"
	".cnt{color:#7f849c}.lbl{color:#cba6f7;font-weight:bold}.caret{color:#cba6f7}"
	".warn{color:#f9e2af}.msg{color:#bac2de}"
	".hints{background:#11111b;padding:2px 8px;white-space:pre;overflow:hidden}"
	".hk{color:#cba6f7;font-weight:bold}.hs{color:#7f849c}.hl{color:#a6adc8}"
	".hp{color:#89b4fa}';"
	"r.appendChild(st);"
	"var mb=e('div','mb');r.appendChild(mb);"
	/* The cell width of the monospace font, and the cells a row has. */
	"var probe=e('span',null,'0000000000');mb.appendChild(probe);"
	"var cw=(probe.getBoundingClientRect().width/10)||8;probe.remove();"
	"var cells=Math.max(1,Math.floor((window.innerWidth-16)/cw));"
	"var i,n=" G_STRINGIFY(GSURF_MINIBUFFER_ROWS) ";"
	"if(s.state==='prompt'&&s.matches.length){var list=e('div','list');"
	"var first=Math.max(0,Math.min(s.selected-(n>>1),s.matches.length-n));"
	"var last=Math.min(s.matches.length,first+n),lw=0,mk=false,sw=false;"
	"for(i=first;i<last;i++){lw=Math.max(lw,w(s.matches[i].label));"
	"mk=mk||!!s.matches[i].marked;sw=sw||!!s.matches[i].color;}"
	"var room=Math.max(1,Math.floor((window.innerWidth-32)/cw)-(mk?2:0)-(sw?2:0));"
	"lw=Math.max(1,Math.min(lw," G_STRINGIFY(GSURF_MINIBUFFER_LABEL_CHARS) ","
	"Math.max(1,room>>1)));"
	"for(i=first;i<last;i++){var m=s.matches[i];"
	"var row=e('div','row'+(i===s.selected?' sel':''));"
	"if(mk)row.appendChild(e('span','mark',m.marked?'D ':'  '));"
	"if(sw){var sp=e('span','sw',m.color?'\\u258c':' ');if(m.color)sp.style.color=m.color;"
	"row.appendChild(sp);}"
	"var nm=hl(e('span',m.detail?'name':'name solo'),m.label,m.label_hl);"
	"if(m.detail)nm.style.width=lw+'ch';"
	"row.appendChild(nm);"
	"if(m.detail)row.appendChild(hl(e('span','det'),m.detail,m.detail_hl));"
	"list.appendChild(row);}"
	"mb.appendChild(list);}"
	"var line=e('div','status');"
	"if(s.state==='prompt'){"
	"line.appendChild(e('span','cnt',(s.matches.length?s.selected+1:0)+'/'+s.matches.length+' '));"
	"line.appendChild(e('span','lbl',s.prompt));"
	"if(!s.list){var ch=Array.from(s.input);"
	"line.appendChild(e('span','in',ch.slice(0,s.cursor).join('')));"
	"line.appendChild(e('span','caret','\\u258f'));"
	"line.appendChild(e('span','in',ch.slice(s.cursor).join('')));}"
	"if(s.message)line.appendChild(e('span','warn','  '+s.message));}"
	"else if(s.state==='echo')line.appendChild(e('span','lbl',s.sequence+'-'));"
	"else line.appendChild(e('span','msg',s.message));"
	"mb.appendChild(line);"
	/* which-key: the fewest rows whose columns fit, column-major. */
	"var hs=s.hints||[];"
	"if(hs.length){var gap=" G_STRINGIFY(GSURF_MINIBUFFER_COLUMN_GAP) ","
	"cap=" G_STRINGIFY(GSURF_MINIBUFFER_WHICH_KEY_DESC_CHARS) ",sep=3,rows,cols,kw,dw;"
	"function measure(rw){var c,j,t=0;cols=Math.ceil(hs.length/rw);kw=[];dw=[];"
	"for(c=0;c<cols;c++){var k=0,d=0;"
	"for(j=c*rw;j<(c+1)*rw&&j<hs.length;j++){k=Math.max(k,w(hs[j].key));"
	"d=Math.max(d,Math.min(w(hs[j].description),cap));}"
	"kw.push(k);dw.push(d);t+=k+sep+d;}"
	"return t+gap*(cols-1);}"
	"for(rows=1;rows<hs.length;rows++)if(measure(rows)<=cells)break;"
	"if(rows>=hs.length){measure(hs.length);"
	"dw[0]=Math.max(1,Math.min(dw[0],cells-kw[0]-sep));}"
	"var h=e('div','hints'),rw2,c2;"
	"for(rw2=0;rw2<rows;rw2++){var ln=e('div');"
	"for(c2=0;c2<cols;c2++){var k2=c2*rows+rw2;if(k2>=hs.length)break;var x=hs[k2];"
	"if(c2>0)ln.appendChild(document.createTextNode(' '.repeat(gap)));"
	"ln.appendChild(e('span','hk',fit(x.key,kw[c2],true)));"
	"ln.appendChild(e('span','hs',' : '));"
	"ln.appendChild(e('span',x.prefix?'hp':'hl',fit(x.description,"
	"c2+1<cols?dw[c2]:Math.min(dw[c2],w(x.description)),false)));}"
	"h.appendChild(ln);}"
	"mb.appendChild(h);}"
	"};"
	"S.draw(s);"
	"})(%s);";

static void
clear_overlay_in(GsurfView *view)
{
	g_autofree gchar *js = g_strdup_printf(overlay_js, "{\"state\":\"hidden\"}");

	gsurf_view_run_chrome_javascript(view, js);
}

/* Draw the state into the window's active page (the previous page's
 * overlay goes away when the active view changed). */
static void
render_overlay(GsurfMinibuffer *self)
{
	g_autofree gchar *json = NULL;
	g_autofree gchar *js = NULL;
	GsurfView *view;

	if (self->window == NULL)
		return;
	view = gsurf_window_get_active_view(self->window);
	if (self->overlay_view != NULL && self->overlay_view != view) {
		clear_overlay_in(self->overlay_view);
		g_object_remove_weak_pointer(G_OBJECT(self->overlay_view),
			(gpointer *)&self->overlay_view);
		self->overlay_view = NULL;
	}
	if (view == NULL)
		return;
	/* Nothing drawn and nothing to draw: leave the page alone. */
	if (self->state == GSURF_MINIBUFFER_HIDDEN && self->overlay_view == NULL)
		return;
	json = gsurf_minibuffer_render_json(self);
	js = g_strdup_printf(overlay_js, json);
	gsurf_view_run_chrome_javascript(view, js);
	if (self->state == GSURF_MINIBUFFER_HIDDEN) {
		/* Removed from the page: nothing left to clean up there. */
		if (self->overlay_view != NULL) {
			g_object_remove_weak_pointer(G_OBJECT(self->overlay_view),
				(gpointer *)&self->overlay_view);
			self->overlay_view = NULL;
		}
	} else if (self->overlay_view == NULL) {
		self->overlay_view = view;
		g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&self->overlay_view);
	}
}
