/*
 * test-tab-memory.c - Tab memory, headless: the view's discard API, the
 *                     scroll restore and the tab_discard module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Without a toolkit or a web engine (docs/tab-memory.org):
 *
 *  1. gsurf_view_discard() / gsurf_view_undiscard() on a recording view:
 *     errors (no backend support, nothing to discard), the saved URI,
 *     title, history answers and scroll, the backend's blank page kept
 *     from every listener, notify::discarded once per change, the page
 *     state reset, and the navigation calls that wake a view;
 *  2. gsurf_view_restore_scroll(): armed for one load, run at its end in
 *     an isolated world, cancelled by a second navigation, never on a
 *     blank page or for (0, 0);
 *  3. the window: activating a discarded tab, or a layout putting it on
 *     screen, brings it back;
 *  4. the real tab_discard module (tab_discard.so): options, a second
 *     configure(), bad input; every "never discard" rule; the page probe
 *     (unsaved input, beforeunload, no answer); after_minutes on a fixed
 *     clock; max_loaded taking the least recently used tabs; the
 *     tab-discard and tab-discard-others commands.
 *
 * The WebKit side (a real page freed and restored, with its history and
 * scroll) runs in test-tab-memory-webkit.c.
 */

#include <gsurf.h>
#include <math.h>
#include <string.h>

/* ===================================================================
 * A headless view that records what the core asks of its backend
 * =================================================================== */

typedef struct {
	GsurfView  parent;
	gchar     *uri;            /* what the "engine" shows */
	gchar     *title;
	gboolean   can_back;
	guint      discards;       /* discard vfunc calls */
	guint      undiscards;     /* undiscard vfunc calls */
	gboolean   last_load;      /* the undiscard vfunc's @load */
	gboolean   refuse_load;    /* undiscard cannot load the history's entry */
	gchar     *saved_uri;      /* the page the "engine" brings back */
	guint      loads;          /* load_uri vfunc calls */
	guint      reloads;
	guint      backs;
	gchar     *probe_answer;   /* what main-world JavaScript returns (NULL: an error) */
	GPtrArray *world_scripts;  /* "world:script" of isolated-world runs */
	guint      main_scripts;   /* main-world runs */
} TestView;
typedef struct { GsurfViewClass parent; } TestViewClass;

GType test_view_get_type(void);
G_DEFINE_TYPE(TestView, test_view, GSURF_TYPE_VIEW)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TestView, g_object_unref)

/* A view whose backend cannot discard. */
typedef struct { GsurfView parent; } BareView;
typedef struct { GsurfViewClass parent; } BareViewClass;
GType bare_view_get_type(void);
G_DEFINE_TYPE(BareView, bare_view, GSURF_TYPE_VIEW)

static const gchar *bare_get_uri(GsurfView *view) { (void)view; return "https://example.org/"; }
static void bare_view_class_init(BareViewClass *klass) { GSURF_VIEW_CLASS(klass)->get_uri = bare_get_uri; }
static void bare_view_init(BareView *self) { (void)self; }

static void
set_string(gchar **field, const gchar *value)
{
	g_free(*field);
	*field = g_strdup(value);
}

static void
tv_load_uri(GsurfView *view, const gchar *uri)
{
	TestView *self = (TestView *)view;

	self->loads++;
	set_string(&self->uri, uri);
}

static void
tv_reload(GsurfView *view, gboolean bypass)
{
	(void)bypass;
	((TestView *)view)->reloads++;
}

static void
tv_go_back(GsurfView *view)
{
	((TestView *)view)->backs++;
}

static gboolean tv_can_go_back(GsurfView *view) { return ((TestView *)view)->can_back; }
static const gchar *tv_get_uri(GsurfView *view) { return ((TestView *)view)->uri; }
static const gchar *tv_get_title(GsurfView *view) { return ((TestView *)view)->title; }

/* Like the WebKit backend: blank the page (its engine reports a new URI
 * and a load, which the core must keep to itself) and keep the old one. */
static gboolean
tv_discard(GsurfView *view, GError **error)
{
	TestView *self = (TestView *)view;

	(void)error;
	self->discards++;
	set_string(&self->saved_uri, self->uri);
	set_string(&self->uri, "about:blank");
	set_string(&self->title, "");
	self->can_back = TRUE;
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_uri_changed(view, "about:blank");
	gsurf_view_emit_title_changed(view, "");
	gsurf_view_emit_progress_changed(view, 1.0);
	gsurf_view_emit_favicon_changed(view);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	gsurf_view_emit_web_process_terminated(view);
	return TRUE;
}

