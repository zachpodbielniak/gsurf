/*
 * test-reader.c - reader module configuration, commands and state
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless tests of the real reader.so against a recording GsurfView:
 *   - defaults and the theme list (built-ins in order, then user themes;
 *     a user theme shadowing a built-in replaces it in place and
 *     inherits the colours it leaves out);
 *   - validation in configure(): an unknown theme falls back to light,
 *     numbers are clamped, bad fonts, colours and alignments are
 *     replaced, a missing css_file is reported, all with a warning, for
 *     YAML and C-assigned values alike;
 *   - a second configure() replaces everything, and keeps the session's
 *     theme choice only while the configured theme is unchanged;
 *   - the commands: registered on activate, gone on deactivate;
 *     reader-toggle evaluates Readability + the engine in the isolated
 *     world "gsurf-reader" and marks the view on "on", messages "No
 *     article found" on "none", reloads on the second toggle, and a new
 *     committed document clears the flag; reader-theme-next cycles with
 *     a message and re-applies the theme to views in reader mode;
 *   - view and module lifetimes (no dangling weak refs or handlers).
 * Every test case runs with its own temporary XDG directories
 * (G_TEST_OPTION_ISOLATE_DIRS).
 */

#include <gsurf.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>

#define DOMAIN "gsurf-reader"
#define WORLD  "gsurf-reader"

/* ------------------------------------------------------------------ */
/* A recording headless view                                           */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfView  parent;
	gchar     *uri;
	GPtrArray *evaluated;  /* "world|source" run in the main frame */
	gchar     *answer;     /* what the next evaluation returns */
	guint      reloads;
} TestView;
typedef struct { GsurfViewClass parent; } TestViewClass;

GType test_view_get_type(void);
G_DEFINE_TYPE(TestView, test_view, GSURF_TYPE_VIEW)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TestView, g_object_unref)

static const gchar *
test_view_get_uri(GsurfView *view)
{
	return ((TestView *)view)->uri;
}

static void
test_view_reload(GsurfView *view, gboolean bypass_cache)
{
	(void)bypass_cache;
	((TestView *)view)->reloads++;
}

static void
test_view_run_in_world_async(GsurfView *view, const gchar *script, const gchar *world,
                             GCancellable *cancellable, GAsyncReadyCallback callback,
                             gpointer user_data)
{
	TestView *self = (TestView *)view;
	GTask *task = g_task_new(view, cancellable, callback, user_data);

	g_ptr_array_add(self->evaluated, g_strconcat(world, "|", script, NULL));
	g_task_return_pointer(task, g_strdup(self->answer), g_free);
	g_object_unref(task);
}

static gchar *
test_view_run_in_world_finish(GsurfView *view, GAsyncResult *result, GError **error)
{
	(void)view;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
test_view_finalize(GObject *object)
{
	TestView *self = (TestView *)object;

	g_free(self->uri);
	g_free(self->answer);
	g_ptr_array_unref(self->evaluated);
	G_OBJECT_CLASS(test_view_parent_class)->finalize(object);
}

static void
test_view_class_init(TestViewClass *klass)
{
	GsurfViewClass *view_class = GSURF_VIEW_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = test_view_finalize;
	view_class->get_uri = test_view_get_uri;
	view_class->reload = test_view_reload;
	view_class->run_javascript_in_world_async = test_view_run_in_world_async;
	view_class->run_javascript_in_world_finish = test_view_run_in_world_finish;
}

static void
test_view_init(TestView *self)
{
	self->evaluated = g_ptr_array_new_with_free_func(g_free);
	self->answer = g_strdup("{\"result\":\"on\"}");
}

static TestView *
new_view(void)
{
	TestView *view = g_object_new(test_view_get_type(), NULL);

	view->uri = g_strdup("https://example.org/article");
	return view;
}

static void
set_answer(TestView *view, const gchar *answer)
{
	g_free(view->answer);
	view->answer = g_strdup(answer);
}

/* Let GTask callbacks run. */
static void
drain(void)
{
	while (g_main_context_iteration(NULL, FALSE))
		;
}

/* ------------------------------------------------------------------ */
/* A prompt provider that records messages                             */
/* ------------------------------------------------------------------ */

typedef struct {
	GObject    parent;
	GPtrArray *messages;
} TestPrompt;
typedef struct { GObjectClass parent; } TestPromptClass;

GType test_prompt_get_type(void);
static void test_prompt_iface_init(GsurfPromptProviderInterface *iface);
G_DEFINE_TYPE_WITH_CODE(TestPrompt, test_prompt, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_prompt_iface_init))
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TestPrompt, g_object_unref)

