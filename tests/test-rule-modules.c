/*
 * test-rule-modules.c - Typed configs of the per-site rule modules
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless tests of the real site_styles, userscripts, useragent and
 * uri_params modules configured through their structs in
 * GsurfConfig::modules: as a C config sets them (rules built with the
 * _new() functions), as YAML loads them (shape and type errors reported
 * at load), the checks the modules keep for values the types allow
 * (missing patterns, bad regexes, unknown settings), and the rule lists
 * as `gsurfctl config get` shows them, which load back unchanged.
 * Script and style injection is recorded by a headless GsurfView.
 */

#include <gsurf.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

/* --- recording headless view --------------------------------------- */

typedef struct {
	GsurfView  parent;
	GPtrArray *scripts;   /* "allow|at_end|source" */
	GPtrArray *styles;    /* "allow|css" */
} RecView;
typedef struct { GsurfViewClass parent; } RecViewClass;

GType rec_view_get_type(void);
G_DEFINE_TYPE(RecView, rec_view, GSURF_TYPE_VIEW)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(RecView, g_object_unref)

static void
rec_view_add_user_script_full(GsurfView *view, const gchar *source, gboolean at_end,
                              const gchar *const *allow)
{
	RecView *self = (RecView *)view;

	g_ptr_array_add(self->scripts, g_strdup_printf("%s|%s|%s",
		allow != NULL ? allow[0] : "*", at_end ? "end" : "start", source));
}

static void
rec_view_add_user_style_full(GsurfView *view, const gchar *css, const gchar *const *allow)
{
	RecView *self = (RecView *)view;

	g_ptr_array_add(self->styles, g_strdup_printf("%s|%s",
		allow != NULL ? allow[0] : "*", css));
}

static void
rec_view_finalize(GObject *object)
{
	RecView *self = (RecView *)object;

	g_ptr_array_unref(self->scripts);
	g_ptr_array_unref(self->styles);
	G_OBJECT_CLASS(rec_view_parent_class)->finalize(object);
}

static void
rec_view_class_init(RecViewClass *klass)
{
	GsurfViewClass *view_class = GSURF_VIEW_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = rec_view_finalize;
	view_class->add_user_script_full = rec_view_add_user_script_full;
	view_class->add_user_style_full = rec_view_add_user_style_full;
}

static void
rec_view_init(RecView *self)
{
	self->scripts = g_ptr_array_new_with_free_func(g_free);
	self->styles = g_ptr_array_new_with_free_func(g_free);
}

/* --- helpers --------------------------------------------------------- */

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

static GsurfConfig *
config_from(const gchar *yaml)
{
	GsurfConfig *config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	return config;
}

/* A manager with the real @name.so configured from @config; NULL (the
 * test skipped) when the module is not built. */
static GsurfModuleManager *
mgr_for(const gchar *name, GsurfConfig *config)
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
	return mgr;
}

/* What a fresh view receives from the modules. */
static RecView *
injected(GsurfModuleManager *mgr)
{
	RecView *view = g_object_new(rec_view_get_type(), NULL);

	gsurf_module_manager_dispatch_inject_scripts(mgr, GSURF_VIEW(view), "https://a.test/");
	return view;
}

/* A file in @dir with @contents; returns its path. */
static gchar *
write_file(const gchar *dir, const gchar *name, const gchar *contents)
{
	gchar *path = g_build_filename(dir, name, NULL);

	g_assert_true(g_file_set_contents(path, contents, -1, NULL));
	return path;
}

/* The member @key of a module's JSON (gsurf_config_dup_module_json()). */
static gchar *
member_json(GsurfConfig *config, const gchar *module, const gchar *key)
{
	g_autofree gchar *json = gsurf_config_dup_module_json(config, module);
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(JsonGenerator) gen = json_generator_new();

	g_assert_nonnull(json);
	g_assert_true(json_parser_load_from_data(parser, json, -1, NULL));
	json_generator_set_root(gen, json_object_get_member(
		json_node_get_object(json_parser_get_root(parser)), key));
	return json_generator_to_data(gen, NULL);
}

/* The module's JSON loads back as YAML (JSON is YAML) to the same JSON. */
static void
assert_round_trip(GsurfConfig *config, const gchar *module)
{
	g_autofree gchar *json = gsurf_config_dup_module_json(config, module);
	g_autofree gchar *yaml = g_strdup_printf("modules:\n  %s: %s\n", module, json);
	g_autoptr(GsurfConfig) again = config_from(yaml);
	g_autofree gchar *json_again = gsurf_config_dup_module_json(again, module);

	g_assert_cmpstr(json_again, ==, json);
}

