/*
 * test-site-settings-webkit.c - Per-site settings in a real WebKit view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Drives WebKit views (GTK3/4.1 or GTK4/6.0) in a real window against a
 * loopback HTTP server reachable as 127.0.0.1 and as localhost (two
 * sites), with a #GsurfSiteSettings store as the default one, the way the
 * gsurf binary sets it up:
 *   - javascript: false (config `sites:`) runs no page script: the page's
 *     beacon request never arrives and its title stays; the other site
 *     runs it;
 *   - images: false loads no image;
 *   - user_agent is the request's User-Agent, a preset name resolved;
 *   - dark_mode (with the dark_mode module) and zoom apply at once when
 *     changed at run time;
 *   - site-toggle-javascript at run time reloads the tab without
 *     scripts, is written to site-settings.yaml, and a new store and view
 *     (a restart) still run none;
 *   - a page's own navigation (a link, location=, a redirect, history)
 *     gets the settings of the site it leads to, both ways; a subframe, a
 *     target=_blank link, a 204, a download, a failed or refused load
 *     leave the page's as they are.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

static guint16 server_port;

/* What the server saw, per host ("127.0.0.1", "localhost"). */
static GHashTable *beacons;      /* host -> GUINT count of /beacon */
static GHashTable *images;       /* host -> GUINT count of /img.png */
static gchar *last_agent;        /* User-Agent of the last /page */
static SoupServerMessage *held;  /* the /hang request not answered yet */

/* A 1x1 transparent PNG. */
static const guchar png[] = {
	0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44,
	0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f,
	0x15, 0xc4, 0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x60,
	0x00, 0x02, 0x00, 0x00, 0x05, 0x00, 0x01, 0xe9, 0xfa, 0xdc, 0xd8, 0x00, 0x00, 0x00, 0x00,
	0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82
};

static void
count(GHashTable *table, const gchar *host)
{
	guint n = GPOINTER_TO_UINT(g_hash_table_lookup(table, host));

	g_hash_table_replace(table, g_strdup(host), GUINT_TO_POINTER(n + 1));
}

static guint
seen(GHashTable *table, const gchar *host)
{
	return GPOINTER_TO_UINT(g_hash_table_lookup(table, host));
}

/* /page: a title, an image and a script that changes the title and asks
 * for /beacon; /img.png, /beacon: counted. */
static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	const gchar *host = g_uri_get_host(soup_server_message_get_uri(msg));
	static const gchar page[] =
		"<!DOCTYPE html><html><head><title>plain</title></head>"
		"<body style='background:#fff;color:#000'><p>text</p>"
		"<img id=i src='/img.png' width=4 height=4>"
		"<script>document.title = 'ran'; fetch('/beacon');</script>"
		"</body></html>";

	(void)server;
	(void)data;
	/* /to?HOST redirects to HOST's /page, /to-hang to its /hang; /none has no content; /file is
	 * a download; /hang waits for release_held(). */
	if (g_str_equal(path, "/to") || g_str_equal(path, "/to-hang")) {
		const gchar *target = g_uri_get_query(soup_server_message_get_uri(msg));
		g_autofree gchar *location = g_strdup_printf("http://%s:%u/%s", target, server_port,
			g_str_equal(path, "/to") ? "page" : "hang");

		soup_server_message_set_redirect(msg, 302, location);
		return;
	}
	if (g_str_equal(path, "/none")) {
		soup_server_message_set_status(msg, 204, NULL);
		return;
	}
	soup_server_message_set_status(msg, 200, NULL);
	if (g_str_equal(path, "/hang")) {
		held = g_object_ref(msg);
		soup_server_message_pause(msg);
		return;
	}
	if (g_str_equal(path, "/file")) {
		soup_server_message_set_response(msg, "application/octet-stream", SOUP_MEMORY_STATIC,
			"data", 4);
		return;
	}
	(void)query;
	if (g_str_equal(path, "/img.png")) {
		count(images, host);
		soup_server_message_set_response(msg, "image/png", SOUP_MEMORY_STATIC,
			(const gchar *)png, sizeof png);
		return;
	}
	if (g_str_equal(path, "/beacon")) {
		count(beacons, host);
		soup_server_message_set_response(msg, "text/plain", SOUP_MEMORY_STATIC, "ok", 2);
		return;
	}
	/* /coop: the page in a browsing context group of its own, which
	 * makes WebKit change the web process on both toolkits. */
	if (g_str_equal(path, "/coop")) {
		SoupMessageHeaders *headers = soup_server_message_get_response_headers(msg);

		soup_message_headers_append(headers, "Cross-Origin-Opener-Policy", "same-origin");
		soup_message_headers_append(headers, "Cross-Origin-Embedder-Policy",
			"require-corp");
	}
	g_free(last_agent);
	last_agent = g_strdup(soup_message_headers_get_one(
		soup_server_message_get_request_headers(msg), "User-Agent"));
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, page,
		sizeof page - 1);
}

