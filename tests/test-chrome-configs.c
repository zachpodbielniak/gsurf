/*
 * test-chrome-configs.c - The chrome modules' typed options, set from C
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * chromebar, find_bar, omnibar, minibuffer and status_bar read their
 * options from GsurfConfig::modules (since 0.8.0). A C config sets the
 * structs directly; these cases load the real modules, configure them
 * from structs set that way (and from YAML where the two must agree)
 * and check what the modules then do: their keys (keybind help), and
 * the reports of values the types allow but a module does not.
 *
 * Headless: only configure() and the keybind help run.
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "test-util.h"

/* --- harness --- */

static gchar *
module_so_path(const gchar *name)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);
	g_autofree gchar *base = g_strconcat(name, ".so", NULL);

	return g_build_filename(dir, "modules", base, NULL);
}

/* A manager with @name.so loaded (configured from an empty config), or
 * NULL when the module is not built (the caller skips). */
static GsurfModuleManager *
load_module(const gchar *name, GsurfModule **module)
{
	g_autofree gchar *so = module_so_path(name);
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfModuleManager *mgr;

	if (!g_file_test(so, G_FILE_TEST_EXISTS))
		return NULL;
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	*module = gsurf_module_manager_load_module(mgr, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(*module);
	return mgr;
}

/* The module's keybind help as key -> action. */
static GHashTable *
keys_of(GsurfModule *module)
{
	g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_keybind_help_free);
	GHashTable *map = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	guint i;

	gsurf_keybind_provider_list_keybinds(GSURF_KEYBIND_PROVIDER(module), entries);
	for (i = 0; i < entries->len; i++) {
		GsurfKeybindHelp *h = g_ptr_array_index(entries, i);

		g_hash_table_insert(map, g_strdup(gsurf_keybind_help_get_key(h)),
			g_strdup(gsurf_keybind_help_get_action(h)));
	}
	return map;
}

/* --- cases --- */

/* chromebar: key_focus from C, "" unbinding it, a bad colour reported. */
static void
test_chromebar(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GHashTable) keys = NULL;
	GsurfModule *m = NULL;

	mgr = load_module("chromebar", &m);
	if (mgr == NULL) {
		g_test_skip("chromebar.so not built");
		return;
	}
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "Ctrl+l"));
	g_clear_pointer(&keys, g_hash_table_unref);

	GSURF_CONFIG_SET_STRING(config->modules.chromebar.key_focus, "Alt+d");
	gsurf_module_configure(m, config);
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "Alt+d"));
	g_assert_false(g_hash_table_contains(keys, "Ctrl+l"));
	g_clear_pointer(&keys, g_hash_table_unref);

	GSURF_CONFIG_SET_STRING(config->modules.chromebar.key_focus, "");
	GSURF_CONFIG_SET_STRING(config->modules.chromebar.mode_insert_color, "not-a-colour");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*chromebar.mode_insert_color*not a CSS colour*");
	gsurf_module_configure(m, config);
	g_test_assert_expected_messages();
	keys = keys_of(m);
	g_assert_cmpuint(g_hash_table_size(keys), ==, 0);
}

/* find_bar: the three keys from C; NULL unbinds; YAML agrees. */
static void
test_find_bar(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GHashTable) keys = NULL;
	GsurfModule *m = NULL;

	mgr = load_module("find_bar", &m);
	if (mgr == NULL) {
		g_test_skip("find_bar.so not built");
		return;
	}
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "slash"));
	g_assert_true(g_hash_table_contains(keys, "n"));
	g_assert_true(g_hash_table_contains(keys, "N"));
	g_clear_pointer(&keys, g_hash_table_unref);

	GSURF_CONFIG_SET_STRING(config->modules.find_bar.key_open, "Ctrl+f");
	GSURF_CONFIG_SET_STRING(config->modules.find_bar.key_next, NULL);
	config->modules.find_bar.match_case = TRUE;
	gsurf_module_configure(m, config);
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "Ctrl+f"));
	g_assert_false(g_hash_table_contains(keys, "slash"));
	g_assert_false(g_hash_table_contains(keys, "n"));
	g_assert_true(g_hash_table_contains(keys, "N"));
	g_clear_pointer(&keys, g_hash_table_unref);

	/* The same from YAML ('' loads as "", which unbinds too). */
	g_clear_object(&config);
	config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  find_bar:\n    key_open: Ctrl+f\n    key_next: ''\n", -1, NULL));
	g_assert_cmpstr(config->modules.find_bar.key_next, ==, "");
	gsurf_module_configure(m, config);
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "Ctrl+f"));
	g_assert_false(g_hash_table_contains(keys, "n"));
}

/* omnibar: its key from C. */
static void
test_omnibar(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GHashTable) keys = NULL;
	GsurfModule *m = NULL;

	mgr = load_module("omnibar", &m);
	if (mgr == NULL) {
		g_test_skip("omnibar.so not built");
		return;
	}
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "Ctrl+Shift+o"));
	g_clear_pointer(&keys, g_hash_table_unref);

	GSURF_CONFIG_SET_STRING(config->modules.omnibar.key, "Ctrl+Shift+h");
	gsurf_module_configure(m, config);
	keys = keys_of(m);
	g_assert_true(g_hash_table_contains(keys, "Ctrl+Shift+h"));
	g_assert_false(g_hash_table_contains(keys, "Ctrl+Shift+o"));
}