static void
expect_warning(const gchar *pattern)
{
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, pattern);
}

/* --- site_styles ----------------------------------------------------- */

static void
test_site_styles_c(void)
{
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-rules-XXXXXX", NULL);
	g_autofree gchar *all = write_file(dir, "all.css", "body{}");
	g_autofree gchar *one = write_file(dir, "one.css", "p{}");
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfSiteStylesConfig *opts = &config->modules.site_styles;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(RecView) view = NULL;
	GsurfSiteStylesConfigRule *rule;

	/* 1. Defaults: no stylesheet. */
	g_assert_cmpstr(opts->default_file, ==, "");
	g_assert_cmpuint(opts->rules->len, ==, 0);

	/* 2. As a C config sets them. */
	opts->enabled = TRUE;
	GSURF_CONFIG_SET_STRING(opts->default_file, all);
	rule = gsurf_site_styles_config_rule_new("https://one.test/*");
	GSURF_CONFIG_SET_STRING(rule->file, one);
	GSURF_CONFIG_SET_STRING(rule->css, "ignored{}");   /* file wins */
	g_ptr_array_add(opts->rules, rule);
	rule = gsurf_site_styles_config_rule_new("https://two.test/*");
	GSURF_CONFIG_SET_STRING(rule->css, "h1{}");
	g_ptr_array_add(opts->rules, rule);
	/* Checked by the module: no pattern, nothing to apply. */
	g_ptr_array_add(opts->rules, gsurf_site_styles_config_rule_new(NULL));
	g_ptr_array_add(opts->rules, gsurf_site_styles_config_rule_new("https://three.test/*"));
	expect_warning("*site_styles: rules[2]: no \"match\" pattern*");
	expect_warning("*site_styles: rules[3] (https://three.test/*): needs a \"file\" or \"css\"*");
	mgr = mgr_for("site_styles", config);
	g_test_assert_expected_messages();
	if (mgr == NULL)
		return;

	view = injected(mgr);
	g_assert_cmpuint(view->styles->len, ==, 3);
	g_assert_cmpstr(g_ptr_array_index(view->styles, 0), ==, "*|body{}");
	g_assert_cmpstr(g_ptr_array_index(view->styles, 1), ==, "https://one.test/*|p{}");
	g_assert_cmpstr(g_ptr_array_index(view->styles, 2), ==, "https://two.test/*|h1{}");

	g_unlink(all);
	g_unlink(one);
	g_rmdir(dir);
}

static void
test_site_styles_yaml(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(RecView) view = NULL;
	g_autofree gchar *rules = NULL;

	/* Shapes and types are reported at load; good rules stay. */
	expect_warning("*modules.site_styles.rules[0]: expected a mapping with a \"match\"*");
	expect_warning("*modules.site_styles.rules[1].colour: unknown option*");
	expect_warning("*modules.site_styles.rules[2].css: expected a single value*");
	expect_warning("*modules.site_styles.rules[2]: expected a mapping with a \"match\"*");
	config = config_from(
		"modules:\n  site_styles:\n    enabled: true\n    rules:\n"
		"      - 'https://bare.test/*'\n"
		"      - { match: 'https://a.test/*', css: 'a{}', colour: red }\n"
		"      - { css: [x] }\n");
	g_test_assert_expected_messages();
	rules = member_json(config, "site_styles", "rules");
	g_assert_cmpstr(rules, ==, "[{\"match\":\"https://a.test/*\",\"css\":\"a{}\"}]");
	assert_round_trip(config, "site_styles");

	mgr = mgr_for("site_styles", config);
	if (mgr == NULL)
		return;
	view = injected(mgr);
	g_assert_cmpuint(view->styles->len, ==, 1);
	g_assert_cmpstr(g_ptr_array_index(view->styles, 0), ==, "https://a.test/*|a{}");
}

/* --- userscripts ----------------------------------------------------- */

