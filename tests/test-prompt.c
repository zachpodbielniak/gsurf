/*
 * test-prompt.c - Minibuffer requests, providers and the core minibuffer
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless (no window, no display):
 *   - candidates, fuzzy orderless matching, its ranking and highlights;
 *   - requests: answering once, cancelling, list actions, completers;
 *   - the provider chain: the embedder's provider, then modules, then the
 *     core minibuffer (which cancels without a window);
 *   - the core minibuffer's keys: editing (UTF-8), completion, selection,
 *     answers, C-g, the buffer list's marks and actions, echo, messages,
 *     and its JSON;
 *   - find-file's helpers: file name completion, history, path detection.
 */

#include <gsurf.h>
#include <gdk/gdk.h>
#include <glib/gstdio.h>
#include <string.h>

#include "core/gsurf-commands.h"
#include "test-util.h"

static gchar *home_dir = NULL;

/* ================================================================== */
/* Helpers                                                             */
/* ================================================================== */

static GPtrArray *
candidates(const gchar *first, ...)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	const gchar *label;
	va_list ap;

	va_start(ap, first);
	for (label = first; label != NULL; label = va_arg(ap, const gchar *)) {
		const gchar *detail = va_arg(ap, const gchar *);

		g_ptr_array_add(out, gsurf_prompt_candidate_new(label, detail, NULL, NULL));
	}
	va_end(ap);
	return out;
}

/* The labels of the filter's hits, joined by commas. */
static gchar *
filtered(GPtrArray *all, const gchar *input)
{
	g_autoptr(GArray) hits = gsurf_prompt_filter(all, input);
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; i < hits->len; i++) {
		if (i > 0)
			g_string_append_c(out, ',');
		g_string_append(out, ((GsurfPromptCandidate *)g_ptr_array_index(all,
			g_array_index(hits, guint, i)))->label);
	}
	return g_string_free(out, FALSE);
}

typedef struct {
	guint  finished;
	gchar *value;
	gboolean cancelled;
	gchar *action;
	gchar *action_values;
} Answer;

static void
on_finished(GsurfPromptRequest *req, const gchar *value, gpointer data)
{
	Answer *a = data;

	(void)req;
	a->finished++;
	g_free(a->value);
	a->value = g_strdup(value);
	a->cancelled = value == NULL;
}

static void
on_action(GsurfPromptRequest *req, const gchar *action, gchar **values, gpointer data)
{
	Answer *a = data;

	(void)req;
	g_free(a->action);
	g_free(a->action_values);
	a->action = g_strdup(action);
	a->action_values = g_strjoinv(",", values);
}

static void
answer_clear(Answer *a)
{
	g_free(a->value);
	g_free(a->action);
	g_free(a->action_values);
	memset(a, 0, sizeof *a);
}

static GsurfPromptRequest *
request_with(Answer *a, const gchar *prompt, GPtrArray *cands)
{
	GsurfPromptRequest *req = gsurf_prompt_request_new(prompt, GSURF_PROMPT_CATEGORY_TEXT);

	if (cands != NULL)
		gsurf_prompt_request_set_candidates(req, cands);
	g_signal_connect(req, "finished", G_CALLBACK(on_finished), a);
	g_signal_connect(req, "action", G_CALLBACK(on_action), a);
	return req;
}

/* Press canonical @key ("C-a", "RET", "é") in @mb. */
static gboolean
key(GsurfMinibuffer *mb, const gchar *k)
{
	guint keyval = 0, mods = 0;

	g_assert_true(gsurf_keyseq_key_to_event(k, &keyval, &mods));
	return gsurf_minibuffer_handle_key(mb, keyval, mods);
}

static void
type(GsurfMinibuffer *mb, const gchar *text)
{
	const gchar *p;

	for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
		gchar one[8] = { 0 };

		g_unichar_to_utf8(g_utf8_get_char(p), one);
		key(mb, g_strcmp0(one, " ") == 0 ? "SPC" : one);
	}
}

static const gchar *
selected_label(GsurfMinibuffer *mb)
{
	gint s = gsurf_minibuffer_get_selected(mb);

	if (s < 0)
		return NULL;
	return ((GsurfPromptCandidate *)g_ptr_array_index(gsurf_minibuffer_get_matches(mb), s))->label;
}

/* ================================================================== */
/* Candidates and matching                                             */
/* ================================================================== */

static void
test_candidate(void)
{
	g_autoptr(GsurfPromptCandidate) a = gsurf_prompt_candidate_new("Label", NULL, NULL, NULL);
	g_autoptr(GsurfPromptCandidate) b = gsurf_prompt_candidate_new("L", "d", "v", "#fff");
	g_autoptr(GsurfPromptCandidate) c = gsurf_prompt_candidate_copy(b);

	/* The value defaults to the label. */
	g_assert_cmpstr(a->value, ==, "Label");
	g_assert_null(a->detail);
	g_assert_cmpstr(c->label, ==, "L");
	g_assert_cmpstr(c->detail, ==, "d");
	g_assert_cmpstr(c->value, ==, "v");
	g_assert_cmpstr(c->color, ==, "#fff");
	g_assert_null(gsurf_prompt_candidate_copy(NULL));
}

/* Orderless: every term, any order, label or detail, any case; ranked
 * by the label. */
static void
test_filter(void)
{
	g_autoptr(GPtrArray) all = candidates(
		"GNU Emacs", "https://www.gnu.org/software/emacs/",
		"doom", "Doom Emacs: evil and C-x chords",
		"emacs", "GNU Emacs keys",
		"Mail", "https://mail.example.org/inbox",
		"emacs-lisp", "a dialect", NULL);
	g_autofree gchar *a = filtered(all, "");
	g_autofree gchar *b = filtered(all, "emacs");
	g_autofree gchar *c = filtered(all, "ORG mail");
	g_autofree gchar *d = filtered(all, "gnu emacs");
	g_autofree gchar *e = filtered(all, "zzz");
	g_autofree gchar *f = filtered(all, "  inbox   example ");
	g_autoptr(GArray) none = gsurf_prompt_filter(NULL, "x");

	g_assert_cmpstr(a, ==, "GNU Emacs,doom,emacs,Mail,emacs-lisp");
	/* Exact label, then label prefix, then label contains, then detail. */
	g_assert_cmpstr(b, ==, "emacs,emacs-lisp,GNU Emacs,doom");
	g_assert_cmpstr(c, ==, "Mail");
	g_assert_cmpstr(d, ==, "GNU Emacs,emacs");
	g_assert_cmpstr(e, ==, "");
	g_assert_cmpstr(f, ==, "Mail");
	g_assert_cmpuint(none->len, ==, 0);
}

/* fzf-style matching: characters in order with gaps, case ignored;
 * word starts and runs score higher; the positions are characters. */