/* A view that keeps the last address it was sent to. */
typedef struct { GsurfView parent; gchar *loaded; } LoadView;
typedef struct { GsurfViewClass parent; } LoadViewClass;

GType load_view_get_type(void);
G_DEFINE_TYPE(LoadView, load_view, GSURF_TYPE_VIEW)

static void
load_view_load_uri(GsurfView *view, const gchar *uri)
{
	g_free(((LoadView *)view)->loaded);
	((LoadView *)view)->loaded = g_strdup(uri);
}

static void
load_view_finalize(GObject *object)
{
	g_free(((LoadView *)object)->loaded);
	G_OBJECT_CLASS(load_view_parent_class)->finalize(object);
}

static void
load_view_class_init(LoadViewClass *klass)
{
	GSURF_VIEW_CLASS(klass)->load_uri = load_view_load_uri;
	G_OBJECT_CLASS(klass)->finalize = load_view_finalize;
}

static void load_view_init(LoadView *self) { (void)self; }

/* omnibar: a relative history.file is the history module's: against the
 * launch directory, whatever the working directory is by then. A dmenu
 * that picks the first line stands in for the real one. */
static void
test_omnibar_relative_history(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-omnibar-XXXXXX", &error);
	g_autofree gchar *dmenu = g_build_filename(dir, "dmenu", NULL);
	g_autofree gchar *history = g_build_filename(dir, "my-history", NULL);
	g_autofree gchar *path = g_strdup_printf("%s:%s", dir, g_getenv("PATH"));
	g_autofree gchar *old_path = g_strdup(g_getenv("PATH"));
	g_autofree gchar *cwd = g_get_current_dir();
	GsurfModule *m = NULL;

	g_assert_no_error(error);
	mgr = load_module("omnibar", &m);
	if (mgr == NULL) {
		g_test_skip("omnibar.so not built");
		gsurf_test_rmtree(dir);
		return;
	}
	g_assert_true(g_file_set_contents(dmenu, "#!/bin/sh\nhead -n 1\n", -1, NULL));
	g_assert_cmpint(g_chmod(dmenu, 0700), ==, 0);
	g_assert_true(g_file_set_contents(history, "https://visited.example/\tVisited\t1\n",
		-1, NULL));

	/* Configured in the directory gsurf was started in, used from another
	 * (main() moves to the runtime directory). */
	g_assert_cmpint(g_chdir(dir), ==, 0);
	GSURF_CONFIG_SET_STRING(config->modules.history.file, "my-history");
	gsurf_module_configure(m, config);
	g_assert_cmpint(g_chdir(cwd), ==, 0);
	g_setenv("PATH", path, TRUE);
	view = g_object_new(load_view_get_type(), NULL);
	g_assert_true(gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(m), view,
		'O', 0, GSURF_MOD_CTRL | GSURF_MOD_SHIFT, GSURF_MODE_NORMAL));
	g_setenv("PATH", old_path, TRUE);
	g_assert_cmpstr(((LoadView *)view)->loaded, ==, "https://visited.example/");
	g_assert_true(gsurf_test_rmtree(dir));
}

/* minibuffer: sizes from C are range-checked like YAML ones; a type
 * error is the loader's. */
static void
test_minibuffer(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfModule *m = NULL;

	mgr = load_module("minibuffer", &m);
	if (mgr == NULL) {
		g_test_skip("minibuffer.so not built");
		return;
	}
	config->modules.minibuffer.max_rows = 12;
	config->modules.minibuffer.label_width = 40;
	gsurf_module_configure(m, config);

	config->modules.minibuffer.max_rows = 0;
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*minibuffer.max_rows must be 1 to 100*");
	gsurf_module_configure(m, config);
	g_test_assert_expected_messages();
	config->modules.minibuffer.max_rows = 8;
	config->modules.minibuffer.label_width = 201;
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*minibuffer.label_width must be 8 to 200*");
	gsurf_module_configure(m, config);
	g_test_assert_expected_messages();

	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.minibuffer.max_rows*expected a whole number*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  minibuffer:\n    max_rows: many\n    columns: 3\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpint(config->modules.minibuffer.max_rows, ==, 8);
	g_assert_cmpint(config->modules.minibuffer.columns, ==, 3);
}

/* status_bar has only `enabled`: other keys are unknown, and the JSON
 * view lists nothing else. */
static void
test_status_bar(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autofree gchar *json = NULL;

	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.status_bar.position*unknown option*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  status_bar:\n    enabled: true\n    position: top\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_true(config->modules.status_bar.enabled);
	json = gsurf_config_dup_module_json(config, "status_bar");
	g_assert_cmpstr(json, ==, "{\"enabled\":true}");
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/chrome-configs/chromebar", test_chromebar);
	g_test_add_func("/chrome-configs/find-bar", test_find_bar);
	g_test_add_func("/chrome-configs/omnibar", test_omnibar);
	g_test_add_func("/chrome-configs/omnibar-relative-history", test_omnibar_relative_history);
	g_test_add_func("/chrome-configs/minibuffer", test_minibuffer);
	g_test_add_func("/chrome-configs/status-bar", test_status_bar);
	return g_test_run();
}
