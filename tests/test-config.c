/*
 * test-config.c - GsurfConfig YAML parsing and lookups
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <gsurf.h>
#include <glib.h>

static void
test_defaults(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();

	g_assert_cmpstr(c->homepage, ==, "about:blank");
	g_assert_cmpint(c->window_width, ==, 1024);
	g_assert_cmpint(c->window_height, ==, 768);
	g_assert_cmpfloat(c->default_zoom, ==, 1.0);
	g_assert_nonnull(c->settings);
	g_assert_nonnull(c->keybinds);
	/* DNT is opt-in (it is a fingerprinting bit; the hardening module
	 * sends it). */
	g_assert_false(c->do_not_track);
	/* Per-site zoom is remembered unless turned off. */
	g_assert_true(c->remember_zoom);
}

/* browser.remember_zoom parses both ways, and a config without it keeps
 * the default (on). */
static void
test_remember_zoom(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(c, "browser:\n  default_zoom: 1.2\n", -1, &error));
	g_assert_no_error(error);
	g_assert_true(c->remember_zoom);
	g_assert_true(gsurf_config_load_from_data(c, "browser:\n  remember_zoom: false\n", -1, &error));
	g_assert_no_error(error);
	g_assert_false(c->remember_zoom);
	g_assert_true(gsurf_config_load_from_data(c, "browser:\n  remember_zoom: true\n", -1, &error));
	g_assert_no_error(error);
	g_assert_true(c->remember_zoom);
}

/* network.do_not_track parses both ways. */
/* The lrg: block (the --lrg=3d scene): defaults, values, clamps, and an
 * empty id meaning "the default". */
static void
test_lrg_block(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_null(c->lrg_arrangement);
	g_assert_null(c->lrg_environment);
	g_assert_cmpfloat(c->lrg_background_fps, ==, 4.0);
	g_assert_cmpint(c->lrg_history_depth, ==, 8);
	g_assert_true(c->lrg_reading_single_tab);

	g_assert_true(gsurf_config_load_from_data(c,
		"lrg:\n  arrangement: grid\n  environment: sky\n  background-fps: 10\n"
		"  history-depth: 12\n  reading-single-tab: false\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(c->lrg_arrangement, ==, "grid");
	g_assert_cmpstr(c->lrg_environment, ==, "sky");
	g_assert_cmpfloat(c->lrg_background_fps, ==, 10.0);
	g_assert_cmpint(c->lrg_history_depth, ==, 12);
	g_assert_false(c->lrg_reading_single_tab);

	g_assert_true(gsurf_config_load_from_data(c,
		"lrg:\n  arrangement: ''\n  background-fps: 500\n  history-depth: 0\n",
		-1, &error));
	g_assert_no_error(error);
	g_assert_null(c->lrg_arrangement);
	g_assert_cmpstr(c->lrg_environment, ==, "sky");
	g_assert_cmpfloat(c->lrg_background_fps, ==, 60.0);
	g_assert_cmpint(c->lrg_history_depth, ==, 1);
}

static void
test_do_not_track(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(c, "network:\n  do_not_track: true\n", -1, &error));
	g_assert_no_error(error);
	g_assert_true(c->do_not_track);
	g_assert_true(gsurf_config_load_from_data(c, "network:\n  do_not_track: false\n", -1, &error));
	g_assert_no_error(error);
	g_assert_false(c->do_not_track);
}

static void
test_load_core(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	static const char *yaml =
		"browser:\n"
		"  homepage: \"https://example.org\"\n"
		"  default_zoom: 1.5\n"
		"  smooth_scroll: false\n"
		"user_agent: \"Agent/2\"\n"
		"webkit:\n"
		"  javascript: false\n"
		"  webgl: true\n"
		"  default_font_size: 20\n"
		"window:\n"
		"  title: \"My gsurf\"\n"
		"  geometry: 800x600\n";

	g_assert_true(gsurf_config_load_from_data(c, yaml, -1, &error));
	g_assert_no_error(error);

	g_assert_cmpstr(c->homepage, ==, "https://example.org");
	g_assert_cmpfloat(c->default_zoom, ==, 1.5);
	g_assert_false(c->smooth_scroll);
	g_assert_cmpstr(c->user_agent, ==, "Agent/2");
	g_assert_cmpstr(c->settings->user_agent, ==, "Agent/2");
	g_assert_false(c->settings->javascript);
	g_assert_true(c->settings->webgl);
	g_assert_cmpuint(c->settings->default_font_size, ==, 20);
	g_assert_cmpstr(c->window_title, ==, "My gsurf");
	g_assert_cmpint(c->window_width, ==, 800);
	g_assert_cmpint(c->window_height, ==, 600);
}

static void
test_keybinds(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	static const char *yaml =
		"keybinds:\n"
		"  \"ctrl+r\": reload\n"          /* lower-case + reordered on load */
		"  \"shift+ctrl+g\": find-prev\n"
		"  \"j\": scroll-down\n"
		"  \"o\": open-prompt\n"
		"  \"G\": scroll-bottom\n";      /* uppercase letter == Shift+g */

	g_assert_true(gsurf_config_load_from_data(c, yaml, -1, &error));
	g_assert_no_error(error);

	/* Lookups use the canonical form produced by gsurf_keys_to_string. */
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+r"), ==, GSURF_ACTION_RELOAD);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+Shift+g"), ==, GSURF_ACTION_FIND_PREV);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "j"), ==, GSURF_ACTION_SCROLL_DOWN);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "o"), ==, GSURF_ACTION_OPEN_PROMPT);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Shift+g"), ==, GSURF_ACTION_SCROLL_BOTTOM);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Shift+G"), ==, GSURF_ACTION_SCROLL_BOTTOM);
	/* Shift+o is its own key, not `o`. */
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Shift+o"), ==, GSURF_ACTION_NONE);

	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+z"), ==, GSURF_ACTION_NONE);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, NULL), ==, GSURF_ACTION_NONE);
}