static gboolean
tv_undiscard(GsurfView *view, gboolean load)
{
	TestView *self = (TestView *)view;

	self->undiscards++;
	self->last_load = load;
	set_string(&self->uri, self->saved_uri);
	return load && !self->refuse_load;
}

static void
tv_run_js(GsurfView *view, const gchar *script, GCancellable *cancellable,
          GAsyncReadyCallback callback, gpointer user_data)
{
	TestView *self = (TestView *)view;
	GTask *task = g_task_new(view, cancellable, callback, user_data);

	(void)script;
	self->main_scripts++;
	if (self->probe_answer != NULL)
		g_task_return_pointer(task, g_strdup(self->probe_answer), g_free);
	else
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_FAILED, "script failed");
	g_object_unref(task);
}

static gchar *
tv_run_js_finish(GsurfView *view, GAsyncResult *result, GError **error)
{
	(void)view;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
tv_run_js_in_world(GsurfView *view, const gchar *script, const gchar *world,
                   GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data)
{
	TestView *self = (TestView *)view;
	GTask *task = g_task_new(view, cancellable, callback, user_data);

	g_ptr_array_add(self->world_scripts, g_strconcat(world, ":", script, NULL));
	g_task_return_pointer(task, g_strdup("true"), g_free);
	g_object_unref(task);
}

static void
tv_finalize(GObject *object)
{
	TestView *self = (TestView *)object;

	g_free(self->uri);
	g_free(self->title);
	g_free(self->saved_uri);
	g_free(self->probe_answer);
	g_ptr_array_unref(self->world_scripts);
	G_OBJECT_CLASS(test_view_parent_class)->finalize(object);
}

static void
test_view_class_init(TestViewClass *klass)
{
	GsurfViewClass *vc = GSURF_VIEW_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = tv_finalize;
	vc->load_uri = tv_load_uri;
	vc->reload = tv_reload;
	vc->go_back = tv_go_back;
	vc->can_go_back = tv_can_go_back;
	vc->get_uri = tv_get_uri;
	vc->get_title = tv_get_title;
	vc->discard = tv_discard;
	vc->undiscard = tv_undiscard;
	vc->run_javascript_async = tv_run_js;
	vc->run_javascript_finish = tv_run_js_finish;
	vc->run_javascript_in_world_async = tv_run_js_in_world;
	vc->run_javascript_in_world_finish = tv_run_js_finish;
}

static void
test_view_init(TestView *self)
{
	self->world_scripts = g_ptr_array_new_with_free_func(g_free);
	self->probe_answer = g_strdup("{\"x\":0,\"y\":640,\"dirty\":false,\"beforeunload\":false}");
}

/* A view showing @uri titled @title (no load events). */
static TestView *
new_view(const gchar *uri, const gchar *title)
{
	TestView *view = g_object_new(test_view_get_type(), NULL);

	set_string(&view->uri, uri);
	set_string(&view->title, title);
	return view;
}

/* ===================================================================
 * A headless window, and a layout that shows chosen views
 * =================================================================== */

typedef struct { GsurfWindow parent; } TestWindow;
typedef struct { GsurfWindowClass parent; } TestWindowClass;
GType test_window_get_type(void);
G_DEFINE_TYPE(TestWindow, test_window, GSURF_TYPE_WINDOW)

static void tw_set_content(GsurfWindow *w, gpointer widget) { (void)w; (void)widget; }
static void test_window_class_init(TestWindowClass *klass) { GSURF_WINDOW_CLASS(klass)->set_content = tw_set_content; }
static void test_window_init(TestWindow *self) { (void)self; }

typedef struct {
	GObject    parent;
	GObject   *root;
	GsurfView *shown;   /* the view a second "pane" shows, besides the active one */
} PaneLayout;
typedef struct { GObjectClass parent; } PaneLayoutClass;

static void pane_layout_iface_init(GsurfWindowLayoutInterface *iface);
GType pane_layout_get_type(void);
G_DEFINE_TYPE_WITH_CODE(PaneLayout, pane_layout, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_WINDOW_LAYOUT, pane_layout_iface_init))

static gpointer pl_root(GsurfWindowLayout *l) { return ((PaneLayout *)l)->root; }
static void pl_attach(GsurfWindowLayout *l, GsurfWindow *w) { (void)l; (void)w; }
static void pl_detach(GsurfWindowLayout *l, GsurfWindow *w) { (void)l; (void)w; }
static void pl_add(GsurfWindowLayout *l, GsurfWindow *w, GsurfView *v) { (void)l; (void)w; (void)v; }
static void pl_remove(GsurfWindowLayout *l, GsurfWindow *w, GsurfView *v) { (void)l; (void)w; (void)v; }
static void pl_activate(GsurfWindowLayout *l, GsurfWindow *w, GsurfView *v) { (void)l; (void)w; (void)v; }