static void
test_fuzzy(void)
{
	g_autoptr(GArray) pos = g_array_new(FALSE, FALSE, sizeof(guint));
	g_autoptr(GPtrArray) files = candidates(
		"gsurf-minibuffer.c", NULL,
		"gsurf-prompt.c", NULL,
		"GsurfPromptRequest.h", NULL,
		"README", NULL,
		"désordre.txt", NULL, NULL);
	g_autoptr(GPtrArray) sites = candidates(
		"GitHub", "https://github.com/",
		"GitLab", "https://gitlab.com/",
		"Hacker News", "https://news.ycombinator.com/", NULL);
	g_autofree gchar *a = NULL, *b = NULL, *c = NULL, *d = NULL, *e = NULL;

	/* Matches and misses. */
	g_assert_cmpint(gsurf_prompt_fuzzy_match("Downloads", "dl", NULL), >, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match("Downloads", "DWN", NULL), >, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match("Downloads", "sd", NULL), <, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match("ab", "abc", NULL), <, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match(NULL, "a", NULL), <, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match("x", "", NULL), ==, 0);
	/* A file name that is not UTF-8 still matches, without overruns. */
	g_assert_cmpint(gsurf_prompt_fuzzy_match("bad\xff\xc3name", "bn", NULL), >, 0);

	/* Word starts beat the middle of words; a run beats a gap. */
	g_assert_cmpint(gsurf_prompt_fuzzy_match("gsurf-prompt.c", "gp", NULL), >,
		gsurf_prompt_fuzzy_match("gsurf-minibuffer.c", "gp", NULL) < 0 ? 0 :
		gsurf_prompt_fuzzy_match("gsurf-minibuffer.c", "gp", NULL));
	g_assert_cmpint(gsurf_prompt_fuzzy_match("abcdef", "abc", NULL), >,
		gsurf_prompt_fuzzy_match("axbxcx", "abc", NULL));
	g_assert_cmpint(gsurf_prompt_fuzzy_match("GsurfPromptRequest", "gpr", NULL), >,
		gsurf_prompt_fuzzy_match("gsurfpromptrequest", "gpr", NULL));

	/* Positions: the tightest, most word-like place. */
	g_assert_cmpint(gsurf_prompt_fuzzy_match("a_xab", "ab", pos), >, 0);
	g_assert_cmpuint(pos->len, ==, 2);
	g_assert_cmpuint(g_array_index(pos, guint, 0), ==, 3);
	g_assert_cmpuint(g_array_index(pos, guint, 1), ==, 4);
	g_array_set_size(pos, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match("gsurf-prompt.c", "gpc", pos), >, 0);
	g_assert_cmpuint(g_array_index(pos, guint, 0), ==, 0);
	g_assert_cmpuint(g_array_index(pos, guint, 1), ==, 6);
	g_assert_cmpuint(g_array_index(pos, guint, 2), ==, 13);
	/* Characters, not bytes: "é" is one. */
	g_array_set_size(pos, 0);
	g_assert_cmpint(gsurf_prompt_fuzzy_match("désordre.txt", "SO", pos), >, 0);
	g_assert_cmpuint(g_array_index(pos, guint, 0), ==, 2);

	/* The filter ranks by score: "gpr" best at word starts. */
	a = filtered(files, "gpr");
	g_assert_cmpstr(a, ==, "GsurfPromptRequest.h,gsurf-prompt.c");
	b = filtered(files, "mini");
	g_assert_cmpstr(b, ==, "gsurf-minibuffer.c");
	c = filtered(sites, "gh");
	g_assert_cmpstr(c, ==, "GitHub");
	/* Terms in any order, each fuzzily; the detail too. */
	d = filtered(sites, "ycomb hn");
	g_assert_cmpstr(d, ==, "Hacker News");
	e = filtered(sites, "gtl");
	g_assert_cmpstr(e, ==, "GitLab");
}

/* The characters to highlight: every term's, a path's last part. */
static void
test_match_positions(void)
{
	g_autoptr(GArray) a = gsurf_prompt_match_positions("Downloads/", "~/dl");
	g_autoptr(GArray) b = gsurf_prompt_match_positions("Hacker News", "news ha");
	g_autoptr(GArray) c = gsurf_prompt_match_positions("Hacker News", "zzz");
	g_autoptr(GArray) d = gsurf_prompt_match_positions("x", NULL);

	g_assert_cmpuint(a->len, ==, 2);
	g_assert_cmpuint(g_array_index(a, guint, 0), ==, 0);
	g_assert_cmpuint(g_array_index(a, guint, 1), ==, 4);
	/* ascending, "news" then "ha" merged */
	g_assert_cmpuint(b->len, ==, 6);
	g_assert_cmpuint(g_array_index(b, guint, 0), ==, 0);
	g_assert_cmpuint(g_array_index(b, guint, 2), ==, 7);
	g_assert_cmpuint(c->len, ==, 0);
	g_assert_cmpuint(d->len, ==, 0);
}

/* ================================================================== */
/* Requests                                                            */
/* ================================================================== */

static GPtrArray *
complete_numbers(const gchar *input, gpointer data)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	guint *calls = data;
	guint i;

	(*calls)++;
	for (i = 1; i <= 3; i++) {
		g_autofree gchar *label = g_strdup_printf("%s%u", input, i);

		g_ptr_array_add(out, gsurf_prompt_candidate_new(label, NULL, NULL, NULL));
	}
	return out;
}

