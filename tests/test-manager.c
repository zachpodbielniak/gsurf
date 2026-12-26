/*
 * test-manager.c - Module manager mechanics and hook dispatch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Exercises the manager's loading, enabled gating, priority, input
 * passthrough, default verdicts, and every hook-dispatch path through
 * the real compiled module .so files (with a NULL view, which each hook
 * tolerates).
 */

#include <gsurf.h>
#include <glib.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <string.h>
#include <gdk/gdk.h>

static char *
module_so_path(const char *name)
{
	char *exe = g_file_read_link("/proc/self/exe", NULL);
	char *dir, *base, *path;

	g_assert_nonnull(exe);
	dir = g_path_get_dirname(exe);
	base = g_strconcat(name, ".so", NULL);
	path = g_build_filename(dir, "modules", base, NULL);
	g_free(exe); g_free(dir); g_free(base);
	return path;
}

/* Build a manager with one module loaded + activated from inline YAML.
 * Returns NULL if the module .so is not present (caller skips). */
static GsurfModuleManager *
mgr_with(const char *modname, const char *yaml)
{
	g_autofree char *so = module_so_path(modname);
	g_autoptr(GError) error = NULL;
	GsurfConfig *config;
	GsurfModuleManager *mgr;

	if (!g_file_test(so, G_FILE_TEST_EXISTS))
		return NULL;

	config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);

	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);

	g_object_unref(config);
	return mgr;
}

/* ---- in-test action-handler module ----
 *
 * Records the last action it saw and answers TRUE only for the action it
 * was built to handle. `claim_highest` sets the highest priority from
 * activate(), as the modal module does. */

#define TEST_TYPE_ACTION_MODULE (test_action_module_get_type())
G_DECLARE_FINAL_TYPE(TestActionModule, test_action_module, TEST, ACTION_MODULE, GsurfModule)

struct _TestActionModule
{
	GsurfModule parent_instance;
	const gchar *name;
	GsurfAction handles;
	gboolean    claim_highest;
	guint       calls;
};

static void test_action_module_iface_init(GsurfActionHandlerInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestActionModule, test_action_module, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_ACTION_HANDLER, test_action_module_iface_init))

static gboolean
test_action_module_handle(GsurfActionHandler *handler, GsurfView *view, GsurfAction action)
{
	TestActionModule *self = TEST_ACTION_MODULE(handler);

	self->calls++;
	return action == self->handles;
}

static void
test_action_module_iface_init(GsurfActionHandlerInterface *iface)
{
	iface->handle_action = test_action_module_handle;
}

static const gchar *
test_action_module_get_name(GsurfModule *module)
{
	return TEST_ACTION_MODULE(module)->name;
}

static gboolean
test_action_module_activate(GsurfModule *module)
{
	if (TEST_ACTION_MODULE(module)->claim_highest)
		gsurf_module_set_priority(module, GSURF_PRIORITY_HIGHEST);
	return TRUE;
}

static void
test_action_module_class_init(TestActionModuleClass *klass)
{
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	module_class->get_name = test_action_module_get_name;
	module_class->activate = test_action_module_activate;
}

static void
test_action_module_init(TestActionModule *self)
{
}

static TestActionModule *
new_action_module(const gchar *name, GsurfAction handles, gboolean claim_highest)
{
	TestActionModule *m = g_object_new(TEST_TYPE_ACTION_MODULE, NULL);

	m->name = name;
	m->handles = handles;
	m->claim_highest = claim_highest;
	gsurf_module_set_enabled(GSURF_MODULE(m), TRUE);
	return m;
}

/* ---- in-test navigation-hook module ----
 *
 * Answers the main-frame response hook with a fixed verdict and counts
 * the calls; `response_hook` FALSE leaves the vfunc unset so the
 * interface default (USE) is exercised. */

#define TEST_TYPE_NAV_MODULE (test_nav_module_get_type())
G_DECLARE_FINAL_TYPE(TestNavModule, test_nav_module, TEST, NAV_MODULE, GsurfModule)

struct _TestNavModule
{
	GsurfModule         parent_instance;
	GsurfPolicyDecision verdict;
	guint               calls;
	gchar              *last_uri;
};

static void test_nav_module_iface_init(GsurfNavigationHookInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestNavModule, test_nav_module, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_NAVIGATION_HOOK, test_nav_module_iface_init))

static GsurfPolicyDecision
test_nav_module_response(GsurfNavigationHook *hook, GsurfView *view, const gchar *uri)
{
	TestNavModule *self = TEST_NAV_MODULE(hook);

	(void)view;
	self->calls++;
	g_free(self->last_uri);
	self->last_uri = g_strdup(uri);
	return self->verdict;
}

static void
test_nav_module_iface_init(GsurfNavigationHookInterface *iface)
{
	iface->decide_main_response = test_nav_module_response;
}

static void
test_nav_module_finalize(GObject *object)
{
	g_free(TEST_NAV_MODULE(object)->last_uri);
	G_OBJECT_CLASS(test_nav_module_parent_class)->finalize(object);
}

static void
test_nav_module_class_init(TestNavModuleClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_nav_module_finalize;
}

static void
test_nav_module_init(TestNavModule *self)
{
	(void)self;
}

/* ---- manager mechanics ---- */

static void
test_defaults_no_modules(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_new();
	gchar *path;

	g_assert_cmpint(gsurf_module_manager_dispatch_before_navigate(mgr, NULL, "https://x"), ==, GSURF_POLICY_USE);
	g_assert_cmpint(gsurf_module_manager_dispatch_main_response(mgr, NULL, "https://x"), ==, GSURF_POLICY_USE);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, NULL, "geolocation", NULL), ==, GSURF_PERMISSION_PROMPT);
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "h", 0), ==, GSURF_TLS_PROMPT);
	path = gsurf_module_manager_dispatch_decide_destination(mgr, "u", "f");
	g_assert_null(path);
	g_assert_null(gsurf_module_manager_dispatch_rewrite_uri(mgr, "x"));
	/* These must not crash with no modules / no view. */
	gsurf_module_manager_dispatch_after_navigate(mgr, NULL, "https://x");
	gsurf_module_manager_dispatch_inject_scripts(mgr, NULL, NULL);
	/* No action handler: the host's key falls through to the page. */
	g_assert_false(gsurf_module_manager_dispatch_action(mgr, NULL, GSURF_ACTION_OPEN_PROMPT));

	g_object_unref(mgr);
}

