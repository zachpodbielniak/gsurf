/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <gsurf.h>
#include <gdk/gdk.h>
#include <string.h>

/* Minimal backends expose model/native synchronization without a display. */
typedef struct { GsurfView parent; } TestLifetimeView;
typedef struct { GsurfViewClass parent; } TestLifetimeViewClass;
typedef struct { GsurfWindow parent; GsurfView *visible; guint switches; } TestLifetimeWindow;
typedef struct { GsurfWindowClass parent; } TestLifetimeWindowClass;

G_DEFINE_TYPE(TestLifetimeView, test_lifetime_view, GSURF_TYPE_VIEW)
G_DEFINE_TYPE(TestLifetimeWindow, test_lifetime_window, GSURF_TYPE_WINDOW)

static void
test_lifetime_view_class_init(TestLifetimeViewClass *klass)
{
	(void) klass;
}

static void
test_lifetime_view_init(TestLifetimeView *self)
{
	(void) self;
}

/* Record exactly which view the base class asks the backend to display. */
static void
set_visible(GsurfWindow *window, GsurfView *view)
{
	TestLifetimeWindow *self = (TestLifetimeWindow *)window;

	self->visible = view;
	self->switches++;
}

static void
test_lifetime_window_class_init(TestLifetimeWindowClass *klass)
{
	GSURF_WINDOW_CLASS(klass)->set_active_view = set_visible;
}

static void
test_lifetime_window_init(TestLifetimeWindow *self)
{
	self->visible = NULL;
	self->switches = 0;
}

/* Observers must see the same active view as the window's public getter. */
static void
active_changed(GsurfWindow *window, GsurfView *view, gpointer data)
{
	guint *count = data;

	g_assert_true(gsurf_window_get_active_view(window) == view);
	(*count)++;
}

/* A view that keeps the scripts run in it (any world). */
typedef struct {
	GsurfView    parent;
	GString     *scripts;
	const gchar *answer;   /* what run_javascript_async() returns */
} ScriptView;
typedef struct { GsurfViewClass parent; } ScriptViewClass;

GType script_view_get_type(void);
G_DEFINE_TYPE(ScriptView, script_view, GSURF_TYPE_VIEW)

static void
script_view_run_in_world(GsurfView *view, const gchar *script, const gchar *world,
                         GCancellable *cancellable, GAsyncReadyCallback callback,
                         gpointer user_data)
{
	GTask *task = g_task_new(view, cancellable, callback, user_data);

	(void)world;
	g_string_append(((ScriptView *)view)->scripts, script);
	g_task_return_pointer(task, g_strdup("null"), g_free);
	g_object_unref(task);
}

static void
script_view_run(GsurfView *view, const gchar *script, GCancellable *cancellable,
                GAsyncReadyCallback callback, gpointer user_data)
{
	GTask *task = g_task_new(view, cancellable, callback, user_data);

	(void)script;
	g_task_return_pointer(task, g_strdup(((ScriptView *)view)->answer), g_free);
	g_object_unref(task);
}

static gchar *
script_view_run_finish(GsurfView *view, GAsyncResult *result, GError **error)
{
	(void)view;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
script_view_finalize(GObject *object)
{
	g_string_free(((ScriptView *)object)->scripts, TRUE);
	G_OBJECT_CLASS(script_view_parent_class)->finalize(object);
}

static void
script_view_class_init(ScriptViewClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = script_view_finalize;
	GSURF_VIEW_CLASS(klass)->run_javascript_in_world_async = script_view_run_in_world;
	GSURF_VIEW_CLASS(klass)->run_javascript_in_world_finish = script_view_run_finish;
	GSURF_VIEW_CLASS(klass)->run_javascript_async = script_view_run;
	GSURF_VIEW_CLASS(klass)->run_javascript_finish = script_view_run_finish;
}

static void script_view_init(ScriptView *self) { self->scripts = g_string_new(NULL); }

/* The in-page keybind help (a window without a native dialog) carries
 * non-ASCII text as it is (#553: g_strescape() turned "é" into the
 * octal escapes "\303\251", which JavaScript shows as "Ã©"). */
static void
test_js_help_text(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	g_autoptr(GsurfView) view = g_object_new(script_view_get_type(), NULL);
	g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_keybind_help_free);
	GString *scripts = ((ScriptView *)view)->scripts;

	gsurf_window_add_view(window, view);
	gsurf_window_set_active_view(window, view);
	g_ptr_array_add(entries, gsurf_keybind_help_new("Ctrl+e", "Caf\xc3\xa9 \"quoted\" \xe2\x86\x92",
		"core", "x"));
	gsurf_window_show_keybind_help(window, entries);
	g_assert_nonnull(strstr(scripts->str, "Caf\xc3\xa9 \\\"quoted\\\" \xe2\x86\x92"));
	g_assert_null(strstr(scripts->str, "\\303"));
}