static gboolean
pl_visible(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view)
{
	return view == gsurf_window_get_active_view(window) || view == ((PaneLayout *)layout)->shown;
}

static void
pane_layout_iface_init(GsurfWindowLayoutInterface *iface)
{
	iface->get_root = pl_root;
	iface->attach = pl_attach;
	iface->detach = pl_detach;
	iface->add_view = pl_add;
	iface->remove_view = pl_remove;
	iface->activate_view = pl_activate;
	iface->is_view_visible = pl_visible;
}

static void
pane_layout_finalize(GObject *object)
{
	g_clear_object(&((PaneLayout *)object)->root);
	G_OBJECT_CLASS(pane_layout_parent_class)->finalize(object);
}

static void pane_layout_class_init(PaneLayoutClass *klass) { G_OBJECT_CLASS(klass)->finalize = pane_layout_finalize; }
static void pane_layout_init(PaneLayout *self) { self->root = g_object_new(G_TYPE_OBJECT, NULL); }

/* Add @view to @window (the window takes its own reference). */
static TestView *
add_to(GsurfWindow *window, TestView *view)
{
	gsurf_window_add_view(window, GSURF_VIEW(view));
	g_object_unref(view);
	return view;
}

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	(void)object;
	(void)pspec;
	(*(guint *)user_data)++;
}

static void
count_signal(GsurfView *view, gpointer user_data)
{
	(void)view;
	(*(guint *)user_data)++;
}

static void
count_load(GsurfView *view, GsurfLoadEvent event, gpointer user_data)
{
	(void)view;
	(void)event;
	(*(guint *)user_data)++;
}

static void
count_string_signal(GsurfView *view, const gchar *value, gpointer user_data)
{
	(void)view;
	(void)value;
	(*(guint *)user_data)++;
}

/* Run pending idles and finished tasks, bounded. */
static void
drain(void)
{
	guint i;

	for (i = 0; i < 200 && g_main_context_iteration(NULL, FALSE); i++)
		;
}

/* ===================================================================
 * 1. The view's discard API
 * =================================================================== */