/* The newer dispatch hooks (request-filter, status, context-menu, render
 * overlay) return pass-through defaults and never crash with no modules. */
static void
test_new_hook_defaults(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_new();
	g_autoptr(GsurfHitTest) hit = gsurf_hit_test_new();
	GPtrArray *items = g_ptr_array_new();
	gchar *redirect = NULL;

	g_assert_cmpint(gsurf_module_manager_dispatch_filter_request(mgr, NULL, "https://x", &redirect),
		==, GSURF_FILTER_ALLOW);
	g_assert_null(gsurf_module_manager_dispatch_status_text(mgr, NULL));
	gsurf_module_manager_dispatch_populate_menu(mgr, hit, items);
	g_assert_cmpuint(items->len, ==, 0);
	gsurf_module_manager_dispatch_render_overlay(mgr, NULL, NULL);

	g_ptr_array_unref(items);
	g_object_unref(mgr);
}

/* The main-frame response hook: first non-USE verdict in priority
 * order wins; inactive modules and modules without the vfunc say USE. */
static void
test_main_response_dispatch(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(TestNavModule) allow = g_object_new(TEST_TYPE_NAV_MODULE, NULL);
	g_autoptr(TestNavModule) veto = g_object_new(TEST_TYPE_NAV_MODULE, NULL);
	g_autoptr(TestNavModule) off = g_object_new(TEST_TYPE_NAV_MODULE, NULL);

	allow->verdict = GSURF_POLICY_USE;
	veto->verdict = GSURF_POLICY_IGNORE;
	off->verdict = GSURF_POLICY_IGNORE;
	gsurf_module_set_enabled(GSURF_MODULE(allow), TRUE);
	gsurf_module_set_enabled(GSURF_MODULE(veto), TRUE);
	gsurf_module_set_priority(GSURF_MODULE(allow), GSURF_PRIORITY_HIGH);
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(off));
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(veto));
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(allow));
	gsurf_module_manager_activate_all(mgr);

	g_assert_cmpint(gsurf_module_manager_dispatch_main_response(mgr, NULL, "https://a/"),
		==, GSURF_POLICY_IGNORE);
	g_assert_cmpuint(allow->calls, ==, 1);
	g_assert_cmpuint(veto->calls, ==, 1);
	g_assert_cmpuint(off->calls, ==, 0);
	g_assert_cmpstr(veto->last_uri, ==, "https://a/");

	/* before_navigate is a separate hook: unset here, so USE. */
	g_assert_cmpint(gsurf_module_manager_dispatch_before_navigate(mgr, NULL, "https://a/"),
		==, GSURF_POLICY_USE);
	g_assert_cmpuint(veto->calls, ==, 1);

	gsurf_module_manager_deactivate_all(mgr);
}

/* Actions go to the first handler (by priority) that performs them;
 * handlers that decline pass it on, inactive modules never see it. */
static void
test_action_dispatch(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(TestActionModule) find = new_action_module("t-find", GSURF_ACTION_FIND, FALSE);
	g_autoptr(TestActionModule) prompt = new_action_module("t-prompt", GSURF_ACTION_OPEN_PROMPT, FALSE);
	g_autoptr(TestActionModule) off = new_action_module("t-off", GSURF_ACTION_OPEN_PROMPT, FALSE);

	gsurf_module_set_priority(GSURF_MODULE(find), GSURF_PRIORITY_HIGH);
	gsurf_module_set_enabled(GSURF_MODULE(off), FALSE);
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(off));
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(prompt));
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(find));
	gsurf_module_manager_activate_all(mgr);

	g_assert_true(gsurf_module_manager_dispatch_action(mgr, NULL, GSURF_ACTION_OPEN_PROMPT));
	g_assert_cmpuint(find->calls, ==, 1);    /* asked first, declined */
	g_assert_cmpuint(prompt->calls, ==, 1);  /* performed it */
	g_assert_cmpuint(off->calls, ==, 0);     /* disabled: never active */

	g_assert_true(gsurf_module_manager_dispatch_action(mgr, NULL, GSURF_ACTION_FIND));
	g_assert_cmpuint(prompt->calls, ==, 1);  /* find consumed it first */

	g_assert_false(gsurf_module_manager_dispatch_action(mgr, NULL, GSURF_ACTION_TAB_NEW));
}

/* ---- execute_action (0.4.4) ---- */

typedef struct { GsurfWindow parent; } ExecWindow;
typedef struct { GsurfWindowClass parent; } ExecWindowClass;

GType exec_window_get_type(void);
G_DEFINE_TYPE(ExecWindow, exec_window, GSURF_TYPE_WINDOW)

static void exec_window_class_init(ExecWindowClass *klass) { (void)klass; }
static void exec_window_init(ExecWindow *self) { (void)self; }

typedef struct {
	guint        calls;
	GsurfWindow *window;
	GsurfAction  action;
	gboolean     answer;
	guint        destroyed;
} ExecLog;

static gboolean
exec_record(GsurfWindow *window, GsurfView *view, GsurfAction action, gpointer user_data)
{
	ExecLog *log = user_data;

	(void)view;
	log->calls++;
	log->window = window;
	log->action = action;
	return log->answer;
}

static void
exec_destroy(gpointer user_data)
{
	((ExecLog *)user_data)->destroyed++;
}

/* gsurf_module_manager_execute_action(): bad actions, modules alone, the
 * host's executor (its destroy notify on replace and dispose), kiosk
 * refusals before anything runs. */
