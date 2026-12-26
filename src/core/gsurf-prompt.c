/*
 * gsurf-prompt.c - Minibuffer requests: completing-read for gsurf
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "core/gsurf-prompt.h"

#include "config/gsurf-keymap.h"
#include "core/gsurf-minibuffer.h"
#include "core/gsurf-remote.h"
#include "interfaces/gsurf-prompt-provider.h"
#include "module/gsurf-module-manager.h"
#include "window/gsurf-window.h"

#include <string.h>

/* ================================================================== */
/* Candidates                                                          */
/* ================================================================== */

GsurfPromptCandidate *
gsurf_prompt_candidate_new(const gchar *label, const gchar *detail, const gchar *value,
                           const gchar *color)
{
	GsurfPromptCandidate *c = g_new0(GsurfPromptCandidate, 1);

	c->label = g_strdup(label != NULL ? label : "");
	c->detail = g_strdup(detail);
	c->value = g_strdup(value != NULL ? value : c->label);
	c->color = g_strdup(color);
	return c;
}

GsurfPromptCandidate *
gsurf_prompt_candidate_copy(const GsurfPromptCandidate *candidate)
{
	if (candidate == NULL)
		return NULL;
	return gsurf_prompt_candidate_new(candidate->label, candidate->detail, candidate->value,
		candidate->color);
}

void
gsurf_prompt_candidate_free(GsurfPromptCandidate *candidate)
{
	if (candidate == NULL)
		return;
	g_free(candidate->label);
	g_free(candidate->detail);
	g_free(candidate->value);
	g_free(candidate->color);
	g_free(candidate);
}

G_DEFINE_BOXED_TYPE(GsurfPromptCandidate, gsurf_prompt_candidate,
                    gsurf_prompt_candidate_copy, gsurf_prompt_candidate_free)

/* Whether @needle (already folded) occurs in @haystack, ignoring case. */
static gint
compare_guint(gconstpointer a, gconstpointer b)
{
	guint x = *(const guint *)a;
	guint y = *(const guint *)b;

	return x < y ? -1 : (x > y);
}

/* ------------------------------------------------------------------ */
/* Fuzzy matching                                                      */
/* ------------------------------------------------------------------ */

/* Score weights, after fzf's: every matched character earns
 * FUZZY_MATCH; one at a word boundary (the text's start, after a
 * separator, a lower-to-upper case change) earns FUZZY_BOUNDARY more,
 * the text's very first character FUZZY_FIRST more again; a character
 * right after the previous match earns FUZZY_CONSECUTIVE. A gap costs
 * FUZZY_GAP_START plus FUZZY_GAP per skipped character. */
#define FUZZY_MATCH        16
#define FUZZY_BOUNDARY     10
#define FUZZY_FIRST        6
#define FUZZY_CONSECUTIVE  8
#define FUZZY_GAP_START    3
#define FUZZY_GAP          1

/* Characters after which a word starts (ASCII punctuation, spaces). */
static gboolean
is_separator(gunichar c)
{
	if (g_unichar_isspace(c))
		return TRUE;
	return c != 0 && c < 128 && strchr("/\\.-_:?=&#,;()[]{}|+~@", (gint)c) != NULL;
}

/* Whether the character at @i starts a word. */
static gboolean
is_boundary(const gunichar *raw, gint i)
{
	if (i == 0)
		return TRUE;
	if (is_separator(raw[i - 1]))
		return TRUE;
	/* camelCase: a capital after a lower-case letter */
	return g_unichar_isupper(raw[i]) && g_unichar_islower(raw[i - 1]);
}