static void
test_discard_errors(void)
{
	g_autoptr(GsurfView) bare = g_object_new(bare_view_get_type(), NULL);
	g_autoptr(TestView) blank = new_view(NULL, NULL);
	g_autoptr(TestView) about = new_view("about:blank", NULL);
	g_autoptr(GError) error = NULL;

	/* No backend support. */
	g_assert_false(gsurf_view_discard(bare, 0, 0, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);
	g_assert_false(gsurf_view_get_discarded(bare));

	/* Nothing worth keeping. */
	g_assert_false(gsurf_view_discard(GSURF_VIEW(blank), 0, 0, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_view_discard(GSURF_VIEW(about), 0, 0, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_assert_cmpuint(blank->discards + about->discards, ==, 0);

	/* Waking a view that is not discarded does nothing. */
	g_assert_false(gsurf_view_undiscard(GSURF_VIEW(blank)));
	g_assert_cmpuint(blank->undiscards, ==, 0);
}

static void
test_discard_keeps_and_silences(void)
{
	g_autoptr(TestView) tv = new_view("https://example.org/long", "Long page");
	GsurfView *view = GSURF_VIEW(tv);
	gboolean discarded = TRUE;
	guint notified = 0, loads = 0, uris = 0, titles = 0, progress = 0, icons = 0, crashes = 0;
	gdouble x = -1, y = -1;
	gchar *script;

	/* 1. The page state the discard ends. */
	gsurf_view_set_editing(view, FALSE);
	gsurf_view_set_playing_audio(view, TRUE);
	tv->can_back = FALSE;
	g_signal_connect(view, "notify::discarded", G_CALLBACK(count_notify), &notified);
	g_signal_connect(view, "load-changed", G_CALLBACK(count_load), &loads);
	g_signal_connect(view, "uri-changed", G_CALLBACK(count_string_signal), &uris);
	g_signal_connect(view, "title-changed", G_CALLBACK(count_string_signal), &titles);
	g_signal_connect(view, "progress-changed", G_CALLBACK(count_signal), &progress);
	g_signal_connect(view, "favicon-changed", G_CALLBACK(count_signal), &icons);
	g_signal_connect(view, "web-process-terminated", G_CALLBACK(count_signal), &crashes);

	/* 2. Discard: the tab keeps showing the page; the blank page's
	 *    signals reach no one; the property says so once. */
	g_assert_true(gsurf_view_discard(view, 12.0, 1500.0, NULL));
	g_assert_true(gsurf_view_get_discarded(view));
	g_object_get(view, "discarded", &discarded, NULL);
	g_assert_true(discarded);
	g_assert_cmpuint(notified, ==, 1);
	g_assert_cmpuint(tv->discards, ==, 1);
	g_assert_cmpstr(tv->uri, ==, "about:blank");
	g_assert_cmpstr(gsurf_view_get_uri(view), ==, "https://example.org/long");
	g_assert_cmpstr(gsurf_view_get_title(view), ==, "Long page");
	g_assert_false(gsurf_view_can_go_back(view));   /* as it was, not the blank page's */
	g_assert_cmpuint(loads + uris + titles + progress + icons + crashes, ==, 0);
	g_assert_false(gsurf_view_get_playing_audio(view));
	g_assert_true(gsurf_view_get_discarded_scroll(view, &x, &y));
	g_assert_cmpfloat(x, ==, 12.0);
	g_assert_cmpfloat(y, ==, 1500.0);

	/* 3. Again: nothing changes. */
	g_assert_true(gsurf_view_discard(view, 0, 0, NULL));
	g_assert_cmpuint(tv->discards, ==, 1);
	g_assert_cmpuint(notified, ==, 1);

	/* 4. Undiscard: the backend loads the page again; the saved URI and
	 *    title stand until the page commits. */
	g_assert_true(gsurf_view_undiscard(view));
	g_assert_false(gsurf_view_get_discarded(view));
	g_assert_cmpuint(notified, ==, 2);
	g_assert_cmpuint(tv->undiscards, ==, 1);
	g_assert_true(tv->last_load);
	g_assert_false(gsurf_view_get_discarded_scroll(view, &x, &y));
	g_assert_cmpfloat(y, ==, 0.0);
	set_string(&tv->title, "");   /* the engine has no title yet */
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	g_assert_cmpstr(gsurf_view_get_title(view), ==, "Long page");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	g_assert_cmpstr(gsurf_view_get_title(view), ==, "");
	g_assert_cmpstr(gsurf_view_get_uri(view), ==, "https://example.org/long");

	/* 5. The page finished: the saved scroll position comes back, in the
	 *    isolated scroll world. */
	g_assert_cmpuint(tv->world_scripts->len, ==, 0);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 1);
	script = g_ptr_array_index(tv->world_scripts, 0);
	g_assert_true(g_str_has_prefix(script, "gsurf-scroll:"));
	g_assert_nonnull(strstr(script, "(12,1500)"));
	g_assert_cmpuint(loads, ==, 3);
	drain();
}

/* Navigation calls bring a discarded view back (with its history). */
static void
test_navigation_wakes(void)
{
	g_autoptr(TestView) tv = new_view("https://example.org/a", "A");
	GsurfView *view = GSURF_VIEW(tv);

	/* 1. load_uri: history back first (no load of the old page), then
	 *    the new page. */
	g_assert_true(gsurf_view_discard(view, 0, 0, NULL));
	gsurf_view_load_uri(view, "https://example.org/b");
	g_assert_false(gsurf_view_get_discarded(view));
	g_assert_cmpuint(tv->undiscards, ==, 1);
	g_assert_false(tv->last_load);
	g_assert_cmpuint(tv->loads, ==, 1);
	g_assert_cmpstr(tv->uri, ==, "https://example.org/b");

	/* 2. reload: one load, the restore itself (no reload on top). */
	g_assert_true(gsurf_view_discard(view, 0, 0, NULL));
	gsurf_view_reload(view, FALSE);
	g_assert_false(gsurf_view_get_discarded(view));
	g_assert_true(tv->last_load);
	g_assert_cmpuint(tv->reloads, ==, 0);

	/* 3. go_back: history back, then back. */
	g_assert_true(gsurf_view_discard(view, 0, 0, NULL));
	gsurf_view_go_back(view);
	g_assert_false(gsurf_view_get_discarded(view));
	g_assert_false(tv->last_load);
	g_assert_cmpuint(tv->backs, ==, 1);

	/* 4. A backend that cannot load the history's entry: the core loads
	 *    the saved URI itself. */
	tv->refuse_load = TRUE;
	set_string(&tv->uri, "https://example.org/c");
	g_assert_true(gsurf_view_discard(view, 0, 0, NULL));
	g_assert_cmpuint(tv->loads, ==, 1);
	g_assert_true(gsurf_view_undiscard(view));
	g_assert_cmpuint(tv->loads, ==, 2);
	g_assert_cmpstr(tv->uri, ==, "https://example.org/c");
	drain();
}

/* ===================================================================
 * 2. The scroll restore
 * =================================================================== */

static void
test_restore_scroll(void)
{
	g_autoptr(TestView) tv = new_view("https://example.org/", "T");
	GsurfView *view = GSURF_VIEW(tv);

	/* 1. The top-left is where a page starts: nothing armed. */
	gsurf_view_restore_scroll(view, 0, 0);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 0);

	/* 2. Not a number: nothing either. */
	gsurf_view_restore_scroll(view, NAN, 100);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 0);

	/* 3. Armed: one run at the end of the next load, then never again. */
	gsurf_view_restore_scroll(view, 0, 800.5);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 0);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 1);
	g_assert_nonnull(strstr(g_ptr_array_index(tv->world_scripts, 0), "(0,800.5)"));
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 1);

	/* 4. A second navigation before the end: the user went elsewhere. */
	gsurf_view_restore_scroll(view, 0, 300);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 1);

	/* 5. An end without a start (a load already under way) and an end
	 *    on a blank page wait for the real one. */
	gsurf_view_restore_scroll(view, 0, 300);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 1);
	set_string(&tv->uri, "about:blank");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_STARTED);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 1);
	set_string(&tv->uri, "https://example.org/");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_cmpuint(tv->world_scripts->len, ==, 2);
	drain();
}

