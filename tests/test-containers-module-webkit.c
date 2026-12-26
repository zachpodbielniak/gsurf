/*
 * test-containers-module-webkit.c - The containers module in real windows
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real containers.so into the default module manager, gives it
 * a host application with a real window, and drives WebKit views
 * (GTK3/4.1 or GTK4/6.0) against a loopback HTTP server reachable as two
 * hosts: 127.0.0.1 (unassigned) and localhost (assigned to "Media").
 * Checks what the headless test cannot:
 *   - an address loaded into a default tab is reopened in Media in the
 *     same place, the blank tab is closed, and the cookie lands in
 *     Media's jar;
 *   - a main-frame navigation by script moves too (main-frame response),
 *     keeping the old tab, which becomes the new tab's opener;
 *   - an iframe of the assigned host is NOT moved;
 *   - container-new-temp and container-reopen-next;
 *   - the tabs module's tab context menu: its entries, reopening a tab in
 *     another container in place with its children kept (also through
 *     container-reopen-next), duplicating, and closing children.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

/* Set by main() before any case runs: every case builds its URLs from
 * it in its declarations, before setup(). */
static guint16 port;
static guint   frame_requests;

/* /set sets a cookie, /get echoes the Cookie header, /frame embeds the
 * assigned host in an iframe, anything else is a plain page. */
static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	SoupMessageHeaders *req = soup_server_message_get_request_headers(msg);
	SoupMessageHeaders *resp = soup_server_message_get_response_headers(msg);
	g_autofree gchar *body = NULL;

	(void)server;
	(void)data;
	if (g_str_equal(path, "/set")) {
		soup_message_headers_append(resp, "Set-Cookie", "jar=filled; Path=/; Max-Age=3600");
		body = g_strdup("<html><body>set</body></html>");
	} else if (g_str_equal(path, "/get")) {
		const gchar *cookie = soup_message_headers_get_one(req, "Cookie");

		if (query != NULL && g_hash_table_contains(query, "frame"))
			frame_requests++;
		body = g_strdup_printf("<html><body><pre id=c>%s</pre></body></html>",
			cookie != NULL ? cookie : "none");
	} else if (g_str_equal(path, "/frame")) {
		body = g_strdup_printf("<html><body><iframe id=f "
			"src='http://localhost:%u/get?frame=1'></iframe></body></html>", port);
	} else {
		body = g_strdup("<html><body>page</body></html>");
	}
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body, strlen(body));
}

static gchar *
url(const gchar *host, const gchar *path)
{
	return g_strdup_printf("http://%s:%u%s", host, port, path);
}

/* Spin (bounded) until @view shows a finished load whose URI starts
 * with @prefix. Polling avoids racing a load that already finished. */
static void
wait_loaded(GsurfView *view, const gchar *prefix)
{
	WebKitWebView *native = gsurf_webkit_test_native(view);
	guint i;

	for (i = 0; i < 400; i++) {
		const gchar *uri = webkit_web_view_get_uri(native);

		if (!webkit_web_view_is_loading(native) && uri != NULL &&
		    g_str_has_prefix(uri, prefix))
			return;
		gsurf_webkit_test_spin(25);
	}
	g_error("timed out waiting for %s (at %s)", prefix,
		webkit_web_view_get_uri(native) != NULL ? webkit_web_view_get_uri(native) : "nothing");
}

/* Spin (bounded) until the window's view @index is not @old. */
static GsurfView *
wait_replaced(GsurfWindow *window, guint index, GsurfView *old)
{
	guint i;

	for (i = 0; i < 400; i++) {
		GsurfView *now = (index < gsurf_window_get_n_views(window))
			? gsurf_window_get_nth_view(window, index) : NULL;

		if (now != NULL && now != old)
			return now;
		gsurf_webkit_test_spin(25);
	}
	g_error("timed out waiting for view %u to change", index);
	return NULL;
}

/* The Cookie header the server saw from @view for the Media host. */
static gchar *
cookie_seen(GsurfView *view)
{
	g_autofree gchar *uri = url("localhost", "/get");

	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
		"document.getElementById('c').textContent");
}

/* A tab like the host's make_tab(): in @container, added to @window. */
static GsurfView *
add_tab(GsurfWindow *window, const gchar *container, const gchar *uri)
{
	GsurfView *view = gsurf_view_new_full(NULL, container, uri, FALSE);

	gsurf_window_add_view(window, view);
	gsurf_window_set_active_view(window, view);
	g_object_unref(view);
	return view;
}

/* Close every tab so each test starts with an empty window. */
static void
clear_window(GsurfWindow *window)
{
	while (gsurf_window_get_n_views(window) > 0)
		gsurf_window_remove_view(window, gsurf_window_get_nth_view(window, 0));
	gsurf_webkit_test_spin(50);
}

typedef struct {
	GsurfApplication *app;
	GsurfWindow      *window;
	SoupServer       *server;
} Fixture;

static Fixture fx;