static void
test_request(void)
{
	Answer a = { 0 };
	g_autoptr(GPtrArray) cands = candidates("one", NULL, "two", NULL, NULL);
	g_autoptr(GsurfPromptRequest) req = request_with(&a, "Pick: ", cands);
	g_autoptr(GPtrArray) got = NULL;
	guint calls = 0;
	const gchar *const marked[] = { "x", "y", NULL };

	g_assert_cmpstr(gsurf_prompt_request_get_prompt(req), ==, "Pick: ");
	g_assert_cmpint(gsurf_prompt_request_get_category(req), ==, GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_initial(req, "on");
	g_assert_cmpstr(gsurf_prompt_request_get_initial(req), ==, "on");
	gsurf_prompt_request_set_require_match(req, TRUE);
	g_assert_true(gsurf_prompt_request_get_require_match(req));
	gsurf_prompt_request_set_list_mode(req, TRUE);
	g_assert_true(gsurf_prompt_request_get_list_mode(req));
	gsurf_prompt_request_set_selected(req, 1);
	g_assert_cmpuint(gsurf_prompt_request_get_selected(req), ==, 1);

	/* Fixed candidates are copied; a completer replaces them. */
	got = gsurf_prompt_request_get_candidates(req, "ignored");
	g_assert_cmpuint(got->len, ==, 2);
	g_clear_pointer(&got, g_ptr_array_unref);
	g_assert_false(gsurf_prompt_request_has_completer(req));
	gsurf_prompt_request_set_completer(req, complete_numbers, &calls, NULL);
	g_assert_true(gsurf_prompt_request_has_completer(req));
	got = gsurf_prompt_request_get_candidates(req, "n");
	g_assert_cmpuint(calls, ==, 1);
	g_assert_cmpstr(((GsurfPromptCandidate *)g_ptr_array_index(got, 0))->label, ==, "n1");

	/* An action while open; then the answer, once. */
	gsurf_prompt_request_act(req, "kill", marked);
	g_assert_cmpstr(a.action, ==, "kill");
	g_assert_cmpstr(a.action_values, ==, "x,y");
	g_assert_false(gsurf_prompt_request_is_finished(req));
	gsurf_prompt_request_finish(req, "two");
	gsurf_prompt_request_finish(req, "again");
	gsurf_prompt_request_cancel(req);
	g_assert_true(gsurf_prompt_request_is_finished(req));
	g_assert_cmpuint(a.finished, ==, 1);
	g_assert_cmpstr(a.value, ==, "two");
	g_assert_false(a.cancelled);
	/* No action after the end. */
	g_clear_pointer(&a.action, g_free);
	gsurf_prompt_request_act(req, "kill", marked);
	g_assert_null(a.action);
	answer_clear(&a);
}

/* ================================================================== */
/* The provider chain                                                  */
/* ================================================================== */

#define TEST_TYPE_PROVIDER (test_provider_get_type())
G_DECLARE_FINAL_TYPE(TestProvider, test_provider, TEST, PROVIDER, GsurfModule)

struct _TestProvider {
	GsurfModule parent_instance;
	gchar      *name;
	guint       reads, echoes, messages;
	gboolean    take;
};

static void test_provider_iface_init(GsurfPromptProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestProvider, test_provider, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_provider_iface_init))

static gboolean
provider_read(GsurfPromptProvider *p, GsurfWindow *window, GsurfPromptRequest *req)
{
	TestProvider *self = TEST_PROVIDER(p);

	(void)window;
	if (!self->take)
		return FALSE;
	self->reads++;
	gsurf_prompt_request_finish(req, self->name);
	return TRUE;
}

static gboolean
provider_echo(GsurfPromptProvider *p, GsurfWindow *window, const gchar *seq, GPtrArray *list)
{
	(void)window;
	(void)seq;
	(void)list;
	TEST_PROVIDER(p)->echoes++;
	return TEST_PROVIDER(p)->take;
}

static gboolean
provider_message(GsurfPromptProvider *p, GsurfWindow *window, const gchar *text)
{
	(void)window;
	(void)text;
	TEST_PROVIDER(p)->messages++;
	return TEST_PROVIDER(p)->take;
}

static void
test_provider_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->read = provider_read;
	iface->echo = provider_echo;
	iface->message = provider_message;
}

static const gchar *provider_name(GsurfModule *m) { return TEST_PROVIDER(m)->name; }
static gboolean provider_activate(GsurfModule *m) { (void)m; return TRUE; }

static void
test_provider_finalize(GObject *o)
{
	g_free(TEST_PROVIDER(o)->name);
	G_OBJECT_CLASS(test_provider_parent_class)->finalize(o);
}

static void
test_provider_class_init(TestProviderClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_provider_finalize;
	GSURF_MODULE_CLASS(klass)->get_name = provider_name;
	GSURF_MODULE_CLASS(klass)->activate = provider_activate;
}

static void
test_provider_init(TestProvider *self)
{
	(void)self;
}

static TestProvider *
provider_new(const gchar *name)
{
	TestProvider *p = g_object_new(TEST_TYPE_PROVIDER, NULL);

	p->name = g_strdup(name);
	p->take = TRUE;
	return p;
}

/* The embedder's provider, then active modules, then the core minibuffer
 * (which cancels without a window). */
static void
test_provider_chain(void)
{
	g_autoptr(TestProvider) embedder = provider_new("embedder");
	g_autoptr(TestProvider) module = provider_new("module");
	Answer a = { 0 };

	/* 1. Nothing but the core, and no window: cancelled. */
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", NULL);

		gsurf_prompt_read(NULL, req);
		g_assert_cmpuint(a.finished, ==, 1);
		g_assert_true(a.cancelled);
		answer_clear(&a);
	}

	/* 2. An active module provider takes it. */
	gsurf_module_set_enabled(GSURF_MODULE(module), TRUE);
	gsurf_module_manager_add_module(gsurf_module_manager_get_default(), GSURF_MODULE(module));
	gsurf_module_activate(GSURF_MODULE(module));
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", NULL);

		gsurf_prompt_read(NULL, req);
		g_assert_cmpstr(a.value, ==, "module");
		answer_clear(&a);
	}
	gsurf_prompt_echo(NULL, "C-x", NULL);
	gsurf_prompt_message(NULL, "hi");
	g_assert_cmpuint(module->echoes, ==, 1);
	g_assert_cmpuint(module->messages, ==, 1);

	/* 3. The embedder's provider goes first. */
	gsurf_prompt_set_provider(G_OBJECT(embedder));
	g_assert_true(gsurf_prompt_get_provider() == G_OBJECT(embedder));
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", NULL);

		gsurf_prompt_read(NULL, req);
		g_assert_cmpstr(a.value, ==, "embedder");
		answer_clear(&a);
	}
	g_assert_cmpuint(module->reads, ==, 1);

	/* 4. A provider that declines passes it on. */
	embedder->take = FALSE;
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", NULL);

		gsurf_prompt_read(NULL, req);
		g_assert_cmpstr(a.value, ==, "module");
		answer_clear(&a);
	}
	gsurf_prompt_set_provider(NULL);
	g_assert_null(gsurf_prompt_get_provider());
	gsurf_module_deactivate(GSURF_MODULE(module));
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", NULL);

		gsurf_prompt_read(NULL, req);
		g_assert_true(a.cancelled);
		answer_clear(&a);
	}
}

/* ================================================================== */
/* The core minibuffer                                                 */
/* ================================================================== */

static guint changes;

static void
on_changed(GsurfMinibuffer *mb, gpointer data)
{
	(void)mb;
	(void)data;
	changes++;
}

