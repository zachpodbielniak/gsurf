/*
 * test-modal.c - The real modal module: link hints, modes and insert keys
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "test-util.h"

/* A headless view captures scripts at the public backend boundary. Complete
 * asynchronously so modal's nested loop follows the real backend contract. */
typedef struct {
	GsurfView parent_instance;
	gchar *script;      /* the last script run */
	GString *all;       /* every script run, newline separated */
	const gchar *reply; /* what a script returns ("0" unless set) */
} HintView;
typedef GsurfViewClass HintViewClass;

GType hint_view_get_type(void);
G_DEFINE_TYPE(HintView, hint_view, GSURF_TYPE_VIEW)

static void
hint_view_run_async(GsurfView *view, const gchar *script,
                    GCancellable *cancellable, GAsyncReadyCallback callback,
                    gpointer user_data)
{
	HintView *self = (HintView *)view;
	g_autoptr(GTask) task = g_task_new(view, cancellable, callback, user_data);

	g_free(self->script);
	self->script = g_strdup(script);
	if (self->all == NULL)
		self->all = g_string_new(NULL);
	g_string_append_printf(self->all, "%s\n", script);
	/* Zero matches leaves modal in normal mode for the next f/F check. */
	g_task_return_pointer(task, g_strdup(self->reply != NULL ? self->reply : "0"), g_free);
}

/* Transfer the result exactly as a real JavaScript backend would. */
static gchar *
hint_view_run_finish(GsurfView *view, GAsyncResult *result, GError **error)
{
	(void)view;
	return (gchar *)g_task_propagate_pointer(G_TASK(result), error);
}

/* Release the captured script before chaining to the base view. */
static void
hint_view_finalize(GObject *object)
{
	g_free(((HintView *)object)->script);
	if (((HintView *)object)->all != NULL)
		g_string_free(((HintView *)object)->all, TRUE);
	G_OBJECT_CLASS(hint_view_parent_class)->finalize(object);
}

/* Install only the vfuncs needed by link hinting; no GTK/display is needed. */
static void
hint_view_class_init(HintViewClass *klass)
{
	klass->run_javascript_async = hint_view_run_async;
	klass->run_javascript_finish = hint_view_run_finish;
	G_OBJECT_CLASS(klass)->finalize = hint_view_finalize;
}

/* GObject zero-initializes the captured script pointer. */
static void
hint_view_init(HintView *self)
{
	(void)self;
}

/* A headless window: view bookkeeping only (no toolkit). */
typedef GsurfWindow TestModeWindow;
typedef GsurfWindowClass TestModeWindowClass;

GType test_mode_window_get_type(void);
G_DEFINE_TYPE(TestModeWindow, test_mode_window, GSURF_TYPE_WINDOW)

static void
test_mode_window_class_init(TestModeWindowClass *klass)
{
	(void)klass;
}

static void
test_mode_window_init(TestModeWindow *self)
{
	(void)self;
}

/* Load the built module once and keep its registered GType resident. Each
 * assertion uses a fresh instance so mode/config state cannot leak. */
static GsurfModule *
new_modal(void)
{
	static GType module_type = G_TYPE_INVALID;

	if (module_type == G_TYPE_INVALID) {
		g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
		g_autofree gchar *dir = g_path_get_dirname(exe);
		g_autofree gchar *path = g_build_filename(dir, "modules", "modal.so", NULL);
		GModule *library = g_module_open(path, G_MODULE_BIND_LAZY);
		GType (*register_type)(void) = NULL;

		g_assert_nonnull(library);
		g_assert_true(g_module_symbol(library, "gsurf_module_register", (gpointer *)&register_type));
		g_module_make_resident(library);
		module_type = register_type();
		g_module_close(library);
	}
	{
		GsurfModule *module = g_object_new(module_type, NULL);

		/* enabled, as the module manager marks a module it runs
		 * before configuring it (a disabled one publishes no mode) */
		gsurf_module_set_enabled(module, TRUE);
		return module;
	}
}

