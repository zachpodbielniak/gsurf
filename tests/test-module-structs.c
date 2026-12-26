/*
 * test-module-structs.c - Built-in modules configured from C structs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Each module here reads its typed options (GsurfConfig::modules.<name>)
 * in configure(). These tests set them as a C config would, without any
 * YAML, load the real module and check it honours them: search_engines,
 * toggles, externalpipe, bookmarks, playexternal, homepage, history,
 * spacesearch, inspector, frames, notifications, geolocation and
 * downloads (hardening is in test-hardening.c). The list and map
 * options also go through YAML and back out as JSON
 * (gsurf_config_dup_module_json()), and deep copies
 * (gsurf_config_dup_module_config()) must not share them.
 */

#include <gsurf.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <unistd.h>

#include "test-util.h"

static gchar *
module_so_path(const gchar *name)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = NULL;
	g_autofree gchar *base = g_strconcat(name, ".so", NULL);

	g_assert_nonnull(exe);
	dir = g_path_get_dirname(exe);
	return g_build_filename(dir, "modules", base, NULL);
}

/* A manager with module @name loaded with @config and activated, or
 * NULL (test skipped) when the module is not built. */
static GsurfModuleManager *
load_with(const gchar *name, GsurfConfig *config)
{
	g_autofree gchar *so = module_so_path(name);
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("module not built");
		return NULL;
	}
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	g_assert_true(gsurf_module_is_active(gsurf_module_manager_get_module(mgr, name)));
	return mgr;
}

/* The help row of module @source with @action, or NULL. */
static const GsurfKeybindHelp *
find_row(GPtrArray *rows, const gchar *source, const gchar *action)
{
	guint i;

	for (i = 0; i < rows->len; i++) {
		const GsurfKeybindHelp *row = g_ptr_array_index(rows, i);

		if (g_strcmp0(row->source, source) == 0 && g_strcmp0(row->action, action) == 0)
			return row;
	}
	return NULL;
}

/* A module's options as JSON, parsed. */
static JsonObject *
module_json(GsurfConfig *config, const gchar *name, JsonParser *parser)
{
	g_autofree gchar *text = gsurf_config_dup_module_json(config, name);

	g_assert_nonnull(text);
	g_assert_true(json_parser_load_from_data(parser, text, -1, NULL));
	return json_node_get_object(json_parser_get_root(parser));
}

/* ===================================================================
 * search_engines
 * =================================================================== */

static void
test_search_engines_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autofree gchar *prefixed = NULL;
	g_autofree gchar *bare = NULL;
	g_autofree gchar *address = NULL;

	config->modules.search_engines.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.search_engines.default_engine, "home");
	g_ptr_array_add(config->modules.search_engines.engines,
		gsurf_search_engines_config_engine_new("site", "s ", "https://site.test/?q=%s"));
	g_ptr_array_add(config->modules.search_engines.engines,
		gsurf_search_engines_config_engine_new("home", NULL, "https://home.test/search/"));
	g_ptr_array_add(config->modules.search_engines.engines,
		gsurf_search_engines_config_engine_new("nourl", "n ", ""));
	mgr = load_with("search_engines", config);
	if (mgr == NULL)
		return;

	prefixed = gsurf_module_manager_dispatch_rewrite_uri(mgr, "s cats");
	g_assert_cmpstr(prefixed, ==, "https://site.test/?q=cats");
	bare = gsurf_module_manager_dispatch_rewrite_uri(mgr, "two words");
	g_assert_cmpstr(bare, ==, "https://home.test/search/two%20words");
	/* An engine without a URL is dropped: its prefix searches the default. */
	address = gsurf_module_manager_dispatch_rewrite_uri(mgr, "n dogs");
	g_assert_cmpstr(address, ==, "https://home.test/search/n%20dogs");

	/* default_is_search off: bare words are left alone. */
	config->modules.search_engines.default_is_search = FALSE;
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "search_engines"), config);
	g_clear_pointer(&bare, g_free);
	bare = gsurf_module_manager_dispatch_rewrite_uri(mgr, "two words");
	g_assert_null(bare);
}