/* Typing, editing (UTF-8), the cursor. */
static void
test_minibuffer_editing(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	Answer a = { 0 };
	g_autoptr(GsurfPromptRequest) req = request_with(&a, "Text: ", NULL);

	g_signal_connect(mb, "changed", G_CALLBACK(on_changed), NULL);
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_HIDDEN);
	g_assert_false(key(mb, "a"));    /* nothing open: not the minibuffer's */

	gsurf_prompt_request_set_initial(req, "café");
	changes = 0;
	gsurf_minibuffer_read(mb, req);
	g_assert_cmpuint(changes, >, 0);
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_PROMPT);
	g_assert_true(gsurf_minibuffer_get_request(mb) == req);
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "café");
	g_assert_cmpuint(gsurf_minibuffer_get_cursor(mb), ==, 4);

	g_assert_true(key(mb, "DEL"));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "caf");
	g_assert_true(key(mb, "é"));
	g_assert_true(key(mb, "C-a"));
	g_assert_cmpuint(gsurf_minibuffer_get_cursor(mb), ==, 0);
	g_assert_true(key(mb, "C-d"));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "afé");
	g_assert_true(key(mb, "Right"));
	g_assert_true(key(mb, "C-f"));
	g_assert_cmpuint(gsurf_minibuffer_get_cursor(mb), ==, 2);
	g_assert_true(key(mb, "C-K"));     /* kill to the end */
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "af");
	g_assert_true(key(mb, "C-b"));
	g_assert_true(key(mb, "Left"));
	g_assert_true(key(mb, "Left"));   /* stays at 0 */
	g_assert_cmpuint(gsurf_minibuffer_get_cursor(mb), ==, 0);
	g_assert_true(key(mb, "End"));
	type(mb, " /usr/share");
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "af /usr/share");
	/* C-w deletes a word (a path component at a time). */
	g_assert_true(key(mb, "C-w"));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "af /usr/");
	g_assert_true(key(mb, "M-DEL"));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "af /");
	g_assert_true(key(mb, "Home"));
	g_assert_true(key(mb, "Delete"));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "f /");
	/* Unknown modified keys are swallowed, bare modifiers too. */
	g_assert_true(key(mb, "C-M-q"));
	g_assert_true(gsurf_minibuffer_handle_key(mb, GDK_KEY_Shift_L, 0));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "f /");
	g_assert_true(key(mb, "C-u"));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "");
	/* C-y with no window yanks nothing. */
	g_assert_true(key(mb, "C-y"));
	type(mb, "raw text");
	g_assert_true(key(mb, "RET"));    /* nothing to match: the input */
	g_assert_cmpstr(a.value, ==, "raw text");
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_HIDDEN);
	answer_clear(&a);
}

static gboolean has_hint(GsurfMinibuffer *mb, const gchar *key, const gchar *what);

/* Matching, selection, TAB, RET, M-RET, require-match, C-g. */
static void
test_minibuffer_completion(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GPtrArray) cands = candidates(
		"switch-buffer", "Switch tab", "switch-to-prev", NULL, "save-page", "Save",
		"scroll-down", NULL, NULL);
	Answer a = { 0 };

	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "M-x ", cands);

		gsurf_minibuffer_read(mb, req);
		g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 4);
		g_assert_cmpstr(selected_label(mb), ==, "switch-buffer");
		/* The hint line names the prompt's keys. */
		g_assert_true(has_hint(mb, "RET", "accept"));
		g_assert_true(has_hint(mb, "TAB", "complete"));
		g_assert_true(has_hint(mb, "C-j/C-k", "move"));
		g_assert_true(has_hint(mb, "M-RET", "as typed"));
		g_assert_true(has_hint(mb, "C-g", "cancel"));
		key(mb, "C-n");
		key(mb, "Down");
		g_assert_cmpstr(selected_label(mb), ==, "save-page");
		key(mb, "C-p");
		g_assert_cmpstr(selected_label(mb), ==, "switch-to-prev");
		key(mb, "M->");
		g_assert_cmpstr(selected_label(mb), ==, "scroll-down");
		key(mb, "C-n");                 /* stays at the end */
		g_assert_cmpstr(selected_label(mb), ==, "scroll-down");
		key(mb, "M-<");
		g_assert_cmpstr(selected_label(mb), ==, "switch-buffer");
		key(mb, "Page_Down");
		g_assert_cmpstr(selected_label(mb), ==, "scroll-down");

		/* Typing filters fuzzily: "sw" is in scroll-doWn too, after the
		 * two names starting with it. TAB completes the common prefix,
		 * then the only match. */
		type(mb, "sw");
		g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 3);
		g_assert_cmpstr(selected_label(mb), ==, "switch-buffer");
		key(mb, "C-a");
		key(mb, "C-K");
		type(mb, "swi");
		g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 2);
		key(mb, "TAB");
		g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "switch-");
		type(mb, "b");
		key(mb, "TAB");
		g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "switch-buffer");
		key(mb, "RET");
		g_assert_cmpstr(a.value, ==, "switch-buffer");
		answer_clear(&a);
	}
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "M-x ", cands);

		/* No common prefix to add: TAB takes the selected match. */
		gsurf_minibuffer_read(mb, req);
		type(mb, "sdn");
		g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 1);
		key(mb, "C-a");
		key(mb, "C-K");
		type(mb, "p");
		g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, >=, 2);
		key(mb, "C-n");
		key(mb, "TAB");
		g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, selected_label(mb));
		key(mb, "C-g");
		answer_clear(&a);
	}
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "Kill: ", cands);

		/* No match and a match is required: a message, still open. */
		gsurf_prompt_request_set_require_match(req, TRUE);
		gsurf_minibuffer_read(mb, req);
		type(mb, "zzz");
		g_assert_cmpint(gsurf_minibuffer_get_selected(mb), ==, -1);
		key(mb, "TAB");
		g_assert_cmpstr(gsurf_minibuffer_get_message(mb), ==, "[No match]");
		key(mb, "RET");
		g_assert_cmpuint(a.finished, ==, 0);
		g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_PROMPT);
		/* M-RET answers with the input as typed. */
		key(mb, "M-RET");
		g_assert_cmpstr(a.value, ==, "zzz");
		answer_clear(&a);
	}
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", cands);

		gsurf_prompt_request_set_selected(req, 2);
		gsurf_minibuffer_read(mb, req);
		g_assert_cmpstr(selected_label(mb), ==, "save-page");
		/* C-j / C-k move down and up (vertico, as Doom Emacs), never
		 * answer; M-RET answers as typed. */
		key(mb, "C-j");
		g_assert_cmpstr(selected_label(mb), ==, "scroll-down");
		key(mb, "C-k");
		key(mb, "C-k");
		g_assert_cmpstr(selected_label(mb), ==, "switch-to-prev");
		g_assert_cmpuint(a.finished, ==, 0);
		type(mb, "sa");
		key(mb, "M-RET");
		g_assert_cmpstr(a.value, ==, "sa");
		answer_clear(&a);
	}
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", cands);

		gsurf_minibuffer_read(mb, req);
		key(mb, "C-g");
		g_assert_true(a.cancelled);
		/* Closed; the earlier "[No match]" may still show a moment. */
		g_assert_cmpint(gsurf_minibuffer_get_state(mb), !=, GSURF_MINIBUFFER_PROMPT);
		g_assert_null(gsurf_minibuffer_get_request(mb));
		answer_clear(&a);
	}
	{
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "x", cands);

		gsurf_minibuffer_read(mb, req);
		key(mb, "ESC");
		g_assert_true(a.cancelled);
		answer_clear(&a);
	}
}

/* One prompt at a time; an answer from elsewhere closes it. */
/* A request that prefers its text (save-page, since 0.11.3): RET answers
 * as typed though a file matches; a candidate only when it was selected,
 * or completed with TAB. */