static void
test_modules_node(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	static const char *yaml =
		"modules:\n"
		"  foo:\n"
		"    enabled: true\n"
		"    n: 3\n";

	g_assert_true(gsurf_config_load_from_data(c, yaml, -1, &error));
	g_assert_no_error(error);

	g_assert_nonnull(gsurf_config_get_module_node(c, "foo"));
	g_assert_null(gsurf_config_get_module_node(c, "missing"));
}

static void
test_bad_geometry_ignored(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	static const char *yaml = "window:\n  geometry: not-a-size\n";

	g_assert_true(gsurf_config_load_from_data(c, yaml, -1, &error));
	g_assert_no_error(error);
	/* Defaults preserved when the geometry can't be parsed. */
	g_assert_cmpint(c->window_width, ==, 1024);
	g_assert_cmpint(c->window_height, ==, 768);
}

static void
test_override(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(c, "browser:\n  homepage: \"https://a\"\n", -1, &error));
	g_assert_cmpstr(c->homepage, ==, "https://a");
	/* A second load merges over the first. */
	g_assert_true(gsurf_config_load_from_data(c, "browser:\n  homepage: \"https://b\"\n", -1, &error));
	g_assert_cmpstr(c->homepage, ==, "https://b");
	g_assert_no_error(error);
}

static void
test_ignore_yaml(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	/* Establish a baseline value. */
	g_assert_true(gsurf_config_load_from_data(c, "browser:\n  homepage: \"https://base\"\n", -1, &error));
	g_assert_cmpstr(c->homepage, ==, "https://base");

	/* A document with ignore_yaml: true is skipped entirely — its homepage
	 * must NOT take effect. */
	g_assert_true(gsurf_config_load_from_data(c,
		"ignore_yaml: true\nbrowser:\n  homepage: \"https://ignored\"\n", -1, &error));
	g_assert_cmpstr(c->homepage, ==, "https://base");

	/* ignore_yaml: false applies normally. */
	g_assert_true(gsurf_config_load_from_data(c,
		"ignore_yaml: false\nbrowser:\n  homepage: \"https://applied\"\n", -1, &error));
	g_assert_cmpstr(c->homepage, ==, "https://applied");
	g_assert_no_error(error);
}