/* The active window is the one that last had input, not the last one
 * added (#577); before any input, the last one added. */
static void
test_active_window_follows_input(void)
{
	g_autoptr(GsurfApplication) app = gsurf_application_new(NULL);
	GsurfWindow *one = g_object_new(test_lifetime_window_get_type(), NULL);
	GsurfWindow *two = g_object_new(test_lifetime_window_get_type(), NULL);

	gsurf_application_add_window(app, one);
	gsurf_application_add_window(app, two);
	g_assert_true(gsurf_application_get_active_window(app) == two);
	gsurf_window_emit_key_press(one, 'x', 0, 0);
	g_assert_true(gsurf_application_get_active_window(app) == one);
	gsurf_window_emit_button_press(two, 1, 0);
	g_assert_true(gsurf_application_get_active_window(app) == two);
	gsurf_window_emit_key_press(one, 'x', 0, 0);
	gsurf_application_remove_window(app, one);
	g_assert_true(gsurf_application_get_active_window(app) == two);
	g_object_unref(one);
	g_object_unref(two);
}

static void
on_shutdown(GsurfApplication *app, gpointer data)
{
	(void)app;
	(*(guint *)data)++;
}

/* A quit asked for before run() (a module, during activation) ends the
 * run at once (#578: it was dropped and run() went on for ever). */
static void
test_quit_before_run(void)
{
	g_autoptr(GsurfApplication) app = gsurf_application_new(NULL);
	guint shutdowns = 0;

	g_signal_connect(app, "shutdown", G_CALLBACK(on_shutdown), &shutdowns);
	gsurf_application_quit(app);
	gsurf_application_run(app);   /* returns at once */
	g_assert_cmpuint(shutdowns, ==, 1);
}

static void
test_remove_active(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	g_autoptr(GsurfView) first = g_object_new(test_lifetime_view_get_type(), NULL);
	g_autoptr(GsurfView) second = g_object_new(test_lifetime_view_get_type(), NULL);
	g_autoptr(GsurfView) third = g_object_new(test_lifetime_view_get_type(), NULL);
	TestLifetimeWindow *native = (TestLifetimeWindow *)window;
	guint changes = 0;

	g_signal_connect(window, "active-view-changed", G_CALLBACK(active_changed), &changes);
	gsurf_window_add_view(window, first);
	gsurf_window_add_view(window, second);
	gsurf_window_add_view(window, third);
	gsurf_window_set_active_view(window, second);
	gsurf_window_remove_view(window, second);
	g_assert_true(gsurf_window_get_active_view(window) == third);
	g_assert_true(native->visible == third);
	g_assert_cmpuint(native->switches, ==, 3);
	g_assert_cmpuint(changes, ==, 3);
	gsurf_window_remove_view(window, third);
	g_assert_true(native->visible == first);
	g_assert_cmpuint(changes, ==, 4);
	gsurf_window_remove_view(window, first);
	g_assert_null(gsurf_window_get_active_view(window));
	g_assert_cmpuint(changes, ==, 5);
}