static gboolean
setup(void)
{
	static gboolean done = FALSE;
	GsurfModuleManager *mgr;
	g_autofree gchar *so = NULL;
	g_autoptr(GError) error = NULL;
	GsurfConfig *config;

	if (!gsurf_webkit_test_init())
		return FALSE;
	if (done)
		return TRUE;
	done = TRUE;

	/* Media gets localhost; new tabs default to the default container
	 * so the unassigned host stays put. */
	config = gsurf_config_new();
	{
		g_autofree gchar *yaml = g_strdup(
			"browser:\n  homepage: about:blank\n  new_view_uri: about:blank\n"
			"modules:\n  containers:\n    enabled: true\n    new_tab: default\n"
			"    temp_cleanup_delay: 0\n    temp_color: '#89b4fa'\n"
			"    containers:\n"
			"      - name: Media\n        color: '#f9e2af'\n        hosts: ['^localhost$']\n"
			"      - name: Work\n");

		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
		g_assert_no_error(error);
	}
	gsurf_config_set_default(config);

	fx.app = gsurf_application_new(config);
	fx.window = gsurf_window_new();
	gsurf_application_add_window(fx.app, fx.window);

	mgr = gsurf_module_manager_get_default();
	gsurf_module_manager_set_application(mgr, fx.app);
	gsurf_module_manager_set_config(mgr, config);
	so = gsurf_webkit_test_module_path("containers");
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	g_object_unref(config);
	return TRUE;
}

/* A typed address (gsurf_view_load_uri) to an assigned host moves before
 * the request: the blank tab is replaced in place and Media's jar gets
 * the cookie. */
static void
test_typed_address_moves(void)
{
	g_autofree gchar *set = NULL;
	g_autofree gchar *seen = NULL;
	GsurfView *first;
	GsurfView *blank;
	GsurfView *moved;
	gpointer weak;

	if (!setup())
		return;
	clear_window(fx.window);

	first = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(first), "about:blank");
	blank = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(blank), "about:blank");
	g_assert_cmpint(gsurf_window_get_view_index(fx.window, blank), ==, 1);

	weak = blank;
	g_object_add_weak_pointer(G_OBJECT(blank), &weak);
	set = url("localhost", "/set");
	gsurf_view_load_uri(blank, set);

	moved = wait_replaced(fx.window, 1, blank);
	g_assert_cmpstr(gsurf_view_get_container_id(moved), ==, "media");
	g_assert_true(gsurf_window_get_active_view(fx.window) == moved);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	g_assert_true(gsurf_window_get_nth_view(fx.window, 0) == first);
	wait_loaded(moved, set);

	/* The old blank tab is gone for good. */
	gsurf_webkit_test_spin(100);
	g_assert_null(weak);

	/* The cookie is in Media's jar; the default jar never saw it (an
	 * explicitly placed default tab keeps its first load). */
	seen = cookie_seen(moved);
	g_assert_cmpstr(seen, ==, "jar=filled");
	g_clear_pointer(&seen, g_free);
	{
		g_autofree gchar *get = url("localhost", "/get");
		GsurfView *in_default = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, get);

		gsurf_webkit_test_load(gsurf_webkit_test_native(in_default), get);
		seen = gsurf_webkit_test_eval(gsurf_webkit_test_native(in_default),
			"document.getElementById('c').textContent");
		g_assert_cmpstr(seen, ==, "none");
		g_assert_cmpstr(gsurf_view_get_container_id(in_default), ==, NULL);
	}
	clear_window(fx.window);
}

/* A script navigation of the main frame is only recognisable at the
 * response; the old tab (with a real page) stays and opens the new one. */
static void
test_main_frame_script_moves(void)
{
	g_autofree gchar *page = url("127.0.0.1", "/page");
	g_autofree gchar *target = url("localhost", "/get");
	g_autofree gchar *js = NULL;
	GsurfView *tab;
	GsurfView *moved;

	if (!setup())
		return;
	clear_window(fx.window);

	tab = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(tab), page);
	g_assert_null(gsurf_view_get_container_id(tab));

	js = g_strdup_printf("location.href = '%s'; 'ok'", target);
	g_free(gsurf_webkit_test_eval(gsurf_webkit_test_native(tab), js));

	moved = wait_replaced(fx.window, 1, NULL);
	g_assert_cmpstr(gsurf_view_get_container_id(moved), ==, "media");
	g_assert_true(gsurf_view_get_opener(moved) == tab);
	g_assert_true(gsurf_window_get_active_view(fx.window) == moved);
	g_assert_true(gsurf_window_get_nth_view(fx.window, 0) == tab);
	wait_loaded(moved, target);

	/* The old tab stayed on its page. */
	wait_loaded(tab, page);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	clear_window(fx.window);
}