static gboolean
test_prompt_message(GsurfPromptProvider *provider, GsurfWindow *window, const gchar *text)
{
	(void)window;
	g_ptr_array_add(((TestPrompt *)provider)->messages, g_strdup(text));
	return TRUE;
}

static void
test_prompt_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->message = test_prompt_message;
}

static void
test_prompt_finalize(GObject *object)
{
	g_ptr_array_unref(((TestPrompt *)object)->messages);
	G_OBJECT_CLASS(test_prompt_parent_class)->finalize(object);
}

static void
test_prompt_class_init(TestPromptClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_prompt_finalize;
}

static void
test_prompt_init(TestPrompt *self)
{
	self->messages = g_ptr_array_new_with_free_func(g_free);
}

/* The last message shown, or NULL. */
static const gchar *
last_message(TestPrompt *prompt)
{
	if (prompt->messages->len == 0)
		return NULL;
	return g_ptr_array_index(prompt->messages, prompt->messages->len - 1);
}

/* ------------------------------------------------------------------ */
/* Module helpers                                                      */
/* ------------------------------------------------------------------ */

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
config_for(const gchar *section)
{
	g_autofree gchar *yaml = g_strdup_printf("modules:\n  reader:\n    enabled: true\n%s",
		section != NULL ? section : "");
	g_autoptr(GError) error = NULL;
	GsurfConfig *config = gsurf_config_new();

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	return config;
}

/* A manager with the real reader.so, configured from @config, activated. */
static GsurfModuleManager *
mgr_with_config(GsurfConfig *config)
{
	g_autofree gchar *so = module_so_path("reader");
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr;

	g_assert_true(g_file_test(so, G_FILE_TEST_EXISTS));
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	return mgr;
}

/* The same, from @section (lines indented under modules: reader:). */
static GsurfModuleManager *
mgr_with(const gchar *section)
{
	g_autoptr(GsurfConfig) config = config_for(section);

	return mgr_with_config(config);
}

static GsurfModule *
module_of(GsurfModuleManager *mgr)
{
	GsurfModule *module = gsurf_module_manager_get_module(mgr, "reader");

	g_assert_nonnull(module);
	return module;
}

static void
reconfigure(GsurfModule *module, const gchar *section)
{
	g_autoptr(GsurfConfig) config = config_for(section);

	gsurf_module_configure(module, config);
}

static gchar *
theme_of(GsurfModule *module)
{
	gchar *theme = NULL;

	g_object_get(module, "theme", &theme, NULL);
	return theme;
}

/* The state the engine receives, parsed. */
static JsonObject *
state_of(GsurfModule *module, JsonParser *parser)
{
	g_autofree gchar *json = NULL;
	JsonNode *root;

	g_object_get(module, "state-json", &json, NULL);
	g_assert_nonnull(json);
	g_assert_true(json_parser_load_from_data(parser, json, -1, NULL));
	root = json_parser_get_root(parser);
	g_assert_true(JSON_NODE_HOLDS_OBJECT(root));
	return json_node_get_object(root);
}

/* One colour of the current theme in the state. */
static gchar *
state_colour(GsurfModule *module, const gchar *key)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonObject *state = state_of(module, parser);

	return g_strdup(json_object_get_string_member(
		json_object_get_object_member(state, "theme"), key));
}

static guint
active_views(GsurfModule *module)
{
	guint n = 0;

	g_object_get(module, "active-views", &n, NULL);
	return n;
}

static gboolean
run(const gchar *command, TestView *view, GError **error)
{
	return gsurf_module_manager_execute_command(gsurf_module_manager_get_default(), NULL,
		GSURF_VIEW(view), command, error);
}

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

/* Defaults: light, the seven built-ins in cycle order, the typography
 * defaults and no CSS. */
