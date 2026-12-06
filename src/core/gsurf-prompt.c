/*
 * gsurf-prompt.c - Minibuffer requests: completing-read for gsurf
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "core/gsurf-prompt.h"

#include "config/gsurf-keymap.h"
#include "core/gsurf-minibuffer.h"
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
static gboolean
contains_folded(const gchar *haystack, const gchar *needle)
{
	g_autofree gchar *folded = NULL;

	if (haystack == NULL)
		return FALSE;
	folded = g_utf8_casefold(haystack, -1);
	return strstr(folded, needle) != NULL;
}

/* A match and how well its label matches (lower is better). */
typedef struct {
	guint index;
	guint rank;
} Ranked;

static gint
compare_ranked(gconstpointer a, gconstpointer b)
{
	const Ranked *ra = a;
	const Ranked *rb = b;

	if (ra->rank != rb->rank)
		return ra->rank < rb->rank ? -1 : 1;
	return ra->index < rb->index ? -1 : (ra->index > rb->index);
}

/* 0: the label is the input; 1: it starts with it; 2: it holds every
 * term; 3: some term is only in the detail. */
static guint
rank_of(const GsurfPromptCandidate *c, const gchar *folded_input, gchar **terms)
{
	g_autofree gchar *label = g_utf8_casefold(c->label, -1);
	guint t;

	if (*folded_input != '\0' && g_strcmp0(label, folded_input) == 0)
		return 0;
	if (*folded_input != '\0' && g_str_has_prefix(label, folded_input))
		return 1;
	for (t = 0; terms[t] != NULL; t++)
		if (*terms[t] != '\0' && strstr(label, terms[t]) == NULL)
			return 3;
	return 2;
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

	/* 1. The terms, case-folded once. */
	folded = g_utf8_casefold(input != NULL ? input : "", -1);
	g_strstrip(folded);
	terms = g_strsplit_set(folded, " \t", -1);
	for (t = 0; terms[t] != NULL; t++)
		if (*terms[t] != '\0')
			empty = FALSE;

	/* 2. Every term in the label or the detail. */
	for (i = 0; i < candidates->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(candidates, i);
		gboolean all = TRUE;
		Ranked r;

		for (t = 0; terms[t] != NULL && all; t++) {
			if (*terms[t] == '\0')
				continue;
			all = contains_folded(c->label, terms[t]) || contains_folded(c->detail, terms[t]);
		}
		if (!all)
			continue;
		r.index = i;
		r.rank = empty ? 0 : rank_of(c, folded, terms);
		g_array_append_val(ranked, r);
	}

	/* 3. Better label matches first; the original order otherwise. */
	g_array_sort(ranked, compare_ranked);
	for (i = 0; i < ranked->len; i++)
		g_array_append_val(out, g_array_index(ranked, Ranked, i).index);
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
	gboolean             list_mode;
	guint                selected;
	GPtrArray           *candidates;   /* GsurfPromptCandidate* */
	GsurfPromptCompleter completer;
	gpointer             completer_data;
	GDestroyNotify       completer_destroy;
	gboolean             finished;
};

G_DEFINE_FINAL_TYPE(GsurfPromptRequest, gsurf_prompt_request, G_TYPE_OBJECT)

enum {
	SIG_FINISHED,
	SIG_ACTION,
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
}

static void
gsurf_prompt_request_init(GsurfPromptRequest *self)
{
	self->candidates = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_prompt_candidate_free);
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
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));

	if (self->finished)
		return;
	self->finished = TRUE;
	g_object_ref(self);
	g_signal_emit(self, signals[SIG_FINISHED], 0, value != NULL ? value : "");
	g_object_unref(self);
}

void
gsurf_prompt_request_cancel(GsurfPromptRequest *self)
{
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));

	if (self->finished)
		return;
	self->finished = TRUE;
	g_object_ref(self);
	g_signal_emit(self, signals[SIG_FINISHED], 0, NULL);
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
	g_return_if_fail(GSURF_IS_PROMPT_REQUEST(self));
	g_return_if_fail(action != NULL);

	if (self->finished)
		return;
	g_signal_emit(self, signals[SIG_ACTION], 0, action, values);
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