gint
gsurf_prompt_fuzzy_match(const gchar *text, const gchar *pattern, GArray *positions)
{
	g_autofree gunichar *raw = NULL;
	g_autofree gunichar *low = NULL;
	g_autofree gunichar *pat = NULL;
	g_autofree gint *last = NULL;
	g_autofree gchar *valid_text = NULL;
	g_autofree gchar *valid_pattern = NULL;
	glong n = 0, m = 0;
	gint i, j, start, end, prev, score;

	if (text == NULL)
		return -1;
	if (pattern == NULL || *pattern == '\0')
		return 0;

	/* 1. Both as characters, lower-cased one by one so that offsets
	 * into the text stay character offsets (casefold may change the
	 * length: ß becomes ss). A file name need not be valid UTF-8:
	 * such text is repaired first (the fast decoder trusts its input). */
	if (!g_utf8_validate(text, -1, NULL))
		text = valid_text = g_utf8_make_valid(text, -1);
	if (!g_utf8_validate(pattern, -1, NULL))
		pattern = valid_pattern = g_utf8_make_valid(pattern, -1);
	raw = g_utf8_to_ucs4_fast(text, -1, &n);
	pat = g_utf8_to_ucs4_fast(pattern, -1, &m);
	low = g_new(gunichar, n + 1);
	for (i = 0; i < n; i++)
		low[i] = g_unichar_tolower(raw[i]);
	for (j = 0; j < m; j++)
		pat[j] = g_unichar_tolower(pat[j]);
	/* A non-empty pattern has m >= 1; saying so also bounds the
	 * allocations below for the compiler (-Walloc-size-larger-than). */
	if (m < 1 || m > n)
		return -1;

	/* 2. Forward: the first place the whole pattern occurs in order;
	 * none means no match. */
	for (i = 0, j = 0; i < n && j < m; i++)
		if (low[i] == pat[j])
			j++;
	if (j < m)
		return -1;
	end = i - 1;

	/* 3. Backward from that end: last[j], the latest place pattern
	 * character j can sit with the rest still fitting after it. The
	 * earliest of them, last[0], also gives the tightest start. */
	last = g_new(gint, m);
	for (i = end, j = (gint)m - 1; i >= 0 && j >= 0; i--)
		if (low[i] == pat[j])
			last[j--] = i;
	start = last[0];

	/* 4. Forward through the window, each character at its best place
	 * up to last[j]: right after the previous match (a run), else the
	 * first word boundary, else the first occurrence. Any place up to
	 * last[j] leaves room for the rest. Score what was picked. */
	score = 0;
	prev = -1;
	for (i = start, j = 0; j < m; j++) {
		gint pick = -1, boundary = -1, k;

		for (k = i; k <= last[j]; k++) {
			if (low[k] != pat[j])
				continue;
			if (pick < 0)
				pick = k;
			if (prev >= 0 && k == prev + 1) {
				boundary = k;
				break;
			}
			if (boundary < 0 && is_boundary(raw, k))
				boundary = k;
		}
		if (boundary >= 0 && !(prev >= 0 && pick == prev + 1))
			pick = boundary;

		score += FUZZY_MATCH;
		if (is_boundary(raw, pick))
			score += FUZZY_BOUNDARY;
		if (pick == 0)
			score += FUZZY_FIRST;
		if (prev >= 0 && pick == prev + 1)
			score += FUZZY_CONSECUTIVE;
		else if (prev >= 0)
			score -= FUZZY_GAP_START + FUZZY_GAP * (pick - prev - 1);
		if (positions != NULL) {
			guint pos = (guint)pick;

			g_array_append_val(positions, pos);
		}
		prev = pick;
		i = pick + 1;
	}
	return MAX(score, 1);
}

/* The best score of @term in the label or the detail (a detail match
 * scores lower), or -1; *in_label says where it matched. */
static gint
term_score(const GsurfPromptCandidate *c, const gchar *term, gboolean *in_label)
{
	gint label = gsurf_prompt_fuzzy_match(c->label, term, NULL);
	gint detail = gsurf_prompt_fuzzy_match(c->detail, term, NULL);

	*in_label = label >= 0;
	if (label >= 0 && label >= detail / 2)
		return label;
	return detail >= 0 ? detail / 2 : label;
}

/* A match: its rank (lower is better), its score (higher is better). */
typedef struct {
	guint index;
	guint rank;
	gint  score;
	gsize length;
} Ranked;

static gint
compare_ranked(gconstpointer a, gconstpointer b)
{
	const Ranked *ra = a;
	const Ranked *rb = b;

	if (ra->rank != rb->rank)
		return ra->rank < rb->rank ? -1 : 1;
	if (ra->score != rb->score)
		return ra->score > rb->score ? -1 : 1;
	if (ra->length != rb->length)
		return ra->length < rb->length ? -1 : 1;
	return ra->index < rb->index ? -1 : (ra->index > rb->index);
}