static void
test_defaults(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(NULL);
	GsurfModule *module = module_of(mgr);
	g_autoptr(JsonParser) parser = json_parser_new();
	g_auto(GStrv) names = NULL;
	g_autofree gchar *theme = theme_of(module);
	g_autofree gchar *joined = NULL;
	JsonObject *state;

	g_assert_cmpstr(theme, ==, "light");
	g_object_get(module, "theme-names", &names, NULL);
	joined = g_strjoinv(",", names);
	g_assert_cmpstr(joined, ==, "light,sepia,dark,catppuccin-latte,catppuccin-frappe,"
		"catppuccin-macchiato,catppuccin-mocha");

	state = state_of(module, parser);
	g_assert_cmpint(json_object_get_int_member(state, "font_size"), ==, 20);
	g_assert_cmpfloat_with_epsilon(json_object_get_double_member(state, "line_height"),
		1.6, 1e-9);
	g_assert_cmpint(json_object_get_int_member(state, "max_width"), ==, 70);
	g_assert_cmpstr(json_object_get_string_member(state, "text_align"), ==, "left");
	g_assert_cmpstr(json_object_get_string_member(state, "font_family"), ==,
		GSURF_READER_DEFAULT_FONT_FAMILY);
	g_assert_cmpstr(json_object_get_string_member(state, "css"), ==, "");
	g_assert_cmpstr(json_object_get_string_member(
		json_object_get_object_member(state, "theme"), "background"), ==, "#fdfdfc");
	g_assert_cmpuint(active_views(module), ==, 0);
}

/* theme: catppuccin-mocha is the official Mocha palette. */
static void
test_mocha_palette(void)
{
	static const gchar *const want[][2] = {
		{ "background", "#1e1e2e" },      /* base */
		{ "foreground", "#cdd6f4" },      /* text */
		{ "muted", "#a6adc8" },           /* subtext0 */
		{ "accent", "#cba6f7" },          /* mauve */
		{ "link", "#89b4fa" },            /* blue */
		{ "code_background", "#181825" }, /* mantle */
		{ "selection", "#45475a" },       /* surface1 */
		{ "heading", "#b4befe" },         /* lavender */
		{ "quote", "#bac2de" },           /* subtext1 */
		{ "code_foreground", "#fab387" }, /* peach */
		{ "border", "#313244" },          /* surface0 */
	};
	g_autoptr(GsurfModuleManager) mgr = mgr_with("    theme: catppuccin-mocha\n");
	GsurfModule *module = module_of(mgr);
	g_autofree gchar *theme = theme_of(module);
	guint i;

	g_assert_cmpstr(theme, ==, "catppuccin-mocha");
	for (i = 0; i < G_N_ELEMENTS(want); i++) {
		g_autofree gchar *value = state_colour(module, want[i][0]);

		g_assert_cmpstr(value, ==, want[i][1]);
	}
}

/* User themes: appended after the built-ins in file order; one named
 * like a built-in replaces it in place and inherits from it; a new one
 * inherits from light. */
static void
test_user_themes(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(
		"    theme: paper\n"
		"    themes:\n"
		"      paper: {background: '#fbfaf7', link: '#0b62c4'}\n"
		"      catppuccin-mocha: {link: '#74c7ec'}\n"
		"      ink: {background: black, foreground: 'rgb(220 220 220)'}\n");
	GsurfModule *module = module_of(mgr);
	g_auto(GStrv) names = NULL;
	g_autofree gchar *joined = NULL;
	g_autofree gchar *bg = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *muted = NULL;

	g_object_get(module, "theme-names", &names, NULL);
	joined = g_strjoinv(",", names);
	g_assert_cmpstr(joined, ==, "light,sepia,dark,catppuccin-latte,catppuccin-frappe,"
		"catppuccin-macchiato,catppuccin-mocha,paper,ink");

	/* paper: its own background and link, light's muted. */
	bg = state_colour(module, "background");
	link = state_colour(module, "link");
	muted = state_colour(module, "muted");
	g_assert_cmpstr(bg, ==, "#fbfaf7");
	g_assert_cmpstr(link, ==, "#0b62c4");
	g_assert_cmpstr(muted, ==, "#656d76");

	/* The shadowed mocha keeps Mocha's base, with the new link. */
	reconfigure(module,
		"    theme: catppuccin-mocha\n"
		"    themes:\n"
		"      catppuccin-mocha: {link: '#74c7ec'}\n");
	g_clear_pointer(&bg, g_free);
	g_clear_pointer(&link, g_free);
	bg = state_colour(module, "background");
	link = state_colour(module, "link");
	g_assert_cmpstr(bg, ==, "#1e1e2e");
	g_assert_cmpstr(link, ==, "#74c7ec");
}