static void
test_set_binds(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();

	/* Programmatic setters (the C-config path). */
	gsurf_config_set_keybind(c, "Ctrl+r", GSURF_ACTION_RELOAD);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+r"), ==, GSURF_ACTION_RELOAD);

	/* The binding string is normalized: modifier order/case is canonicalized,
	 * so this resolves to the same "Ctrl+Shift+t" the runtime looks up. */
	gsurf_config_set_keybind(c, "shift+ctrl+t", GSURF_ACTION_TAB_NEW);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+Shift+t"), ==, GSURF_ACTION_TAB_NEW);

	/* GSURF_ACTION_NONE removes the binding. */
	gsurf_config_set_keybind(c, "Ctrl+r", GSURF_ACTION_NONE);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+r"), ==, GSURF_ACTION_NONE);

	/* Mousebinds likewise. */
	gsurf_config_set_mousebind(c, "Button8", GSURF_ACTION_BACK);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Button8"), ==, GSURF_ACTION_BACK);
	gsurf_config_set_mousebind(c, "Button8", GSURF_ACTION_NONE);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Button8"), ==, GSURF_ACTION_NONE);

	/* Surrounding whitespace is tolerated and normalized away. */
	gsurf_config_set_keybind(c, "  ctrl + l  ", GSURF_ACTION_OPEN_PROMPT);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+l"), ==, GSURF_ACTION_OPEN_PROMPT);

	/* NULL / empty bindings are no-ops, not crashes. */
	gsurf_config_set_keybind(c, NULL, GSURF_ACTION_RELOAD);
	gsurf_config_set_keybind(c, "", GSURF_ACTION_RELOAD);
	gsurf_config_set_mousebind(c, NULL, GSURF_ACTION_BACK);
	gsurf_config_set_mousebind(c, "", GSURF_ACTION_BACK);
}

static void
test_non_mapping_root(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	/* A sequence at the root is not a valid config. */
	g_assert_false(gsurf_config_load_from_data(c, "- a\n- b\n", -1, &error));
	g_assert_nonnull(error);
	/* Defaults remain intact after a failed load. */
	g_assert_cmpstr(c->homepage, ==, "about:blank");
}

/* A value a core option cannot take is reported and changes nothing:
 * `strict: 1` and `sandbox: ture` used to read as FALSE and switch the
 * protection off, `16px` as a font size of 0. */
static void
test_core_scalars(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	guint font = c->settings->default_font_size;
	gdouble zoom = c->default_zoom;

	g_assert_true(c->tls_strict);
	g_assert_true(c->sandbox);
	/* 1. what every other option accepts */
	g_assert_true(gsurf_config_load_from_data(c,
		"tls: {strict: 1}\nbrowser: {sandbox: on, default_zoom: 1.5}\n"
		"webkit: {javascript: 0, default_font_size: 18}\n", -1, &error));
	g_assert_no_error(error);
	g_assert_true(c->tls_strict);
	g_assert_true(c->sandbox);
	g_assert_false(c->settings->javascript);
	g_assert_cmpfloat(c->default_zoom, ==, 1.5);
	g_assert_cmpuint(c->settings->default_font_size, ==, 18);
	c->default_zoom = zoom;
	c->settings->default_font_size = font;

	/* 2. what none of them can read */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*browser.default_zoom*'150%'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*browser.sandbox*'ture'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*webkit.default_font_size*'16px'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*tls.strict*'yep'*");
	g_assert_true(gsurf_config_load_from_data(c,
		"tls: {strict: yep}\nbrowser: {sandbox: ture, default_zoom: 150%}\n"
		"webkit: {default_font_size: 16px}\n", -1, &error));
	g_test_assert_expected_messages();
	g_assert_no_error(error);
	g_assert_true(c->tls_strict);
	g_assert_true(c->sandbox);
	g_assert_cmpfloat(c->default_zoom, ==, zoom);
	g_assert_cmpuint(c->settings->default_font_size, ==, font);

	/* 3. out of range */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*browser.default_zoom must be*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*webkit.default_font_size must be*");
	g_assert_true(gsurf_config_load_from_data(c,
		"browser: {default_zoom: 0}\nwebkit: {default_font_size: -2}\n", -1, &error));
	g_test_assert_expected_messages();
	g_assert_cmpfloat(c->default_zoom, ==, zoom);
	g_assert_cmpuint(c->settings->default_font_size, ==, font);
}