GArray *
gsurf_prompt_filter(GPtrArray *candidates, const gchar *input)
{
	GArray *out = g_array_new(FALSE, FALSE, sizeof(guint));
	g_autoptr(GArray) ranked = g_array_new(FALSE, FALSE, sizeof(Ranked));
	g_autofree gchar *folded = NULL;
	g_auto(GStrv) terms = NULL;
	gboolean empty = TRUE;
	guint i, t;

	if (candidates == NULL)
		return out;

	/* 1. The terms; matching ignores case itself. */
	folded = g_utf8_strdown(input != NULL ? input : "", -1);
	g_strstrip(folded);
	terms = g_strsplit_set(folded, " \t", -1);
	for (t = 0; terms[t] != NULL; t++)
		if (*terms[t] != '\0')
			empty = FALSE;

	/* 2. Every term fuzzily in the label or the detail; the scores add
	 * up. */
	for (i = 0; i < candidates->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(candidates, i);
		g_autofree gchar *label = NULL;
		gboolean all = TRUE, all_label = TRUE;
		Ranked r;

		r.score = 0;
		for (t = 0; terms[t] != NULL && all; t++) {
			gboolean in_label = FALSE;
			gint s;

			if (*terms[t] == '\0')
				continue;
			s = term_score(c, terms[t], &in_label);
			all = s >= 0;
			all_label = all_label && in_label;
			r.score += MAX(s, 0);
		}
		if (!all)
			continue;
		r.index = i;
		r.length = strlen(c->label);

		/* 3. The rank: 0 the label is the input, 1 it starts with it,
		 * 2 every term in the label, 3 some term only in the detail. */
		label = g_utf8_strdown(c->label, -1);
		if (empty)
			r.rank = 0;
		else if (g_strcmp0(label, folded) == 0)
			r.rank = 0;
		else if (g_str_has_prefix(label, folded))
			r.rank = 1;
		else
			r.rank = all_label ? 2 : 3;
		if (empty)
			r.score = 0, r.length = 0;
		g_array_append_val(ranked, r);
	}

	/* 4. Best first; the original order among equals. */
	g_array_sort(ranked, compare_ranked);
	for (i = 0; i < ranked->len; i++)
		g_array_append_val(out, g_array_index(ranked, Ranked, i).index);
	return out;
}

GArray *
gsurf_prompt_match_positions(const gchar *text, const gchar *input)
{
	GArray *out = g_array_new(FALSE, FALSE, sizeof(guint));
	g_auto(GStrv) terms = NULL;
	g_autoptr(GHashTable) seen = g_hash_table_new(NULL, NULL);
	const gchar *slash;
	guint t, i;

	if (text == NULL || input == NULL || *input == '\0')
		return out;

	/* 1. Each term's characters; a term that does not match is
	 * skipped (it matched the other column). */
	terms = g_strsplit_set(input, " \t", -1);
	for (t = 0; terms[t] != NULL; t++) {
		g_autoptr(GArray) pos = g_array_new(FALSE, FALSE, sizeof(guint));

		if (*terms[t] == '\0')
			continue;
		if (gsurf_prompt_fuzzy_match(text, terms[t], pos) < 0) {
			/* 2. A path: the part after its last "/", as file-name
			 * completion matches it ("~/dl" against "Downloads/"). */
			slash = strrchr(terms[t], '/');
			g_array_set_size(pos, 0);
			if (slash == NULL || slash[1] == '\0' ||
			    gsurf_prompt_fuzzy_match(text, slash + 1, pos) < 0)
				continue;
		}
		for (i = 0; i < pos->len; i++) {
			guint p = g_array_index(pos, guint, i);

			if (!g_hash_table_contains(seen, GUINT_TO_POINTER(p + 1))) {
				g_hash_table_add(seen, GUINT_TO_POINTER(p + 1));
				g_array_append_val(out, p);
			}
		}
	}
	g_array_sort(out, (GCompareFunc)compare_guint);
	return out;
}

/* ================================================================== */
/* Requests                                                            */
/* ================================================================== */