static void
test_userscripts_c(void)
{
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-rules-XXXXXX", NULL);
	g_autofree gchar *global = write_file(dir, "global.js", "g()");
	g_autofree gchar *site = write_file(dir, "site.js", "s()");
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfUserscriptsConfig *opts = &config->modules.userscripts;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(RecView) view = NULL;
	g_autoptr(GsurfConfig) yaml = NULL;

	/* 1. Defaults: no scripts, at document end. */
	g_assert_cmpstr(opts->global, ==, "");
	g_assert_cmpstr(opts->dir, ==, "");
	g_assert_cmpstr(opts->inject_time, ==, "end");
	g_assert_cmpuint(opts->rules->len, ==, 0);

	/* 2. As a C config sets them. */
	opts->enabled = TRUE;
	GSURF_CONFIG_SET_STRING(opts->global, global);
	GSURF_CONFIG_SET_STRING(opts->inject_time, "start");
	g_ptr_array_add(opts->rules, gsurf_userscripts_config_rule_new("https://s.test/*", site));
	g_ptr_array_add(opts->rules, gsurf_userscripts_config_rule_new("", site));
	expect_warning("*userscripts: rules[1]: no URL pattern*");
	mgr = mgr_for("userscripts", config);
	g_test_assert_expected_messages();
	if (mgr == NULL)
		return;
	view = injected(mgr);
	g_assert_cmpuint(view->scripts->len, ==, 2);
	g_assert_cmpstr(g_ptr_array_index(view->scripts, 0), ==, "*|start|g()");
	g_assert_cmpstr(g_ptr_array_index(view->scripts, 1), ==, "https://s.test/*|start|s()");

	/* 3. An inject_time that is neither start nor end: end, reported. */
	GSURF_CONFIG_SET_STRING(opts->inject_time, "middle");
	expect_warning("*userscripts: inject_time 'middle' is not start or end*");
	expect_warning("*userscripts: rules[1]: no URL pattern*");
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, "userscripts"), config);
	g_test_assert_expected_messages();

	/* 4. YAML: `rules` is a mapping of pattern to file, kept in order. */
	yaml = config_from("modules:\n  userscripts:\n    rules:\n"
		"      'https://b.test/*': b.js\n      'https://a.test/*': a.js\n");
	g_assert_cmpuint(yaml->modules.userscripts.rules->len, ==, 2);
	g_assert_cmpstr(((GsurfUserscriptsConfigRule *)
		g_ptr_array_index(yaml->modules.userscripts.rules, 0))->match, ==, "https://b.test/*");
	{
		g_autofree gchar *rules = member_json(yaml, "userscripts", "rules");

		g_assert_cmpstr(rules, ==,
			"{\"https://b.test/*\":\"b.js\",\"https://a.test/*\":\"a.js\"}");
	}
	assert_round_trip(yaml, "userscripts");

	g_unlink(global);
	g_unlink(site);
	g_rmdir(dir);
}

/* --- useragent ------------------------------------------------------- */

static void
test_useragent_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfUseragentConfig *opts = &config->modules.useragent;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfSettings) settings = NULL;

	/* 1. As a C config sets them: a default, a preset, rules. */
	opts->enabled = TRUE;
	GSURF_CONFIG_SET_STRING(opts->default_ua, "Base/1");
	g_hash_table_replace(opts->presets, g_strdup("ff"), g_strdup("FF/1"));
	g_ptr_array_add(opts->rules, gsurf_useragent_config_rule_new("[", "x"));
	g_ptr_array_add(opts->rules, gsurf_useragent_config_rule_new("google", "ff"));
	g_ptr_array_add(opts->rules, gsurf_useragent_config_rule_new("example", "Literal/2"));
	g_ptr_array_add(opts->rules, gsurf_useragent_config_rule_new(NULL, "x"));
	expect_warning("*useragent: rules[0]: bad regex '['*");
	expect_warning("*useragent: rules[3]: needs a \"regex\" and a \"ua\"*");
	mgr = mgr_for("useragent", config);
	g_test_assert_expected_messages();
	if (mgr == NULL)
		return;

	settings = gsurf_settings_new();
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://google.test/");
	g_assert_cmpstr(settings->user_agent, ==, "FF/1");
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://example.test/");
	g_assert_cmpstr(settings->user_agent, ==, "Literal/2");
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://other.test/");
	g_assert_cmpstr(settings->user_agent, ==, "Base/1");

	/* 2. The JSON shape, and back. */
	{
		g_autofree gchar *rules = member_json(config, "useragent", "rules");

		g_assert_true(g_str_has_prefix(rules, "[{\"regex\":\"[\",\"ua\":\"x\"},"
			"{\"regex\":\"google\",\"ua\":\"ff\"}"));
	}
	g_ptr_array_remove_index(opts->rules, 3);   /* a NULL regex: not YAML */
	assert_round_trip(config, "useragent");
}