static gchar *
url(const gchar *host, const gchar *path)
{
	return g_strdup_printf("http://%s:%u%s", host, server_port, path);
}

/* ------------------------------------------------------------------ */
/* The host: an application with a window, a store, modules            */
/* ------------------------------------------------------------------ */

typedef struct {
	gchar              *dir;
	gchar              *file;     /* site-settings.yaml */
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfWindow        *window;
	GsurfSiteSettings  *store;
	GsurfModuleManager *mgr;      /* the default manager */
} Host;

/* A store on @host's file, loaded, the default one. */
static void
host_store(Host *host)
{
	g_autoptr(GError) error = NULL;

	g_clear_object(&host->store);
	host->store = gsurf_site_settings_new(host->file);
	gsurf_site_settings_set_config(host->store, host->config);
	g_assert_true(gsurf_site_settings_load(host->store, &error));
	g_assert_no_error(error);
	gsurf_site_settings_set_default(host->store);
}

/* The application, a presented window, the default config @yaml, the
 * store, and @modules (NULL-terminated, may be empty) on the default
 * manager. FALSE (skipped) without a display or a module. */
static gboolean
host_init(Host *host, const gchar *const *modules, const gchar *yaml)
{
	g_autoptr(GError) error = NULL;
	guint i;

	memset(host, 0, sizeof(*host));
	if (!gsurf_webkit_test_init())
		return FALSE;
	for (i = 0; modules[i] != NULL; i++) {
		g_autofree gchar *so = gsurf_webkit_test_module_path(modules[i]);

		if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
			g_test_skip("a module this test needs is not built");
			return FALSE;
		}
	}
	host->dir = g_dir_make_tmp("gsurf-site-settings-gui-XXXXXX", NULL);
	host->file = g_build_filename(host->dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	host->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(host->config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(host->config);
	host_store(host);

	host->app = gsurf_application_new(host->config);
	host->window = gsurf_window_new();
	gsurf_window_set_default_size(host->window, 800, 600);
	gsurf_application_add_window(host->app, host->window);
	host->mgr = gsurf_module_manager_get_default();
	gsurf_module_manager_set_application(host->mgr, host->app);
	gsurf_module_manager_set_config(host->mgr, host->config);
	gsurf_window_present(host->window);
	for (i = 0; modules[i] != NULL; i++) {
		g_autofree gchar *so = gsurf_webkit_test_module_path(modules[i]);

		g_assert_nonnull(gsurf_module_manager_load_module(host->mgr, so, &error));
		g_assert_no_error(error);
	}
	gsurf_module_manager_activate_all(host->mgr);
	return TRUE;
}

static void
host_free(Host *host)
{
	gsurf_webkit_test_spin(50);
	if (host->mgr != NULL) {
		gsurf_module_manager_deactivate_all(host->mgr);
		gsurf_module_manager_set_application(host->mgr, NULL);
	}
	gsurf_site_settings_set_default(NULL);
	gsurf_config_set_default(NULL);
	g_clear_object(&host->store);
	g_clear_object(&host->window);
	g_clear_object(&host->app);
	g_clear_object(&host->config);
	gsurf_webkit_test_spin(50);
	if (host->dir != NULL)
		gsurf_test_rmtree(host->dir);
	g_free(host->dir);
	g_free(host->file);
}

/* Load @uri the way gsurf does (gsurf_view_load_uri(), which applies the
 * site's settings before the request) and wait for it. */
static void
load(GsurfView *view, const gchar *uri)
{
	WebKitWebView *native = gsurf_webkit_test_native(view);
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	gulong handler = g_signal_connect(native, "load-changed",
		G_CALLBACK(gsurf_webkit_test_on_load), loop);
	guint timeout = g_timeout_add_seconds(20, gsurf_webkit_test_deadline, (gpointer)uri);

	gsurf_view_load_uri(view, uri);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_signal_handler_disconnect(native, handler);
}

/* A new tab in the host's window with the modules' scripts, loaded with
 * @host_name's /page and waited for. */
static GsurfView *
open_tab(Host *host, const gchar *host_name)
{
	g_autofree gchar *uri = url(host_name, "/page");
	GsurfView *view = gsurf_view_new();

	gsurf_module_manager_dispatch_inject_scripts(host->mgr, view, NULL);
	gsurf_window_add_view(host->window, view);
	g_object_unref(view);
	gsurf_window_set_active_view(host->window, view);
	load(view, uri);
	return view;
}

/* The page title as the engine reports it (no JavaScript needed). */
static const gchar *
title_of(GsurfView *view)
{
	return webkit_web_view_get_title(gsurf_webkit_test_native(view));
}

/* Let a page's late requests (the beacon) arrive. */
static void
settle(void)
{
	gsurf_webkit_test_spin(400);
}

/* ------------------------------------------------------------------ */
/* Cases                                                               */
/* ------------------------------------------------------------------ */

/* javascript: false in `sites:` runs no script on that site; the other
 * site runs it. */
static void
test_javascript_off(void)
{
	static const gchar *const none[] = { NULL };
	Host host;
	GsurfView *off, *on;

	if (!host_init(&host, none, "sites:\n  127.0.0.1:\n    javascript: false\n"))
		return;
	off = open_tab(&host, "127.0.0.1");
	settle();
	g_assert_cmpstr(title_of(off), ==, "plain");
	g_assert_cmpuint(seen(beacons, "127.0.0.1"), ==, 0);
	g_assert_cmpuint(seen(images, "127.0.0.1"), ==, 1);   /* only scripts are off */

	on = open_tab(&host, "localhost");
	settle();
	g_assert_cmpstr(title_of(on), ==, "ran");
	g_assert_cmpuint(seen(beacons, "localhost"), ==, 1);

	/* The same view going back to the first site: scripts off again. */
	{
		g_autofree gchar *back = url("127.0.0.1", "/page");

		load(on, back);
	}
	settle();
	g_assert_cmpstr(title_of(on), ==, "plain");
	g_assert_cmpuint(seen(beacons, "127.0.0.1"), ==, 0);
	host_free(&host);
}

/* images: false loads no image (a runtime choice this time). */
static void
test_images_off(void)
{
	static const gchar *const none[] = { NULL };
	Host host;
	GsurfView *view;
	guint before;

	if (!host_init(&host, none, "browser:\n  default_zoom: 1.0\n"))
		return;
	g_assert_true(gsurf_site_settings_set(host.store, "localhost", "images", "off", NULL));
	before = seen(images, "localhost");
	view = open_tab(&host, "localhost");
	settle();
	g_assert_cmpuint(seen(images, "localhost"), ==, before);
	g_assert_cmpstr(title_of(view), ==, "ran");
	host_free(&host);
}

/* user_agent: a preset name resolves; a literal is sent as is. */
static void
test_user_agent(void)
{
	static const gchar *const none[] = { NULL };
	Host host;

	if (!host_init(&host, none,
			"modules:\n  useragent:\n    presets:\n      tiny: 'TinyAgent/2.0'\n"
			"sites:\n  '*.0.0.1':\n    user_agent: 'SiteAgent/1.0'\n"))
		return;
	(void)open_tab(&host, "127.0.0.1");
	g_assert_cmpstr(last_agent, ==, "SiteAgent/1.0");
	g_assert_true(gsurf_site_settings_set(host.store, "localhost", "user_agent", "tiny", NULL));
	(void)open_tab(&host, "localhost");
	g_assert_cmpstr(last_agent, ==, "TinyAgent/2.0");
	host_free(&host);
}

/* dark_mode and zoom change an open page at once. */
static void
test_dark_mode_and_zoom(void)
{
	static const gchar *const modules[] = { "dark_mode", NULL };
	g_autofree gchar *filter = NULL;
	g_autoptr(GsurfSiteZoom) zoom = NULL;
	Host host;
	GsurfView *view;
	guint i;

	if (!host_init(&host, modules, "modules:\n  dark_mode:\n    enabled: true\n    mode: off\n"))
		return;
	zoom = gsurf_site_zoom_new(NULL);
	gsurf_site_settings_set_zoom_store(host.store, zoom);
	view = open_tab(&host, "127.0.0.1");
	if (gsurf_webkit_test_display_unusable(gsurf_webkit_test_native(view))) {
		host_free(&host);
		g_test_skip("the test display gives this view no layout (devicePixelRatio)");
		return;
	}
	filter = gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
		"getComputedStyle(document.documentElement).filter");
	g_assert_cmpstr(filter, ==, "none");

	/* 1. dark_mode on for the site: the open page darkens at once. */
	g_assert_true(gsurf_site_settings_set(host.store, "127.0.0.1", "dark_mode", "on", NULL));
	for (i = 0; i < 100; i++) {
		g_clear_pointer(&filter, g_free);
		filter = gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
			"getComputedStyle(document.documentElement).filter");
		if (g_strcmp0(filter, "invert(1) hue-rotate(180deg)") == 0)
			break;
		gsurf_webkit_test_spin(50);
	}
	g_assert_cmpstr(filter, ==, "invert(1) hue-rotate(180deg)");

	/* 2. zoom: kept for the site and given to its open tab. */
	g_assert_true(gsurf_site_settings_set(host.store, "127.0.0.1", "zoom", "1.5", NULL));
	g_assert_cmpuint(gsurf_site_settings_apply_live(host.store, "127.0.0.1", "zoom"), ==, 0);
	g_assert_cmpfloat_with_epsilon(gsurf_view_get_zoom_level(view), 1.5, 0.001);
	g_assert_true(gsurf_site_settings_set(host.store, "127.0.0.1", "zoom", NULL, NULL));
	gsurf_site_settings_apply_live(host.store, "127.0.0.1", "zoom");
	g_assert_cmpfloat_with_epsilon(gsurf_view_get_zoom_level(view), 1.0, 0.001);
	host_free(&host);
}