/* An iframe of the assigned host loads inside the page; nothing moves. */
static void
test_subframe_stays(void)
{
	g_autofree gchar *page = url("127.0.0.1", "/frame");
	GsurfView *tab;
	guint i;

	if (!setup())
		return;
	clear_window(fx.window);
	frame_requests = 0;

	tab = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(tab), page);
	for (i = 0; i < 200 && frame_requests == 0; i++)
		gsurf_webkit_test_spin(25);
	g_assert_cmpuint(frame_requests, >=, 1);
	/* Give a (wrong) reopen every chance to run. */
	gsurf_webkit_test_spin(300);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 1);
	g_assert_true(gsurf_window_get_nth_view(fx.window, 0) == tab);
	g_assert_null(gsurf_view_get_container_id(tab));
	wait_loaded(tab, page);
	clear_window(fx.window);
}

static gboolean
act(GsurfView *view, GsurfAction action)
{
	return gsurf_module_manager_dispatch_action(gsurf_module_manager_get_default(),
		view, action);
}

static void
test_actions(void)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	g_autofree gchar *page = url("127.0.0.1", "/page");
	GsurfContainer *temp;
	GsurfView *base;
	GsurfView *view;
	GsurfView *next;
	GsurfView *other;

	if (!setup())
		return;
	clear_window(fx.window);

	/* container-new-temp: a new active tab, last, in a fresh temporary
	 * container with temp_color, on new_view_uri. */
	base = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(base), page);
	g_assert_true(act(base, GSURF_ACTION_CONTAINER_NEW_TEMP));
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	view = gsurf_window_get_nth_view(fx.window, 1);
	g_assert_true(gsurf_window_get_active_view(fx.window) == view);
	temp = gsurf_container_registry_lookup(registry, gsurf_view_get_container_id(view));
	g_assert_nonnull(temp);
	g_assert_true(gsurf_container_get_temporary(temp));
	g_assert_cmpstr(gsurf_container_get_color(temp), ==, "#89b4fa");
	wait_loaded(view, "about:blank");

	/* container-reopen-next on a child tab in the middle: default ->
	 * Media -> Work -> temporary -> default, same place, same opener,
	 * old tab closed, same page. */
	other = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_window_move_view(fx.window, other, 2);
	view = gsurf_view_new_full(base, GSURF_CONTAINER_DEFAULT, page, FALSE);
	gsurf_window_insert_view(fx.window, view, 1);
	g_object_unref(view);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), page);

	{
		static const gchar *const cycle[] = { "media", "work", "tmp-", NULL };
		guint i;

		for (i = 0; i < G_N_ELEMENTS(cycle); i++) {
			gpointer weak = view;
			const gchar *id;

			g_object_add_weak_pointer(G_OBJECT(view), &weak);
			g_assert_true(act(view, GSURF_ACTION_CONTAINER_REOPEN_NEXT));
			next = gsurf_window_get_nth_view(fx.window, 1);
			g_assert_true(next != view);
			g_assert_true(gsurf_view_get_opener(next) == base);
			g_assert_true(gsurf_window_get_active_view(fx.window) == next);
			g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 4);
			id = gsurf_view_get_container_id(next);
			if (cycle[i] == NULL)
				g_assert_null(id);
			else
				g_assert_true(g_str_has_prefix(id, cycle[i]));
			wait_loaded(next, page);
			gsurf_webkit_test_spin(50);
			g_assert_null(weak);
			view = next;
		}
	}
	clear_window(fx.window);
}

/* The tabs module, loading it if no earlier case did (cases run in any
 * order; loading the .so twice would add a second tabs module). */
static GsurfModule *
tabs_module(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autofree gchar *so = NULL;
	g_autoptr(GError) error = NULL;
	GsurfModule *tabs = gsurf_module_manager_get_module(mgr, "tabs");

	if (tabs != NULL)
		return tabs;
	so = gsurf_webkit_test_module_path("tabs");
	if (!g_file_test(so, G_FILE_TEST_EXISTS))
		return NULL;
	tabs = gsurf_module_manager_load_module(mgr, so, &error);
	g_assert_no_error(error);
	return tabs;
}

/* The tabs module opens new and reopened tabs with their URI as the
 * container placement hint, so a tab for an assigned host is created
 * straight in its container: no reassignment, no request from the
 * wrong jar. The tabs cases deactivate the module when they end, so the
 * other cases see no tab tree whatever the order. */
static void
test_tabs_reopen_uses_hint(void)
{
	g_autofree gchar *page = url("localhost", "/page");
	GsurfModule *tabs;
	GsurfView *base;
	GsurfView *media;
	GsurfView *reopened;

	if (!setup())
		return;
	tabs = tabs_module();
	if (tabs == NULL) {
		g_test_skip("tabs.so not built");
		return;
	}
	clear_window(fx.window);
	g_assert_true(gsurf_module_activate(tabs));

	base = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(base), "about:blank");
	media = add_tab(fx.window, "media", page);
	gsurf_webkit_test_load(gsurf_webkit_test_native(media), page);
	g_assert_cmpstr(gsurf_view_get_container_id(media), ==, "media");

	/* Close the Media tab through tabs (it remembers the URI), then
	 * reopen: the new view is in Media the moment it exists. */
	gsurf_window_set_active_view(fx.window, media);
	g_assert_true(act(media, GSURF_ACTION_TAB_CLOSE));
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 1);
	g_assert_true(act(base, GSURF_ACTION_TAB_REOPEN));
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	reopened = gsurf_window_get_active_view(fx.window);
	g_assert_true(reopened != base);
	g_assert_cmpstr(gsurf_view_get_container_id(reopened), ==, "media");
	g_assert_cmpstr(gsurf_view_get_initial_uri(reopened), ==, page);

	/* And it stays: the containers module has nothing to move. */
	wait_loaded(reopened, page);
	gsurf_webkit_test_spin(100);
	g_assert_true(gsurf_window_get_active_view(fx.window) == reopened);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);

	gsurf_module_deactivate(tabs);
	clear_window(fx.window);
}