/* A file with nothing in it sets nothing; it is not an error. */
static void
test_empty_config(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(c, "", -1, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_config_load_from_data(c, "# only a comment\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(c->homepage, ==, "about:blank");
}

static void
test_default_singleton(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();

	gsurf_config_set_default(c);
	g_assert_true(gsurf_config_get_default() == c);
	gsurf_config_set_default(NULL);
	g_assert_null(gsurf_config_get_default());
}

/* "none" (any case) in a later layer removes a binding an earlier one made
 * (the built-in defaults). Since 0.8.1 a name that is no action is a
 * command line: it replaces the binding (and is reported if no such
 * command exists when the key is pressed). */
static void
test_yaml_unbind(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(c,
		"keybinds:\n  \"Ctrl+r\": reload\n  \"Ctrl+l\": open-prompt\n"
		"mousebinds:\n  \"Ctrl+Button4\": zoom-in\n  \"Ctrl+Button5\": zoom-out\n"
		"  \"Button8\": back\n", -1, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_config_load_from_data(c,
		"keybinds:\n  \"Ctrl+r\": none\n  \"Ctrl+l\": not-an-action\n"
		"mousebinds:\n  \"Ctrl+Button4\": none\n  \"Ctrl+Button5\": NONE\n"
		"  \"Button8\": bogus\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+r"), ==, GSURF_ACTION_NONE);
	g_assert_cmpint(gsurf_config_get_keybind_action(c, "Ctrl+l"), ==, GSURF_ACTION_NONE);
	g_assert_cmpstr(gsurf_config_get_keybind_command(c, "Ctrl+l"), ==, "not-an-action");
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Ctrl+Button4"), ==, GSURF_ACTION_NONE);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Ctrl+Button5"), ==, GSURF_ACTION_NONE);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Button8"), ==, GSURF_ACTION_NONE);
	g_assert_cmpstr(gsurf_config_get_mousebind_command(c, "Button8"), ==, "bogus");
}

/* The shipped defaults zoom on Ctrl+wheel (buttons 4 and 5). */
static void
test_default_wheel_zoom(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);
	g_autofree gchar *path = g_build_filename(dir, "..", "..", "data", "default-config.yaml", NULL);
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_file(c, path, &error));
	g_assert_no_error(error);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Ctrl+Button4"), ==, GSURF_ACTION_ZOOM_IN);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Ctrl+Button5"), ==, GSURF_ACTION_ZOOM_OUT);
	g_assert_cmpint(gsurf_config_get_mousebind_action(c, "Button5"), ==, GSURF_ACTION_NONE);
}

static void
on_reloaded(GsurfConfig *config, gpointer data)
{
	(*(guint *)data)++;
}

/* gsurf_config_reload_from() takes what can change at run time and
 * leaves what only applies at startup; "reloaded" follows. */