/* Dispatch both actual keys and inspect the backend's resulting CSS. */
static void
assert_hint_size(GsurfModule *module, gint size)
{
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	g_autofree gchar *css = g_strdup_printf("font:bold %dpx monospace", size);
	const guint keys[] = { 'f', 'F' };
	guint i;

	for (i = 0; i < G_N_ELEMENTS(keys); i++) {
		g_assert_true(gsurf_input_handler_handle_key_event(
			GSURF_INPUT_HANDLER(module), view, keys[i], 0, 0, GSURF_MODE_NORMAL));
		g_assert_nonnull(strstr(((HintView *)view)->script, css));
		g_assert_nonnull(strstr(((HintView *)view)->script,
			i == 0 ? "window.__gsurfNV=false" : "window.__gsurfNV=true"));
	}
}

/* Missing values preserve the old appearance; a YAML override changes both
 * follow modes, and reconfiguration without the option retains that value. */
static void
test_hint_yaml(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	assert_hint_size(module, 11);
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  modal:\n    hint_font_size: 15\n", -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(module, config);
	assert_hint_size(module, 15);
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  modal:\n    enabled: true\n", -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(module, config);
	assert_hint_size(module, 15);
}

/* Invalid scalars and containers must not generate unusable CSS or silently
 * truncate a fractional/unit-suffixed size to an accepted integer. */
static void
test_hint_invalid(void)
{
	const gchar *values[] = { "0", "-1", "1.5", "15px", "true", "null",
		"\"\"", "[]", "{}", "2147483648", "999999999999999999999999" };
	g_autoptr(GsurfModule) module = new_modal();
	guint i;

	/* A value that is not a whole number is refused by the config loader
	 * (modules.modal.hint_font_size: expected a whole number), one below
	 * 1 by the module (positive integer): one warning either way, and
	 * the default size stays. */
	for (i = 0; i < G_N_ELEMENTS(values); i++) {
		g_autofree gchar *yaml = g_strdup_printf(
			"modules:\n  modal:\n    hint_font_size: %s\n", values[i]);
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autoptr(GError) error = NULL;

		g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, i < 2
			? "*hint_font_size*positive integer*" : "*modal.hint_font_size*");
		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
		g_assert_no_error(error);
		gsurf_module_configure(module, config);
		g_test_assert_expected_messages();
		assert_hint_size(module, 11);
	}
}

/* The JS literal the labels are made of in a FOLLOW session's script. */
static void
assert_alphabet(GsurfModule *module, const gchar *literal)
{
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	g_autofree gchar *want = g_strdup_printf("var A=%s.split('')", literal);

	g_assert_true(gsurf_input_handler_handle_key_event(
		GSURF_INPUT_HANDLER(module), view, 'f', 0, 0, GSURF_MODE_NORMAL));
	g_assert_nonnull(strstr(((HintView *)view)->script, want));
}

/* hint_chars: lower case, each character once; an alphabet with fewer
 * than two (the page's label loop never ended) or with a blank is
 * reported and the default kept; a quote cannot break out of the script. */
static void
test_hint_chars(void)
{
	static const struct { const gchar *value; const gchar *literal; } good[] = {
		{ "'12345'", "\"12345\"" },
		{ "ASDF", "\"asdf\"" },
		{ "abAB", "\"ab\"" },
		{ "'ab\"\\'", "\"ab\\\"\\\\\"" },
	};
	static const gchar *const bad[] = { "a", "aA", "''", "'a b'", "'\"\"'" };
	guint i;

	for (i = 0; i < G_N_ELEMENTS(good); i++) {
		g_autoptr(GsurfModule) module = new_modal();
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autofree gchar *yaml = g_strdup_printf(
			"modules:\n  modal:\n    hint_chars: %s\n", good[i].value);

		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, NULL));
		gsurf_module_configure(module, config);
		assert_alphabet(module, good[i].literal);
	}
	for (i = 0; i < G_N_ELEMENTS(bad); i++) {
		g_autoptr(GsurfModule) module = new_modal();
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autofree gchar *yaml = g_strdup_printf(
			"modules:\n  modal:\n    hint_chars: %s\n", bad[i]);

		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, NULL));
		g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*hint_chars*at least two*");
		gsurf_module_configure(module, config);
		g_test_assert_expected_messages();
		assert_alphabet(module, "\"asdfghjkl\"");
	}
}