/* ===================================================================
 * 3. The window brings tabs back
 * =================================================================== */

static void
test_window_wakes(void)
{
	g_autoptr(GsurfWindow) window = g_object_new(test_window_get_type(), NULL);
	TestView *a = add_to(window, new_view("https://example.org/a", "A"));
	TestView *b = add_to(window, new_view("https://example.org/b", "B"));
	TestView *c = add_to(window, new_view("https://example.org/c", "C"));
	PaneLayout *layout;

	/* 1. Switching to a discarded tab restores it. */
	gsurf_window_set_active_view(window, GSURF_VIEW(a));
	g_assert_true(gsurf_view_discard(GSURF_VIEW(b), 0, 0, NULL));
	gsurf_window_set_active_view(window, GSURF_VIEW(b));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(b)));
	g_assert_true(b->last_load);

	/* 2. A layout showing a discarded tab in another pane restores it
	 *    before the visible-views signal. */
	layout = g_object_new(pane_layout_get_type(), NULL);
	g_assert_true(gsurf_window_set_layout(window, GSURF_WINDOW_LAYOUT(layout)));
	g_object_unref(layout);
	g_assert_true(gsurf_view_discard(GSURF_VIEW(c), 0, 0, NULL));
	gsurf_window_layout_notify_visible(window);
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(c)));   /* not shown yet */
	layout->shown = GSURF_VIEW(c);
	gsurf_window_layout_notify_visible(window);
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(c)));
	drain();
}

/* ===================================================================
 * 4. The tab_discard module
 * =================================================================== */

typedef struct {
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfWindow        *window;
	GsurfModuleManager *mgr;
	GsurfModule        *module;
} Host;

static gchar *
module_so_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);

	return g_build_filename(dir, "modules", "tab_discard.so", NULL);
}

/* An application with one headless window on the default manager, and
 * tab_discard.so configured from @yaml. FALSE (skipped) when the module
 * is not built. */
static gboolean
host_init(Host *host, const gchar *yaml)
{
	g_autofree gchar *so = module_so_path();
	g_autoptr(GError) error = NULL;

	memset(host, 0, sizeof(*host));
	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("tab_discard.so is not built");
		return FALSE;
	}
	host->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(host->config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(host->config);
	host->app = gsurf_application_new(host->config);
	host->window = g_object_new(test_window_get_type(), NULL);
	gsurf_application_add_window(host->app, host->window);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), host->app);
	host->mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(host->mgr, host->config);
	host->module = gsurf_module_manager_load_module(host->mgr, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(host->module);
	gsurf_module_manager_activate_all(host->mgr);
	g_assert_true(gsurf_module_is_active(host->module));
	return TRUE;
}

static void
host_free(Host *host)
{
	gpointer weak = host->module;

	drain();
	g_object_add_weak_pointer(G_OBJECT(host->module), &weak);
	g_clear_object(&host->mgr);
	g_assert_null(weak);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	gsurf_config_set_default(NULL);
	g_clear_object(&host->window);
	g_clear_object(&host->app);
	g_clear_object(&host->config);
}

/* Run a command line on the default manager. */
static gboolean
run(Host *host, const gchar *command, GError **error)
{
	return gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		host->window, NULL, command, error);
}

/* `tab-discard ID` for @view; TRUE when it was accepted. */
static gboolean
discard_by_id(Host *host, TestView *view, GError **error)
{
	g_autofree gchar *command = g_strdup_printf("tab-discard %" G_GUINT64_FORMAT,
		gsurf_view_get_id(GSURF_VIEW(view)));
	gboolean ok = run(host, command, error);

	drain();
	return ok;
}