/* Close @view with the tabs module, then reopen it; returns the new tab. */
static GsurfView *
close_and_reopen(GsurfView *base, GsurfView *view)
{
	gsurf_window_set_active_view(fx.window, view);
	g_assert_true(act(view, GSURF_ACTION_TAB_CLOSE));
	g_assert_true(act(base, GSURF_ACTION_TAB_REOPEN));
	g_assert_true(gsurf_window_get_active_view(fx.window) != base);
	return gsurf_window_get_active_view(fx.window);
}

/* tab-reopen goes back to the container the tab was in: also against the
 * host rules, and into a temporary container that is still in its cleanup
 * delay (its cookies are). A container that is gone gives a new temporary
 * one, with a message; never the default jar, nor the host's rule. */
static void
test_tabs_reopen_container(void)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	g_autofree gchar *page = url("localhost", "/page");
	g_autofree gchar *other = url("127.0.0.1", "/page");
	g_autofree gchar *set = url("127.0.0.1", "/set");
	g_autofree gchar *get = url("127.0.0.1", "/get");
	g_autofree gchar *temp = NULL;
	g_autofree gchar *seen = NULL;
	GsurfModule *tabs;
	GsurfView *base;
	GsurfView *view;
	guint i;

	if (!setup())
		return;
	tabs = tabs_module();
	if (tabs == NULL) {
		g_test_skip("tabs.so not built");
		return;
	}
	clear_window(fx.window);
	g_assert_true(gsurf_module_activate(tabs));
	base = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(base), "about:blank");

	/* 1. In Work, on a host the rules give to Media; and in the default
	 *    container on that host. Both come back where they were. */
	view = add_tab(fx.window, "work", page);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), page);
	view = close_and_reopen(base, view);
	g_assert_cmpstr(gsurf_view_get_container_id(view), ==, "work");
	wait_loaded(view, page);
	view = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, page);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), page);
	view = close_and_reopen(base, view);
	g_assert_null(gsurf_view_get_container_id(view));
	wait_loaded(view, page);
	gsurf_webkit_test_spin(100);
	g_assert_true(gsurf_window_get_active_view(fx.window) == view);

	/* 2. A temporary container within its delay: the same jar. */
	gsurf_container_registry_set_temp_cleanup_delay(registry, 60);
	view = add_tab(fx.window, GSURF_CONTAINER_TEMPORARY, set);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), set);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), get);
	temp = g_strdup(gsurf_view_get_container_id(view));
	g_assert_nonnull(temp);
	view = close_and_reopen(base, view);
	g_assert_cmpstr(gsurf_view_get_container_id(view), ==, temp);
	wait_loaded(view, get);
	seen = gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
		"document.getElementById('c').textContent");
	g_assert_cmpstr(seen, ==, "jar=filled");

	/* 3. Cleaned up meanwhile: another temporary container. */
	gsurf_container_registry_set_temp_cleanup_delay(registry, 0);
	g_assert_true(act(view, GSURF_ACTION_TAB_CLOSE));
	for (i = 0; i < 200 && gsurf_container_registry_lookup(registry, temp) != NULL; i++)
		gsurf_webkit_test_spin(25);
	g_assert_null(gsurf_container_registry_lookup(registry, temp));
	g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "*is gone*temporary container*");
	g_assert_true(act(base, GSURF_ACTION_TAB_REOPEN));
	g_test_assert_expected_messages();
	view = gsurf_window_get_active_view(fx.window);
	g_assert_true(g_str_has_prefix(gsurf_view_get_container_id(view), "tmp-"));
	g_assert_cmpstr(gsurf_view_get_container_id(view), !=, temp);
	wait_loaded(view, get);

	/* 4. A named container removed since, on the host Media's rule takes:
	 *    a temporary one too, and it stays there. */
	g_assert_nonnull(gsurf_container_registry_define(registry, "gone", "Gone", NULL, NULL));
	view = add_tab(fx.window, "gone", page);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), page);
	g_assert_true(act(view, GSURF_ACTION_TAB_CLOSE));
	gsurf_webkit_test_spin(50);
	g_assert_true(gsurf_container_registry_undefine(registry, "gone", NULL));
	g_test_expect_message(NULL, G_LOG_LEVEL_MESSAGE, "*Container Gone is gone*");
	g_assert_true(act(base, GSURF_ACTION_TAB_REOPEN));
	g_test_assert_expected_messages();
	view = gsurf_window_get_active_view(fx.window);
	g_assert_true(g_str_has_prefix(gsurf_view_get_container_id(view), "tmp-"));
	wait_loaded(view, page);
	gsurf_webkit_test_spin(100);
	g_assert_true(gsurf_window_get_active_view(fx.window) == view);
	(void)other;

	gsurf_module_deactivate(tabs);
	clear_window(fx.window);
}