/* In FOLLOW every character of the alphabet is a key: digits and
 * punctuation too, a letter in either case; one that is not does nothing,
 * but a letter ends the session as before. */
static void
test_hint_keys(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	HintView *hv = (HintView *)view;
	static const struct { guint keyval; guint state; const gchar *script; } keys[] = {
		{ '1', 0, "window.__gsurf_press(\"1\")" },
		{ 0xffb1 /* KP_1 */, 0, "window.__gsurf_press(\"1\")" },
		{ ';', 0, "window.__gsurf_press(\";\")" },
		{ '"', GSURF_MOD_SHIFT, "window.__gsurf_press(\"\\\"\")" },
		{ 'A', GSURF_MOD_SHIFT, "window.__gsurf_press(\"a\")" },
		{ 0xff08 /* BackSpace */, 0, "window.__gsurf_press(\"BackSpace\")" },
		{ '9', 0, NULL },
		{ 'z', 0, "window.__gsurf_press(\"z\")" },
	};
	guint i;

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  modal:\n    hint_chars: '12;\"A'\n", -1, NULL));
	gsurf_module_configure(module, config);
	hv->reply = "3";
	g_assert_true(gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(module), view,
		'f', 0, 0, GSURF_MODE_NORMAL));
	hv->reply = "more";
	for (i = 0; i < G_N_ELEMENTS(keys); i++) {
		g_clear_pointer(&hv->script, g_free);
		g_assert_true(gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(module),
			view, keys[i].keyval, 0, keys[i].state, GSURF_MODE_NORMAL));
		g_assert_cmpstr(hv->script, ==, keys[i].script);
	}
	hv->reply = "none";
	g_assert_true(gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(module), view,
		0xff1b /* Escape */, 0, 0, GSURF_MODE_NORMAL));
}

/* Exercise the actual crispy compile/load path after a disabled YAML file.
 * Embedded YAML in C is still parsed: ignore_yaml applies per document. */