G_DEFINE_ENUM_TYPE(GsurfPromptCategory, gsurf_prompt_category,
	G_DEFINE_ENUM_VALUE(GSURF_PROMPT_CATEGORY_TEXT, "text"),
	G_DEFINE_ENUM_VALUE(GSURF_PROMPT_CATEGORY_URL, "url"),
	G_DEFINE_ENUM_VALUE(GSURF_PROMPT_CATEGORY_FILE, "file"),
	G_DEFINE_ENUM_VALUE(GSURF_PROMPT_CATEGORY_BUFFER, "buffer"),
	G_DEFINE_ENUM_VALUE(GSURF_PROMPT_CATEGORY_COMMAND, "command"))

struct _GsurfPromptRequest
{
	GObject              parent_instance;

	gchar               *prompt;
	GsurfPromptCategory  category;
	gchar               *initial;
	gboolean             require_match;
	gboolean             prefer_input; /* RET takes the text (0.11.3) */
	gboolean             list_mode;
	gboolean             no_marks;     /* list without d/u/x marking (0.11.0) */
	guint                selected;
	GPtrArray           *candidates;   /* GsurfPromptCandidate* */
	GsurfPromptCompleter completer;
	gpointer             completer_data;
	GDestroyNotify       completer_destroy;
	gboolean             finished;
	GPtrArray           *list_keys;    /* ListKey* (since 0.11.0) */
	gboolean             remote;       /* a program opened it or typed into it */
};

/* One key a list-mode request binds itself (since 0.11.0). */
typedef struct {
	gchar *key;
	gchar *action;
	gchar *label;
} ListKey;

static void
list_key_free(gpointer data)
{
	ListKey *k = data;

	g_free(k->key);
	g_free(k->action);
	g_free(k->label);
	g_free(k);
}

G_DEFINE_FINAL_TYPE(GsurfPromptRequest, gsurf_prompt_request, G_TYPE_OBJECT)

enum {
	SIG_FINISHED,
	SIG_ACTION,
	SIG_CANDIDATES_CHANGED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

static void
clear_completer(GsurfPromptRequest *self)
{
	if (self->completer_destroy != NULL)
		self->completer_destroy(self->completer_data);
	self->completer = NULL;
	self->completer_data = NULL;
	self->completer_destroy = NULL;
}

static void
gsurf_prompt_request_finalize(GObject *object)
{
	GsurfPromptRequest *self = GSURF_PROMPT_REQUEST(object);

	clear_completer(self);
	g_free(self->prompt);
	g_free(self->initial);
	g_clear_pointer(&self->candidates, g_ptr_array_unref);
	g_clear_pointer(&self->list_keys, g_ptr_array_unref);
	G_OBJECT_CLASS(gsurf_prompt_request_parent_class)->finalize(object);
}

static void
gsurf_prompt_request_class_init(GsurfPromptRequestClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gsurf_prompt_request_finalize;

	/**
	 * GsurfPromptRequest::finished:
	 * @self: the request
	 * @value: (nullable): the answer, %NULL when cancelled
	 *
	 * Emitted once, when the request is answered or cancelled.
	 */
	signals[SIG_FINISHED] = g_signal_new("finished", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 1, G_TYPE_STRING);

	/**
	 * GsurfPromptRequest::action:
	 * @self: the request
	 * @action: the action ("kill")
	 * @values: (array zero-terminated=1): the marked candidates' values
	 *
	 * A buffer list acted on its marked candidates; the request is still
	 * open (a handler may update its candidates).
	 */
	signals[SIG_ACTION] = g_signal_new("action", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 2, G_TYPE_STRING, G_TYPE_STRV);

	/**
	 * GsurfPromptRequest::candidates-changed:
	 * @self: the request
	 *
	 * The fixed candidates were replaced while the request may be open
	 * (gsurf_prompt_request_set_candidates(): a download's progress, a
	 * history entry deleted). Whoever shows the request matches the input
	 * against them again and keeps the selected candidate selected.
	 *
	 * Since: 0.9.0
	 */
	signals[SIG_CANDIDATES_CHANGED] = g_signal_new("candidates-changed",
		G_TYPE_FROM_CLASS(klass), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

static void
gsurf_prompt_request_init(GsurfPromptRequest *self)
{
	self->candidates = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_prompt_candidate_free);
	gsurf_prompt_request_touch(self);
}

void
gsurf_prompt_request_touch(GsurfPromptRequest *self)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	if (gsurf_remote_is_active())
		self->remote = TRUE;
}

/* What an answer runs belongs to the program that had a hand in the
 * prompt, even when the user pressed RET. */
static gboolean
enter_for(GsurfPromptRequest *self)
{
	gsurf_prompt_request_touch(self);
	if (self->remote)
		gsurf_remote_enter();
	return self->remote;
}

static void
leave_for(gboolean remote)
{
	if (remote)
		gsurf_remote_leave();
}

GsurfPromptRequest *
gsurf_prompt_request_new(const gchar *prompt, GsurfPromptCategory category)
{
	GsurfPromptRequest *self = g_object_new(GSURF_TYPE_PROMPT_REQUEST, NULL);

	self->prompt = g_strdup(prompt != NULL ? prompt : "");
	self->category = category;
	return self;
}

const gchar *
gsurf_prompt_request_get_prompt(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), NULL);
	return self->prompt;
}