/* A discarded tab that was put in Work on Media's host wakes where it
 * was: the host rules do not take its page to a new tab in Media (which
 * left this one blank). A navigation asked for while it wakes is judged
 * as ever. */
static void
test_waking_stays(void)
{
	g_autofree gchar *page = url("localhost", "/page");
	g_autofree gchar *free_page = url("127.0.0.1", "/page");
	g_autofree gchar *set = url("localhost", "/set");
	g_autoptr(GError) error = NULL;
	GsurfView *front;
	GsurfView *view;
	GsurfView *moved;
	guint i;

	if (!setup())
		return;
	clear_window(fx.window);
	view = add_tab(fx.window, "work", page);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), page);
	front = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(front), "about:blank");

	/* 1. Discard, and show it again. */
	g_assert_true(gsurf_view_discard(view, 0, 0, &error));
	g_assert_no_error(error);
	wait_loaded(view, "about:blank");
	gsurf_window_set_active_view(fx.window, view);
	g_assert_true(gsurf_view_get_waking(view));
	wait_loaded(view, page);
	gsurf_webkit_test_spin(100);
	g_assert_false(gsurf_view_get_waking(view));
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	g_assert_true(gsurf_window_get_active_view(fx.window) == view);
	g_assert_cmpstr(gsurf_view_get_container_id(view), ==, "work");

	/* 2. A tab on a free host, woken and sent to Media's host at once:
	 *    that is a navigation, and moves. */
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), free_page);
	gsurf_window_set_active_view(fx.window, front);
	g_assert_true(gsurf_view_discard(view, 0, 0, &error));
	g_assert_no_error(error);
	wait_loaded(view, "about:blank");
	gsurf_window_set_active_view(fx.window, view);
	g_assert_true(gsurf_view_get_waking(view));
	gsurf_view_load_uri(view, set);
	g_assert_false(gsurf_view_get_waking(view));
	for (i = 0; i < 200 && gsurf_window_get_active_view(fx.window) == view; i++)
		gsurf_webkit_test_spin(25);
	moved = gsurf_window_get_active_view(fx.window);
	g_assert_true(moved != view);
	g_assert_cmpstr(gsurf_view_get_container_id(moved), ==, "media");
	wait_loaded(moved, set);
	clear_window(fx.window);
}

/* --- Tab context menu --- */

/* The sidebar row (the widget with the "gsurf-tab-row" class) of the
 * view with @id, searching the widget tree under @root. */
static GtkWidget *
find_row(GtkWidget *root, guint64 id)
{
	guint64 *wid = g_object_get_data(G_OBJECT(root), "gsurf-tab-view-id");
	GtkWidget *found = NULL;

#ifdef GSURF_BACKEND_GTK4
	if (wid != NULL && *wid == id && gtk_widget_has_css_class(root, "gsurf-tab-row"))
		return root;
	{
		GtkWidget *child;

		for (child = gtk_widget_get_first_child(root); child != NULL && found == NULL;
		     child = gtk_widget_get_next_sibling(child))
			found = find_row(child, id);
	}
#else
	if (wid != NULL && *wid == id &&
	    gtk_style_context_has_class(gtk_widget_get_style_context(root), "gsurf-tab-row"))
		return root;
	if (GTK_IS_CONTAINER(root)) {
		g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(root));
		GList *l;

		for (l = children; l != NULL && found == NULL; l = l->next)
			found = find_row(l->data, id);
	}
#endif
	return found;
}

/* Right-click @view's sidebar row (once it is on screen), as the user
 * does: the GTK4 gesture or the GTK3 button-press handler for button 3. */
static void
right_click(GsurfView *view)
{
	GtkWidget *toplevel = gsurf_window_get_native_widget(fx.window);
	GtkWidget *row = NULL;
	guint i;

	for (i = 0; i < 200; i++) {
		row = find_row(toplevel, gsurf_view_get_id(view));
		if (row != NULL && gtk_widget_get_mapped(row))
			break;
		gsurf_webkit_test_spin(25);
	}
	g_assert_nonnull(row);
	g_assert_true(gtk_widget_get_mapped(row));
#ifdef GSURF_BACKEND_GTK4
	{
		g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(row);
		GtkEventController *found = NULL;
		GtkWidget *title;
		graphene_rect_t bounds;

		for (i = 0; i < g_list_model_get_n_items(controllers) && found == NULL; i++) {
			g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);

			if (g_strcmp0(gtk_event_controller_get_name(c), "gsurf-chrome-click-3") == 0)
				found = c; /* still owned by the row */
		}
		g_assert_nonnull(found);
		/* Press on the title, as a user would: the row ignores presses
		 * that land on its own buttons (twisty, close). */
		for (title = gtk_widget_get_first_child(row); title != NULL;
		     title = gtk_widget_get_next_sibling(title)) {
			if (g_strcmp0(gtk_widget_get_name(title), "gsurf-tab-title") == 0)
				break;
		}
		g_assert_nonnull(title);
		/* Mapped is not laid out: wait for the title to get its size. */
		for (i = 0; i < 200 && gtk_widget_get_width(title) == 0; i++)
			gsurf_webkit_test_spin(25);
		g_assert_true(gtk_widget_compute_bounds(title, row, &bounds));
		g_assert_cmpfloat(bounds.size.width, >, 0);
		g_signal_emit_by_name(found, "pressed", 1,
			(gdouble)(bounds.origin.x + bounds.size.width / 2),
			(gdouble)(bounds.origin.y + bounds.size.height / 2));
	}