/* Bad values are reported and replaced; the rest of the section applies. */
static void
test_validation(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(NULL);
	GsurfModule *module = module_of(mgr);
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *theme = NULL;
	g_autofree gchar *bg = NULL;
	g_autofree gchar *missing = g_build_filename(g_get_tmp_dir(), "no-such-reader.css", NULL);
	g_autofree gchar *section = NULL;
	JsonObject *state;

	/* 1. Unknown theme -> light. */
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.theme: unknown theme 'nope'*using light");
	reconfigure(module, "    theme: nope\n");
	g_test_assert_expected_messages();
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "light");

	/* 2. Out-of-range numbers are clamped; a bad alignment and font are
	 *    replaced; a colour that could break out of CSS is inherited;
	 *    a missing css_file is reported and the inline CSS kept. */
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.themes.evil.background: 'red;}body{display:none' is not a usable CSS colour*");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.font_family: 'x}y' is not a usable CSS font-family list*");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.font_size: 300 is outside 10-48; using 48");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.line_height: 0.5 is outside 1-3; using 1");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.max_width: 5 is outside 30-200; using 30");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
		"reader.text_align: 'center' is not left or justify; using left");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING, "reader.css_file: *no-such-reader.css*");
	section = g_strdup_printf(
		"    theme: evil\n"
		"    themes:\n"
		"      evil: {background: 'red;}body{display:none', link: teal}\n"
		"    font_family: 'x}y'\n"
		"    font_size: 300\n"
		"    line_height: 0.5\n"
		"    max_width: 5\n"
		"    text_align: center\n"
		"    css: 'p { margin: 0; }'\n"
		"    css_file: '%s'\n", missing);
	reconfigure(module, section);
	g_test_assert_expected_messages();

	state = state_of(module, parser);
	g_assert_cmpint(json_object_get_int_member(state, "font_size"), ==, 48);
	g_assert_cmpfloat_with_epsilon(json_object_get_double_member(state, "line_height"),
		1.0, 1e-9);
	g_assert_cmpint(json_object_get_int_member(state, "max_width"), ==, 30);
	g_assert_cmpstr(json_object_get_string_member(state, "text_align"), ==, "left");
	g_assert_cmpstr(json_object_get_string_member(state, "font_family"), ==,
		GSURF_READER_DEFAULT_FONT_FAMILY);
	g_assert_cmpstr(json_object_get_string_member(state, "css"), ==, "p { margin: 0; }");
	bg = state_colour(module, "background");
	g_assert_cmpstr(bg, ==, "#fdfdfc");

	/* 3. Values set from C are checked the same way. */
	{
		g_autoptr(GsurfConfig) config = config_for(NULL);

		config->modules.reader.font_size = 4;
		GSURF_CONFIG_SET_STRING(config->modules.reader.theme, "catppuccin-latte");
		GSURF_CONFIG_SET_STRING(config->modules.reader.text_align, "JUSTIFY");
		g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING,
			"reader.font_size: 4 is outside 10-48; using 10");
		gsurf_module_configure(module, config);
		g_test_assert_expected_messages();
		g_clear_pointer(&theme, g_free);
		theme = theme_of(module);
		g_assert_cmpstr(theme, ==, "catppuccin-latte");
		g_clear_object(&parser);
		parser = json_parser_new();
		state = state_of(module, parser);
		g_assert_cmpint(json_object_get_int_member(state, "font_size"), ==, 10);
		g_assert_cmpstr(json_object_get_string_member(state, "text_align"), ==, "justify");
	}
}

/* css and css_file, in that order; "~/" resolves against $HOME. */
static void
test_css_file(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(NULL);
	GsurfModule *module = module_of(mgr);
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *dir = g_build_filename(g_get_home_dir(), ".config", "gsurf", NULL);
	g_autofree gchar *file = g_build_filename(dir, "reader.css", NULL);
	JsonObject *state;

	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(file, "h1 { color: hotpink; }", -1, NULL));
	reconfigure(module,
		"    css: 'p { margin: 0; }'\n"
		"    css_file: '~/.config/gsurf/reader.css'\n");
	state = state_of(module, parser);
	g_assert_cmpstr(json_object_get_string_member(state, "css"), ==,
		"p { margin: 0; }\nh1 { color: hotpink; }");
}