static void
test_hint_c_config(void)
{
	const gchar *source =
		"#include <gsurf/gsurf.h>\n"
		"G_MODULE_EXPORT gboolean gsurf_config_init(void)\n"
		"{\n"
		" GsurfConfig *config = gsurf_config_get_default();\n"
		" return gsurf_config_load_from_data(config,\n"
		"  \"modules:\\n  modal:\\n    hint_font_size: 19\\n\", -1, NULL);\n"
		"}\n";
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfigCompiler) compiler = gsurf_config_compiler_new(&error);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModule) module = new_modal();
	g_autofree gchar *dir = NULL;
	g_autofree gchar *path = NULL;

	g_assert_no_error(error);
	g_assert_nonnull(compiler);
	dir = g_dir_make_tmp("gsurf-hint-config-XXXXXX", &error);
	g_assert_no_error(error);
	path = g_build_filename(dir, "config.c", NULL);
	g_assert_true(g_file_set_contents(path, source, -1, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_config_load_from_data(config,
		"ignore_yaml: true\nmodules:\n  modal:\n    hint_font_size: 30\n", -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(module, config);
	assert_hint_size(module, 11);
	gsurf_config_set_default(config);
	g_assert_true(gsurf_config_compiler_compile_and_load(compiler, path, &error));
	g_assert_no_error(error);
	gsurf_module_configure(module, config);
	assert_hint_size(module, 19);
	gsurf_config_set_default(NULL);
	g_assert_cmpint(g_unlink(path), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* --- modes and insert keys --- */

#define KEY_ESCAPE (0xff1b)

static gboolean
key(GsurfModule *module, GsurfView *view, guint keyval)
{
	return gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(module), view,
		keyval, 0, 0, GSURF_MODE_NORMAL);
}

/* INSERT publishes passthrough to the manager (the host drops bare keys),
 * and the mode itself for mode indicators: the two always agree. */
static gboolean
inserting(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	gboolean passthrough = gsurf_module_manager_get_input_passthrough(mgr);

	g_assert_cmpint(passthrough, ==,
		gsurf_module_manager_get_mode(mgr) == GSURF_MODE_INSERT);
	return passthrough;
}

static void
configure_yaml(GsurfModule *module, const gchar *yaml)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(module, config);
}

/* Both default insert keys enter INSERT; Escape leaves it and blurs the
 * focused field (the blur script ran and the editing state is cleared). */
static void
test_insert_keys_default(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	HintView *hv = (HintView *)view;
	const guint keys[] = { 'i', 'a' };
	guint i;

	for (i = 0; i < G_N_ELEMENTS(keys); i++) {
		g_assert_false(inserting());
		g_assert_true(key(module, view, keys[i]));
		g_assert_true(inserting());
		/* In INSERT every bare key belongs to the page. */
		g_assert_false(key(module, view, 'o'));
		g_assert_false(key(module, view, 'j'));
		g_assert_true(inserting());
		gsurf_view_set_editing(view, TRUE);
		g_clear_pointer(&hv->script, g_free);
		g_assert_true(key(module, view, KEY_ESCAPE));
		g_assert_false(inserting());
		g_assert_false(gsurf_view_get_editing(view));
		g_assert_nonnull(hv->script);
		g_assert_nonnull(strstr(hv->script, ".blur()"));
		g_assert_nonnull(strstr(hv->script, "shadowRoot"));
	}

	/* The actions do the same. */
	g_assert_true(gsurf_action_handler_handle_action(GSURF_ACTION_HANDLER(module), view,
		GSURF_ACTION_ENTER_INSERT_MODE));
	g_assert_true(inserting());
	g_clear_pointer(&hv->script, g_free);
	g_assert_true(gsurf_action_handler_handle_action(GSURF_ACTION_HANDLER(module), view,
		GSURF_ACTION_ENTER_NORMAL_MODE));
	g_assert_false(inserting());
	g_assert_nonnull(strstr(hv->script, ".blur()"));
}

/* The published mode follows every switch (FOLLOW included would need
 * a page; INSERT and NORMAL here), and a deactivated modal module leaves
 * NORMAL behind, passthrough off. */
static void
test_mode_published(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_assert_true(gsurf_module_activate(module));
	g_assert_true(key(module, view, 'i'));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_INSERT);
	gsurf_module_deactivate(module);
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_assert_false(inserting());
	/* start_mode: insert publishes INSERT at configuration. */
	configure_yaml(module, "modules:\n  modal:\n    start_mode: insert\n");
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_INSERT);
	g_assert_true(key(module, view, KEY_ESCAPE));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	/* ... but not for a disabled module (#525): nothing would ever turn
	 * the passthrough off again, and every bare-key binding would be
	 * dead. Enabled and started, it takes effect. */
	gsurf_module_set_enabled(module, FALSE);
	configure_yaml(module, "modules:\n  modal:\n    enabled: false\n    start_mode: insert\n");
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_assert_false(inserting());
	gsurf_module_set_enabled(module, TRUE);
	g_assert_true(gsurf_module_activate(module));
	g_assert_true(inserting());
	gsurf_module_deactivate(module);
	g_assert_false(inserting());
}

/* With a page field focused (NORMAL), bare keys are typing, never
 * commands or mode switches; Escape blurs and stays in NORMAL. */