/* engines: YAML mapping -> list of structs -> JSON object; copies are deep. */
static void
test_search_engines_yaml_json(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GError) error = NULL;
	GsurfSearchEnginesConfig *copy;
	GsurfSearchEnginesConfigEngine *engine;
	JsonObject *root, *engines, *g;

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  search_engines:\n    default: g\n    engines:\n"
		"      g: { prefix: 'g ', url: 'https://g.test/?q=%s' }\n"
		"      w: { url: 'https://w.test/%s' }\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(config->modules.search_engines.engines->len, ==, 2);
	engine = g_ptr_array_index(config->modules.search_engines.engines, 0);
	g_assert_cmpstr(engine->name, ==, "g");
	g_assert_cmpstr(engine->prefix, ==, "g ");
	engine = g_ptr_array_index(config->modules.search_engines.engines, 1);
	g_assert_cmpstr(engine->name, ==, "w");
	g_assert_null(engine->prefix);

	root = module_json(config, "search_engines", parser);
	g_assert_cmpstr(json_object_get_string_member(root, "default"), ==, "g");
	g_assert_true(json_object_get_boolean_member(root, "default_is_search"));
	engines = json_object_get_object_member(root, "engines");
	g_assert_cmpuint(json_object_get_size(engines), ==, 2);
	g = json_object_get_object_member(engines, "g");
	g_assert_cmpstr(json_object_get_string_member(g, "prefix"), ==, "g ");
	g_assert_cmpstr(json_object_get_string_member(g, "url"), ==, "https://g.test/?q=%s");
	g_assert_true(json_object_get_null_member(json_object_get_object_member(engines, "w"),
		"prefix"));

	/* A later document's engines replace the whole list. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  search_engines:\n    engines:\n      d: { prefix: 'd ', url: 'x' }\n",
		-1, &error));
	g_assert_cmpuint(config->modules.search_engines.engines->len, ==, 1);

	copy = gsurf_config_dup_module_config(config, "search_engines", NULL);
	g_assert_true(copy->engines != config->modules.search_engines.engines);
	g_assert_true(g_ptr_array_index(copy->engines, 0) !=
		g_ptr_array_index(config->modules.search_engines.engines, 0));
	g_assert_cmpstr(((GsurfSearchEnginesConfigEngine *)g_ptr_array_index(copy->engines, 0))->url,
		==, "x");
	gsurf_config_free_module_config("search_engines", copy);

	/* An engine that is not a mapping, and an unknown key, are reported. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*search_engines.engines.bad*mapping*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*search_engines.engines.ok.weight*unknown*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  search_engines:\n    engines:\n      bad: 3\n"
		"      ok: { url: 'u', weight: 2 }\n", -1, &error));
	g_test_assert_expected_messages();
	g_assert_cmpuint(config->modules.search_engines.engines->len, ==, 1);
}

/* ===================================================================
 * toggles
 * =================================================================== */

static void
test_toggles_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	const GsurfKeybindHelp *row;

	config->modules.toggles.enabled = TRUE;
	config->modules.toggles.notify_on_toggle = FALSE;
	g_hash_table_replace(config->modules.toggles.keys, g_strdup("javascript"),
		g_strdup("Ctrl+Alt+j"));
	g_hash_table_replace(config->modules.toggles.keys, g_strdup("images"), NULL);
	mgr = load_with("toggles", config);
	if (mgr == NULL)
		return;

	rows = gsurf_module_manager_collect_keybinds(mgr);
	row = find_row(rows, "toggles", "javascript");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "Ctrl+Alt+j");
	/* A NULL key ("unbind") binds nothing. */
	g_assert_null(find_row(rows, "toggles", "images"));

	/* A reconfigure replaces every binding. */
	g_hash_table_remove_all(config->modules.toggles.keys);
	g_hash_table_replace(config->modules.toggles.keys, g_strdup("webgl"), g_strdup("Alt+w"));
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "toggles"), config);
	g_clear_pointer(&rows, g_ptr_array_unref);
	rows = gsurf_module_manager_collect_keybinds(mgr);
	g_assert_null(find_row(rows, "toggles", "javascript"));
	g_assert_nonnull(find_row(rows, "toggles", "webgl"));
}

/* ===================================================================
 * externalpipe
 * =================================================================== */