static void
test_execute_action(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(TestActionModule) find = new_action_module("t-find", GSURF_ACTION_FIND, FALSE);
	g_autoptr(GsurfWindow) window = g_object_new(exec_window_get_type(), NULL);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	ExecLog log = { 0 };

	gsurf_module_manager_add_module(mgr, GSURF_MODULE(find));
	gsurf_module_manager_activate_all(mgr);

	/* 1. Not an action. */
	g_assert_false(gsurf_module_manager_execute_action(mgr, NULL, NULL, GSURF_ACTION_NONE,
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_module_manager_execute_action(mgr, NULL, NULL, GSURF_ACTION_LAST,
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* 2. No executor: the modules only. */
	g_assert_true(gsurf_module_manager_execute_action(mgr, NULL, NULL, GSURF_ACTION_FIND,
		&error));
	g_assert_no_error(error);
	g_assert_cmpuint(find->calls, ==, 1);
	g_assert_false(gsurf_module_manager_execute_action(mgr, NULL, NULL, GSURF_ACTION_ZOOM_IN,
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_assert_nonnull(strstr(error->message, "zoom-in"));
	g_clear_error(&error);

	/* 3. The executor gets the window and the action; FALSE is an error.
	 *    Without a window (no application, none given) it is skipped. */
	gsurf_module_manager_set_action_executor(mgr, exec_record, &log, exec_destroy);
	log.answer = TRUE;
	g_assert_true(gsurf_module_manager_execute_action(mgr, window, NULL, GSURF_ACTION_ZOOM_IN,
		&error));
	g_assert_no_error(error);
	g_assert_cmpuint(log.calls, ==, 1);
	g_assert_true(log.window == window);
	g_assert_cmpint(log.action, ==, GSURF_ACTION_ZOOM_IN);
	log.answer = FALSE;
	g_assert_false(gsurf_module_manager_execute_action(mgr, window, NULL, GSURF_ACTION_RELOAD,
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);
	g_assert_true(gsurf_module_manager_execute_action(mgr, NULL, NULL, GSURF_ACTION_FIND, NULL));
	g_assert_cmpuint(log.calls, ==, 2);

	/* 4. Kiosk refuses forbidden actions before the executor runs. */
	config->kiosk = TRUE;
	gsurf_config_set_default(config);
	log.answer = TRUE;
	g_assert_false(gsurf_module_manager_execute_action(mgr, window, NULL,
		GSURF_ACTION_OPEN_PROMPT, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
	g_assert_nonnull(strstr(error->message, "open-prompt"));
	g_clear_error(&error);
	g_assert_cmpuint(log.calls, ==, 2);
	g_assert_true(gsurf_module_manager_execute_action(mgr, window, NULL, GSURF_ACTION_ZOOM_IN,
		&error));
	g_assert_cmpuint(log.calls, ==, 3);
	gsurf_config_set_default(NULL);

	/* 5. Replacing the executor frees the old data; so does dispose. */
	gsurf_module_manager_set_action_executor(mgr, exec_record, &log, exec_destroy);
	g_assert_cmpuint(log.destroyed, ==, 1);
	gsurf_module_manager_set_action_executor(mgr, NULL, NULL, NULL);
	g_assert_cmpuint(log.destroyed, ==, 2);
	gsurf_module_manager_set_action_executor(mgr, exec_record, &log, exec_destroy);
	g_clear_object(&mgr);
	g_assert_cmpuint(log.destroyed, ==, 3);
}

/* A priority claimed inside activate() takes effect for dispatch: the
 * manager sorts again after activating (modal relies on this). */
static void
test_priority_set_in_activate(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(TestActionModule) early = new_action_module("t-early", GSURF_ACTION_FIND, FALSE);
	g_autoptr(TestActionModule) late = new_action_module("t-late", GSURF_ACTION_FIND, TRUE);

	gsurf_module_set_priority(GSURF_MODULE(early), GSURF_PRIORITY_HIGH);
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(early));
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(late));
	gsurf_module_manager_activate_all(mgr);

	g_assert_true(gsurf_module_manager_dispatch_action(mgr, NULL, GSURF_ACTION_FIND));
	g_assert_cmpuint(late->calls, ==, 1);
	g_assert_cmpuint(early->calls, ==, 0);
}

static void
test_passthrough_flag(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_new();
	g_assert_false(gsurf_module_manager_get_input_passthrough(mgr));
	gsurf_module_manager_set_input_passthrough(mgr, TRUE);
	g_assert_true(gsurf_module_manager_get_input_passthrough(mgr));
	gsurf_module_manager_set_input_passthrough(mgr, FALSE);
	g_assert_false(gsurf_module_manager_get_input_passthrough(mgr));
	g_object_unref(mgr);
}

static void
count_mode(GsurfModuleManager *mgr, GsurfModePolicy mode, gpointer user_data)
{
	GString *log = user_data;

	(void)mgr;
	g_string_append_printf(log, "%s,", gsurf_mode_policy_get_label(mode));
}

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	(void)object;
	(void)pspec;
	(*(guint *)user_data)++;
}

/* The published input mode: NORMAL at first; a change notifies
 * GsurfModuleManager:mode and emits mode-changed once; the same mode
 * again is silent; the property sets it too; it is independent of the
 * passthrough flag. */
static void
test_mode(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(GString) log = g_string_new(NULL);
	GsurfModePolicy read = GSURF_MODE_FIND;
	guint notifies = 0;

	g_assert_cmpint(gsurf_module_manager_get_mode(mgr), ==, GSURF_MODE_NORMAL);
	g_signal_connect(mgr, "mode-changed", G_CALLBACK(count_mode), log);
	g_signal_connect(mgr, "notify::mode", G_CALLBACK(count_notify), &notifies);

	gsurf_module_manager_set_mode(mgr, GSURF_MODE_INSERT);
	gsurf_module_manager_set_mode(mgr, GSURF_MODE_INSERT);
	gsurf_module_manager_set_mode(mgr, GSURF_MODE_FOLLOW);
	g_object_set(mgr, "mode", GSURF_MODE_NORMAL, NULL);
	g_assert_cmpstr(log->str, ==, "INSERT,FOLLOW,NORMAL,");
	g_assert_cmpuint(notifies, ==, 3);
	g_object_get(mgr, "mode", &read, NULL);
	g_assert_cmpint(read, ==, GSURF_MODE_NORMAL);
	g_assert_false(gsurf_module_manager_get_input_passthrough(mgr));

	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_CRITICAL, "*GSURF_IS_MODULE_MANAGER*");
	g_assert_cmpint(gsurf_module_manager_get_mode(NULL), ==, GSURF_MODE_NORMAL);
	g_test_assert_expected_messages();
}

static void
test_load_bad_path(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_new();
	g_autoptr(GError) error = NULL;

	g_assert_null(gsurf_module_manager_load_module(mgr, "/nonexistent/x.so", &error));
	g_assert_nonnull(error);
	g_object_unref(mgr);
}

/* Programmatic search-path management (the embedding API). */
static void
test_search_paths(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_new();
	GPtrArray *paths;
	const gchar *set[] = { "/one", "/two", "/three", NULL };

	paths = gsurf_module_manager_get_search_paths(mgr);
	g_assert_nonnull(paths);
	g_assert_cmpuint(paths->len, ==, 0);

	/* Append + dedup + NULL/empty are ignored. */
	gsurf_module_manager_add_search_path(mgr, "/a");
	gsurf_module_manager_add_search_path(mgr, "/a");   /* duplicate */
	gsurf_module_manager_add_search_path(mgr, NULL);
	gsurf_module_manager_add_search_path(mgr, "");
	gsurf_module_manager_add_search_path(mgr, "/b");
	g_assert_cmpuint(paths->len, ==, 2);
	g_assert_cmpstr(g_ptr_array_index(paths, 0), ==, "/a");
	g_assert_cmpstr(g_ptr_array_index(paths, 1), ==, "/b");

	/* set replaces wholesale and preserves order. */
	gsurf_module_manager_set_search_paths(mgr, set);
	g_assert_cmpuint(paths->len, ==, 3);
	g_assert_cmpstr(g_ptr_array_index(paths, 2), ==, "/three");

	/* clear + set(NULL) both empty it. */
	gsurf_module_manager_clear_search_paths(mgr);
	g_assert_cmpuint(paths->len, ==, 0);
	gsurf_module_manager_set_search_paths(mgr, set);
	gsurf_module_manager_set_search_paths(mgr, NULL);
	g_assert_cmpuint(paths->len, ==, 0);

	g_assert_nonnull(gsurf_module_manager_get_system_module_dir());

	/* load_modules with no search paths loads nothing and does not crash. */
	g_assert_cmpuint(gsurf_module_manager_load_modules(mgr), ==, 0);

	g_object_unref(mgr);
}

/* load_modules pulls .so files from a configured search path. */
static void
test_load_modules_from_path(void)
{
	g_autofree char *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree char *dir = g_path_get_dirname(exe);
	g_autofree char *moddir = g_build_filename(dir, "modules", NULL);
	GsurfModuleManager *mgr;
	guint n;

	if (!g_file_test(moddir, G_FILE_TEST_IS_DIR)) {
		g_test_skip("modules dir not built");
		return;
	}

	mgr = gsurf_module_manager_new();
	gsurf_module_manager_add_search_path(mgr, moddir);
	n = gsurf_module_manager_load_modules(mgr);
	g_assert_cmpuint(n, >, 0);
	/* A known module resolved by name. */
	g_assert_nonnull(gsurf_module_manager_get_module(mgr, "search_engines"));

	g_object_unref(mgr);
}

static void
test_priority_api(void)
{
	GsurfModuleManager *mgr = mgr_with("search_engines",
		"modules:\n  search_engines:\n    enabled: true\n");
	GsurfModule *m;

	if (mgr == NULL) { g_test_skip("search_engines.so not built"); return; }
	m = gsurf_module_manager_get_module(mgr, "search_engines");
	g_assert_nonnull(m);
	g_assert_cmpint(gsurf_module_get_priority(m), ==, GSURF_PRIORITY_DEFAULT);
	gsurf_module_set_priority(m, 10);
	g_assert_cmpint(gsurf_module_get_priority(m), ==, 10);
	g_assert_true(gsurf_module_get_enabled(m));
	g_assert_true(gsurf_module_is_active(m));
	g_object_unref(mgr);
}

static void
test_enabled_gating(void)
{
	GsurfModuleManager *mgr = mgr_with("search_engines",
		"modules:\n  search_engines:\n    enabled: false\n"
		"    engines:\n      g: { prefix: \"g \", url: \"https://g/?q=%s\" }\n");
	GsurfModule *m;
	gchar *out;

	if (mgr == NULL) { g_test_skip("search_engines.so not built"); return; }
	m = gsurf_module_manager_get_module(mgr, "search_engines");
	g_assert_nonnull(m);
	g_assert_false(gsurf_module_get_enabled(m));
	g_assert_false(gsurf_module_is_active(m));
	/* Inactive module must not participate in dispatch. */
	out = gsurf_module_manager_dispatch_rewrite_uri(mgr, "g hi");
	g_assert_null(out);
	g_object_unref(mgr);
}

/* Priorities are public gint values: comparisons must not overflow at
 * either endpoint, both when registering and when activating modules. */
static void
test_priority_extremes(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = module_so_path("uri_params");
	GsurfModule *first, *second;
	GPtrArray *modules;

	mgr = mgr_with("useragent", "modules:\n  useragent:\n    enabled: true\n");
	if (mgr == NULL || !g_file_test(path, G_FILE_TEST_EXISTS)) {
		g_test_skip("useragent.so and uri_params.so must be built");
		return;
	}
	first = gsurf_module_manager_get_module(mgr, "useragent");
	gsurf_module_set_priority(first, G_MININT);
	second = gsurf_module_manager_load_module(mgr, path, &error);
	g_assert_no_error(error);
	g_assert_nonnull(second);
	modules = gsurf_module_manager_get_modules(mgr);
	g_assert_true(g_ptr_array_index(modules, 0) == first);

	gsurf_module_set_priority(second, G_MAXINT);
	gsurf_module_manager_activate_all(mgr);
	/* the sort replaced the list */
	modules = gsurf_module_manager_get_modules(mgr);
	g_assert_true(g_ptr_array_index(modules, 0) == first);
	g_assert_true(g_ptr_array_index(modules, 1) == second);

	/* Also exercise the opposite comparator argument order. */
	gsurf_module_set_priority(first, G_MAXINT);
	gsurf_module_set_priority(second, G_MININT);
	gsurf_module_manager_activate_all(mgr);
	/* the sort replaced the list */
	modules = gsurf_module_manager_get_modules(mgr);
	g_assert_true(g_ptr_array_index(modules, 0) == second);
}

/* Supply a new configuration object just as an embedding host does. */
static void
reconfigure_module(GsurfModuleManager *mgr, const gchar *name, const gchar *yaml)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(gsurf_module_manager_get_module(mgr, name), config);
}

/* Removing a site from the replacement rules must restore baseline settings. */
static void
test_uri_params_reconfigure(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfSettings) settings = NULL;

	mgr = mgr_with("uri_params",
		"modules:\n  uri_params:\n    enabled: true\n"
		"    rules:\n      - regex: old\n        settings: {javascript: false}\n");
	if (mgr == NULL) {
		g_test_skip("uri_params.so not built");
		return;
	}
	reconfigure_module(mgr, "uri_params",
		"modules:\n  uri_params:\n"
		"    rules:\n      - regex: new\n        settings: {images: false}\n");
	settings = gsurf_settings_new();
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://old.test");
	g_assert_true(settings->javascript);
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://new.test");
	g_assert_false(settings->images);

	reconfigure_module(mgr, "uri_params", "modules:\n  uri_params:\n    rules: []\n");
	settings->images = TRUE;
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://new.test");
	g_assert_true(settings->images);
}

/* Replaced rules must win immediately, and empty collections remove both
 * cached rules and named presets instead of retaining earlier values.
 * Every configure() takes the whole config->modules.useragent, so each
 * new config repeats the default it keeps. */
static void
test_useragent_reconfigure(void)
{
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfSettings) settings = NULL;

	mgr = mgr_with("useragent",
		"modules:\n  useragent:\n    enabled: true\n    default: Baseline\n"
		"    presets: {desktop: OldAgent}\n"
		"    rules:\n      - {regex: example, ua: desktop}\n");
	if (mgr == NULL) {
		g_test_skip("useragent.so not built");
		return;
	}
	settings = gsurf_settings_new();
	reconfigure_module(mgr, "useragent",
		"modules:\n  useragent:\n    default: Baseline\n    presets: {desktop: NewAgent}\n"
		"    rules:\n      - {regex: example, ua: desktop}\n");
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://example.test");
	g_assert_cmpstr(settings->user_agent, ==, "NewAgent");

	reconfigure_module(mgr, "useragent",
		"modules:\n  useragent:\n    default: Baseline\n    presets: {}\n"
		"    rules:\n      - {regex: example, ua: desktop}\n");
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://example.test");
	/* Unknown preset names are documented literal user-agent strings. */
	g_assert_cmpstr(settings->user_agent, ==, "desktop");

	reconfigure_module(mgr, "useragent",
		"modules:\n  useragent:\n    default: Baseline\n    rules: []\n");
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://example.test");
	g_assert_cmpstr(settings->user_agent, ==, "Baseline");
}

/* ---- hook dispatch through real modules ---- */

static void
test_uri_params(void)
{
	GsurfModuleManager *mgr = mgr_with("uri_params",
		"modules:\n  uri_params:\n    enabled: true\n"
		"    rules:\n      - regex: \"example\"\n        settings:\n          javascript: false\n");
	g_autoptr(GsurfSettings) match = NULL;
	g_autoptr(GsurfSettings) nomatch = NULL;

	if (mgr == NULL) { g_test_skip("uri_params.so not built"); return; }
	match = gsurf_settings_new();
	nomatch = gsurf_settings_new();
	g_assert_true(match->javascript);

	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, match, "https://example.com/");
	g_assert_false(match->javascript);                 /* rule matched -> overridden */

	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, nomatch, "https://other.org/");
	g_assert_true(nomatch->javascript);                /* no match -> unchanged */
	g_object_unref(mgr);
}