static void
test_application_dispose(void)
{
	g_autoptr(GsurfApplication) app = gsurf_application_new(NULL);
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);

	/* A host can retain its window after disposing the application. */
	gsurf_application_add_window(app, window);
	g_assert_cmpuint(g_signal_handler_find(window, G_SIGNAL_MATCH_DATA,
		0, 0, NULL, NULL, app), !=, 0);
	g_object_run_dispose(G_OBJECT(app));
	g_assert_cmpuint(g_signal_handler_find(window, G_SIGNAL_MATCH_DATA,
		0, 0, NULL, NULL, app), ==, 0);
	g_clear_object(&app);
	g_assert_false(gsurf_window_emit_close_request(window));
}

/* Duplicate membership must not produce duplicate addition notifications. */
static void
count_additions(GObject *owner, GObject *child, gpointer data)
{
	guint *count = data;

	(void) owner;
	(void) child;
	(*count)++;
}

static void
test_duplicate_view(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	g_autoptr(GsurfView) view = g_object_new(test_lifetime_view_get_type(), NULL);
	guint additions = 0;

	g_signal_connect(window, "view-added", G_CALLBACK(count_additions), &additions);
	gsurf_window_add_view(window, view);
	gsurf_window_add_view(window, view);
	g_assert_cmpuint(gsurf_window_get_n_views(window), ==, 1);
	g_assert_cmpuint(additions, ==, 1);
	/* One removal must release membership completely. */
	gsurf_window_remove_view(window, view);
	g_assert_cmpuint(gsurf_window_get_n_views(window), ==, 0);
	g_assert_null(gsurf_window_get_active_view(window));
}

static void
test_duplicate_window(void)
{
	g_autoptr(GsurfApplication) app = gsurf_application_new(NULL);
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	guint additions = 0;

	g_signal_connect(app, "window-added", G_CALLBACK(count_additions), &additions);
	gsurf_application_add_window(app, window);
	gsurf_application_add_window(app, window);
	g_assert_cmpuint(gsurf_application_get_windows(app)->len, ==, 1);
	g_assert_cmpuint(additions, ==, 1);
	/* A single close must leave no stale tracked window behind. */
	g_assert_false(gsurf_window_emit_close_request(window));
	g_assert_cmpuint(gsurf_application_get_windows(app)->len, ==, 0);
	g_assert_null(gsurf_application_get_active_window(app));
}

/* Active pointers are borrowed from the owned view list. Selecting a
 * foreign or already removed view must not publish an unowned pointer. */
static void
test_foreign_active_view(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	g_autoptr(GsurfView) member = g_object_new(test_lifetime_view_get_type(), NULL);
	g_autoptr(GsurfView) foreign = g_object_new(test_lifetime_view_get_type(), NULL);
	TestLifetimeWindow *native = (TestLifetimeWindow *)window;
	guint changes = 0;

	g_signal_connect(window, "active-view-changed", G_CALLBACK(active_changed), &changes);
	gsurf_window_set_active_view(window, foreign);
	g_assert_null(gsurf_window_get_active_view(window));
	g_assert_cmpuint(changes, ==, 0);
	gsurf_window_add_view(window, member);
	gsurf_window_set_active_view(window, foreign);
	g_assert_true(gsurf_window_get_active_view(window) == member);
	g_assert_true(native->visible == member);
	g_assert_cmpuint(changes, ==, 1);
	g_assert_cmpuint(native->switches, ==, 1);
	gsurf_window_remove_view(window, member);
	gsurf_window_set_active_view(window, member);
	g_assert_null(gsurf_window_get_active_view(window));
	g_assert_cmpuint(changes, ==, 2);
}

/* What a button-press handler saw during gsurf_window_emit_wheel(). */
typedef struct {
	guint      buttons[16];
	guint      states[16];
	GsurfView *pointer[16];
	guint      n;
	gboolean   consume;   /* the handler's answer */
} WheelLog;

static gboolean
wheel_pressed(GsurfWindow *window, guint button, guint state, gpointer data)
{
	WheelLog *log = data;

	g_assert_cmpuint(log->n, <, G_N_ELEMENTS(log->buttons));
	log->buttons[log->n] = button;
	log->states[log->n] = state;
	log->pointer[log->n] = gsurf_window_get_pointer_view(window);
	log->n++;
	return log->consume;
}