#else
	{
		GdkEvent *event = gdk_event_new(GDK_BUTTON_PRESS);
		gboolean handled = FALSE;

		event->button.button = 3;
		g_signal_emit_by_name(row, "button-press-event", event, &handled);
		gdk_event_free(event);
		g_assert_true(handled);
	}
#endif
}

/* Every label of @model in order, "|"-terminated; a submenu's labels
 * are bracketed after its own. */
static void
append_labels(GMenuModel *model, GString *out)
{
	gint i;

	for (i = 0; i < g_menu_model_get_n_items(model); i++) {
		g_autofree gchar *label = NULL;
		g_autoptr(GMenuModel) section = NULL;
		g_autoptr(GMenuModel) submenu = NULL;

		if (g_menu_model_get_item_attribute(model, i, G_MENU_ATTRIBUTE_LABEL, "s", &label))
			g_string_append_printf(out, "%s|", label);
		section = g_menu_model_get_item_link(model, i, G_MENU_LINK_SECTION);
		if (section != NULL)
			append_labels(section, out);
		submenu = g_menu_model_get_item_link(model, i, G_MENU_LINK_SUBMENU);
		if (submenu != NULL) {
			g_string_append_c(out, '[');
			append_labels(submenu, out);
			g_string_append_c(out, ']');
		}
	}
}

/* The labels of the menu last opened by @tabs. */
static gchar *
menu_labels(GsurfModule *tabs)
{
	GMenuModel *model = g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-model");
	GString *out = g_string_new(NULL);

	g_assert_nonnull(model);
	append_labels(model, out);
	return g_string_free(out, FALSE);
}

/* The strip tab button of the view with @id: a widget carrying its id
 * under the widget named "gsurf-tab-strip" that has a right-click
 * handler (the close button next to it has none). */
static GtkWidget *
find_strip_tab(GtkWidget *root, guint64 id, gboolean in_strip)
{
	guint64 *wid = g_object_get_data(G_OBJECT(root), "gsurf-tab-view-id");
	GtkWidget *found = NULL;

	if (g_strcmp0(gtk_widget_get_name(root), "gsurf-tab-strip") == 0)
		in_strip = TRUE;
#ifdef GSURF_BACKEND_GTK4
	if (in_strip && wid != NULL && *wid == id) {
		g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(root);
		guint i;

		for (i = 0; i < g_list_model_get_n_items(controllers); i++) {
			g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);

			if (g_strcmp0(gtk_event_controller_get_name(c), "gsurf-chrome-click-3") == 0)
				return root;
		}
	}
	{
		GtkWidget *child;

		for (child = gtk_widget_get_first_child(root); child != NULL && found == NULL;
		     child = gtk_widget_get_next_sibling(child))
			found = find_strip_tab(child, id, in_strip);
	}
#else
	if (in_strip && wid != NULL && *wid == id &&
	    g_object_get_data(G_OBJECT(root), "gsurf-chrome-click-func-3") != NULL)
		return root;
	if (GTK_IS_CONTAINER(root)) {
		g_autoptr(GList) children = gtk_container_get_children(GTK_CONTAINER(root));
		GList *l;

		for (l = children; l != NULL && found == NULL; l = l->next)
			found = find_strip_tab(l->data, id, in_strip);
	}
#endif
	return found;
}

/* Right-click @view's tab in the strip (once it is on screen). */
static void
right_click_strip(GsurfView *view)
{
	GtkWidget *toplevel = gsurf_window_get_native_widget(fx.window);
	GtkWidget *tab = NULL;
	guint i;

	for (i = 0; i < 200; i++) {
		tab = find_strip_tab(toplevel, gsurf_view_get_id(view), FALSE);
		if (tab != NULL && gtk_widget_get_mapped(tab))
			break;
		gsurf_webkit_test_spin(25);
	}
	g_assert_nonnull(tab);
	g_assert_true(gtk_widget_get_mapped(tab));
#ifdef GSURF_BACKEND_GTK4
	{
		g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(tab);

		for (i = 0; i < g_list_model_get_n_items(controllers); i++) {
			g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);

			if (g_strcmp0(gtk_event_controller_get_name(c), "gsurf-chrome-click-3") == 0) {
				g_signal_emit_by_name(c, "pressed", 1, 2.0, 2.0);
				break;
			}
		}
	}