/* A second configure() replaces everything; the session theme survives
 * a reconfigure with the same configured theme, not a changed one. */
static void
test_reconfigure(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with("    theme: dark\n    font_size: 30\n");
	GsurfModule *module = module_of(mgr);
	g_autoptr(TestPrompt) prompt = g_object_new(test_prompt_get_type(), NULL);
	g_autoptr(TestView) view = new_view();
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *theme = NULL;
	g_autoptr(GError) error = NULL;
	JsonObject *state;

	gsurf_prompt_set_provider(G_OBJECT(prompt));
	g_assert_true(run("reader-theme-next", view, &error));
	g_assert_no_error(error);
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "catppuccin-latte");

	/* Same configured theme: the session choice stays; the rest resets. */
	reconfigure(module, "    theme: dark\n");
	g_clear_pointer(&theme, g_free);
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "catppuccin-latte");
	state = state_of(module, parser);
	g_assert_cmpint(json_object_get_int_member(state, "font_size"), ==, 20);

	/* A new configured theme wins over the session choice. */
	reconfigure(module, "    theme: sepia\n");
	g_clear_pointer(&theme, g_free);
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "sepia");

	/* No config at all: every default. */
	gsurf_module_configure(module, NULL);
	g_clear_pointer(&theme, g_free);
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "light");
	gsurf_prompt_set_provider(NULL);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

/* Registered with descriptions while active, gone when deactivated. */
static void
test_commands_registered(void)
{
	GsurfModuleManager *global = gsurf_module_manager_get_default();
	g_autoptr(GsurfModuleManager) mgr = mgr_with(NULL);
	GsurfModule *module = module_of(mgr);
	g_autoptr(GPtrArray) list = NULL;
	gboolean described = FALSE;
	guint i;

	g_assert_true(gsurf_module_manager_has_command(global, "reader-toggle"));
	g_assert_true(gsurf_module_manager_has_command(global, "reader-theme-next"));
	list = gsurf_module_manager_list_commands(global);
	for (i = 0; i < list->len; i++) {
		GsurfKeybindHelp *help = g_ptr_array_index(list, i);

		if (g_strcmp0(gsurf_keybind_help_get_key(help), "reader-toggle") == 0)
			described = gsurf_keybind_help_get_description(help) != NULL &&
				*gsurf_keybind_help_get_description(help) != '\0';
	}
	g_assert_true(described);

	gsurf_module_deactivate(module);
	g_assert_false(gsurf_module_manager_has_command(global, "reader-toggle"));
	g_assert_false(gsurf_module_manager_has_command(global, "reader-theme-next"));
}

/* reader-toggle: Readability + the engine in the isolated world; "on"
 * marks the view; a second toggle reloads; a committed load clears the
 * flag. */