static void
test_externalpipe_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	const GsurfKeybindHelp *row;

	config->modules.externalpipe.enabled = TRUE;
	g_ptr_array_add(config->modules.externalpipe.commands,
		gsurf_externalpipe_config_command_new("Ctrl+Alt+u", "cat >/dev/null", "uri"));
	g_ptr_array_add(config->modules.externalpipe.commands,
		gsurf_externalpipe_config_command_new("Ctrl+Alt+x", NULL, "text"));
	g_ptr_array_add(config->modules.externalpipe.commands,
		gsurf_externalpipe_config_command_new("Ctrl+Alt+o", "true", "pdf"));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*externalpipe: commands[1] needs a key*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*commands[2]: unknown input 'pdf'*");
	mgr = load_with("externalpipe", config);
	g_test_assert_expected_messages();
	if (mgr == NULL)
		return;

	rows = gsurf_module_manager_collect_keybinds(mgr);
	row = find_row(rows, "externalpipe", "uri");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "Ctrl+Alt+u");
	g_assert_null(find_row(rows, "externalpipe", "text"));
	/* An unknown input pipes the HTML. */
	row = find_row(rows, "externalpipe", "html");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "Ctrl+Alt+o");

	/* A reconfigure replaces the commands instead of adding to them. */
	g_ptr_array_set_size(config->modules.externalpipe.commands, 0);
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "externalpipe"), config);
	g_clear_pointer(&rows, g_ptr_array_unref);
	rows = gsurf_module_manager_collect_keybinds(mgr);
	g_assert_null(find_row(rows, "externalpipe", "uri"));
}

static void
test_externalpipe_yaml_json(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GError) error = NULL;
	GsurfExternalpipeConfigCommand *entry;
	JsonArray *commands;
	JsonObject *first;

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  externalpipe:\n    commands:\n"
		"      - { key: 'Ctrl+Shift+l', command: 'linkextract', input: html }\n"
		"      - { key: 'Ctrl+Shift+u', command: 'echo' }\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(config->modules.externalpipe.commands->len, ==, 2);
	entry = g_ptr_array_index(config->modules.externalpipe.commands, 1);
	g_assert_cmpstr(entry->key, ==, "Ctrl+Shift+u");
	g_assert_null(entry->input);

	commands = json_object_get_array_member(module_json(config, "externalpipe", parser),
		"commands");
	g_assert_cmpuint(json_array_get_length(commands), ==, 2);
	first = json_array_get_object_element(commands, 0);
	g_assert_cmpstr(json_object_get_string_member(first, "key"), ==, "Ctrl+Shift+l");
	g_assert_cmpstr(json_object_get_string_member(first, "command"), ==, "linkextract");
	g_assert_cmpstr(json_object_get_string_member(first, "input"), ==, "html");
	g_assert_true(json_object_get_null_member(json_array_get_object_element(commands, 1),
		"input"));

	/* Not a list, an element that is not a mapping, an unknown key. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*externalpipe.commands*expected a list*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  externalpipe:\n    commands: echo\n", -1, &error));
	g_test_assert_expected_messages();
	g_assert_cmpuint(config->modules.externalpipe.commands->len, ==, 2);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*externalpipe.commands[0]*mapping*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*externalpipe.commands[1].when*unknown*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  externalpipe:\n    commands:\n      - echo\n"
		"      - { key: a, command: b, when: never }\n", -1, &error));
	g_test_assert_expected_messages();
	g_assert_cmpuint(config->modules.externalpipe.commands->len, ==, 1);
}

/* ===================================================================
 * bookmarks, playexternal, homepage, inspector: keys and commands
 * =================================================================== */

/* A view with an address. */
typedef struct { GsurfView parent; } AddressView;
typedef struct { GsurfViewClass parent; } AddressViewClass;

GType address_view_get_type(void);
G_DEFINE_TYPE(AddressView, address_view, GSURF_TYPE_VIEW)

static const gchar *
address_view_get_uri(GsurfView *view)
{
	(void)view;
	return "https://kept.example/";
}

static void
address_view_class_init(AddressViewClass *klass)
{
	GSURF_VIEW_CLASS(klass)->get_uri = address_view_get_uri;
}

static void address_view_init(AddressView *self) { (void)self; }

/* A bookmark that cannot be written is reported: the command fails with
 * the reason, the key warns; one that can is in the file. */