static void
test_normal_with_field(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	HintView *hv = (HintView *)view;
	const guint keys[] = { 'o', 'a', 'i', 'f', 'g', 'j' };
	guint i;

	gsurf_view_set_editing(view, TRUE);
	for (i = 0; i < G_N_ELEMENTS(keys); i++) {
		g_assert_false(key(module, view, keys[i]));
		g_assert_false(inserting());
	}
	g_assert_null(hv->script);
	g_assert_true(key(module, view, KEY_ESCAPE));
	g_assert_false(gsurf_view_get_editing(view));
	g_assert_false(inserting());
	g_assert_nonnull(strstr(hv->script, ".blur()"));
	/* Unfocused, `a` is a command again. */
	g_assert_true(key(module, view, 'a'));
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));
}

static void
test_insert_keys_config(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);

	/* A list replaces the defaults. */
	configure_yaml(module, "modules:\n  modal:\n    insert_keys: [i, I]\n");
	g_assert_false(key(module, view, 'a'));
	g_assert_false(inserting());
	g_assert_true(key(module, view, 'I'));
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));

	/* Another document of the same config without the option keeps
	 * them (a fresh config would be every default again). */
	{
		g_autoptr(GsurfConfig) config = gsurf_config_new();

		g_assert_true(gsurf_config_load_from_data(config,
			"modules:\n  modal:\n    insert_keys: [i, I]\n", -1, NULL));
		g_assert_true(gsurf_config_load_from_data(config,
			"modules:\n  modal:\n    scroll_step: 10\n", -1, NULL));
		gsurf_module_configure(module, config);
	}
	g_assert_true(key(module, view, 'I'));
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));

	/* A single name is accepted too. */
	configure_yaml(module, "modules:\n  modal:\n    insert_keys: a\n");
	g_assert_false(key(module, view, 'I'));
	g_assert_true(key(module, view, 'a'));
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));

	/* Bad values are reported and change nothing. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*insert_keys must be a list*");
	configure_yaml(module, "modules:\n  modal:\n    insert_keys: {x: 1}\n");
	g_test_assert_expected_messages();
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*insert_keys: entry 1 is not a key name*");
	configure_yaml(module, "modules:\n  modal:\n    insert_keys: [i, [x]]\n");
	g_test_assert_expected_messages();
	g_assert_true(key(module, view, 'a'));
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));

	/* An empty list leaves only the action. */
	configure_yaml(module, "modules:\n  modal:\n    insert_keys: []\n");
	g_assert_false(key(module, view, 'a'));
	g_assert_false(key(module, view, 'i'));
	g_assert_false(inserting());
}

/* A C config sets the struct directly: the module honours it, and checks
 * it like a YAML value. */
static void
test_hint_struct(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	static const gchar *insert[] = { "I", NULL };

	config->modules.modal.hint_font_size = 23;
	GSURF_CONFIG_SET_STRV(config->modules.modal.insert_keys, insert);
	gsurf_module_configure(module, config);
	assert_hint_size(module, 23);
	g_assert_false(key(module, view, 'i'));
	g_assert_true(key(module, view, 'I'));
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));

	config->modules.modal.hint_font_size = 0;
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*hint_font_size*positive integer*");
	gsurf_module_configure(module, config);
	g_test_assert_expected_messages();
	assert_hint_size(module, 11);
}

/* insert_keys is a custom field: YAML in, the struct, a copy (as the
 * keymap profile gets it) and JSON out agree; a bad list keeps the
 * previous keys, reported at load. */