GsurfPromptCategory
gsurf_prompt_request_get_category(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), GSURF_PROMPT_CATEGORY_TEXT);
	return self->category;
}

void
gsurf_prompt_request_set_initial(GsurfPromptRequest *self, const gchar *initial)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	g_free(self->initial);
	self->initial = g_strdup(initial);
}

const gchar *
gsurf_prompt_request_get_initial(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), NULL);
	return self->initial;
}

void
gsurf_prompt_request_set_require_match(GsurfPromptRequest *self, gboolean require_match)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	self->require_match = require_match;
}

gboolean
gsurf_prompt_request_get_require_match(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), FALSE);
	return self->require_match;
}

void
gsurf_prompt_request_set_prefer_input(GsurfPromptRequest *self, gboolean prefer_input)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	self->prefer_input = prefer_input;
}

gboolean
gsurf_prompt_request_get_prefer_input(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), FALSE);
	return self->prefer_input;
}

void
gsurf_prompt_request_set_list_mode(GsurfPromptRequest *self, gboolean list_mode)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	self->list_mode = list_mode;
}

gboolean
gsurf_prompt_request_get_list_mode(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), FALSE);
	return self->list_mode;
}

void
gsurf_prompt_request_set_list_marks(
	GsurfPromptRequest *self,
	gboolean            marks
){
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	self->no_marks = !marks;
}

gboolean
gsurf_prompt_request_get_list_marks(
	GsurfPromptRequest *self
){
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), TRUE);
	return !self->no_marks;
}

void
gsurf_prompt_request_add_candidate(GsurfPromptRequest *self, GsurfPromptCandidate *candidate)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	g_return_if_fail(candidate != NULL);
	g_ptr_array_add(self->candidates, candidate);
}

void
gsurf_prompt_request_set_candidates(GsurfPromptRequest *self, GPtrArray *candidates)
{
	guint i;

	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));

	g_ptr_array_set_size(self->candidates, 0);
	for (i = 0; candidates != NULL && i < candidates->len; i++)
		g_ptr_array_add(self->candidates,
			gsurf_prompt_candidate_copy(g_ptr_array_index(candidates, i)));
	g_signal_emit(self, signals[SIG_CANDIDATES_CHANGED], 0);
}

void
gsurf_prompt_request_set_selected(GsurfPromptRequest *self, guint index)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	self->selected = index;
}

guint
gsurf_prompt_request_get_selected(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), 0);
	return self->selected;
}

void
gsurf_prompt_request_set_completer(GsurfPromptRequest *self, GsurfPromptCompleter completer,
                                   gpointer user_data, GDestroyNotify destroy)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	clear_completer(self);
	self->completer = completer;
	self->completer_data = user_data;
	self->completer_destroy = destroy;
}

gboolean
gsurf_prompt_request_has_completer(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), FALSE);
	return self->completer != NULL;
}

GPtrArray *
gsurf_prompt_request_get_candidates(GsurfPromptRequest *self, const gchar *input)
{
	GPtrArray *out;
	guint i;

	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), NULL);

	if (self->completer != NULL) {
		out = self->completer(input != NULL ? input : "", self->completer_data);
		if (out != NULL)
			return out;
	}
	out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	for (i = 0; i < self->candidates->len; i++)
		g_ptr_array_add(out, gsurf_prompt_candidate_copy(g_ptr_array_index(self->candidates, i)));
	return out;
}