static void
test_toggle(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with("    theme: catppuccin-mocha\n");
	GsurfModule *module = module_of(mgr);
	g_autoptr(TestPrompt) prompt = g_object_new(test_prompt_get_type(), NULL);
	g_autoptr(TestView) view = new_view();
	g_autoptr(GError) error = NULL;
	const gchar *script;

	gsurf_prompt_set_provider(G_OBJECT(prompt));

	/* 1. Into reader mode. */
	g_assert_true(run("reader-toggle", view, &error));
	g_assert_no_error(error);
	drain();
	g_assert_cmpuint(view->evaluated->len, ==, 1);
	script = g_ptr_array_index(view->evaluated, 0);
	g_assert_true(g_str_has_prefix(script, WORLD "|"));
	g_assert_nonnull(strstr(script, "function Readability(doc, options)"));
	g_assert_nonnull(strstr(script, "function isProbablyReaderable(doc"));
	g_assert_nonnull(strstr(script, "__gsurf_reader.enter({\"theme\":{\"name\":\"catppuccin-mocha\""));
	/* the reader page's marker token (#581) */
	g_assert_nonnull(strstr(script, "\"mark\":\""));
	g_assert_cmpuint(active_views(module), ==, 1);
	g_assert_cmpuint(view->reloads, ==, 0);
	g_assert_null(last_message(prompt));

	/* 2. Out again: a reload, no evaluation. */
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_assert_cmpuint(view->reloads, ==, 1);
	g_assert_cmpuint(view->evaluated->len, ==, 1);
	g_assert_cmpuint(active_views(module), ==, 0);

	/* 3. In again, then a new document commits: out without a reload. */
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_assert_cmpuint(active_views(module), ==, 1);
	gsurf_view_emit_load_changed(GSURF_VIEW(view), GSURF_LOAD_STARTED);
	g_assert_cmpuint(active_views(module), ==, 1);
	gsurf_view_emit_load_changed(GSURF_VIEW(view), GSURF_LOAD_COMMITTED);
	g_assert_cmpuint(active_views(module), ==, 0);
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_assert_cmpuint(view->reloads, ==, 1);
	g_assert_cmpuint(view->evaluated->len, ==, 3);

	/* 4. "already": the page is a reader page the module lost track of
	 *    (Back brought it out of the page cache). The toggle leaves it,
	 *    with one press. */
	gsurf_view_emit_load_changed(GSURF_VIEW(view), GSURF_LOAD_COMMITTED);
	set_answer(view, "{\"result\":\"already\"}");
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_assert_cmpuint(active_views(module), ==, 0);
	g_assert_cmpuint(view->reloads, ==, 2);

	/* 5. No view: an error, not a crash. */
	g_assert_false(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		NULL, NULL, "reader-toggle", &error));
	g_assert_nonnull(error);
	gsurf_prompt_set_provider(NULL);
}

/* "none": the message, and the view stays out of reader mode; an engine
 * error is logged and shown. */
static void
test_toggle_no_article(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(NULL);
	GsurfModule *module = module_of(mgr);
	g_autoptr(TestPrompt) prompt = g_object_new(test_prompt_get_type(), NULL);
	g_autoptr(TestView) view = new_view();
	g_autoptr(GError) error = NULL;

	gsurf_prompt_set_provider(G_OBJECT(prompt));
	set_answer(view, "{\"result\":\"none\"}");
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_assert_cmpstr(last_message(prompt), ==, "No article found");
	g_assert_cmpuint(active_views(module), ==, 0);

	set_answer(view, "{\"result\":\"error\",\"message\":\"boom\"}");
	g_test_expect_message(DOMAIN, G_LOG_LEVEL_WARNING, "reader-toggle: Reader mode failed: boom");
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_test_assert_expected_messages();
	g_assert_cmpstr(last_message(prompt), ==, "Reader mode failed: boom");
	g_assert_cmpuint(active_views(module), ==, 0);
	gsurf_prompt_set_provider(NULL);
}

/* reader-theme-next cycles built-ins then user themes, wraps, names the
 * theme, and re-applies it to views in reader mode only. */
static void
test_theme_next(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(
		"    theme: catppuccin-macchiato\n"
		"    themes:\n"
		"      paper: {background: '#fbfaf7'}\n");
	GsurfModule *module = module_of(mgr);
	g_autoptr(TestPrompt) prompt = g_object_new(test_prompt_get_type(), NULL);
	g_autoptr(TestView) reading = new_view();
	g_autoptr(TestView) other = new_view();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *theme = NULL;
	const gchar *script;

	gsurf_prompt_set_provider(G_OBJECT(prompt));
	g_assert_true(run("reader-toggle", reading, &error));
	drain();
	g_assert_cmpuint(active_views(module), ==, 1);

	/* 1. macchiato -> mocha, applied to the reading view only. */
	g_assert_true(run("reader-theme-next", reading, &error));
	drain();
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "catppuccin-mocha");
	g_assert_cmpstr(last_message(prompt), ==, "Reader theme: catppuccin-mocha");
	g_assert_cmpuint(reading->evaluated->len, ==, 2);
	script = g_ptr_array_index(reading->evaluated, 1);
	g_assert_true(g_str_has_prefix(script, WORLD "|"));
	g_assert_nonnull(strstr(script, "__gsurf_reader.apply({\"theme\":{\"name\":\"catppuccin-mocha\""));
	g_assert_null(strstr(script, "function Readability"));
	g_assert_cmpuint(other->evaluated->len, ==, 0);

	/* 2. mocha -> paper (the user theme) -> light (wraps). */
	g_assert_true(run("reader-theme-next", other, &error));
	g_clear_pointer(&theme, g_free);
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "paper");
	g_assert_true(run("reader-theme-next", other, &error));
	g_clear_pointer(&theme, g_free);
	theme = theme_of(module);
	g_assert_cmpstr(theme, ==, "light");
	g_assert_cmpstr(last_message(prompt), ==, "Reader theme: light");

	/* 3. Once the reading view leaves reader mode, nothing is pushed. */
	gsurf_view_emit_load_changed(GSURF_VIEW(reading), GSURF_LOAD_COMMITTED);
	g_assert_true(run("reader-theme-next", other, &error));
	drain();
	g_assert_cmpuint(reading->evaluated->len, ==, 4);
	gsurf_prompt_set_provider(NULL);
}