static void
test_insert_keys_field(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autofree gchar *json = NULL;
	GsurfModalConfig *copy;

	json = gsurf_config_dup_module_json(config, "modal");
	g_assert_nonnull(strstr(json, "\"insert_keys\":[\"i\",\"a\"]"));
	g_clear_pointer(&json, g_free);

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  modal:\n    insert_keys: [j, k]\n", -1, NULL));
	json = gsurf_config_dup_module_json(config, "modal");
	g_assert_nonnull(strstr(json, "\"insert_keys\":[\"j\",\"k\"]"));
	g_clear_pointer(&json, g_free);
	copy = gsurf_config_dup_module_config(config, "modal", NULL);
	g_assert_cmpstrv(copy->insert_keys, config->modules.modal.insert_keys);
	g_assert_true(copy->insert_keys != config->modules.modal.insert_keys);
	gsurf_config_free_module_config("modal", copy);

	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*insert_keys: entry 0 is not a key name*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  modal:\n    insert_keys: [\"\"]\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpstr(config->modules.modal.insert_keys[0], ==, "j");

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  modal:\n    insert_keys: ~\n", -1, NULL));
	json = gsurf_config_dup_module_json(config, "modal");
	g_assert_nonnull(strstr(json, "\"insert_keys\":[]"));
}

/* Type a key sequence through the default keymap manager, as the gsurf
 * binary does ahead of the modules (not typing). */
static GsurfKeymapFeed
feed(GsurfView *view, guint keyval)
{
	return gsurf_keymap_manager_feed_key(gsurf_keymap_manager_get_default(), NULL, view,
		keyval, 0, FALSE);
}

/* g i focuses the first field (the page script, which checks the focus
 * took) and, when there was one, records the field's focus at once: the
 * next keys are the field's (typing in NORMAL) for as long as it keeps
 * the focus, with no sticky INSERT. Escape leaves the field. Since 0.8.1
 * `g i` is a keymap binding of the module (the focus-first-field
 * command), typed through the keymap manager, not parsed by the module. */
static void
test_gi(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	HintView *hv = (HintView *)view;

	g_assert_true(gsurf_module_activate(module));
	hv->reply = "none";
	g_assert_cmpint(feed(view, 'g'), ==, GSURF_KEYMAP_FEED_PENDING);
	g_assert_cmpint(feed(view, 'i'), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_nonnull(strstr(hv->script, "querySelectorAll"));
	g_assert_nonnull(strstr(hv->script, "focus()"));
	g_assert_nonnull(strstr(hv->script, "a!==e"));
	g_assert_false(inserting());
	g_assert_false(gsurf_view_get_editing(view));

	hv->reply = "ok";
	feed(view, 'g');
	g_assert_cmpint(feed(view, 'i'), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_false(inserting());
	g_assert_true(gsurf_view_get_editing(view));
	g_assert_true(gsurf_module_manager_is_typing(mgr, view));
	/* The field's keys: never commands. */
	g_assert_false(key(module, view, 'j'));
	/* The field loses the focus (a click elsewhere): commands again. */
	gsurf_view_set_editing(view, FALSE);
	g_assert_false(gsurf_module_manager_is_typing(mgr, view));
	g_assert_true(key(module, view, 'j'));

	feed(view, 'g');
	feed(view, 'i');
	g_assert_true(gsurf_view_get_editing(view));
	g_assert_true(key(module, view, KEY_ESCAPE));
	g_assert_false(gsurf_view_get_editing(view));
	g_assert_nonnull(strstr(hv->script, ".blur()"));
	g_assert_false(inserting());

	/* The module no longer takes a bare `g` itself. */
	g_assert_false(key(module, view, 'g'));
	gsurf_module_deactivate(module);
}

/* The g sequences live in the keymap's module layer while the NORMAL
 * keys are on: they share the `g` prefix with a profile's or the config's
 * bindings ("g h"), a profile can bind over one, normal_keys: false (the
 * emacs profile) and deactivation remove them. */
static void
test_g_sequences(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	GsurfKeymapManager *km = gsurf_keymap_manager_get_default();
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GsurfKeymap) map = NULL;
	g_autoptr(GsurfConfig) off = NULL;
	const gchar *command = NULL;

	g_assert_true(gsurf_module_activate(module));
	g_assert_true(gsurf_module_manager_has_command(mgr, "focus-first-field"));
	g_assert_true(gsurf_module_manager_has_command(mgr, "read-or-hints"));

	/* 1. In the default profile, next to a user's `g h`. */
	g_assert_true(gsurf_keymap_manager_bind(km, "default", "normal", "g h", "home", NULL));
	map = gsurf_keymap_manager_build_keymap(km, "default", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g g", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "scroll-top");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g t", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "next-buffer");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g T", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "previous-buffer");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g h", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "home");
	g_clear_object(&map);

	/* 2. Not while typing (the normal state only). */
	map = gsurf_keymap_manager_build_keymap(km, "default", FALSE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g g", &command), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_clear_object(&map);

	/* 3. A profile binding goes over the module's. */
	g_assert_true(gsurf_keymap_manager_bind(km, "default", "normal", "g t", "reload", NULL));
	map = gsurf_keymap_manager_build_keymap(km, "default", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g t", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "reload");
	g_clear_object(&map);
	g_assert_true(gsurf_keymap_manager_bind(km, "default", "normal", "g t", NULL, NULL));
	g_assert_true(gsurf_keymap_manager_bind(km, "default", "normal", "g h", NULL, NULL));

	/* 4. normal_keys: false takes them away, true brings them back. */
	off = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(off,
		"modules:\n  modal:\n    normal_keys: false\n", -1, NULL));
	gsurf_module_configure(module, off);
	map = gsurf_keymap_manager_build_keymap(km, "default", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g g", &command), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_clear_object(&map);
	gsurf_module_configure(module, NULL);
	map = gsurf_keymap_manager_build_keymap(km, "default", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g g", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_clear_object(&map);

	/* 5. Deactivation removes them and the module's commands. */
	gsurf_module_deactivate(module);
	map = gsurf_keymap_manager_build_keymap(km, "default", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g g", &command), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_false(gsurf_module_manager_has_command(mgr, "focus-first-field"));
}

/* A FOLLOW session ends with its labels: on a mouse press (which still
 * reaches the page, and drops the labels), when its page commits a new
 * document or its web process dies, and when another view becomes
 * active in the window (the old page's labels removed). Escape and the
 * insert keys are unaffected outside FOLLOW. */
static void
test_follow_ends(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GsurfView) view = g_object_new(hint_view_get_type(), NULL);
	g_autoptr(GsurfView) other = g_object_new(hint_view_get_type(), NULL);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfApplication) app = gsurf_application_new(config);
	g_autoptr(GsurfWindow) window = g_object_new(test_mode_window_get_type(), NULL);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	HintView *hv = (HintView *)view;

	/* 1. A mouse press. */
	hv->reply = "3";
	g_assert_true(key(module, view, 'f'));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_FOLLOW);
	g_clear_pointer(&hv->script, g_free);
	g_assert_false(gsurf_input_handler_handle_mouse_event(GSURF_INPUT_HANDLER(module),
		view, 1, 0));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_assert_nonnull(hv->script);
	g_assert_nonnull(strstr(hv->script, "__gsurf_clear"));
	/* Outside FOLLOW a press changes nothing. */
	g_assert_false(gsurf_input_handler_handle_mouse_event(GSURF_INPUT_HANDLER(module),
		view, 1, 0));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);

	/* 2. The page commits a new document; a start alone does not end it. */
	g_assert_true(key(module, view, 'f'));
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_FOLLOW);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	/* A later load of the same view is no longer watched. */
	g_assert_true(key(module, view, 'i'));
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	g_assert_true(inserting());
	g_assert_true(key(module, view, KEY_ESCAPE));

	/* 3. The web process dies. */
	g_assert_true(key(module, view, 'f'));
	gsurf_view_emit_web_process_terminated(view);
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);

	/* 4. Another view becomes active in the window. */
	gsurf_window_add_view(window, view);
	gsurf_window_add_view(window, other);
	gsurf_application_add_window(app, window);
	gsurf_module_manager_set_application(mgr, app);
	g_assert_true(key(module, view, 'f'));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_FOLLOW);
	g_clear_pointer(&hv->script, g_free);
	gsurf_window_set_active_view(window, other);
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_assert_nonnull(hv->script);
	g_assert_nonnull(strstr(hv->script, "__gsurf_clear"));

	/* 5. A hint key that settles the session (no match) ends it too, and
	 *    the window is no longer watched afterwards. */
	gsurf_window_set_active_view(window, view);
	g_assert_true(key(module, view, 'f'));
	hv->reply = "none";
	g_assert_true(key(module, view, 'q'));
	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_assert_true(key(module, view, 'i'));
	gsurf_window_set_active_view(window, other);
	g_assert_true(inserting());
	gsurf_action_handler_handle_action(GSURF_ACTION_HANDLER(module), view,
		GSURF_ACTION_ENTER_NORMAL_MODE);

	gsurf_module_manager_set_application(mgr, NULL);
	gsurf_window_remove_view(window, other);
	gsurf_window_remove_view(window, view);
}