void
gsurf_prompt_request_finish(GsurfPromptRequest *self, const gchar *value)
{
	gboolean remote;

	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));

	if (self->finished)
		return;
	self->finished = TRUE;
	g_object_ref(self);
	remote = enter_for(self);
	g_signal_emit(self, signals[SIG_FINISHED], 0, value != NULL ? value : "");
	leave_for(remote);
	g_object_unref(self);
}

void
gsurf_prompt_request_cancel(GsurfPromptRequest *self)
{
	gboolean remote;

	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));

	if (self->finished)
		return;
	self->finished = TRUE;
	g_object_ref(self);
	remote = enter_for(self);
	g_signal_emit(self, signals[SIG_FINISHED], 0, NULL);
	leave_for(remote);
	g_object_unref(self);
}

gboolean
gsurf_prompt_request_is_finished(GsurfPromptRequest *self)
{
	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), TRUE);
	return self->finished;
}

void
gsurf_prompt_request_act(GsurfPromptRequest *self, const gchar *action,
                         const gchar *const *values)
{
	gboolean remote;

	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	g_return_if_fail(action != NULL);

	if (self->finished)
		return;
	g_object_ref(self);
	remote = enter_for(self);
	g_signal_emit(self, signals[SIG_ACTION], 0, action, values);
	leave_for(remote);
	g_object_unref(self);
}

/* The entry binding @key, or NULL. */
static ListKey *
find_list_key(GsurfPromptRequest *self, const gchar *key)
{
	guint i;

	for (i = 0; self->list_keys != NULL && i < self->list_keys->len; i++) {
		ListKey *k = g_ptr_array_index(self->list_keys, i);

		if (g_strcmp0(k->key, key) == 0)
			return k;
	}
	return NULL;
}

void
gsurf_prompt_request_add_list_key(GsurfPromptRequest *self, const gchar *key,
                                  const gchar *action, const gchar *label)
{
	ListKey *k;

	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	g_return_if_fail(key != NULL && *key != '\0');
	g_return_if_fail(action == NULL || *action != '\0');

	/* A NULL action unbinds the key: it gets its built-in meaning back. */
	k = find_list_key(self, key);
	if (action == NULL) {
		if (k != NULL)
			g_ptr_array_remove(self->list_keys, k);
		return;
	}

	/* A key bound again takes the new action (and label). */
	if (k == NULL) {
		if (self->list_keys == NULL)
			self->list_keys = g_ptr_array_new_with_free_func(list_key_free);
		k = g_new0(ListKey, 1);
		k->key = g_strdup(key);
		g_ptr_array_add(self->list_keys, k);
	}
	g_free(k->action);
	k->action = g_strdup(action);
	g_free(k->label);
	k->label = g_strdup(label != NULL ? label : action);
}

const gchar *
gsurf_prompt_request_get_list_key_action(GsurfPromptRequest *self, const gchar *key)
{
	ListKey *k;

	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), NULL);

	k = key != NULL ? find_list_key(self, key) : NULL;
	return k != NULL ? k->action : NULL;
}

const gchar *
gsurf_prompt_request_get_list_key_label(GsurfPromptRequest *self, const gchar *key)
{
	ListKey *k;

	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), NULL);

	k = key != NULL ? find_list_key(self, key) : NULL;
	return k != NULL ? k->label : NULL;
}

gchar **
gsurf_prompt_request_dup_list_keys(GsurfPromptRequest *self)
{
	g_autoptr(GStrvBuilder) builder = NULL;
	guint i;

	g_return_val_if_fail(GSURF_IS_PROMPT_REQUEST(self), NULL);

	builder = g_strv_builder_new();
	for (i = 0; self->list_keys != NULL && i < self->list_keys->len; i++)
		g_strv_builder_add(builder, ((ListKey *)g_ptr_array_index(self->list_keys, i))->key);
	return g_strv_builder_end(builder);
}

/* ================================================================== */
/* The provider chain                                                  */
/* ================================================================== */

static GObject *embedder_provider = NULL;

void
gsurf_prompt_set_provider(GObject *provider)
{
	g_return_if_fail(provider == NULL || GSURF_IS_PROMPT_PROVIDER(provider));
	g_set_object(&embedder_provider, provider);
}

GObject *
gsurf_prompt_get_provider(void)
{
	return embedder_provider;
}