static void
test_bookmarks_write_fails(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-bookmarks-XXXXXX", &error);
	g_autofree gchar *file = g_build_filename(dir, "bookmarks", NULL);
	g_autofree gchar *text = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfView) view = g_object_new(address_view_get_type(), NULL);
	GsurfModuleManager *commands = gsurf_module_manager_get_default();
	GsurfModule *module;

	config->modules.bookmarks.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.bookmarks.file, file);
	mgr = load_with("bookmarks", config);
	if (mgr == NULL) {
		gsurf_test_rmtree(dir);
		return;
	}
	module = gsurf_module_manager_get_module(mgr, "bookmarks");

	/* 1. A directory in the file's place. */
	g_assert_cmpint(g_mkdir(file, 0700), ==, 0);
	g_assert_false(gsurf_module_manager_execute_command(commands, NULL, view,
		"bookmark-add", &error));
	g_assert_nonnull(error);
	g_assert_nonnull(strstr(error->message, file));
	g_clear_error(&error);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*bookmarks: cannot write*");
	g_assert_true(gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(module), view,
		'd', 0, GSURF_MOD_CTRL, GSURF_MODE_NORMAL));
	g_test_assert_expected_messages();

	/* 2. A full disk, which only the flush sees. */
	g_assert_cmpint(g_rmdir(file), ==, 0);
	if (g_file_test("/dev/full", G_FILE_TEST_EXISTS)) {
		g_assert_cmpint(symlink("/dev/full", file), ==, 0);
		g_assert_false(gsurf_module_manager_execute_command(commands, NULL, view,
			"bookmark-add", &error));
		g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
		g_clear_error(&error);
		g_assert_cmpint(g_unlink(file), ==, 0);
	}

	/* 3. And one that works. */
	g_assert_true(gsurf_module_manager_execute_command(commands, NULL, view,
		"bookmark-add", &error));
	g_assert_no_error(error);
	g_assert_true(g_file_get_contents(file, &text, NULL, NULL));
	g_assert_cmpstr(text, ==, "https://kept.example/\n");
	g_assert_true(gsurf_test_rmtree(dir));
}

static void
test_bookmarks_from_c(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-bookmarks-XXXXXX", &error);
	g_autofree gchar *file = NULL;
	g_autofree gchar *sub = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	const GsurfKeybindHelp *row;

	g_assert_no_error(error);
	sub = g_build_filename(dir, "sub", NULL);
	file = g_build_filename(sub, "bookmarks", NULL);
	config->modules.bookmarks.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.bookmarks.file, file);
	GSURF_CONFIG_SET_STRING(config->modules.bookmarks.key_add, "Alt+b");
	GSURF_CONFIG_SET_STRING(config->modules.bookmarks.key_open, "");
	mgr = load_with("bookmarks", config);
	if (mgr == NULL) {
		gsurf_test_rmtree(dir);
		return;
	}

	/* The file's directory is made at configure time. */
	g_assert_true(g_file_test(sub, G_FILE_TEST_IS_DIR));
	rows = gsurf_module_manager_collect_keybinds(mgr);
	row = find_row(rows, "bookmarks", "bookmark-add");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "Alt+b");
	g_assert_null(find_row(rows, "bookmarks", "bookmark-open"));
	g_assert_true(gsurf_test_rmtree(dir));
}

static void
test_playexternal_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	const GsurfKeybindHelp *row;

	config->modules.playexternal.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.playexternal.command, "mpv --no-terminal --");
	GSURF_CONFIG_SET_STRING(config->modules.playexternal.key, "Ctrl+Alt+m");
	mgr = load_with("playexternal", config);
	if (mgr == NULL)
		return;
	rows = gsurf_module_manager_collect_keybinds(mgr);
	row = find_row(rows, "playexternal", "play-external");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "Ctrl+Alt+m");

	/* NULL unbinds the key. */
	GSURF_CONFIG_SET_STRING(config->modules.playexternal.key, NULL);
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "playexternal"), config);
	g_clear_pointer(&rows, g_ptr_array_unref);
	rows = gsurf_module_manager_collect_keybinds(mgr);
	g_assert_null(find_row(rows, "playexternal", "play-external"));
}

static void
test_homepage_inspector_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) home = NULL;
	g_autoptr(GsurfModuleManager) inspector = NULL;
	g_autoptr(GPtrArray) rows = NULL;
	const GsurfKeybindHelp *row;

	config->modules.homepage.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.homepage.uri, "https://home.test/");
	GSURF_CONFIG_SET_STRING(config->modules.homepage.key_home, "Alt+Home");
	config->modules.inspector.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.inspector.key, "F12");
	home = load_with("homepage", config);
	if (home == NULL)
		return;
	rows = gsurf_module_manager_collect_keybinds(home);
	row = find_row(rows, "homepage", "home");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "Alt+Home");
	g_clear_pointer(&rows, g_ptr_array_unref);

	inspector = load_with("inspector", config);
	if (inspector == NULL)
		return;
	rows = gsurf_module_manager_collect_keybinds(inspector);
	row = find_row(rows, "inspector", "inspector");
	g_assert_nonnull(row);
	g_assert_cmpstr(row->key, ==, "F12");

	/* "" unbinds it. */
	GSURF_CONFIG_SET_STRING(config->modules.inspector.key, "");
	gsurf_module_configure(gsurf_module_manager_get_module(inspector, "inspector"), config);
	g_clear_pointer(&rows, g_ptr_array_unref);
	rows = gsurf_module_manager_collect_keybinds(inspector);
	g_assert_null(find_row(rows, "inspector", "inspector"));
}