static void
test_minibuffer_prefer_input(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GPtrArray) files = candidates("~/page-old.pdf", NULL, "~/page-older.pdf", NULL, NULL);
	Answer a = { 0 };
	const struct { const gchar *keys; const gchar *want; } cases[] = {
		{ "RET", "~/page.pdf" },
		{ "C-n RET", "~/page-old.pdf" },
		{ "C-n C-n C-p RET", "~/page-old.pdf" },
		{ "C-n C-p RET", "~/page.pdf" },
		{ "C-p RET", "~/page.pdf" },
		{ "TAB RET", "~/page-old.pdf" },
		{ "C-n DEL f RET", "~/page.pdf" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(GsurfPromptRequest) req = request_with(&a, "Save page to: ", files);
		g_auto(GStrv) keys = g_strsplit(cases[i].keys, " ", -1);
		guint k;

		gsurf_prompt_request_set_prefer_input(req, TRUE);
		gsurf_prompt_request_set_initial(req, "~/page.pdf");
		gsurf_minibuffer_read(mb, req);
		/* the files do match, fuzzily */
		g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 2);
		g_assert_cmpint(gsurf_minibuffer_get_selected(mb), ==, -1);
		for (k = 0; keys[k] != NULL; k++)
			key(mb, keys[k]);
		g_assert_cmpstr(a.value, ==, cases[i].want);
		answer_clear(&a);
	}
}

static void
test_minibuffer_replace(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	Answer first = { 0 }, second = { 0 };
	g_autoptr(GsurfPromptRequest) a = request_with(&first, "a", NULL);
	g_autoptr(GsurfPromptRequest) b = request_with(&second, "b", NULL);

	gsurf_minibuffer_read(mb, a);
	gsurf_minibuffer_read(mb, b);
	g_assert_true(first.cancelled);
	g_assert_true(gsurf_minibuffer_get_request(mb) == b);
	gsurf_prompt_request_finish(b, "elsewhere");
	g_assert_cmpstr(second.value, ==, "elsewhere");
	g_assert_null(gsurf_minibuffer_get_request(mb));
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_HIDDEN);
	gsurf_minibuffer_cancel(mb);    /* nothing open: nothing happens */
	answer_clear(&first);
	answer_clear(&second);
}

/* Whether the hint line has @key doing @what. */
static gboolean
has_hint(GsurfMinibuffer *mb, const gchar *key, const gchar *what)
{
	GPtrArray *hints = gsurf_minibuffer_get_hints(mb);
	guint i;

	for (i = 0; i < hints->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(hints, i);
		g_autofree gchar *description = gsurf_keymap_entry_describe(e);

		if (g_strcmp0(e->key, key) == 0 && g_strcmp0(description, what) == 0)
			return TRUE;
	}
	return FALSE;
}

/* The buffer list: move, mark, unmark, act, choose, quit. */
static void
test_minibuffer_list(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GPtrArray) cands = candidates("a", NULL, "b", NULL, "c", NULL, "d", NULL, NULL);
	Answer a = { 0 };
	g_autoptr(GsurfPromptRequest) req = request_with(&a, "Buffers", cands);
	g_autofree gchar *json = NULL;

	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_minibuffer_read(mb, req);
	/* Letters are commands, not input. */
	key(mb, "j");
	key(mb, "d");                   /* mark b, move to c */
	g_assert_true(gsurf_minibuffer_is_marked(mb, 1));
	g_assert_cmpstr(selected_label(mb), ==, "c");
	key(mb, "d");                   /* mark c */
	key(mb, "C-k");                 /* C-j / C-k move too */
	key(mb, "C-j");
	key(mb, "k");
	key(mb, "k");                   /* back on b */
	key(mb, "u");                   /* unmark b */
	g_assert_false(gsurf_minibuffer_is_marked(mb, 1));
	g_assert_true(gsurf_minibuffer_is_marked(mb, 2));
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb), ==, "");
	json = gsurf_minibuffer_render_json(mb);
	g_assert_nonnull(strstr(json, "\"list\":true"));
	/* The hint line names the list's keys. */
	g_assert_true(has_hint(mb, "d", "mark"));
	g_assert_true(has_hint(mb, "x", "kill marked"));
	g_assert_true(has_hint(mb, "q", "quit"));
	g_assert_false(has_hint(mb, "TAB", "complete"));
	g_assert_nonnull(strstr(json, "\"hints\":[{\"key\":\"RET\",\"description\":\"choose\""));
	g_assert_nonnull(strstr(json, "\"label\":\"c\",\"detail\":\"\",\"color\":\"\",\"marked\":true"));
	key(mb, "x");
	g_assert_cmpstr(a.action, ==, "kill");
	g_assert_cmpstr(a.action_values, ==, "c");
	g_assert_false(gsurf_minibuffer_is_marked(mb, 2));
	/* x with no marks says so. */
	key(mb, "x");
	g_assert_nonnull(strstr(gsurf_minibuffer_get_message(mb), "No marks"));
	/* U clears marks; G / g go to the ends; RET chooses. */
	key(mb, "d");
	key(mb, "U");
	g_assert_false(gsurf_minibuffer_is_marked(mb, 2));
	key(mb, "G");
	g_assert_cmpstr(selected_label(mb), ==, "d");
	key(mb, "g");
	key(mb, "RET");
	g_assert_cmpstr(a.value, ==, "a");
	answer_clear(&a);
	{
		g_autoptr(GsurfPromptRequest) again = request_with(&a, "Buffers", cands);

		gsurf_prompt_request_set_list_mode(again, TRUE);
		gsurf_minibuffer_read(mb, again);
		key(mb, "q");
		g_assert_true(a.cancelled);
		answer_clear(&a);
	}
}

static gboolean
quit_loop(gpointer loop)
{
	g_main_loop_quit(loop);
	return G_SOURCE_REMOVE;
}

/* The echo area and messages; a message goes after a while; JSON. */
/* candidates() pairs labels with details; make each detail the value
 * too, so a candidate keeps its identity while its label changes. */
static void
values_from_details(GPtrArray *cands)
{
	guint i;

	for (i = 0; i < cands->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(cands, i);

		g_free(c->value);
		c->value = g_strdup(c->detail);
	}
}

/* Counts GsurfPromptRequest::candidates-changed. */
static void
count_signal(GsurfPromptRequest *request, gpointer user_data)
{
	(void)request;
	(*(guint *)user_data)++;
}

/*
 * Live candidates (0.9.0): replacing an open request's candidates
 * (gsurf_prompt_request_set_candidates(), as the download list does on
 * progress) emits candidates-changed, and the open minibuffer matches the
 * input against the new set at once, keeping the selected candidate
 * selected by value even when its position or label changes; when it is
 * gone, the selection falls back to the first match.
 */