static void
test_useragent(void)
{
	GsurfModuleManager *mgr = mgr_with("useragent",
		"modules:\n  useragent:\n    enabled: true\n    default: \"DefaultUA\"\n"
		"    presets:\n      firefox: \"FF/1\"\n"
		"    rules:\n      - regex: \"google\"\n        ua: firefox\n");
	g_autoptr(GsurfSettings) a = NULL;
	g_autoptr(GsurfSettings) b = NULL;

	if (mgr == NULL) { g_test_skip("useragent.so not built"); return; }
	a = gsurf_settings_new();
	b = gsurf_settings_new();

	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, a, "https://google.com/");
	g_assert_cmpstr(a->user_agent, ==, "FF/1");        /* preset resolved */

	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, b, "https://elsewhere.net/");
	g_assert_cmpstr(b->user_agent, ==, "DefaultUA");   /* default fallback */
	g_object_unref(mgr);
}

static void
test_downloads(void)
{
	g_autofree char *dir = g_build_filename(g_get_tmp_dir(), "gsurf-dltest", NULL);
	g_autofree char *yaml = g_strdup_printf(
		"modules:\n  downloads:\n    enabled: true\n    dir: \"%s\"\n", dir);
	GsurfModuleManager *mgr = mgr_with("downloads", yaml);
	g_autofree char *expected = NULL;
	gchar *dest;

	if (mgr == NULL) { g_test_skip("downloads.so not built"); return; }
	dest = gsurf_module_manager_dispatch_decide_destination(mgr, "https://x/file.bin", "file.bin");
	expected = g_build_filename(dir, "file.bin", NULL);
	g_assert_cmpstr(dest, ==, expected);
	g_free(dest);
	g_rmdir(dir);
	g_object_unref(mgr);
}