#else
	{
		GdkEvent *event = gdk_event_new(GDK_BUTTON_PRESS);
		gboolean handled = FALSE;

		event->button.button = 3;
		g_signal_emit_by_name(tab, "button-press-event", event, &handled);
		gdk_event_free(event);
		g_assert_true(handled);
	}
#endif
}

/* The string state of the menu's "container" action. */
static gchar *
menu_container_state(GActionGroup *actions)
{
	g_autoptr(GVariant) state = g_action_group_get_action_state(actions, "container");

	return g_variant_dup_string(state, NULL);
}

#define MENU_WITH_CHILDREN \
	"Reload Tab|Duplicate Tab|Reopen in Container|" \
	"[Default|Media|Work|New Temporary Container|]" \
	"Collapse Tree|Close Children|Close Tab|"
#define MENU_LEAF \
	"Reload Tab|Duplicate Tab|Reopen in Container|" \
	"[Default|Media|Work|New Temporary Container|]Close Tab|"

/* Right click on a tab in the tree sidebar: the menu offers the
 * containers and the tree actions that apply; reopening in another
 * container (from the menu, or with container-reopen-next) replaces the
 * tab in place and keeps its children under it; Duplicate opens a child
 * copy in the same container; Close Children closes the subtree; Close
 * is disabled on the last tab. */
static void
test_tabs_context_menu(void)
{
	g_autofree gchar *page = url("127.0.0.1", "/page");
	g_autofree gchar *labels = NULL;
	g_autofree gchar *state = NULL;
	GActionGroup *actions;
	GsurfModule *tabs;
	GsurfView *base;
	GsurfView *child;
	GsurfView *fresh;
	GsurfView *next;
	GsurfView *copy;
	gpointer weak;
	guint i;

	if (!setup())
		return;
	tabs = tabs_module();
	if (tabs == NULL) {
		g_test_skip("tabs.so not built");
		return;
	}
	clear_window(fx.window);
	g_assert_true(gsurf_module_activate(tabs));
	actions = g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-actions");
	g_assert_nonnull(actions);

	/* 1. [base, child of base], the sidebar on screen. */
	base = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(base), page);
	child = gsurf_view_new_full(base, GSURF_CONTAINER_DEFAULT, page, FALSE);
	gsurf_window_add_view(fx.window, child);
	g_object_unref(child);
	gsurf_webkit_test_load(gsurf_webkit_test_native(child), page);
	gsurf_window_set_active_view(fx.window, base);
	gsurf_window_present(fx.window);
	g_assert_true(act(base, GSURF_ACTION_TAB_SIDEBAR_TOGGLE));

	/* 2. The parent's menu: containers, tree actions, a real menu. */
	right_click(base);
	labels = menu_labels(tabs);
	g_assert_cmpstr(labels, ==, MENU_WITH_CHILDREN);
	g_assert_nonnull(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));
	state = menu_container_state(actions);
	g_assert_cmpstr(state, ==, GSURF_CONTAINER_DEFAULT);
	g_assert_true(g_action_group_get_action_enabled(actions, "close"));

	/* 3. Reopen in Media: same place, active, the child still its
	 *    child, the old tab gone. */
	weak = base;
	g_object_add_weak_pointer(G_OBJECT(base), &weak);
	g_action_group_activate_action(actions, "container", g_variant_new_string("media"));
	fresh = gsurf_window_get_nth_view(fx.window, 0);
	g_assert_true(fresh != weak || weak == NULL);
	g_assert_cmpstr(gsurf_view_get_container_id(fresh), ==, "media");
	g_assert_true(gsurf_window_get_active_view(fx.window) == fresh);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	g_assert_true(gsurf_window_get_nth_view(fx.window, 1) == child);
	wait_loaded(fresh, page);
	for (i = 0; i < 100 && weak != NULL; i++)
		gsurf_webkit_test_spin(20);
	g_assert_null(weak);
	right_click(fresh);
	g_clear_pointer(&labels, g_free);
	labels = menu_labels(tabs);
	g_assert_cmpstr(labels, ==, MENU_WITH_CHILDREN);
	g_clear_pointer(&state, g_free);
	state = menu_container_state(actions);
	g_assert_cmpstr(state, ==, "media");

	/* 4. container-reopen-next (Ctrl+Alt+c) keeps the children too. */
	g_assert_true(act(fresh, GSURF_ACTION_CONTAINER_REOPEN_NEXT));
	next = gsurf_window_get_nth_view(fx.window, 0);
	g_assert_cmpstr(gsurf_view_get_container_id(next), ==, "work");
	g_assert_true(gsurf_window_get_nth_view(fx.window, 1) == child);
	wait_loaded(next, page);
	right_click(next);
	g_clear_pointer(&labels, g_free);
	labels = menu_labels(tabs);
	g_assert_cmpstr(labels, ==, MENU_WITH_CHILDREN);

	/* 5. Duplicate the child: a child copy in the child's container,
	 *    right after it, active. */
	right_click(child);
	g_clear_pointer(&labels, g_free);
	labels = menu_labels(tabs);
	g_assert_cmpstr(labels, ==, MENU_LEAF);
	g_action_group_activate_action(actions, "duplicate", NULL);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 3);
	copy = gsurf_window_get_nth_view(fx.window, 2);
	g_assert_true(gsurf_window_get_active_view(fx.window) == copy);
	g_assert_true(gsurf_view_get_opener(copy) == child);
	g_assert_null(gsurf_view_get_container_id(copy));
	wait_loaded(copy, page);

	/* 6. Close Children on the top tab closes the whole subtree. */
	right_click(next);
	g_action_group_activate_action(actions, "close-children", NULL);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 1);
	g_assert_true(gsurf_window_get_nth_view(fx.window, 0) == next);

	/* 7. The last tab cannot be closed from the menu. */
	right_click(next);
	g_clear_pointer(&labels, g_free);
	labels = menu_labels(tabs);
	g_assert_cmpstr(labels, ==, MENU_LEAF);
	g_assert_false(g_action_group_get_action_enabled(actions, "close"));
	g_action_group_activate_action(actions, "close", NULL);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 1);

	g_assert_true(act(next, GSURF_ACTION_TAB_SIDEBAR_TOGGLE));
	gsurf_module_deactivate(tabs);
	g_assert_null(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-actions"));
	g_assert_null(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));
	clear_window(fx.window);
}