/* ===================================================================
 * history, spacesearch, downloads
 * =================================================================== */

static void
test_history_from_c(void)
{
	static const gchar *const exclude[] = { "^https://secret\\.test/", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-history-XXXXXX", &error);
	g_autofree gchar *file = NULL;
	g_autofree gchar *contents = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;

	g_assert_no_error(error);
	file = g_build_filename(dir, "visits", NULL);
	config->modules.history.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.history.file, file);
	config->modules.history.log_titles = FALSE;
	config->modules.history.max_entries = 5;
	GSURF_CONFIG_SET_STRV(config->modules.history.exclude, exclude);
	mgr = load_with("history", config);
	if (mgr == NULL) {
		gsurf_test_rmtree(dir);
		return;
	}
	/* URI, an empty title field (log_titles off), the visit time; the
	 * excluded visit is not logged. */
	gsurf_module_manager_dispatch_after_navigate(mgr, NULL, "https://secret.test/");
	gsurf_module_manager_dispatch_after_navigate(mgr, NULL, "https://one.test/");
	g_assert_true(g_file_get_contents(file, &contents, NULL, &error));
	g_assert_true(g_str_has_prefix(contents, "https://one.test/\t\t"));
	/* One line: its only newline is the last byte. */
	g_assert_true(strchr(contents, '\n') == contents + strlen(contents) - 1);

	/* "" turns logging off: the file is left as it was. */
	GSURF_CONFIG_SET_STRING(config->modules.history.file, "");
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "history"), config);
	gsurf_module_manager_dispatch_after_navigate(mgr, NULL, "https://two.test/");
	{
		g_autofree gchar *after = NULL;

		g_assert_true(g_file_get_contents(file, &after, NULL, &error));
		g_assert_cmpstr(after, ==, contents);
	}
	g_assert_true(gsurf_test_rmtree(dir));
}

static void
test_spacesearch_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autofree gchar *out = NULL;
	g_autofree gchar *off = NULL;

	config->modules.spacesearch.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.spacesearch.url, "https://s.test/?q=%s&x=1");
	mgr = load_with("spacesearch", config);
	if (mgr == NULL)
		return;
	out = gsurf_module_manager_dispatch_rewrite_uri(mgr, " example.com");
	g_assert_cmpstr(out, ==, "https://s.test/?q=example.com&x=1");

	/* NULL turns it off. */
	GSURF_CONFIG_SET_STRING(config->modules.spacesearch.url, NULL);
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "spacesearch"), config);
	off = gsurf_module_manager_dispatch_rewrite_uri(mgr, " example.com");
	g_assert_null(off);
}

static void
test_downloads_from_c(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-downloads-XXXXXX", &error);
	g_autofree gchar *path = NULL;
	g_autofree gchar *expected = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;

	g_assert_no_error(error);
	config->modules.downloads.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.downloads.dir, dir);
	mgr = load_with("downloads", config);
	if (mgr == NULL) {
		gsurf_test_rmtree(dir);
		return;
	}
	path = gsurf_module_manager_dispatch_decide_destination(mgr, "https://x.test/f", "f.pdf");
	expected = g_build_filename(dir, "f.pdf", NULL);
	g_assert_cmpstr(path, ==, expected);

	g_assert_true(gsurf_test_rmtree(dir));
}

/* ===================================================================
 * frames
 * =================================================================== */