static void
test_cert_manager(void)
{
	GsurfModuleManager *mgr = mgr_with("cert_manager",
		"modules:\n  cert_manager:\n    enabled: true\n"
		"    pins:\n      \"self.example\": \"sha256//AAAA\"\n");

	if (mgr == NULL) { g_test_skip("cert_manager.so not built"); return; }
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "self.example", 0), ==, GSURF_TLS_PROCEED);
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "other.example", 0), ==, GSURF_TLS_PROMPT);
	g_object_unref(mgr);
}

static void
test_geolocation(void)
{
	GsurfModuleManager *mgr = mgr_with("geolocation",
		"modules:\n  geolocation:\n    enabled: true\n    default: deny\n");

	if (mgr == NULL) { g_test_skip("geolocation.so not built"); return; }
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, NULL, "geolocation", NULL), ==, GSURF_PERMISSION_DENY);
	/* It only governs geolocation; other types fall through to PROMPT. */
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, NULL, "notification", NULL), ==, GSURF_PERMISSION_PROMPT);
	g_object_unref(mgr);
}

static void
test_notifications(void)
{
	GsurfModuleManager *mgr = mgr_with("notifications",
		"modules:\n  notifications:\n    enabled: true\n    allow_web_notifications: deny\n");

	if (mgr == NULL) { g_test_skip("notifications.so not built"); return; }
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, NULL, "notification", NULL), ==, GSURF_PERMISSION_DENY);
	g_object_unref(mgr);
}

/* ---- typed options set from C (config->modules.<name>) ----
 *
 * A headless view that remembers the proxy and cookie policy the
 * modules give it, so their keys can be checked without WebKit. */

typedef struct {
	GsurfView  parent;
	gchar     *proxy;
	gint       cookie_policy;
} RecView;
typedef struct { GsurfViewClass parent; } RecViewClass;

GType rec_view_get_type(void);
G_DEFINE_TYPE(RecView, rec_view, GSURF_TYPE_VIEW)

static void
rec_view_set_proxy(GsurfView *view, const gchar *uri)
{
	RecView *self = (RecView *)view;

	g_free(self->proxy);
	self->proxy = g_strdup(uri);
}