/* A view finalized while in reader mode is forgotten; the module can go
 * first while views live on. */
static void
test_lifetimes(void)
{
	g_autoptr(GsurfModuleManager) mgr = mgr_with(NULL);
	GsurfModule *module = module_of(mgr);
	TestView *view = new_view();
	TestView *survivor = new_view();
	gpointer weak = view;
	g_autoptr(GError) error = NULL;

	/* 1. The view goes first. */
	g_object_add_weak_pointer(G_OBJECT(view), &weak);
	g_assert_true(run("reader-toggle", view, &error));
	drain();
	g_assert_cmpuint(active_views(module), ==, 1);
	g_object_unref(view);
	g_assert_null(weak);
	g_assert_cmpuint(active_views(module), ==, 0);

	/* 2. The module goes first: the survivor must not call into it. */
	g_assert_true(run("reader-toggle", survivor, &error));
	drain();
	gsurf_module_deactivate(module);
	g_clear_object(&mgr);
	gsurf_view_emit_load_changed(GSURF_VIEW(survivor), GSURF_LOAD_COMMITTED);
	g_object_unref(survivor);
}

/* Switched off, the module stops watching the site settings store
 * (#545): its changed handler entered reader mode on a site switched on
 * even with the module off. On again, it watches again. */
static void
test_store_unwatched(void)
{
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-reader-XXXXXX", NULL);
	g_autofree gchar *path = g_build_filename(dir, "site-settings.yaml", NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	GsurfSiteSettings *saved = gsurf_site_settings_get_default();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	GsurfModule *module;

	if (saved != NULL)
		g_object_ref(saved);
	gsurf_site_settings_set_default(store);
	mgr = mgr_with(NULL);
	module = module_of(mgr);
	g_assert_cmpuint(g_signal_handler_find(store, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL,
		module), !=, 0);
	g_assert_true(gsurf_module_manager_set_module_active(mgr, module, FALSE));
	g_assert_cmpuint(g_signal_handler_find(store, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL,
		module), ==, 0);
	g_assert_true(gsurf_module_manager_set_module_active(mgr, module, TRUE));
	g_assert_cmpuint(g_signal_handler_find(store, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL,
		module), !=, 0);
	g_clear_object(&mgr);
	gsurf_site_settings_set_default(saved);
	g_clear_object(&saved);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);

	g_test_add_func("/gsurf/reader/defaults", test_defaults);
	g_test_add_func("/gsurf/reader/mocha-palette", test_mocha_palette);
	g_test_add_func("/gsurf/reader/user-themes", test_user_themes);
	g_test_add_func("/gsurf/reader/validation", test_validation);
	g_test_add_func("/gsurf/reader/css-file", test_css_file);
	g_test_add_func("/gsurf/reader/reconfigure", test_reconfigure);
	g_test_add_func("/gsurf/reader/commands-registered", test_commands_registered);
	g_test_add_func("/gsurf/reader/toggle", test_toggle);
	g_test_add_func("/gsurf/reader/toggle-no-article", test_toggle_no_article);
	g_test_add_func("/gsurf/reader/theme-next", test_theme_next);
	g_test_add_func("/gsurf/reader/lifetimes", test_lifetimes);
	g_test_add_func("/gsurf/reader/store-unwatched", test_store_unwatched);
	return g_test_run();
}