static void
test_minibuffer_live_candidates(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GPtrArray) first = candidates("alpha 10%", "a", "beta 10%", "b",
		"gamma 10%", "c", NULL);
	g_autoptr(GPtrArray) later = NULL;
	g_autoptr(GPtrArray) gone = NULL;
	Answer a = { 0 };
	g_autoptr(GsurfPromptRequest) req = request_with(&a, "Downloads", first);
	guint emitted = 0;

	values_from_details(first);
	gsurf_prompt_request_set_candidates(req, first);
	g_signal_connect(req, "candidates-changed", G_CALLBACK(count_signal), &emitted);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_minibuffer_read(mb, req);
	key(mb, "j");
	g_assert_cmpstr(selected_label(mb), ==, "beta 10%");

	/* Progress: new labels, a new first entry; beta stays selected. */
	later = candidates("delta 0%", "d", "alpha 50%", "a", "beta 60%", "b",
		"gamma 70%", "c", NULL);
	values_from_details(later);
	gsurf_prompt_request_set_candidates(req, later);
	g_assert_cmpuint(emitted, ==, 1);
	g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 4);
	g_assert_cmpstr(selected_label(mb), ==, "beta 60%");

	/* The selected one is gone: the first match is selected. */
	gone = candidates("delta 5%", "d", "alpha 90%", "a", NULL);
	values_from_details(gone);
	gsurf_prompt_request_set_candidates(req, gone);
	g_assert_cmpuint(emitted, ==, 2);
	g_assert_cmpuint(gsurf_minibuffer_get_matches(mb)->len, ==, 2);
	g_assert_cmpstr(selected_label(mb), ==, "delta 5%");

	/* Closed: a later replacement reaches nobody. */
	key(mb, "C-g");
	gsurf_prompt_request_set_candidates(req, first);
	g_assert_cmpuint(emitted, ==, 3);
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), !=, GSURF_MINIBUFFER_PROMPT);
}

/* Keys a list-mode request binds itself (0.11.0): they act on the marks,
 * else on the selection, the list stays open, the hint line shows them,
 * and they win over the list's own keys; a handler may answer at once. */
static void
on_own_answer(GsurfPromptRequest *req, const gchar *action, gchar **values, gpointer data)
{
	(void)values;
	(void)data;
	if (g_strcmp0(action, "yes") == 0)
		gsurf_prompt_request_finish(req, "yes");
}

static void
test_minibuffer_list_keys(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GPtrArray) cands = candidates("one", "1", "two", "2", "three", "3", NULL);
	Answer a = { 0 };
	g_autoptr(GsurfPromptRequest) req = request_with(&a, "Scripts", NULL);
	g_autoptr(GsurfPromptRequest) ask = NULL;
	g_auto(GStrv) keys = NULL;

	values_from_details(cands);
	gsurf_prompt_request_set_candidates(req, cands);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_add_list_key(req, "RET", "toggle", "toggle");
	gsurf_prompt_request_add_list_key(req, "e", "edit", NULL);
	gsurf_prompt_request_add_list_key(req, "u", "update", "update");
	gsurf_prompt_request_add_list_key(req, "e", "edit", "edit it");
	keys = gsurf_prompt_request_dup_list_keys(req);
	g_assert_cmpuint(g_strv_length(keys), ==, 3);
	g_assert_cmpstr(gsurf_prompt_request_get_list_key_action(req, "u"), ==, "update");
	g_assert_cmpstr(gsurf_prompt_request_get_list_key_label(req, "e"), ==, "edit it");
	g_assert_null(gsurf_prompt_request_get_list_key_action(req, "x"));
	gsurf_minibuffer_read(mb, req);

	/* 1. The hint line: the request's keys replace RET and u. */
	g_assert_true(has_hint(mb, "RET", "toggle"));
	g_assert_true(has_hint(mb, "u", "update"));
	g_assert_true(has_hint(mb, "e", "edit it"));
	g_assert_false(has_hint(mb, "RET", "choose"));
	g_assert_false(has_hint(mb, "u", "unmark"));
	g_assert_true(has_hint(mb, "d", "mark"));

	/* 2. RET on the selection: an action, not an answer. */
	key(mb, "j");
	key(mb, "RET");
	g_assert_cmpstr(a.action, ==, "toggle");
	g_assert_cmpstr(a.action_values, ==, "2");
	g_assert_cmpuint(a.finished, ==, 0);
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_PROMPT);

	/* 3. Marks win over the selection; u is no longer unmark. */
	key(mb, "g");
	key(mb, "d");
	key(mb, "d");
	key(mb, "e");
	g_assert_cmpstr(a.action, ==, "edit");
	g_assert_cmpstr(a.action_values, ==, "1,2");
	key(mb, "u");
	g_assert_cmpstr(a.action, ==, "update");
	g_assert_cmpstr(a.action_values, ==, "3");

	/* 4. A handler that answers closes the list (y/n prompts). */
	ask = request_with(&a, "Install? (y/n)", cands);
	gsurf_prompt_request_set_list_mode(ask, TRUE);
	gsurf_prompt_request_add_list_key(ask, "y", "yes", "install");
	g_signal_connect(ask, "action", G_CALLBACK(on_own_answer), NULL);
	gsurf_minibuffer_read(mb, ask);
	key(mb, "y");
	g_assert_cmpstr(a.value, ==, "yes");
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), !=, GSURF_MINIBUFFER_PROMPT);
	answer_clear(&a);
}