static void
rec_view_set_cookie_accept_policy(GsurfView *view, gint policy)
{
	((RecView *)view)->cookie_policy = policy;
}

static void
rec_view_finalize(GObject *object)
{
	g_free(((RecView *)object)->proxy);
	G_OBJECT_CLASS(rec_view_parent_class)->finalize(object);
}

static void
rec_view_class_init(RecViewClass *klass)
{
	GsurfViewClass *view_class = GSURF_VIEW_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = rec_view_finalize;
	view_class->set_proxy = rec_view_set_proxy;
	view_class->set_cookie_accept_policy = rec_view_set_cookie_accept_policy;
}

static void rec_view_init(RecView *self) { self->cookie_policy = -1; }

/* A manager with module @name loaded from a config built in C. */
static GsurfModuleManager *
mgr_with_config(const char *name, GsurfConfig *config)
{
	g_autofree char *so = module_so_path(name);
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr;

	if (!g_file_test(so, G_FILE_TEST_EXISTS))
		return NULL;
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	return mgr;
}

/* Ctrl+<keyval> through the manager. */
static gboolean
press_ctrl(GsurfModuleManager *mgr, GsurfView *view, guint keyval)
{
	return gsurf_module_manager_dispatch_key_event(mgr, view, keyval, 0,
		GSURF_MOD_CTRL, GSURF_MODE_NORMAL);
}

static void
test_cert_manager_c_config(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfModuleManager *mgr;
	GsurfModule *module;

	config->modules.cert_manager.enabled = TRUE;
	g_hash_table_replace(config->modules.cert_manager.pins,
		g_strdup("self.example"), g_strdup(""));
	mgr = mgr_with_config("cert_manager", config);
	if (mgr == NULL) { g_test_skip("cert_manager.so not built"); return; }
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "self.example", 0), ==, GSURF_TLS_PROCEED);
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "other.example", 0), ==, GSURF_TLS_PROMPT);

	/* A reconfigure replaces the exceptions (a dropped pin is gone). */
	module = gsurf_module_manager_get_module(mgr, "cert_manager");
	g_hash_table_remove_all(config->modules.cert_manager.pins);
	g_hash_table_replace(config->modules.cert_manager.pins,
		g_strdup("other.example"), NULL);
	gsurf_module_configure(module, config);
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "self.example", 0), ==, GSURF_TLS_PROMPT);
	g_assert_cmpint(gsurf_module_manager_dispatch_verify_cert(mgr, "other.example", 0), ==, GSURF_TLS_PROCEED);
	g_object_unref(mgr);
}

/* A window for the "every view" checks: inserting views needs nothing. */
typedef struct { GsurfWindow parent; } AllWindow;
typedef struct { GsurfWindowClass parent; } AllWindowClass;

GType all_window_get_type(void);
G_DEFINE_TYPE(AllWindow, all_window, GSURF_TYPE_WINDOW)

static void all_noop(GsurfWindow *w, GsurfView *v) { (void)w; (void)v; }
static void all_content(GsurfWindow *w, gpointer widget) { (void)w; (void)widget; }

static void
all_window_class_init(AllWindowClass *klass)
{
	GsurfWindowClass *wc = GSURF_WINDOW_CLASS(klass);

	wc->insert_view = all_noop;
	wc->remove_view = all_noop;
	wc->set_active_view = all_noop;
	wc->set_content = all_content;
}

static void all_window_init(AllWindow *self) { (void)self; }

/* An application on the default manager with one window holding
 * @a and @b (the modules walk the default manager's windows). */
static GsurfApplication *
app_with_views(GsurfConfig *config, GsurfView *a, GsurfView *b)
{
	GsurfApplication *app = gsurf_application_new(config);
	g_autoptr(GsurfWindow) window = g_object_new(all_window_get_type(), NULL);

	gsurf_window_add_view(window, a);
	gsurf_window_add_view(window, b);
	gsurf_application_add_window(app, window);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), app);
	return app;
}

static void
app_done(GsurfApplication *app)
{
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	g_object_unref(app);
}

static void
test_cookie_policy_c_config(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfView) view = g_object_new(rec_view_get_type(), NULL);
	RecView *rec = (RecView *)view;
	GsurfModuleManager *mgr;
	GsurfModule *module;

	config->modules.cookie_policy.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.policy, "never");
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.key_toggle, "Ctrl+k");
	mgr = mgr_with_config("cookie_policy", config);
	if (mgr == NULL) { g_test_skip("cookie_policy.so not built"); return; }

	/* never (1) -> no-third-party (2) -> always (0). */
	g_assert_false(press_ctrl(mgr, view, GDK_KEY_j));
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_k));
	g_assert_cmpint(rec->cookie_policy, ==, 2);
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_k));
	g_assert_cmpint(rec->cookie_policy, ==, 0);

	/* An unknown policy from C is reported and the default used; an
	 * empty key unbinds. */
	module = gsurf_module_manager_get_module(mgr, "cookie_policy");
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.policy, "sometimes");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*unknown policy 'sometimes'*");
	gsurf_module_configure(module, config);
	g_test_assert_expected_messages();
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_k));
	g_assert_cmpint(rec->cookie_policy, ==, 0);   /* 2 -> 0 */
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.policy, "always");
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.key_toggle, "");
	gsurf_module_configure(module, config);
	g_assert_false(press_ctrl(mgr, view, GDK_KEY_k));
	g_object_unref(mgr);
}

static void
test_proxy_switch_c_config(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfView) view = g_object_new(rec_view_get_type(), NULL);
	RecView *rec = (RecView *)view;
	GsurfModuleManager *mgr;
	GsurfModule *module;

	config->modules.proxy_switch.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.proxy_switch.key_cycle, "Ctrl+y");
	g_ptr_array_add(config->modules.proxy_switch.presets,
		gsurf_proxy_switch_config_preset_new("direct", ""));
	g_ptr_array_add(config->modules.proxy_switch.presets,
		gsurf_proxy_switch_config_preset_new("tor", "socks5://127.0.0.1:9050"));
	g_ptr_array_add(config->modules.proxy_switch.presets,
		gsurf_proxy_switch_config_preset_new("corp", "http://proxy.corp:3128"));
	mgr = mgr_with_config("proxy_switch", config);
	if (mgr == NULL) { g_test_skip("proxy_switch.so not built"); return; }

	/* The key moves to the next preset, in list order, and wraps. */
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_y));
	g_assert_cmpstr(rec->proxy, ==, "socks5://127.0.0.1:9050");
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_y));
	g_assert_cmpstr(rec->proxy, ==, "http://proxy.corp:3128");
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_y));
	g_assert_cmpstr(rec->proxy, ==, "");

	/* A reconfigure replaces the presets (it used to append them). */
	module = gsurf_module_manager_get_module(mgr, "proxy_switch");
	g_ptr_array_remove_index(config->modules.proxy_switch.presets, 2);
	gsurf_module_configure(module, config);
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_y));
	g_assert_cmpstr(rec->proxy, ==, "socks5://127.0.0.1:9050");
	g_assert_true(press_ctrl(mgr, view, GDK_KEY_y));
	g_assert_cmpstr(rec->proxy, ==, "");
	g_object_unref(mgr);
}