static void
test_frames_from_c(void)
{
	g_autofree gchar *so = module_so_path("frames");
	g_autofree gchar *moddir = g_path_get_dirname(so);
	g_autofree gchar *webext = g_build_filename(moddir, "frames-webext",
		"gsurf-frames-webext.so", NULL);
	g_autofree gchar *expected = g_path_get_dirname(webext);
	g_autofree gchar *dir = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	GsurfModule *module;

	if (!g_file_test(webext, G_FILE_TEST_EXISTS)) {
		g_test_skip("the frames web-process extension is not built");
		return;
	}
	config->modules.frames.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.frames.web_process_extension, webext);
	mgr = load_with("frames", config);
	if (mgr == NULL)
		return;
	dir = gsurf_web_process_extension_get_directory();
	g_assert_cmpstr(dir, ==, expected);
	g_clear_pointer(&dir, g_free);

	/* A path that is not there registers nothing. */
	module = gsurf_module_manager_get_module(mgr, "frames");
	gsurf_module_deactivate(module);
	GSURF_CONFIG_SET_STRING(config->modules.frames.web_process_extension, "/nonexistent/x.so");
	gsurf_module_configure(module, config);
	g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "*not found at /nonexistent/x.so*");
	g_assert_true(gsurf_module_activate(module));
	g_test_assert_expected_messages();
	dir = gsurf_web_process_extension_get_directory();
	g_assert_null(dir);
	gsurf_module_manager_deactivate_all(mgr);
}

/* ===================================================================
 * notifications, geolocation
 * =================================================================== */

static void
test_permissions_from_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) notifications = NULL;
	g_autoptr(GsurfModuleManager) geolocation = NULL;
	GsurfModule *module;

	config->modules.notifications.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.notifications.allow_web_notifications, "allow");
	config->modules.geolocation.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.geolocation.default_policy, "ask");

	notifications = load_with("notifications", config);
	if (notifications == NULL)
		return;
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(notifications, NULL,
		"notification", "https://a.test"), ==, GSURF_PERMISSION_ALLOW);
	module = gsurf_module_manager_get_module(notifications, "notifications");
	GSURF_CONFIG_SET_STRING(config->modules.notifications.allow_web_notifications, "deny");
	gsurf_module_configure(module, config);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(notifications, NULL,
		"notification", "https://a.test"), ==, GSURF_PERMISSION_DENY);
	/* An unknown value is reported and asks. */
	GSURF_CONFIG_SET_STRING(config->modules.notifications.allow_web_notifications, "maybe");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*unknown allow_web_notifications 'maybe'*");
	gsurf_module_configure(module, config);
	g_test_assert_expected_messages();
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(notifications, NULL,
		"notification", "https://a.test"), ==, GSURF_PERMISSION_PROMPT);

	geolocation = load_with("geolocation", config);
	if (geolocation == NULL)
		return;
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(geolocation, NULL,
		"geolocation", "https://a.test"), ==, GSURF_PERMISSION_PROMPT);
	module = gsurf_module_manager_get_module(geolocation, "geolocation");
	GSURF_CONFIG_SET_STRING(config->modules.geolocation.default_policy, "allow");
	gsurf_module_configure(module, config);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(geolocation, NULL,
		"geolocation", "https://a.test"), ==, GSURF_PERMISSION_ALLOW);
	GSURF_CONFIG_SET_STRING(config->modules.geolocation.default_policy, "sometimes");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*geolocation: unknown default 'sometimes'*");
	gsurf_module_configure(module, config);
	g_test_assert_expected_messages();
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(geolocation, NULL,
		"geolocation", "https://a.test"), ==, GSURF_PERMISSION_DENY);
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/module-structs/search-engines", test_search_engines_from_c);
	g_test_add_func("/gsurf/module-structs/search-engines-yaml-json", test_search_engines_yaml_json);
	g_test_add_func("/gsurf/module-structs/toggles", test_toggles_from_c);
	g_test_add_func("/gsurf/module-structs/externalpipe", test_externalpipe_from_c);
	g_test_add_func("/gsurf/module-structs/externalpipe-yaml-json", test_externalpipe_yaml_json);
	g_test_add_func("/gsurf/module-structs/bookmarks", test_bookmarks_from_c);
	g_test_add_func("/gsurf/module-structs/bookmarks-write-fails", test_bookmarks_write_fails);
	g_test_add_func("/gsurf/module-structs/playexternal", test_playexternal_from_c);
	g_test_add_func("/gsurf/module-structs/homepage-inspector", test_homepage_inspector_from_c);
	g_test_add_func("/gsurf/module-structs/history", test_history_from_c);
	g_test_add_func("/gsurf/module-structs/spacesearch", test_spacesearch_from_c);
	g_test_add_func("/gsurf/module-structs/downloads", test_downloads_from_c);
	g_test_add_func("/gsurf/module-structs/frames", test_frames_from_c);
	g_test_add_func("/gsurf/module-structs/permissions", test_permissions_from_c);
	return g_test_run();
}