/* A runtime toggle reloads the tab without scripts and survives a
 * restart of the store and the view. */
static void
test_toggle_persists(void)
{
	static const gchar *const none[] = { NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	Host host;
	GsurfView *view;
	guint before;

	if (!host_init(&host, none, "browser:\n  default_zoom: 1.0\n"))
		return;
	view = open_tab(&host, "localhost");
	settle();
	g_assert_cmpstr(title_of(view), ==, "ran");

	/* 1. The command: kept, the tab reloaded without scripts. */
	before = seen(beacons, "localhost");
	g_assert_true(gsurf_module_manager_execute_command(host.mgr, host.window, view,
		"site-toggle-javascript", &error));
	g_assert_no_error(error);
	gsurf_webkit_test_wait_finished(gsurf_webkit_test_native(view));
	settle();
	g_assert_cmpstr(title_of(view), ==, "plain");
	g_assert_cmpuint(seen(beacons, "localhost"), ==, before);
	g_assert_true(g_file_get_contents(host.file, &text, NULL, NULL));
	g_assert_nonnull(strstr(text, "\"localhost\":\n    javascript: false\n"));

	/* 2. A restart: a new store from the file, a new tab. */
	gsurf_window_remove_view(host.window, view);
	host_store(&host);
	view = open_tab(&host, "localhost");
	settle();
	g_assert_cmpstr(title_of(view), ==, "plain");
	g_assert_cmpuint(seen(beacons, "localhost"), ==, before);

	/* 3. Back on: reloaded with scripts. */
	g_assert_true(gsurf_module_manager_execute_command(host.mgr, host.window, view,
		"site-toggle-javascript", &error));
	gsurf_webkit_test_wait_finished(gsurf_webkit_test_native(view));
	settle();
	g_assert_cmpstr(title_of(view), ==, "ran");
	g_assert_cmpuint(seen(beacons, "localhost"), ==, before + 1);
	host_free(&host);
}

/* Whether the engine runs scripts in @view now (the native switch). */
static gboolean
scripts_on(GsurfView *view)
{
	return webkit_settings_get_enable_javascript(
		webkit_web_view_get_settings(gsurf_webkit_test_native(view)));
}

/* The same for WebGL. */
static gboolean
webgl_on(GsurfView *view)
{
	return webkit_settings_get_enable_webgl(
		webkit_web_view_get_settings(gsurf_webkit_test_native(view)));
}

/* Run @script in @view's page and wait until its host is @host_name and
 * the page is loaded. */
static void
follow(GsurfView *view, const gchar *script, const gchar *host_name)
{
	WebKitWebView *native = gsurf_webkit_test_native(view);
	guint i;

	webkit_web_view_evaluate_javascript(native, script, -1, NULL, NULL, NULL, NULL, NULL);
	for (i = 0; i < 200; i++) {
		g_autofree gchar *site =
			gsurf_site_settings_site_for_uri(gsurf_view_get_committed_uri(view));

		if (g_strcmp0(site, host_name) == 0 && !webkit_web_view_is_loading(native))
			break;
		gsurf_webkit_test_spin(50);
	}
	if (i == 200)
		g_test_message("waited for %s: committed %s, uri %s, loading %d", host_name,
			gsurf_view_get_committed_uri(view), gsurf_view_get_uri(view),
			webkit_web_view_is_loading(native));
	g_assert_cmpuint(i, <, 200);
	settle();
}

/* A link to @host_name's @path, clicked. */
static gchar *
click(const gchar *host_name, const gchar *path)
{
	return g_strdup_printf("(function(){var a=document.createElement('a');"
		"a.href='http://%s:%u%s';document.body.appendChild(a);a.click();})()",
		host_name, server_port, path);
}

#define NAV_YAML \
	"sites:\n  nojs.localhost:\n    javascript: false\n    user_agent: 'NoJs/1.0'\n" \
	"    webgl: true\n  yes.localhost:\n    webgl: false\n"

/* A link in a page, location=, a redirect and history lead to a site
 * with scripts off and away from it again: each page gets its own
 * site's settings before its first script. */
static void
test_page_navigation(void)
{
	static const gchar *const none[] = { NULL };
	g_autofree gchar *link = click("nojs.localhost", "/page");
	g_autofree gchar *coop = click("nojs.localhost", "/coop");
	g_autofree gchar *redirect = click("other.localhost", "/to?nojs.localhost");
	g_autofree gchar *location = g_strdup_printf(
		"location = 'http://nojs.localhost:%u/page'", server_port);
	const gchar *const ways[] = { link, location, redirect, coop };
	Host host;
	GsurfView *view;
	guint i, on;

	if (!host_init(&host, none, NAV_YAML))
		return;
	for (i = 0; i < G_N_ELEMENTS(ways); i++) {
		view = open_tab(&host, "yes.localhost");
		settle();
		g_assert_cmpstr(title_of(view), ==, "ran");
		g_assert_true(scripts_on(view));

		g_test_message("way %u", i);
		/* 1. To the site without scripts. */
		follow(view, ways[i], "nojs.localhost");
		g_assert_cmpstr(title_of(view), ==, "plain");
		g_assert_cmpuint(seen(beacons, "nojs.localhost"), ==, 0);
		g_assert_false(scripts_on(view));

		/* (WebKitGTK 4.1 stays "loading" after a way back from /coop.) */
		if (ways[i] == coop) {
			gsurf_window_remove_view(host.window, view);
			continue;
		}
		g_test_message("way %u: back", i);
		/* 2. Back, and forward again. */
		on = seen(beacons, "yes.localhost");
		gsurf_view_go_back(view);
		follow(view, "", "yes.localhost");
		g_assert_cmpstr(title_of(view), ==, "ran");
		g_assert_true(scripts_on(view));
		g_assert_cmpuint(seen(beacons, "yes.localhost"), >=, on);
		g_test_message("way %u: forward", i);
		follow(view, "history.forward()", "nojs.localhost");
		g_assert_cmpstr(title_of(view), ==, "plain");
		g_assert_cmpuint(seen(beacons, "nojs.localhost"), ==, 0);
		gsurf_window_remove_view(host.window, view);
	}

	/* 3. From the site without scripts, to one with them: a
	 *    typed address redirects there. */
	view = open_tab(&host, "nojs.localhost");
	g_assert_cmpstr(last_agent, ==, "NoJs/1.0");
	{
		g_autofree gchar *uri = url("nojs.localhost", "/to?yes.localhost");

		/* The redirect's target is asked for with its own user agent. */
		load(view, uri);
	}
	settle();
	g_assert_cmpstr(title_of(view), ==, "ran");
	g_assert_cmpstr(last_agent, !=, "NoJs/1.0");
	g_assert_true(scripts_on(view));
	host_free(&host);
}

/* What does not replace the page leaves its settings alone: a subframe
 * on another site, a target=_blank link, loads without a new document. */
static void
test_page_keeps_settings(void)
{
	static const gchar *const none[] = { NULL };
	static const gchar *const paths[] = { "/none", "/file", "/hang" };
	Host host;
	GsurfView *view;
	guint i, n, way;

	if (!host_init(&host, none, NAV_YAML))
		return;
	view = open_tab(&host, "yes.localhost");
	settle();

	/* 1. A subframe, and a link for a new window. */
	{
		g_autofree gchar *frame = g_strdup_printf("(function(){"
			"var f=document.createElement('iframe');f.src='http://nojs.localhost:%u/page';"
			"document.body.appendChild(f);})()", server_port);
		g_autofree gchar *blank = g_strdup_printf("(function(){"
			"var a=document.createElement('a');a.href='http://nojs.localhost:%u/page';"
			"a.target='_blank';document.body.appendChild(a);a.click();})()", server_port);

		follow(view, frame, "yes.localhost");
		g_assert_true(scripts_on(view));
		follow(view, blank, "yes.localhost");
		g_assert_true(scripts_on(view));
	}

	/* 2. Loads that end without a document, the page's own and the
	 *    host's: no content, a download, one that is stopped. */
	for (way = 0; way < 2; way++) {
		for (i = 0; i < G_N_ELEMENTS(paths); i++) {
			g_autofree gchar *script = click("nojs.localhost", paths[i]);
			g_autofree gchar *uri = url("nojs.localhost", paths[i]);

			if (way == 0)
				webkit_web_view_evaluate_javascript(gsurf_webkit_test_native(view),
					script, -1, NULL, NULL, NULL, NULL, NULL);
			else
				gsurf_view_load_uri(view, uri);
			/* 2a. Under way (the server holds it). When the page
			 *     asked, it gets none of the target's rights; what
			 *     the target may not do is off. Then stop. */
			if (g_str_equal(paths[i], "/hang")) {
				for (n = 0; held == NULL && n < 100; n++)
					gsurf_webkit_test_spin(50);
				g_assert_nonnull(held);
				g_assert_cmpint(webgl_on(view), ==, way == 1);
				g_assert_false(scripts_on(view));
				g_assert_cmpstr(gsurf_view_get_committed_uri(view), !=, uri);
				gsurf_view_stop_loading(view);
				settle();
				soup_server_message_unpause(held);
				g_clear_object(&held);
			}
			/* 2b. Over. */
			settle();
			for (n = 0; n < 200 && webkit_web_view_is_loading(
					gsurf_webkit_test_native(view)); n++)
				gsurf_webkit_test_spin(50);
			g_assert_cmpuint(n, <, 200);
			g_test_message("%s, way %u", paths[i], way);
			g_assert_true(scripts_on(view));
			g_assert_false(webgl_on(view));
			g_assert_true(g_str_has_prefix(gsurf_view_get_committed_uri(view),
				"http://yes.localhost:"));
		}
	}
	host_free(&host);
}

/* A page that is on its way to a site with geolocation allowed, through
 * a redirect the target does not answer, asks for the location: it is
 * still the asking page that is judged. */
static void
test_permission_redirect(void)
{
	static const gchar *const none[] = { NULL };
	Host host;
	GsurfView *view;
	WebKitWebView *native;
	g_autofree gchar *script = NULL;
	guint n;

	if (!host_init(&host, none, "sites:\n  maps.localhost:\n    geolocation: allow\n"
	                            "  yes.localhost:\n    geolocation: deny\n"))
		return;
	view = open_tab(&host, "yes.localhost");
	native = gsurf_webkit_test_native(view);
	settle();
	script = g_strdup_printf("location = 'http://yes.localhost:%u/to-hang?maps.localhost'",
		server_port);
	webkit_web_view_evaluate_javascript(native, script, -1, NULL, NULL, NULL, NULL, NULL);
	for (n = 0; held == NULL && n < 100; n++)
		gsurf_webkit_test_spin(50);
	g_assert_nonnull(held);
	g_assert_true(g_str_has_prefix(webkit_web_view_get_uri(native), "http://maps.localhost:"));

	webkit_web_view_evaluate_javascript(native,
		"navigator.geolocation.getCurrentPosition(function(){document.title='position'},"
		"function(e){document.title='error '+e.code})", -1, NULL, NULL, NULL, NULL, NULL);
	for (n = 0; n < 60 && g_str_equal(title_of(view), "ran"); n++)
		gsurf_webkit_test_spin(50);
	g_assert_cmpstr(title_of(view), ==, "error 1");   /* PERMISSION_DENIED */
	gsurf_view_stop_loading(view);
	settle();
	soup_server_message_unpause(held);
	g_clear_object(&held);
	host_free(&host);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-site-settings-webkit-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	g_autoptr(SoupServer) server = NULL;
	gint result;

	/* Keep web data out of the user's directories. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);

	beacons = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	images = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	server_port = gsurf_webkit_test_listen(server);

	g_test_add_func("/gsurf/site-settings/webkit/javascript-off", test_javascript_off);
	g_test_add_func("/gsurf/site-settings/webkit/images-off", test_images_off);
	g_test_add_func("/gsurf/site-settings/webkit/user-agent", test_user_agent);
	g_test_add_func("/gsurf/site-settings/webkit/dark-mode-and-zoom", test_dark_mode_and_zoom);
	g_test_add_func("/gsurf/site-settings/webkit/toggle-persists", test_toggle_persists);
	g_test_add_func("/gsurf/site-settings/webkit/page-navigation", test_page_navigation);
	g_test_add_func("/gsurf/site-settings/webkit/page-keeps-settings",
		test_page_keeps_settings);
	g_test_add_func("/gsurf/site-settings/webkit/permission-redirect",
		test_permission_redirect);
	result = g_test_run();
	g_hash_table_unref(beacons);
	g_hash_table_unref(images);
	g_free(last_agent);
	gsurf_test_rmtree(home);
	return result;
}