/* The cookie policy and the proxy preset are the browser's, not one
 * tab's (#533): a switch reaches every open view (other windows, other
 * containers' sessions) and every view opened later. */
static void
test_switches_reach_every_view(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfView) a = g_object_new(rec_view_get_type(), NULL);
	g_autoptr(GsurfView) b = g_object_new(rec_view_get_type(), NULL);
	g_autoptr(GsurfView) later = g_object_new(rec_view_get_type(), NULL);
	GsurfApplication *app;
	GsurfModuleManager *mgr;

	config->modules.cookie_policy.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.policy, "never");
	GSURF_CONFIG_SET_STRING(config->modules.cookie_policy.key_toggle, "Ctrl+k");
	config->modules.proxy_switch.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.proxy_switch.key_cycle, "Ctrl+y");
	g_ptr_array_add(config->modules.proxy_switch.presets,
		gsurf_proxy_switch_config_preset_new("direct", ""));
	g_ptr_array_add(config->modules.proxy_switch.presets,
		gsurf_proxy_switch_config_preset_new("tor", "socks5://127.0.0.1:9050"));
	app = app_with_views(config, a, b);
	mgr = mgr_with_config("cookie_policy", config);
	if (mgr == NULL) {
		app_done(app);
		g_test_skip("cookie_policy.so not built");
		return;
	}
	{
		g_autofree char *so = module_so_path("proxy_switch");
		g_autoptr(GError) error = NULL;

		if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
			g_object_unref(mgr);
			app_done(app);
			g_test_skip("proxy_switch.so not built");
			return;
		}
		g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
		g_assert_no_error(error);
		gsurf_module_manager_activate_all(mgr);
	}

	/* the key on a: b (same window, could be another container) too */
	g_assert_true(press_ctrl(mgr, a, GDK_KEY_k));
	g_assert_cmpint(((RecView *)a)->cookie_policy, ==, 2);
	g_assert_cmpint(((RecView *)b)->cookie_policy, ==, 2);
	g_assert_true(press_ctrl(mgr, a, GDK_KEY_y));
	g_assert_cmpstr(((RecView *)a)->proxy, ==, "socks5://127.0.0.1:9050");
	g_assert_cmpstr(((RecView *)b)->proxy, ==, "socks5://127.0.0.1:9050");
	/* a view opened later gets both at its first navigation */
	g_assert_cmpint(((RecView *)later)->cookie_policy, ==, -1);
	gsurf_module_manager_dispatch_inject_scripts(mgr, later, NULL);
	g_assert_cmpint(((RecView *)later)->cookie_policy, ==, 2);
	g_assert_cmpstr(((RecView *)later)->proxy, ==, "socks5://127.0.0.1:9050");

	g_object_unref(mgr);
	app_done(app);
}

/* `presets` round-trips YAML -> list (in order) -> JSON object. */
static void
test_proxy_switch_presets_json(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;
	GsurfProxySwitchConfigPreset *preset;
	GsurfProxySwitchConfig *copy;

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  proxy_switch:\n    presets:\n"
		"      tor: socks5://127.0.0.1:9050\n"
		"      none: ''\n"
		"      alpha: http://a:1\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(config->modules.proxy_switch.presets->len, ==, 3);
	preset = g_ptr_array_index(config->modules.proxy_switch.presets, 1);
	g_assert_cmpstr(preset->name, ==, "none");
	g_assert_cmpstr(preset->uri, ==, "");
	preset = g_ptr_array_index(config->modules.proxy_switch.presets, 2);
	g_assert_cmpstr(preset->name, ==, "alpha");
	json = gsurf_config_dup_module_json(config, "proxy_switch");
	g_assert_cmpstr(json, ==, "{\"enabled\":false,\"key_cycle\":\"Ctrl+Shift+p\","
		"\"presets\":{\"tor\":\"socks5://127.0.0.1:9050\",\"none\":\"\","
		"\"alpha\":\"http://a:1\"}}");

	copy = gsurf_config_dup_module_config(config, "proxy_switch", NULL);
	g_assert_cmpuint(copy->presets->len, ==, 3);
	g_assert_true(g_ptr_array_index(copy->presets, 0) !=
		g_ptr_array_index(config->modules.proxy_switch.presets, 0));
	g_assert_cmpstr(((GsurfProxySwitchConfigPreset *)g_ptr_array_index(copy->presets, 0))->uri,
		==, "socks5://127.0.0.1:9050");
	gsurf_config_free_module_config("proxy_switch", copy);

	/* Not a mapping: reported, the list kept. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.proxy_switch.presets: expected a mapping*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  proxy_switch:\n    presets: [a, b]\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpuint(config->modules.proxy_switch.presets->len, ==, 3);
}

/* ---- a hook that switches a module during dispatch (#537) ---- */

typedef struct {
	GsurfModule  parent;
	guint        calls;
	GsurfModule *wake;      /* activated by this module's first key */
	GsurfModuleManager *mgr;
	gint         priority;  /* set by activate() */
} CountModule;
typedef struct { GsurfModuleClass parent; } CountModuleClass;

static void count_module_input_init(GsurfInputHandlerInterface *iface);
GType count_module_get_type(void);
G_DEFINE_TYPE_WITH_CODE(CountModule, count_module, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, count_module_input_init))

static gboolean
count_module_key(GsurfInputHandler *handler, GsurfView *view, guint keyval, guint keycode,
                 guint state, GsurfModePolicy mode)
{
	CountModule *self = (CountModule *)handler;

	(void)view; (void)keyval; (void)keycode; (void)state; (void)mode;
	self->calls++;
	if (self->wake != NULL)
		gsurf_module_manager_set_module_active(self->mgr, g_steal_pointer(&self->wake), TRUE);
	return FALSE;
}