/* gsurf_window_emit_wheel(): notches become wheel buttons 4-7 with the
 * pointer view set; fractional travel adds up; an unbound wheel is not
 * consumed (the page scrolls). */
static void
test_wheel(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	g_autoptr(GsurfView) view = g_object_new(test_lifetime_view_get_type(), NULL);
	WheelLog log = { { 0 }, { 0 }, { NULL }, 0, TRUE };

	g_signal_connect(window, "button-press", G_CALLBACK(wheel_pressed), &log);

	/* 1. A mouse wheel: each notch is a press, up = 4, down = 5, with the
	 *    view under the pointer; it is unset again afterwards. */
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -1.0, GSURF_MOD_CTRL));
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -1.0, GSURF_MOD_CTRL));
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, 1.0, GSURF_MOD_CTRL));
	g_assert_cmpuint(log.n, ==, 3);
	g_assert_cmpuint(log.buttons[0], ==, GSURF_BUTTON_WHEEL_UP);
	g_assert_cmpuint(log.buttons[1], ==, GSURF_BUTTON_WHEEL_UP);
	g_assert_cmpuint(log.buttons[2], ==, GSURF_BUTTON_WHEEL_DOWN);
	g_assert_cmpuint(log.states[0], ==, GSURF_MOD_CTRL);
	g_assert_true(log.pointer[0] == view);
	g_assert_null(gsurf_window_get_pointer_view(window));

	/* 2. Horizontal: the dominant axis picks 6 / 7. */
	log.n = 0;
	gsurf_window_emit_wheel(window, NULL, -1.0, 0.2, 0);
	gsurf_window_emit_wheel(window, NULL, 1.0, 0.0, 0);
	g_assert_cmpuint(log.n, ==, 2);
	g_assert_cmpuint(log.buttons[0], ==, GSURF_BUTTON_WHEEL_LEFT);
	g_assert_cmpuint(log.buttons[1], ==, GSURF_BUTTON_WHEEL_RIGHT);
	g_assert_null(log.pointer[0]);

	/* 3. A touchpad: the first delta in a direction is a notch at once,
	 *    then a notch per whole unit; between notches the scroll stays
	 *    consumed (the page must not move under a zoom). */
	log.n = 0;
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -0.25, GSURF_MOD_CTRL));
	g_assert_cmpuint(log.n, ==, 1);
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -0.25, GSURF_MOD_CTRL));
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -0.25, GSURF_MOD_CTRL));
	g_assert_cmpuint(log.n, ==, 1);
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -0.5, GSURF_MOD_CTRL));
	g_assert_cmpuint(log.n, ==, 2);
	/* Other modifiers start over: a notch at once. */
	g_assert_true(gsurf_window_emit_wheel(window, view, 0.0, -0.25, 0));
	g_assert_cmpuint(log.n, ==, 3);

	/* 4. Unbound (the handler declines): not consumed, notch or not, so
	 *    the page scrolls; no zero-length event is emitted. */
	log.n = 0;
	log.consume = FALSE;
	g_assert_false(gsurf_window_emit_wheel(window, view, 0.0, 1.0, 0));
	g_assert_false(gsurf_window_emit_wheel(window, view, 0.0, 0.25, 0));
	g_assert_false(gsurf_window_emit_wheel(window, view, 0.0, 0.0, 0));
	g_assert_cmpuint(log.n, ==, 1);
}

static gboolean
count_key(GsurfWindow *window, guint keyval, guint keycode, guint state, gpointer data)
{
	(void)window;
	(void)keyval;
	(void)keycode;
	(void)state;
	(*(guint *)data)++;
	return TRUE;
}

/* Keys go to gsurf again once the in-page help is gone, however it went:
 * another document, another tab, a click beside it (which only the page
 * knows of). */