/* Expect `tab-discard` to refuse @view with @reason in the message, and
 * the view's discarded state to stay what it was. */
static void
assert_kept(Host *host, TestView *view, const gchar *reason)
{
	g_autoptr(GError) error = NULL;
	gboolean before = gsurf_view_get_discarded(GSURF_VIEW(view));

	g_assert_false(discard_by_id(host, view, &error));
	g_assert_nonnull(error);
	g_assert_nonnull(strstr(error->message, reason));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(view)) == before);
}

static void
test_module_config(void)
{
	GsurfTabDiscardConfig *opts;
	Host host;

	/* 1. The library defaults (the shipped configs turn it on). */
	{
		g_autoptr(GsurfConfig) config = gsurf_config_new();

		opts = &config->modules.tab_discard;
		g_assert_false(opts->enabled);
		g_assert_cmpint(opts->after_minutes, ==, 30);
		g_assert_cmpint(opts->max_loaded, ==, 0);
		g_assert_null(opts->exclude);
		g_assert_true(opts->keep_playing);
	}

	/* 2. Every key from YAML. */
	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"
	    "    after_minutes: 5\n    max_loaded: 3\n    keep_playing: false\n"
	    "    exclude: ['^https://mail\\.example/', 'chat']\n"))
		return;
	opts = &host.config->modules.tab_discard;
	g_assert_cmpint(opts->after_minutes, ==, 5);
	g_assert_cmpint(opts->max_loaded, ==, 3);
	g_assert_false(opts->keep_playing);
	g_assert_cmpuint(g_strv_length(opts->exclude), ==, 2);
	g_assert_true(gsurf_module_manager_has_command(gsurf_module_manager_get_default(),
		"tab-discard"));
	g_assert_true(gsurf_module_manager_has_command(gsurf_module_manager_get_default(),
		"tab-discard-others"));

	/* 3. Bad values: reported, the default used, a broken expression
	 *    skipped (a second configure() starts from scratch). */
	opts->after_minutes = -1;
	opts->max_loaded = GSURF_TAB_DISCARD_MAX_LOADED + 1;
	GSURF_CONFIG_SET_STRV(opts->exclude, ((const gchar *[]){ "(", "", "ok", NULL }));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*after_minutes -1 is out of range*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*max_loaded 10001 is out of range*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*exclude[0] '(' is not a valid*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*exclude[1] is empty*");
	gsurf_module_configure(host.module, host.config);
	g_test_assert_expected_messages();

	/* 4. Deactivated: the commands go. */
	gsurf_module_manager_set_module_active(host.mgr, host.module, FALSE);
	g_assert_false(gsurf_module_manager_has_command(gsurf_module_manager_get_default(),
		"tab-discard"));
	host_free(&host);
}

