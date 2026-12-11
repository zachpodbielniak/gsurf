/*
 * test-describe-bindings.c - The describe-bindings command (0.9.0)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless: an embedder prompt provider records the request the command
 * opens. Checks that the candidates hold the active profile's sequences
 * (leader ones written with the leader: "SPC b b"), the config's core
 * keybinds and command bindings, each with its command and source in the
 * detail; that the input narrows them by key or by what they do; that
 * RET runs the chosen binding's command; and that a binding without a
 * command only says so.
 */

#include <gsurf.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* An embedder prompt provider that keeps the last request             */
/* ------------------------------------------------------------------ */

#define TEST_TYPE_RECORDER (test_recorder_get_type())
G_DECLARE_FINAL_TYPE(TestRecorder, test_recorder, TEST, RECORDER, GObject)

struct _TestRecorder {
	GObject             parent_instance;
	GsurfPromptRequest *request;   /* the last request shown */
	gchar              *message;   /* the last message shown */
};

static void test_recorder_iface_init(GsurfPromptProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestRecorder, test_recorder, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_recorder_iface_init))

static gboolean
recorder_read(GsurfPromptProvider *p, GsurfWindow *window, GsurfPromptRequest *request)
{
	TestRecorder *self = TEST_RECORDER(p);

	(void)window;
	g_set_object(&self->request, request);
	return TRUE;
}

static gboolean
recorder_echo(GsurfPromptProvider *p, GsurfWindow *window, const gchar *sequence,
              GPtrArray *continuations)
{
	(void)p;
	(void)window;
	(void)sequence;
	(void)continuations;
	return TRUE;
}

static gboolean
recorder_message(GsurfPromptProvider *p, GsurfWindow *window, const gchar *text)
{
	TestRecorder *self = TEST_RECORDER(p);

	(void)window;
	g_free(self->message);
	self->message = g_strdup(text);
	return TRUE;
}

static void
test_recorder_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->read = recorder_read;
	iface->echo = recorder_echo;
	iface->message = recorder_message;
}

static void
test_recorder_finalize(GObject *object)
{
	TestRecorder *self = TEST_RECORDER(object);

	g_clear_object(&self->request);
	g_free(self->message);
	G_OBJECT_CLASS(test_recorder_parent_class)->finalize(object);
}

static void
test_recorder_class_init(TestRecorderClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_recorder_finalize;
}