static void
count_module_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = count_module_key;
}

static gboolean
count_module_activate(GsurfModule *module)
{
	gsurf_module_set_priority(module, ((CountModule *)module)->priority);
	return TRUE;
}

static const gchar *count_module_name(GsurfModule *m) { (void)m; return "count"; }

static void
count_module_class_init(CountModuleClass *klass)
{
	GSURF_MODULE_CLASS(klass)->activate = count_module_activate;
	GSURF_MODULE_CLASS(klass)->get_name = count_module_name;
}

static void count_module_init(CountModule *self) { (void)self; }

/* @priority until activate(), @active_priority after (as modal moves
 * itself to the highest priority when it starts) */
static CountModule *
count_module_new(GsurfModuleManager *mgr, gint priority, gint active_priority)
{
	CountModule *m = g_object_new(count_module_get_type(), NULL);

	m->priority = active_priority;
	m->mgr = mgr;
	gsurf_module_set_priority(GSURF_MODULE(m), priority);
	gsurf_module_set_enabled(GSURF_MODULE(m), TRUE);
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(m));
	return m;
}

/* A key hook that switches on a module of higher priority re-sorted the
 * list the dispatch loop was walking: a handler ran twice (or one was
 * skipped). The loop now walks the list as it was when it began, so
 * every handler runs once. */
static void
test_dispatch_resort(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	CountModule *a, *b, *c, *woken;

	a = count_module_new(mgr, 10, 10);
	b = count_module_new(mgr, 20, 20);
	c = count_module_new(mgr, 30, 30);
	/* last until it starts, then first: the list is re-sorted */
	woken = count_module_new(mgr, 100, -100);
	g_assert_true(gsurf_module_manager_set_module_active(mgr, GSURF_MODULE(a), TRUE));
	g_assert_true(gsurf_module_manager_set_module_active(mgr, GSURF_MODULE(b), TRUE));
	g_assert_true(gsurf_module_manager_set_module_active(mgr, GSURF_MODULE(c), TRUE));
	a->wake = GSURF_MODULE(woken);

	g_assert_false(gsurf_module_manager_dispatch_key_event(mgr, NULL, 'x', 0, 0,
		GSURF_MODE_NORMAL));
	g_assert_cmpuint(a->calls, ==, 1);
	g_assert_cmpuint(b->calls, ==, 1);
	g_assert_cmpuint(c->calls, ==, 1);
	/* (it sat last in the list the loop walks, and runs by then) */
	g_assert_cmpuint(woken->calls, ==, 1);
	g_assert_true(gsurf_module_is_active(GSURF_MODULE(woken)));
	/* the next dispatch walks the new order, each once */
	g_assert_false(gsurf_module_manager_dispatch_key_event(mgr, NULL, 'x', 0, 0,
		GSURF_MODE_NORMAL));
	g_assert_cmpuint(woken->calls, ==, 2);
	g_assert_cmpuint(a->calls, ==, 2);
	g_assert_cmpuint(c->calls, ==, 2);

	g_object_unref(a);
	g_object_unref(b);
	g_object_unref(c);
	g_object_unref(woken);
}

static gboolean
cmd_fail_silently(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                  GError **error)
{
	(void)window; (void)view; (void)args; (void)data; (void)error;
	return FALSE;
}

/* A command that fails without a GError still fails with one (#542:
 * callers print error->message). */
static void
test_command_fails_with_error(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(GError) error = NULL;

	gsurf_module_manager_register_command(mgr, "test-silent", "fails", GSURF_COMMAND_NONE,
		cmd_fail_silently, NULL, NULL);
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, NULL, "test-silent", &error));
	g_assert_nonnull(error);
	g_assert_nonnull(strstr(error->message, "test-silent"));
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, NULL, "test-silent", NULL));
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/manager/defaults-no-modules", test_defaults_no_modules);
	g_test_add_func("/gsurf/manager/new-hook-defaults", test_new_hook_defaults);
	g_test_add_func("/gsurf/manager/passthrough-flag", test_passthrough_flag);
	g_test_add_func("/gsurf/manager/mode", test_mode);
	g_test_add_func("/gsurf/manager/action-dispatch", test_action_dispatch);
	g_test_add_func("/gsurf/manager/dispatch-resort", test_dispatch_resort);
	g_test_add_func("/gsurf/manager/command-fails-with-error", test_command_fails_with_error);
	g_test_add_func("/gsurf/manager/execute-action", test_execute_action);
	g_test_add_func("/gsurf/manager/main-response-dispatch", test_main_response_dispatch);
	g_test_add_func("/gsurf/manager/priority-set-in-activate", test_priority_set_in_activate);
	g_test_add_func("/gsurf/manager/load-bad-path", test_load_bad_path);
	g_test_add_func("/gsurf/manager/search-paths", test_search_paths);
	g_test_add_func("/gsurf/manager/load-modules-from-path", test_load_modules_from_path);
	g_test_add_func("/gsurf/manager/priority-api", test_priority_api);
	g_test_add_func("/gsurf/manager/priority-extremes", test_priority_extremes);
	g_test_add_func("/gsurf/manager/uri-params-reconfigure", test_uri_params_reconfigure);
	g_test_add_func("/gsurf/manager/useragent-reconfigure", test_useragent_reconfigure);
	g_test_add_func("/gsurf/manager/enabled-gating", test_enabled_gating);
	g_test_add_func("/gsurf/manager/uri-params", test_uri_params);
	g_test_add_func("/gsurf/manager/useragent", test_useragent);
	g_test_add_func("/gsurf/manager/downloads", test_downloads);
	g_test_add_func("/gsurf/manager/cert-manager", test_cert_manager);
	g_test_add_func("/gsurf/manager/cert-manager-c-config", test_cert_manager_c_config);
	g_test_add_func("/gsurf/manager/cookie-policy-c-config", test_cookie_policy_c_config);
	g_test_add_func("/gsurf/manager/proxy-switch-c-config", test_proxy_switch_c_config);
	g_test_add_func("/gsurf/manager/switches-reach-every-view", test_switches_reach_every_view);
	g_test_add_func("/gsurf/manager/proxy-switch-presets-json", test_proxy_switch_presets_json);
	g_test_add_func("/gsurf/manager/geolocation", test_geolocation);
	g_test_add_func("/gsurf/manager/notifications", test_notifications);
	return g_test_run();
}