static void
test_reload_from(void)
{
	g_autoptr(GsurfConfig) live = gsurf_config_new();
	g_autoptr(GsurfConfig) fresh = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	guint reloaded = 0;

	g_assert_true(gsurf_config_load_from_data(live,
		"browser: { homepage: 'https://old.example' }\n"
		"keybinds: { 'Ctrl+r': reload }\n", -1, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_config_load_from_data(fresh,
		"browser: { homepage: 'https://new.example', default_zoom: 1.5 }\n"
		"webkit: { javascript: false }\n"
		"keymap: { profile: doom, which_key_delay: 250 }\n"
		"keybinds: { 'Ctrl+r': stop }\n"
		"modules: { history: { file: /tmp/h } }\n", -1, &error));
	g_assert_no_error(error);

	/* A startup-only value that differs. */
	fresh->window_width = live->window_width + 100;
	fresh->control_enabled = !live->control_enabled;
	g_signal_connect(live, "reloaded", G_CALLBACK(on_reloaded), &reloaded);
	gsurf_config_reload_from(live, fresh);
	g_clear_object(&fresh);         /* nothing taken may dangle */

	g_assert_cmpuint(reloaded, ==, 1);
	g_assert_cmpstr(live->homepage, ==, "https://new.example");
	g_assert_cmpfloat(live->default_zoom, ==, 1.5);
	g_assert_false(live->settings->javascript);
	g_assert_cmpstr(live->keymap_profile, ==, "doom");
	g_assert_cmpint(live->which_key_delay, ==, 250);
	g_assert_cmpint(gsurf_config_get_keybind_action(live, "Ctrl+r"), ==, GSURF_ACTION_STOP);
	g_assert_nonnull(gsurf_config_get_module_node(live, "history"));
	/* Startup-only: the window size and the control socket stay. */
	g_assert_cmpint(live->window_width, ==, GSURF_DEFAULT_WIDTH);
	g_assert_true(live->control_enabled);
}

/* `homepage: ~` (YAML null) and an empty one mean about:blank, never a
 * NULL homepage (#569: it reached load_uri_rewritten(view, NULL)). */
static void
test_null_homepage(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfConfig) empty = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(config,
		"browser:\n  homepage: ~\n  new_view_uri: ~\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->homepage, ==, "about:blank");
	g_assert_cmpstr(config->new_view_uri, ==, "about:blank");
	g_assert_true(gsurf_config_load_from_data(empty, "browser:\n  homepage: ''\n", -1, &error));
	g_assert_cmpstr(empty->homepage, ==, "about:blank");
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/config/defaults", test_defaults);
	g_test_add_func("/gsurf/config/do-not-track", test_do_not_track);
	g_test_add_func("/gsurf/config/remember-zoom", test_remember_zoom);
	g_test_add_func("/gsurf/config/lrg", test_lrg_block);
	g_test_add_func("/gsurf/config/load-core", test_load_core);
	g_test_add_func("/gsurf/config/keybinds", test_keybinds);
	g_test_add_func("/gsurf/config/modules-node", test_modules_node);
	g_test_add_func("/gsurf/config/bad-geometry", test_bad_geometry_ignored);
	g_test_add_func("/gsurf/config/override", test_override);
	g_test_add_func("/gsurf/config/ignore-yaml", test_ignore_yaml);
	g_test_add_func("/gsurf/config/set-binds", test_set_binds);
	g_test_add_func("/gsurf/config/reload-from", test_reload_from);
	g_test_add_func("/gsurf/config/yaml-unbind", test_yaml_unbind);
	g_test_add_func("/gsurf/config/default-wheel-zoom", test_default_wheel_zoom);
	g_test_add_func("/gsurf/config/non-mapping-root", test_non_mapping_root);
	g_test_add_func("/gsurf/config/core-scalars", test_core_scalars);
	g_test_add_func("/gsurf/config/empty", test_empty_config);
	g_test_add_func("/gsurf/config/default-singleton", test_default_singleton);
	g_test_add_func("/gsurf/config/null-homepage", test_null_homepage);
	return g_test_run();
}