/* Which provider call to make. */
typedef enum {
	CALL_READ,
	CALL_ECHO,
	CALL_MESSAGE
} Call;

typedef struct {
	Call                call;
	GsurfWindow        *window;
	GsurfPromptRequest *request;
	const gchar        *text;      /* sequence or message */
	GPtrArray          *list;
} Args;

static gboolean
call_provider(GsurfPromptProvider *provider, const Args *a)
{
	switch (a->call) {
	case CALL_READ:
		return gsurf_prompt_provider_read(provider, a->window, a->request);
	case CALL_ECHO:
		return gsurf_prompt_provider_echo(provider, a->window, a->text, a->list);
	case CALL_MESSAGE:
	default:
		return gsurf_prompt_provider_message(provider, a->window, a->text);
	}
}

/* The embedder's provider, then active modules, then the core
 * minibuffer of @window. */
static void
dispatch(const Args *a)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GPtrArray *modules = gsurf_module_manager_get_modules(mgr);
	GsurfMinibuffer *mb;
	guint i;

	if (embedder_provider != NULL &&
	    call_provider(GSURF_PROMPT_PROVIDER(embedder_provider), a))
		return;
	for (i = 0; modules != NULL && i < modules->len; i++) {
		GsurfModule *m = g_ptr_array_index(modules, i);

		if (gsurf_module_is_active(m) && GSURF_IS_PROMPT_PROVIDER(m) &&
		    call_provider(GSURF_PROMPT_PROVIDER(m), a))
			return;
	}

	mb = a->window != NULL ? gsurf_minibuffer_get_for_window(a->window) : NULL;
	switch (a->call) {
	case CALL_READ:
		if (mb != NULL)
			gsurf_minibuffer_read(mb, a->request);
		else
			gsurf_prompt_request_cancel(a->request);
		break;
	case CALL_ECHO:
		if (mb != NULL)
			gsurf_minibuffer_echo(mb, a->text, a->list);
		break;
	case CALL_MESSAGE:
	default:
		if (mb != NULL)
			gsurf_minibuffer_message(mb, a->text);
		else if (a->text != NULL)
			g_message("gsurf: %s", a->text);
		break;
	}
}

static GsurfWindow *
window_or_active(GsurfWindow *window)
{
	return window != NULL ? window
	                      : gsurf_module_manager_get_active_window(gsurf_module_manager_get_default());
}

static void
on_keymap_pending(GsurfKeymapManager *km, GsurfWindow *window, const gchar *sequence,
                  GPtrArray *continuations, gpointer user_data)
{
	(void)km;
	(void)user_data;
	gsurf_prompt_echo(window, sequence, continuations);
}

static void
on_keymap_message(GsurfKeymapManager *km, GsurfWindow *window, const gchar *text,
                  gpointer user_data)
{
	(void)km;
	(void)user_data;
	gsurf_prompt_message(window, text);
}

void
gsurf_prompt_follow_keymap(gpointer keymaps)
{
	g_return_if_fail(GSURF_IS_KEYMAP_MANAGER(keymaps));

	if (g_object_get_data(G_OBJECT(keymaps), "gsurf-prompt-followed") != NULL)
		return;
	g_object_set_data(G_OBJECT(keymaps), "gsurf-prompt-followed", GINT_TO_POINTER(1));
	g_signal_connect(keymaps, "pending-changed", G_CALLBACK(on_keymap_pending), NULL);
	g_signal_connect(keymaps, "message", G_CALLBACK(on_keymap_message), NULL);
}

void
gsurf_prompt_read(GsurfWindow *window, GsurfPromptRequest *request)
{
	Args a = { CALL_READ, window_or_active(window), request, NULL, NULL };

	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(request));
	gsurf_prompt_request_touch(request);
	dispatch(&a);
}

void
gsurf_prompt_echo(GsurfWindow *window, const gchar *sequence, GPtrArray *continuations)
{
	Args a = { CALL_ECHO, window_or_active(window), NULL, sequence, continuations };

	dispatch(&a);
}

void
gsurf_prompt_message(GsurfWindow *window, const gchar *text)
{
	Args a = { CALL_MESSAGE, window_or_active(window), NULL, text, NULL };

	g_return_if_fail(text != NULL);
	dispatch(&a);
}