/* The help list follows the configured insert keys; the g sequences are
 * the keymap's to list (module layer), not the module's. */
static void
test_keybind_list(void)
{
	g_autoptr(GsurfModule) module = new_modal();
	g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_keybind_help_free);
	gboolean seen_i = FALSE, seen_a = FALSE, seen_gi = FALSE;
	guint i;

	gsurf_keybind_provider_list_keybinds(GSURF_KEYBIND_PROVIDER(module), entries);
	for (i = 0; i < entries->len; i++) {
		GsurfKeybindHelp *e = g_ptr_array_index(entries, i);
		const gchar *k = gsurf_keybind_help_get_key(e);

		seen_i |= g_strcmp0(k, "i") == 0;
		seen_a |= g_strcmp0(k, "a") == 0;
		seen_gi |= g_str_has_prefix(k, "g") && strlen(k) == 2;
	}
	g_assert_true(seen_i);
	g_assert_true(seen_a);
	g_assert_false(seen_gi);
}

/* Isolate crispy's cache from the user's real browser configuration. */
int
main(int argc, char **argv)
{
	g_autofree gchar *cache = NULL;
	gint result;

	g_test_init(&argc, &argv, NULL);
	cache = g_dir_make_tmp("gsurf-hint-cache-XXXXXX", NULL);
	g_assert_nonnull(cache);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_add_func("/gsurf/modal/hint-yaml", test_hint_yaml);
	g_test_add_func("/gsurf/modal/hint-invalid", test_hint_invalid);
	g_test_add_func("/gsurf/modal/hint-c-config", test_hint_c_config);
	g_test_add_func("/gsurf/modal/hint-struct", test_hint_struct);
	g_test_add_func("/gsurf/modal/hint-chars", test_hint_chars);
	g_test_add_func("/gsurf/modal/hint-keys", test_hint_keys);
	g_test_add_func("/gsurf/modal/insert-keys-field", test_insert_keys_field);
	g_test_add_func("/gsurf/modal/insert-keys-default", test_insert_keys_default);
	g_test_add_func("/gsurf/modal/normal-with-field", test_normal_with_field);
	g_test_add_func("/gsurf/modal/insert-keys-config", test_insert_keys_config);
	g_test_add_func("/gsurf/modal/gi", test_gi);
	g_test_add_func("/gsurf/modal/g-sequences", test_g_sequences);
	g_test_add_func("/gsurf/modal/follow-ends", test_follow_ends);
	g_test_add_func("/gsurf/modal/mode-published", test_mode_published);
	g_test_add_func("/gsurf/modal/keybind-list", test_keybind_list);
	result = g_test_run();
	/* The C config compiler may leave more than gsurf/cconfig behind (a
	 * ccache-wrapped gcc writes $XDG_CACHE_HOME/ccache), so remove the
	 * whole temporary tree instead of assuming its layout. */
	g_assert_true(gsurf_test_rmtree(cache));
	return result;
}