static void
test_useragent_yaml_shapes(void)
{
	g_autoptr(GsurfConfig) config = NULL;

	expect_warning("*modules.useragent.rules[0]: expected a mapping with \"regex\" and \"ua\"*");
	expect_warning("*modules.useragent.rules[1].agent: unknown option*");
	expect_warning("*modules.useragent.rules[1]: expected a mapping with \"regex\" and \"ua\"*");
	expect_warning("*modules.useragent.presets: expected a mapping*");
	config = config_from("modules:\n  useragent:\n    rules:\n"
		"      - google\n      - { regex: x, agent: y }\n      - { regex: ok, ua: z }\n"
		"    presets: [a]\n");
	g_test_assert_expected_messages();
	g_assert_cmpuint(config->modules.useragent.rules->len, ==, 1);
}

/* --- uri_params ------------------------------------------------------ */

static void
test_uri_params_c(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfUriParamsConfig *opts = &config->modules.uri_params;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfSettings) settings = NULL;
	GsurfUriParamsConfigRule *rule;

	/* 1. As a C config sets them. */
	opts->enabled = TRUE;
	rule = gsurf_uri_params_config_rule_new("example");
	gsurf_uri_params_config_rule_set(rule, "javascript", FALSE);
	gsurf_uri_params_config_rule_set(rule, "webgl", TRUE);
	gsurf_uri_params_config_rule_set(rule, "colour", TRUE);
	g_ptr_array_add(opts->rules, rule);
	g_ptr_array_add(opts->rules, gsurf_uri_params_config_rule_new("("));
	expect_warning("*uri_params: rules[0]: unknown setting 'colour'*");
	expect_warning("*uri_params: rules[1]: bad regex '('*");
	mgr = mgr_for("uri_params", config);
	g_test_assert_expected_messages();
	if (mgr == NULL)
		return;

	settings = gsurf_settings_new();
	settings->webgl = FALSE;
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://example.test/");
	g_assert_false(settings->javascript);
	g_assert_true(settings->webgl);

	/* 2. The JSON shape (names sorted), and back. */
	{
		g_autofree gchar *rules = member_json(config, "uri_params", "rules");

		g_assert_cmpstr(rules, ==, "[{\"regex\":\"example\",\"settings\":"
			"{\"colour\":true,\"javascript\":false,\"webgl\":true}},"
			"{\"regex\":\"(\",\"settings\":{}}]");
	}
	assert_round_trip(config, "uri_params");
}

static void
test_uri_params_yaml_shapes(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	GsurfUriParamsConfigRule *rule;

	expect_warning("*modules.uri_params.rules[0].settings.images: expected true or false*");
	expect_warning("*modules.uri_params.rules[1].settings: expected a mapping*");
	expect_warning("*modules.uri_params.rules[1]: expected a mapping with \"regex\" and \"settings\"*");
	config = config_from("modules:\n  uri_params:\n    rules:\n"
		"      - { regex: a, settings: { javascript: no, images: maybe } }\n"
		"      - { regex: b, settings: [javascript] }\n");
	g_test_assert_expected_messages();
	g_assert_cmpuint(config->modules.uri_params.rules->len, ==, 1);
	rule = g_ptr_array_index(config->modules.uri_params.rules, 0);
	g_assert_cmpuint(g_hash_table_size(rule->settings), ==, 1);
	g_assert_false(GPOINTER_TO_INT(g_hash_table_lookup(rule->settings, "javascript")));
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/rule-modules/site-styles/c", test_site_styles_c);
	g_test_add_func("/gsurf/rule-modules/site-styles/yaml", test_site_styles_yaml);
	g_test_add_func("/gsurf/rule-modules/userscripts/c", test_userscripts_c);
	g_test_add_func("/gsurf/rule-modules/useragent/c", test_useragent_c);
	g_test_add_func("/gsurf/rule-modules/useragent/yaml-shapes", test_useragent_yaml_shapes);
	g_test_add_func("/gsurf/rule-modules/uri-params/c", test_uri_params_c);
	g_test_add_func("/gsurf/rule-modules/uri-params/yaml-shapes", test_uri_params_yaml_shapes);
	return g_test_run();
}