static void
test_minibuffer_echo(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GsurfKeymap) map = gsurf_keymap_new();
	g_auto(GStrv) prefix = gsurf_keyseq_parse("C-x", NULL);
	g_autoptr(GPtrArray) entries = NULL;
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	g_autofree gchar *json = NULL;

	gsurf_keymap_bind(map, "C-x C-s", "save-page", NULL);
	gsurf_keymap_bind(map, "C-x 5 2", "quit", NULL);
	entries = gsurf_keymap_list_continuations(map, (const gchar *const *)prefix, 1);

	gsurf_minibuffer_echo(mb, "C-x", NULL);
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_ECHO);
	g_assert_cmpstr(gsurf_minibuffer_get_echo_sequence(mb), ==, "C-x");
	g_assert_null(gsurf_minibuffer_get_echo_entries(mb));
	g_assert_cmpuint(gsurf_minibuffer_get_hints(mb)->len, ==, 0);
	gsurf_minibuffer_echo(mb, "C-x", entries);
	g_assert_cmpuint(gsurf_minibuffer_get_echo_entries(mb)->len, ==, 2);
	/* The hint line: each key that may follow and, tersely, what it
	 * does (the command, or +prefix), as szzl's hint line. */
	g_assert_cmpuint(gsurf_minibuffer_get_hints(mb)->len, ==, 2);
	g_assert_true(has_hint(mb, "C-s", "save-page"));
	g_assert_true(has_hint(mb, "5", "+prefix"));
	json = gsurf_minibuffer_render_json(mb);
	g_assert_nonnull(strstr(json, "\"state\":\"echo\""));
	g_assert_nonnull(strstr(json, "\"key\":\"C-s\""));
	g_assert_nonnull(strstr(json, "\"key\":\"5\",\"description\":\"+prefix\",\"prefix\":true"));
	/* which-key's order (0.9.0): a bare key before a Ctrl key. */
	g_assert_nonnull(strstr(json, "\"hints\":[{\"key\":\"5\",\"description\":\"+prefix\""));
	g_assert_cmpstr(((GsurfKeymapEntry *)g_ptr_array_index(gsurf_minibuffer_get_hints(mb), 0))->key,
		==, "5");
	g_assert_cmpstr(((GsurfKeymapEntry *)g_ptr_array_index(gsurf_minibuffer_get_hints(mb), 1))->key,
		==, "C-s");
	gsurf_minibuffer_echo(mb, NULL, NULL);
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_HIDDEN);
	g_assert_cmpuint(gsurf_minibuffer_get_hints(mb)->len, ==, 0);

	/* A message for a while; a new sequence replaces it. */
	gsurf_minibuffer_message(mb, "Quit");
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_MESSAGE);
	g_assert_cmpstr(gsurf_minibuffer_get_message(mb), ==, "Quit");
	gsurf_minibuffer_echo(mb, "C-x", NULL);
	g_assert_null(gsurf_minibuffer_get_message(mb));
	gsurf_minibuffer_echo(mb, NULL, NULL);
	gsurf_minibuffer_message(mb, "Wrote /tmp/x");
	g_timeout_add(GSURF_MINIBUFFER_MESSAGE_MS + 300, quit_loop, loop);
	g_main_loop_run(loop);
	g_assert_null(gsurf_minibuffer_get_message(mb));
	g_assert_cmpint(gsurf_minibuffer_get_state(mb), ==, GSURF_MINIBUFFER_HIDDEN);

	/* Claimed by a renderer, or not. */
	g_assert_false(gsurf_minibuffer_get_claimed(mb));
	gsurf_minibuffer_set_claimed(mb, TRUE);
	g_assert_true(gsurf_minibuffer_get_claimed(mb));
	g_assert_null(gsurf_minibuffer_get_window(mb));
}

/* ================================================================== */
/* find-file's helpers                                                 */
/* ================================================================== */

static gchar *
labels_of(GPtrArray *list)
{
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; i < list->len; i++) {
		if (i > 0)
			g_string_append_c(out, ',');
		g_string_append(out, ((GsurfPromptCandidate *)g_ptr_array_index(list, i))->label);
	}
	return g_string_free(out, FALSE);
}