static void
test_recorder_init(TestRecorder *self)
{
	(void)self;
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

static guint ran;           /* how often test-command ran */
static gchar *ran_args;     /* with what */

static gboolean
test_command(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
             GError **error)
{
	(void)window;
	(void)view;
	(void)data;
	(void)error;
	ran++;
	g_free(ran_args);
	ran_args = g_strdup(args);
	return TRUE;
}

/* The candidate whose name (the key) is @key, or NULL. */
static GsurfPromptCandidate *
find_key(GPtrArray *candidates, const gchar *key)
{
	guint i;

	for (i = 0; i < candidates->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(candidates, i);

		if (g_strcmp0(c->label, key) == 0)
			return c;
	}
	return NULL;
}

/* ------------------------------------------------------------------ */
/* The test                                                            */
/* ------------------------------------------------------------------ */

static void
test_describe_bindings(void)
{
	g_autoptr(TestRecorder) recorder = g_object_new(TEST_TYPE_RECORDER, NULL);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GPtrArray) all = NULL;
	g_autoptr(GArray) hits = NULL;
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfKeymapManager *km = gsurf_keymap_manager_get_default();
	GsurfPromptCandidate *c;
	guint i;
	gboolean found_buffer = FALSE;

	/* 1. A config with a core key and a key bound to a command line, the
	 *    doom profile with one extra leader binding, and a command. */
	gsurf_config_set_keybind(config, "Ctrl+r", GSURF_ACTION_RELOAD);
	gsurf_config_set_keybind_command(config, "F7", "test-command from-core");
	gsurf_config_set_default(config);
	gsurf_module_manager_set_config(mgr, config);
	gsurf_keymap_manager_load_config(km, config);
	g_assert_true(gsurf_keymap_manager_set_profile(km, "doom", &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_keymap_manager_bind(km, "doom", "leader", "z z",
		"test-command from-leader", &error));
	g_assert_no_error(error);
	gsurf_module_manager_register_command(mgr, "test-command", "A test command",
		GSURF_COMMAND_TAKES_ARGS, test_command, NULL, NULL);
	g_assert_true(gsurf_module_manager_has_command(mgr, "describe-bindings"));
	gsurf_prompt_set_provider(G_OBJECT(recorder));

	/* 2. It opens one prompt that needs a match. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, NULL,
		"describe-bindings", &error));
	g_assert_no_error(error);
	g_assert_nonnull(recorder->request);
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(recorder->request), ==,
		"Describe bindings: ");
	g_assert_true(gsurf_prompt_request_get_require_match(recorder->request));
	all = gsurf_prompt_request_get_candidates(recorder->request, "");
	g_assert_cmpuint(all->len, >, 50);

	/* 3. The profile's leader sequences, written with the leader. */
	c = find_key(all, "SPC b b");
	g_assert_nonnull(c);
	g_assert_cmpstr(c->value, ==, "switch-buffer");
	g_assert_nonnull(strstr(c->detail, "switch-buffer"));
	g_assert_nonnull(strstr(c->detail, "[keymap:doom]"));
	c = find_key(all, "SPC z z");
	g_assert_nonnull(c);
	g_assert_cmpstr(c->value, ==, "test-command from-leader");
	/* Global chords too. */
	c = find_key(all, "C-x C-f");
	g_assert_nonnull(c);
	g_assert_cmpstr(c->value, ==, "find-file");

	/* 4. The core table: an action and a command line, its keys in the
	 *    profile's notation ("C-r", not the config's "Ctrl+r"). */
	g_assert_null(find_key(all, "Ctrl+r"));
	c = find_key(all, "C-r");
	g_assert_nonnull(c);
	g_assert_cmpstr(c->value, ==, "reload");
	g_assert_nonnull(strstr(c->detail, "[core]"));
	c = find_key(all, "F7");
	g_assert_nonnull(c);
	g_assert_cmpstr(c->value, ==, "test-command from-core");

	/* 5. The input narrows by what a key does, not only by the key:
	 *    "switch buffer" finds SPC b b among the hits. */
	hits = gsurf_prompt_filter(all, "switch buffer");
	g_assert_cmpuint(hits->len, >, 0);
	g_assert_cmpuint(hits->len, <, all->len);
	for (i = 0; i < hits->len; i++) {
		GsurfPromptCandidate *hit = g_ptr_array_index(all, g_array_index(hits, guint, i));

		if (g_strcmp0(hit->label, "SPC b b") == 0)
			found_buffer = TRUE;
	}
	g_assert_true(found_buffer);

	/* 6. RET runs the binding's command, arguments and all. */
	gsurf_prompt_request_finish(recorder->request, "test-command from-leader");
	g_assert_cmpuint(ran, ==, 1);
	g_assert_cmpstr(ran_args, ==, "from-leader");

	/* 7. A binding without a command of its own only says so. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, NULL,
		"describe-bindings", &error));
	g_assert_no_error(error);
	gsurf_prompt_request_finish(recorder->request, "");
	g_assert_cmpuint(ran, ==, 1);
	g_assert_nonnull(recorder->message);
	g_assert_nonnull(strstr(recorder->message, "no command"));

	/* 8. Cancelled: nothing runs, nothing is said. */
	g_clear_pointer(&recorder->message, g_free);
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, NULL,
		"describe-bindings", &error));
	gsurf_prompt_request_cancel(recorder->request);
	g_assert_cmpuint(ran, ==, 1);
	g_assert_null(recorder->message);

	gsurf_prompt_set_provider(NULL);
	gsurf_module_manager_unregister_command(mgr, "test-command");
	gsurf_keymap_manager_set_profile(km, GSURF_KEYMAP_DEFAULT_PROFILE, NULL);
	gsurf_config_set_default(NULL);
	g_clear_pointer(&ran_args, g_free);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/describe-bindings/candidates-and-run", test_describe_bindings);
	return g_test_run();
}