static void
test_js_help_gone(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	g_autoptr(GsurfView) view = g_object_new(script_view_get_type(), NULL);
	g_autoptr(GsurfView) other = g_object_new(script_view_get_type(), NULL);
	g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_keybind_help_free);
	guint keys = 0;

	((ScriptView *)view)->answer = "gsurf-help-open";
	g_signal_connect(window, "key-press", G_CALLBACK(count_key), &keys);
	gsurf_window_add_view(window, view);
	gsurf_window_add_view(window, other);
	gsurf_window_set_active_view(window, view);

	/* 1. Open: the help has the keys. */
	gsurf_window_show_keybind_help(window, entries);
	g_assert_true(gsurf_window_emit_key_press(window, GDK_KEY_x, 0, 0));
	while (g_main_context_iteration(NULL, FALSE))
		;
	g_assert_cmpuint(keys, ==, 0);

	/* 2. A new document. */
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_window_emit_key_press(window, GDK_KEY_x, 0, 0);
	g_assert_cmpuint(keys, ==, 0);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	gsurf_window_emit_key_press(window, GDK_KEY_x, 0, 0);
	g_assert_cmpuint(keys, ==, 1);

	/* 3. Another tab; the page it was in loses it. */
	gsurf_window_show_keybind_help(window, entries);
	g_string_truncate(((ScriptView *)view)->scripts, 0);
	gsurf_window_set_active_view(window, other);
	gsurf_window_emit_key_press(window, GDK_KEY_x, 0, 0);
	g_assert_cmpuint(keys, ==, 2);
	g_assert_nonnull(strstr(((ScriptView *)view)->scripts->str, "removeChild"));

	/* 4. Clicked away: the first key finds out and is not lost. */
	gsurf_window_set_active_view(window, view);
	gsurf_window_show_keybind_help(window, entries);
	((ScriptView *)view)->answer = "gsurf-help-gone";
	gsurf_window_emit_key_press(window, GDK_KEY_j, 0, 0);
	while (g_main_context_iteration(NULL, FALSE))
		;
	g_assert_cmpuint(keys, ==, 3);
	gsurf_window_emit_key_press(window, GDK_KEY_x, 0, 0);
	g_assert_cmpuint(keys, ==, 4);
}

/* A wheel binding that closes the view under the pointer. */
static gboolean
wheel_closes(GsurfWindow *window, guint button, guint state, gpointer data)
{
	GsurfView *view = gsurf_window_get_pointer_view(window);

	(void)button;
	(void)state;
	(*(guint *)data)++;
	g_assert_nonnull(view);
	gsurf_window_remove_view(window, view);
	g_assert_null(gsurf_window_get_pointer_view(window));
	return TRUE;
}

static void
test_wheel_closes_view(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_lifetime_window_get_type(), NULL);
	GsurfView *view = g_object_new(test_lifetime_view_get_type(), NULL);
	guint presses = 0;

	gsurf_window_add_view(window, view);
	g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&view);
	g_object_unref(view);   /* the window's now */
	g_signal_connect(window, "button-press", G_CALLBACK(wheel_closes), &presses);
	/* The first notch comes at once: two more units make three. */
	gsurf_window_emit_wheel(window, view, 0.0, 3.0, 0);
	g_assert_null(view);
	g_assert_cmpuint(presses, ==, 1);

	view = g_object_new(test_lifetime_view_get_type(), NULL);
	gsurf_window_add_view(window, view);
	g_object_unref(view);
	gsurf_window_emit_wheel(window, view, 0.0, 3.0, 0);
	g_assert_cmpuint(presses, ==, 2);
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/window/remove-active", test_remove_active);
	g_test_add_func("/gsurf/window/application-dispose", test_application_dispose);
	g_test_add_func("/gsurf/window/duplicate-view", test_duplicate_view);
	g_test_add_func("/gsurf/window/duplicate-window", test_duplicate_window);
	g_test_add_func("/gsurf/window/foreign-active-view", test_foreign_active_view);
	g_test_add_func("/gsurf/window/wheel", test_wheel);
	g_test_add_func("/gsurf/window/js-help-text", test_js_help_text);
	g_test_add_func("/gsurf/window/js-help-gone", test_js_help_gone);
	g_test_add_func("/gsurf/window/wheel-closes-view", test_wheel_closes_view);
	g_test_add_func("/gsurf/window/active-follows-input", test_active_window_follows_input);
	g_test_add_func("/gsurf/window/quit-before-run", test_quit_before_run);
	return g_test_run();
}