static void
test_complete_file(void)
{
	g_autofree gchar *docs = g_build_filename(home_dir, "Documents", NULL);
	g_autofree gchar *down = g_build_filename(home_dir, "Downloads", NULL);
	g_autofree gchar *dotfile = g_build_filename(home_dir, ".dotrc", NULL);
	g_autofree gchar *file = g_build_filename(home_dir, "dog.txt", NULL);
	g_autofree gchar *abs = g_strconcat(home_dir, "/DOW", NULL);
	g_autoptr(GPtrArray) a = NULL;
	g_autoptr(GPtrArray) b = NULL;
	g_autoptr(GPtrArray) c = NULL;
	g_autoptr(GPtrArray) d = NULL;
	g_autoptr(GPtrArray) e = NULL;
	g_autofree gchar *la = NULL, *lb = NULL, *lc = NULL, *ld = NULL;

	g_assert_cmpint(g_mkdir_with_parents(docs, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(down, 0700), ==, 0);
	g_assert_true(g_file_set_contents(dotfile, "", -1, NULL));
	g_assert_true(g_file_set_contents(file, "", -1, NULL));

	/* Directories first with their slash; the value keeps "~/". */
	a = gsurf_commands_complete_file("~/d");
	la = labels_of(a);
	g_assert_cmpstr(la, ==, "Documents/,Downloads/,dog.txt");
	g_assert_cmpstr(((GsurfPromptCandidate *)g_ptr_array_index(a, 1))->value, ==, "~/Downloads/");
	g_assert_null(((GsurfPromptCandidate *)g_ptr_array_index(a, 2))->color);
	/* Hidden only when asked for; "~" alone is the home. */
	b = gsurf_commands_complete_file("~/.");
	lb = labels_of(b);
	g_assert_cmpstr(lb, ==, ".dotrc");
	c = gsurf_commands_complete_file("~");
	lc = labels_of(c);
	g_assert_cmpstr(lc, ==, "Documents/,Downloads/,dog.txt");
	/* An absolute path, case ignored; and the inside of a directory. */
	d = gsurf_commands_complete_file(abs);
	ld = labels_of(d);
	g_assert_cmpstr(ld, ==, "Downloads/");
	e = gsurf_commands_complete_file("~/Documents/");
	g_assert_cmpuint(e->len, ==, 0);
	g_clear_pointer(&e, g_ptr_array_unref);
	/* Fuzzy: "dl" is in Downloads only; "dt" best in dog.txt (both at
	 * word starts) before Documents (t mid-word). */
	e = gsurf_commands_complete_file("~/dl");
	{
		g_autofree gchar *le = labels_of(e);

		g_assert_cmpstr(le, ==, "Downloads/");
	}
	g_clear_pointer(&e, g_ptr_array_unref);
	e = gsurf_commands_complete_file("~/dt");
	{
		g_autofree gchar *le = labels_of(e);

		g_assert_cmpstr(le, ==, "dog.txt,Documents/");
	}
	g_clear_pointer(&e, g_ptr_array_unref);
	/* A file:// address stays one: names percent-encoded, what is
	 * typed decoded, a half escape left out. */
	{
		g_autofree gchar *odd = g_build_filename(docs, "100% \303\251?#.txt", NULL);
		g_autofree gchar *base = g_strdup_printf("file://%s/Documents/", home_dir);
		const gchar *typed[] = { "", "100%25%20", "100%2", "100", "100%25%20%C3" };
		guint i;

		g_assert_true(g_file_set_contents(odd, "", -1, NULL));
		for (i = 0; i < G_N_ELEMENTS(typed); i++) {
			g_autofree gchar *input = g_strconcat(base, typed[i], NULL);
			g_autofree gchar *want = g_strconcat(base, "100%25%20%C3%A9%3F%23.txt", NULL);
			g_autofree gchar *back = NULL;
			GsurfPromptCandidate *c;

			e = gsurf_commands_complete_file(input);
			g_assert_cmpuint(e->len, ==, 1);
			c = g_ptr_array_index(e, 0);
			g_assert_cmpstr(c->label, ==, "100% \303\251?#.txt");
			g_assert_cmpstr(c->value, ==, want);
			back = g_filename_from_uri(c->value, NULL, NULL);
			g_assert_cmpstr(back, ==, odd);
			g_clear_pointer(&e, g_ptr_array_unref);
		}
		g_assert_cmpint(g_remove(odd), ==, 0);
	}
	/* Addresses that name no local file. */
	e = gsurf_commands_complete_file("file://");
	g_assert_cmpuint(e->len, ==, 0);
	g_clear_pointer(&e, g_ptr_array_unref);
	e = gsurf_commands_complete_file("file://other.example/tmp/x");
	g_assert_cmpuint(e->len, ==, 0);
	g_clear_pointer(&e, g_ptr_array_unref);
	/* Not a path, or no such directory: nothing. */
	e = gsurf_commands_complete_file("example.com");
	g_assert_cmpuint(e->len, ==, 0);
	g_clear_pointer(&e, g_ptr_array_unref);
	e = gsurf_commands_complete_file("/no/such/dir/x");
	g_assert_cmpuint(e->len, ==, 0);
	g_clear_pointer(&e, g_ptr_array_unref);
	/* "~" then a non-slash (a "~user" form) has no slash to split
	 * on: nothing, and no crash (#499). */
	e = gsurf_commands_complete_file("~x");
	g_assert_cmpuint(e->len, ==, 0);
	g_clear_pointer(&e, g_ptr_array_unref);
	e = gsurf_commands_complete_file("~zach");
	g_assert_cmpuint(e->len, ==, 0);
}

/* The save-page / print-pdf file name: a long title is cut at a
 * character boundary, never inside one (#526). */
static void
test_default_file(void)
{
	g_autoptr(GString) title = g_string_new("a");
	g_autofree gchar *path = NULL;
	g_autofree gchar *name = NULL;
	guint i;

	/* "a" then 3-byte euro signs: byte 80 falls inside the 27th one
	 * (bytes 79-81), so the cut must stop at 79 */
	for (i = 0; i < 40; i++)
		g_string_append(title, "\xe2\x82\xac");
	path = gsurf_commands_default_file(title->str, "pdf");
	g_assert_true(g_utf8_validate(path, -1, NULL));
	name = g_path_get_basename(path);
	g_assert_true(g_str_has_suffix(name, ".pdf"));
	g_assert_cmpuint(strlen(name) - strlen(".pdf"), ==, 79);
	g_clear_pointer(&path, g_free);
	g_clear_pointer(&name, g_free);
	/* unsafe characters replaced; no title is "page" */
	path = gsurf_commands_default_file("a/b:c", "mhtml");
	g_assert_true(g_str_has_suffix(path, "/a_b_c.mhtml"));
	g_clear_pointer(&path, g_free);
	path = gsurf_commands_default_file(NULL, "pdf");
	g_assert_true(g_str_has_suffix(path, "/page.pdf"));
}

static void
test_is_path(void)
{
	g_assert_true(gsurf_commands_is_path("/etc"));
	g_assert_true(gsurf_commands_is_path("~"));
	g_assert_true(gsurf_commands_is_path("~/x"));
	g_assert_true(gsurf_commands_is_path("./a"));
	g_assert_true(gsurf_commands_is_path("../a"));
	g_assert_true(gsurf_commands_is_path("file:///tmp"));
	g_assert_false(gsurf_commands_is_path("example.com"));
	g_assert_false(gsurf_commands_is_path("gnu emacs"));
	g_assert_false(gsurf_commands_is_path(".hidden"));
	g_assert_false(gsurf_commands_is_path(NULL));
}

/* Newest first, one per URI, the latest title; the limit holds. */
static void
test_history(void)
{
	g_autofree gchar *path = g_build_filename(home_dir, "history", NULL);
	g_autoptr(GPtrArray) all = NULL;
	g_autoptr(GPtrArray) one = NULL;
	g_autoptr(GPtrArray) none = NULL;
	GsurfPromptCandidate *c;

	g_assert_true(g_file_set_contents(path,
		"https://a.example/\tA old\n"
		"https://b.example/\n"
		"https://a.example/\tA new\n"
		"\n"
		"https://c.example/\tC\n", -1, NULL));
	all = gsurf_commands_read_history(path, 100);
	g_assert_cmpuint(all->len, ==, 3);
	c = g_ptr_array_index(all, 0);
	g_assert_cmpstr(c->label, ==, "C");
	g_assert_cmpstr(c->value, ==, "https://c.example/");
	c = g_ptr_array_index(all, 1);
	g_assert_cmpstr(c->label, ==, "A new");
	g_assert_cmpstr(c->detail, ==, "https://a.example/");
	c = g_ptr_array_index(all, 2);
	g_assert_cmpstr(c->label, ==, "https://b.example/");
	one = gsurf_commands_read_history(path, 1);
	g_assert_cmpuint(one->len, ==, 1);
	none = gsurf_commands_read_history("/no/such/history", 10);
	g_assert_cmpuint(none->len, ==, 0);
}

int
main(int argc, char *argv[])
{
	g_autoptr(GError) error = NULL;
	gint status;

	/* A home of our own for file completion ("~/..."), before GLib
	 * caches the real one. */
	home_dir = g_dir_make_tmp("gsurf-prompt-home-XXXXXX", &error);
	g_assert_no_error(error);
	g_setenv("HOME", home_dir, TRUE);
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/prompt/candidate", test_candidate);
	g_test_add_func("/gsurf/prompt/filter", test_filter);
	g_test_add_func("/gsurf/prompt/fuzzy", test_fuzzy);
	g_test_add_func("/gsurf/prompt/match-positions", test_match_positions);
	g_test_add_func("/gsurf/prompt/request", test_request);
	g_test_add_func("/gsurf/prompt/provider-chain", test_provider_chain);
	g_test_add_func("/gsurf/prompt/minibuffer/editing", test_minibuffer_editing);
	g_test_add_func("/gsurf/prompt/minibuffer/completion", test_minibuffer_completion);
	g_test_add_func("/gsurf/prompt/minibuffer/prefer-input", test_minibuffer_prefer_input);
	g_test_add_func("/gsurf/prompt/minibuffer/replace", test_minibuffer_replace);
	g_test_add_func("/gsurf/prompt/minibuffer/list", test_minibuffer_list);
	g_test_add_func("/gsurf/prompt/minibuffer/live-candidates", test_minibuffer_live_candidates);
	g_test_add_func("/gsurf/prompt/minibuffer/echo", test_minibuffer_echo);
	g_test_add_func("/gsurf/prompt/minibuffer/list-keys", test_minibuffer_list_keys);
	g_test_add_func("/gsurf/prompt/commands/complete-file", test_complete_file);
	g_test_add_func("/gsurf/prompt/commands/default-file", test_default_file);
	g_test_add_func("/gsurf/prompt/commands/is-path", test_is_path);
	g_test_add_func("/gsurf/prompt/commands/history", test_history);

	status = g_test_run();
	gsurf_test_rmtree(home_dir);
	g_free(home_dir);
	return status;
}