static void
test_module_rules(void)
{
	TestView *active, *bg, *other;
	g_autoptr(GError) error = NULL;
	Host host;

	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"
	    "    after_minutes: 0\n    exclude: ['^https://keep\\.example/']\n"))
		return;
	active = add_to(host.window, new_view("https://example.org/active", "Active"));
	bg = add_to(host.window, new_view("https://example.org/bg", "Background"));
	other = add_to(host.window, new_view("https://keep.example/x", "Excluded"));
	gsurf_window_set_active_view(host.window, GSURF_VIEW(active));

	/* 1. The tabs the rules keep, and why. */
	assert_kept(&host, active, "active tab");
	assert_kept(&host, other, "matches `exclude`");
	gsurf_view_set_playing_audio(GSURF_VIEW(bg), TRUE);
	assert_kept(&host, bg, "playing audio");
	gsurf_view_set_playing_audio(GSURF_VIEW(bg), FALSE);
	gsurf_view_set_editing(GSURF_VIEW(bg), TRUE);
	assert_kept(&host, bg, "being edited");
	gsurf_view_set_editing(GSURF_VIEW(bg), FALSE);
	gsurf_view_set_page_fullscreen(GSURF_VIEW(bg), TRUE);
	assert_kept(&host, bg, "fullscreen");
	gsurf_view_set_page_fullscreen(GSURF_VIEW(bg), FALSE);
	gsurf_view_set_secret_hold(GSURF_VIEW(bg));
	assert_kept(&host, bg, "secret");
	gsurf_view_emit_load_changed(GSURF_VIEW(bg), GSURF_LOAD_COMMITTED);  /* ends the hold */

	/* 2. The page is asked: unsaved input, a beforeunload handler, no
	 *    answer and a malformed answer all keep the tab. */
	set_string(&bg->probe_answer, "{\"x\":0,\"y\":10,\"dirty\":true,\"beforeunload\":false}");
	g_assert_true(discard_by_id(&host, bg, NULL));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(bg)));
	set_string(&bg->probe_answer, "{\"x\":0,\"y\":10,\"dirty\":false,\"beforeunload\":true}");
	g_assert_true(discard_by_id(&host, bg, NULL));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(bg)));
	set_string(&bg->probe_answer, NULL);
	g_assert_true(discard_by_id(&host, bg, NULL));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(bg)));
	set_string(&bg->probe_answer, "not json");
	g_assert_true(discard_by_id(&host, bg, NULL));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(bg)));
	g_assert_cmpuint(bg->main_scripts, ==, 4);

	/* 3. A clean page goes, with the scroll position it reported. */
	set_string(&bg->probe_answer, "{\"x\":3,\"y\":2400,\"dirty\":false,\"beforeunload\":false}");
	g_assert_true(discard_by_id(&host, bg, NULL));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(bg)));
	{
		gdouble x = 0, y = 0;

		g_assert_true(gsurf_view_get_discarded_scroll(GSURF_VIEW(bg), &x, &y));
		g_assert_cmpfloat(x, ==, 3.0);
		g_assert_cmpfloat(y, ==, 2400.0);
	}
	assert_kept(&host, bg, "already discarded");

	/* 4. keep_playing: false lets a playing tab go. */
	host.config->modules.tab_discard.keep_playing = FALSE;
	gsurf_module_configure(host.module, host.config);
	gsurf_window_set_active_view(host.window, GSURF_VIEW(bg));   /* wakes it */
	gsurf_window_set_active_view(host.window, GSURF_VIEW(active));
	gsurf_view_set_playing_audio(GSURF_VIEW(bg), TRUE);
	g_assert_true(discard_by_id(&host, bg, NULL));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(bg)));

	/* 5. Bad ids. */
	g_assert_false(run(&host, "tab-discard nope", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(run(&host, "tab-discard 999999", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	host_free(&host);
}

/* A wmux pane on screen is never discarded. */
static void
test_module_visible(void)
{
	TestView *active, *shown;
	PaneLayout *layout;
	Host host;

	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"))
		return;
	active = add_to(host.window, new_view("https://example.org/a", "A"));
	shown = add_to(host.window, new_view("https://example.org/b", "B"));
	gsurf_window_set_active_view(host.window, GSURF_VIEW(active));
	layout = g_object_new(pane_layout_get_type(), NULL);
	layout->shown = GSURF_VIEW(shown);
	g_assert_true(gsurf_window_set_layout(host.window, GSURF_WINDOW_LAYOUT(layout)));
	g_object_unref(layout);
	assert_kept(&host, shown, "on screen");
	host_free(&host);
}

/* after_minutes on a fixed clock (the module's `clock` property). */
static void
test_module_after_minutes(void)
{
	const gint64 t0 = G_GINT64_CONSTANT(1000) * G_USEC_PER_SEC;
	const gint64 minute = G_GINT64_CONSTANT(60) * G_USEC_PER_SEC;
	TestView *a, *b, *c;
	Host host;

	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"
	    "    after_minutes: 30\n"))
		return;
	g_object_set(host.module, "clock", t0, NULL);
	a = add_to(host.window, new_view("https://example.org/a", "A"));
	b = add_to(host.window, new_view("https://example.org/b", "B"));
	c = add_to(host.window, new_view("https://example.org/c", "C"));
	gsurf_window_set_active_view(host.window, GSURF_VIEW(a));
	drain();

	/* 1. 29 minutes: nothing is old enough. */
	g_object_set(host.module, "clock", t0 + 29 * minute, NULL);
	drain();
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(b)));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(c)));

	/* 2. B was looked at in between: only C is 30 minutes old. */
	gsurf_window_set_active_view(host.window, GSURF_VIEW(b));
	gsurf_window_set_active_view(host.window, GSURF_VIEW(a));
	g_object_set(host.module, "clock", t0 + 31 * minute, NULL);
	drain();
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(a)));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(b)));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(c)));

	/* 3. Later, B too; the active tab never. */
	g_object_set(host.module, "clock", t0 + 120 * minute, NULL);
	drain();
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(b)));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(a)));

	/* 4. after_minutes: 0 never discards by time. */
	gsurf_window_set_active_view(host.window, GSURF_VIEW(b));
	gsurf_window_set_active_view(host.window, GSURF_VIEW(a));
	host.config->modules.tab_discard.after_minutes = 0;
	gsurf_module_configure(host.module, host.config);
	g_object_set(host.module, "clock", t0 + 10000 * minute, NULL);
	drain();
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(b)));
	host_free(&host);
}