/* The strip's context menu survives the strip being rebuilt under it
 * (#502): on GTK4 the popover hangs off the strip's box, which
 * strip_rebuild() clears, so closing a tab from the menu freed the
 * popover and the next right click unparented freed memory. */
static void
test_tabs_strip_menu_rebuild(void)
{
	GActionGroup *actions;
	GsurfModule *tabs;
	GsurfView *a;
	GsurfView *b;
	GsurfView *c;

	if (!setup())
		return;
	tabs = tabs_module();
	if (tabs == NULL) {
		g_test_skip("tabs.so not built");
		return;
	}
	clear_window(fx.window);
	g_assert_true(gsurf_module_activate(tabs));
	actions = g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-actions");
	g_assert_nonnull(actions);

	a = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	b = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	c = add_tab(fx.window, GSURF_CONTAINER_DEFAULT, NULL);
	gsurf_window_set_active_view(fx.window, a);
	gsurf_window_present(fx.window);

	/* Close and Reload from the menu both rebuild the strip. */
	right_click_strip(c);
	g_assert_nonnull(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));
	g_action_group_activate_action(actions, "close", NULL);
	g_assert_cmpuint(gsurf_window_get_n_views(fx.window), ==, 2);
	gsurf_webkit_test_spin(50);
	right_click_strip(b);
	g_assert_nonnull(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));
	g_action_group_activate_action(actions, "reload", NULL);
	gsurf_webkit_test_spin(50);
	right_click_strip(a);
	g_assert_nonnull(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));
	right_click_strip(b);
	g_assert_nonnull(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));

	gsurf_module_deactivate(tabs);
	g_assert_null(g_object_get_data(G_OBJECT(tabs), "gsurf-tabs-menu-widget"));
	clear_window(fx.window);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-containers-module-gui-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	gint result;

	/* Keep container profiles out of the user's real data directory. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);
	/* The loopback server starts before any case, so the port is known
	 * to the URLs a case builds before its setup() (a case run alone
	 * with -p would otherwise load port 0). */
	fx.server = soup_server_new(NULL, NULL);
	soup_server_add_handler(fx.server, NULL, serve, NULL, NULL);
	port = gsurf_webkit_test_listen(fx.server);
	g_test_add_func("/gsurf/containers-module/webkit/typed-address-moves",
		test_typed_address_moves);
	g_test_add_func("/gsurf/containers-module/webkit/main-frame-script-moves",
		test_main_frame_script_moves);
	g_test_add_func("/gsurf/containers-module/webkit/subframe-stays", test_subframe_stays);
	g_test_add_func("/gsurf/containers-module/webkit/actions", test_actions);
	g_test_add_func("/gsurf/containers-module/webkit/tabs-reopen-uses-hint",
		test_tabs_reopen_uses_hint);
	g_test_add_func("/gsurf/containers-module/webkit/tabs-reopen-container",
		test_tabs_reopen_container);
	g_test_add_func("/gsurf/containers-module/webkit/waking-stays", test_waking_stays);
	g_test_add_func("/gsurf/containers-module/webkit/tabs-context-menu",
		test_tabs_context_menu);
	g_test_add_func("/gsurf/containers-module/webkit/tabs-strip-menu-rebuild",
		test_tabs_strip_menu_rebuild);
	result = g_test_run();
	/* The window, application and module stay alive until exit: the
	 * default module manager outlives the test functions. */
	g_clear_object(&fx.server);
	gsurf_test_rmtree(home);
	return result;
}