/* max_loaded: beyond the cap, the least recently used go first. */
static void
test_module_max_loaded(void)
{
	const gint64 t0 = G_GINT64_CONSTANT(5000) * G_USEC_PER_SEC;
	TestView *v[5];
	guint i;
	Host host;

	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"
	    "    after_minutes: 0\n"))
		return;
	g_object_set(host.module, "clock", t0, NULL);
	for (i = 0; i < 5; i++) {
		g_autofree gchar *uri = g_strdup_printf("https://example.org/%u", i);

		v[i] = add_to(host.window, new_view(uri, uri));
	}

	/* 1. Used in the order 4, 3, 2, 1, 0 (0 last: active); then a cap
	 *    of 2: 5 loaded, so the 3 least recently used go: 4, 3, 2. */
	for (i = 5; i-- > 0;) {
		g_object_set(host.module, "clock", t0 + (gint64)(5 - i) * G_USEC_PER_SEC, NULL);
		gsurf_window_set_active_view(host.window, GSURF_VIEW(v[i]));
		drain();
	}
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(v[4])));
	host.config->modules.tab_discard.max_loaded = 2;
	gsurf_module_configure(host.module, host.config);
	g_object_set(host.module, "clock", t0 + 10 * G_USEC_PER_SEC, NULL);
	drain();
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(v[0])));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(v[1])));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(v[2])));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(v[3])));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(v[4])));

	/* 2. Coming back to one pushes the next least recently used out. */
	g_object_set(host.module, "clock", t0 + 20 * G_USEC_PER_SEC, NULL);
	gsurf_window_set_active_view(host.window, GSURF_VIEW(v[4]));
	drain();
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(v[4])));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(v[0])));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(v[1])));
	host_free(&host);
}

/* tab-discard without an argument and tab-discard-others. */
static void
test_module_commands(void)
{
	TestView *a, *b, *c;
	Host host;

	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"
	    "    after_minutes: 0\n"))
		return;
	a = add_to(host.window, new_view("https://example.org/a", "A"));
	b = add_to(host.window, new_view("https://example.org/b", "B"));
	c = add_to(host.window, new_view("about:blank", NULL));
	gsurf_window_set_active_view(host.window, GSURF_VIEW(a));

	g_assert_true(run(&host, "tab-discard", NULL));
	drain();
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(a)));
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(b)));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(c)));   /* blank */

	gsurf_window_set_active_view(host.window, GSURF_VIEW(b));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(b)));
	g_assert_true(run(&host, "tab-discard-others", NULL));
	drain();
	g_assert_true(gsurf_view_get_discarded(GSURF_VIEW(a)));
	g_assert_false(gsurf_view_get_discarded(GSURF_VIEW(b)));
	host_free(&host);
}

/* Each discarded view's page gets the beforeunload counter once. */
static void
test_module_injects_once(void)
{
	TestView *a;
	Host host;

	if (!host_init(&host, "modules:\n  tab_discard:\n    enabled: true\n"))
		return;
	a = add_to(host.window, new_view("https://example.org/a", "A"));
	gsurf_script_injector_inject(GSURF_SCRIPT_INJECTOR(host.module), GSURF_VIEW(a), NULL);
	gsurf_script_injector_inject(GSURF_SCRIPT_INJECTOR(host.module), GSURF_VIEW(a), NULL);
	g_assert_nonnull(g_object_get_data(G_OBJECT(a), "gsurf-tab-discard-tracked"));
	host_free(&host);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/tab-memory/view/discard-errors", test_discard_errors);
	g_test_add_func("/gsurf/tab-memory/view/discard-keeps-and-silences",
		test_discard_keeps_and_silences);
	g_test_add_func("/gsurf/tab-memory/view/navigation-wakes", test_navigation_wakes);
	g_test_add_func("/gsurf/tab-memory/view/restore-scroll", test_restore_scroll);
	g_test_add_func("/gsurf/tab-memory/window/wakes", test_window_wakes);
	g_test_add_func("/gsurf/tab-memory/module/config", test_module_config);
	g_test_add_func("/gsurf/tab-memory/module/rules", test_module_rules);
	g_test_add_func("/gsurf/tab-memory/module/visible", test_module_visible);
	g_test_add_func("/gsurf/tab-memory/module/after-minutes", test_module_after_minutes);
	g_test_add_func("/gsurf/tab-memory/module/max-loaded", test_module_max_loaded);
	g_test_add_func("/gsurf/tab-memory/module/commands", test_module_commands);
	g_test_add_func("/gsurf/tab-memory/module/injects-once", test_module_injects_once);
	return g_test_run();
}
