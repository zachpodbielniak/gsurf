/*
 * test-view-source-webkit.c - view-source on a real WebKit page
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real view_source module and a page from a loopback HTTP
 * server whose script rewrites the DOM (and the title) after load, then
 * runs the view-source command as a keymap binding or M-x would:
 *   - gsurf_view_get_source_async() gives the bytes the server sent and
 *     their MIME type, not the rewritten DOM;
 *   - the command opens a child tab (opener = the page's view, made
 *     active) titled "Source: <title>", on about:blank, whose lines are
 *     exactly the served bytes (the mutated DOM nowhere), highlighted
 *     (tag, attribute, value, comment, doctype, entity, JS string and
 *     keyword spans), with no script element, no image and a CSP;
 *   - new_tab: false shows the source in place (no new tab; Back returns
 *     to the page);
 *   - max_bytes caps what is shown and says so;
 *   - a plain-text resource is shown unhighlighted.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

/* The page: every kind of token, a non-ASCII character, and a script
 * that rewrites the whole body and the title once loaded. */
static const gchar fixture[] =
	"<!DOCTYPE html>\n"
	"<html lang=\"en\">\n"
	"<head>\n"
	"  <meta charset=\"utf-8\">\n"
	"  <title>Original</title>\n"
	"  <!-- a comment with <b>markup</b> -->\n"
	"  <style>body { color: #333; }</style>\n"
	"</head>\n"
	"<body class='plain' data-x=1>\n"
	"  <p id=\"greeting\">Caf\xC3\xA9 &amp; cr\xC3\xA8me &lt;3</p>\n"
	"  <script>\n"
	"    const msg = \"rewritten by script\";\n"
	"    window.addEventListener('load', function () {\n"
	"      document.body.innerHTML = '<h1 id=\"mutated\">' + msg + '</h1>';\n"
	"      document.title = 'Mutated';\n"
	"    });\n"
	"  </script>\n"
	"</body>\n"
	"</html>\n";

static const gchar plain_text[] = "just <plain> text & more\nsecond line\n";

static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	(void)server;
	(void)query;
	(void)data;
	soup_server_message_set_status(msg, 200, NULL);
	if (g_str_equal(path, "/plain.txt"))
		soup_server_message_set_response(msg, "text/plain", SOUP_MEMORY_STATIC,
			plain_text, strlen(plain_text));
	else
		soup_server_message_set_response(msg, "text/html; charset=utf-8", SOUP_MEMORY_STATIC,
			fixture, strlen(fixture));
}

/* The test's browser: config, app, window, the page's view, module. */
typedef struct
{
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfWindow        *window;
	GsurfView          *view;
	GsurfModuleManager *mgr;
	GsurfModule        *module;
	gchar              *base;
} H;

static gchar *
eval(GsurfView *view, const gchar *expression)
{
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(view), expression);
}

/* Load the page at @path in the test view and wait until its script has
 * rewritten it (the DOM no longer matches the served bytes) and the view
 * has seen the new title (title-changed arrives on its own schedule). */
static void
load_page(H *h, const gchar *path)
{
	g_autofree gchar *uri = g_strconcat(h->base, path, NULL);
	guint i;

	gsurf_webkit_test_load(gsurf_webkit_test_native(h->view), uri);
	if (g_str_has_suffix(path, ".txt"))
		return;
	for (i = 0; i < 100; i++) {
		g_autofree gchar *done = eval(h->view, "String(!!document.getElementById('mutated'))");

		if (g_strcmp0(done, "true") == 0 &&
		    g_strcmp0(gsurf_view_get_title(h->view), "Mutated") == 0)
			return;
		gsurf_webkit_test_spin(30);
	}
	g_error("the fixture's script never rewrote the page");
}

/* Wait (bounded) until @view shows a finished view-source page titled
 * @title. */
static void
wait_source_page(GsurfView *view, const gchar *title)
{
	g_autofree gchar *state = NULL;
	guint i;

	for (i = 0; i < 200; i++) {
		if (g_strcmp0(gsurf_view_get_title(view), title) == 0) {
			g_clear_pointer(&state, g_free);
			state = eval(view, "document.readyState + ':' + !!document.querySelector('main')");
			if (g_strcmp0(state, "complete:true") == 0)
				return;
		}
		gsurf_webkit_test_spin(30);
	}
	g_error("no view-source page titled '%s' (title '%s', state %s)", title,
		gsurf_view_get_title(view), state);
}

/* The source text a reader sees: every line's text, joined by "\n". */
static gchar *
source_text(GsurfView *view)
{
	return eval(view, "Array.from(document.querySelectorAll('main .l'))"
		".map(function (l) { return l.textContent; }).join('\\n')");
}

/* Run view-source as a binding does, and return the window's views. */
static void
run_view_source(H *h)
{
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_module_manager_execute_command(h->mgr, h->window, h->view,
		"view-source", &error));
	g_assert_no_error(error);
}

/* gsurf_view_get_source_async() straight: the served bytes. */
typedef struct
{
	GMainLoop *loop;
	GBytes    *bytes;
	gchar     *mime;
	GError    *error;
} SourceResult;

static void
on_source(GObject *source, GAsyncResult *result, gpointer data)
{
	SourceResult *out = data;

	out->bytes = gsurf_view_get_source_finish(GSURF_VIEW(source), result, &out->mime,
		&out->error);
	g_main_loop_quit(out->loop);
}

static void
check_get_source(GsurfView *view, const gchar *want, const gchar *want_mime)
{
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	SourceResult result = { loop, NULL, NULL, NULL };
	guint timeout = g_timeout_add_seconds(10, gsurf_webkit_test_deadline, "get_source");
	gsize length = 0;
	const gchar *data;

	gsurf_view_get_source_async(view, NULL, on_source, &result);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_assert_no_error(result.error);
	g_assert_nonnull(result.bytes);
	data = g_bytes_get_data(result.bytes, &length);
	g_assert_cmpuint(length, ==, strlen(want));
	g_assert_true(memcmp(data, want, length) == 0);
	g_assert_cmpstr(result.mime, ==, want_mime);
	g_bytes_unref(result.bytes);
	g_free(result.mime);
}

/* Configure the module with new options (as a config reload does). */
static void
reconfigure(H *h, gboolean new_tab, gint max_bytes)
{
	h->config->modules.view_source.new_tab = new_tab;
	h->config->modules.view_source.max_bytes = max_bytes;
	gsurf_module_configure(h->module, h->config);
}

/* The newest view of the window (the tab view-source just opened). */
static GsurfView *
last_view(H *h)
{
	return gsurf_window_get_nth_view(h->window, gsurf_window_get_n_views(h->window) - 1);
}

static void
test_view_source(void)
{
	g_autoptr(SoupServer) server = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *so = gsurf_webkit_test_module_path("view_source");
	g_autofree gchar *want = NULL;
	H h = { 0 };
	GsurfView *child;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("view_source.so not built");
		return;
	}
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	h.base = g_strdup_printf("http://127.0.0.1:%u", gsurf_webkit_test_listen(server));

	/* Config, app, manager and the module, wired as the gsurf binary does. */
	h.config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(h.config,
		"modules:\n  view_source:\n    enabled: true\n", -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(h.config);
	h.app = gsurf_application_new(h.config);
	h.mgr = gsurf_module_manager_get_default();
	gsurf_module_manager_set_application(h.mgr, h.app);
	gsurf_module_manager_set_config(h.mgr, h.config);
	h.module = gsurf_module_manager_load_module(h.mgr, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(h.module);

	h.window = gsurf_window_new();
	h.view = gsurf_view_new();
	gsurf_window_add_view(h.window, h.view);
	gsurf_application_add_window(h.app, h.window);
	gsurf_module_manager_activate_all(h.mgr);
	gsurf_window_present(h.window);
	g_assert_true(gsurf_module_manager_has_command(h.mgr, "view-source"));
	load_page(&h, "/");
	g_assert_cmpstr(gsurf_view_get_title(h.view), ==, "Mutated");

	/* 1. The view API: the served bytes and MIME type, not the DOM. */
	check_get_source(h.view, fixture, "text/html");

	/* 2. view-source: a child tab of the page, active, titled after the
	 *    page's (current) title. */
	run_view_source(&h);
	for (i = 0; i < 100 && gsurf_window_get_n_views(h.window) < 2; i++)
		gsurf_webkit_test_spin(30);
	g_assert_cmpuint(gsurf_window_get_n_views(h.window), ==, 2);
	child = last_view(&h);
	g_assert_true(gsurf_view_get_opener(child) == h.view);
	g_assert_true(gsurf_window_get_active_view(h.window) == child);
	wait_source_page(child, "Source: Mutated");

	/* 2a. Its text is the served bytes (the final line break ends the
	 *     last line), with the mutated DOM nowhere. */
	want = g_strndup(fixture, strlen(fixture) - 1);
	{
		g_autofree gchar *text = source_text(child);
		g_autofree gchar *lines = eval(child,
			"String(document.querySelectorAll('main .l').length)");

		g_assert_cmpstr(text, ==, want);
		g_assert_cmpstr(lines, ==, "19");
		g_assert_null(strstr(text, "id=\"mutated\">rewritten"));
		g_assert_nonnull(strstr(text, "Caf\xC3\xA9 &amp; cr\xC3\xA8me &lt;3"));
	}

	/* 2b. Highlighted: every kind of token has spans. */
	{
		static const gchar *const classes[] = { "d", "t", "a", "v", "p", "c", "e", "s", "k" };

		for (i = 0; i < G_N_ELEMENTS(classes); i++) {
			g_autofree gchar *expr = g_strdup_printf(
				"String(document.querySelectorAll('main span.%s').length > 0)", classes[i]);
			g_autofree gchar *found = eval(child, expr);

			g_test_message("class %s: %s", classes[i], found);
			g_assert_cmpstr(found, ==, "true");
		}
	}

	/* 2c. Safe: about:blank, a CSP, no scripts, nothing the source names
	 *     loaded as an element; line numbers come from CSS. */
	{
		g_autofree gchar *where = eval(child, "location.href");
		g_autofree gchar *inert = eval(child,
			"String(document.scripts.length + document.images.length + "
			"document.querySelectorAll('iframe,object,embed,link').length)");
		g_autofree gchar *csp = eval(child,
			"document.querySelector('meta[http-equiv=\"Content-Security-Policy\"]')"
			".getAttribute('content')");
		g_autofree gchar *gutter = eval(child,
			"getComputedStyle(document.querySelector('main .l'), '::before').content");

		g_assert_cmpstr(where, ==, "about:blank#view-source");
		g_assert_cmpstr(inert, ==, "0");
		g_assert_true(g_str_has_prefix(csp, "default-src 'none'"));
		g_test_message("gutter: %s", gutter);
		g_assert_cmpstr(gutter, !=, "none");
		g_assert_cmpstr(gutter, !=, "");
	}

	/* 3. new_tab: false replaces the page's content; no tab is added.
	 *    WebKit's load_html takes over the page's own history entry, so
	 *    Back goes to the page before it. */
	gsurf_window_remove_view(h.window, child);
	gsurf_window_set_active_view(h.window, h.view);
	reconfigure(&h, FALSE, 8 * 1024 * 1024);
	load_page(&h, "/plain.txt");
	load_page(&h, "/");
	run_view_source(&h);
	wait_source_page(h.view, "Source: Mutated");
	g_assert_cmpuint(gsurf_window_get_n_views(h.window), ==, 1);
	{
		g_autofree gchar *text = source_text(h.view);
		g_autofree gchar *plain_uri = g_strconcat(h.base, "/plain.txt", NULL);

		g_assert_cmpstr(text, ==, want);
		g_assert_cmpstr(gsurf_view_get_uri(h.view), ==, "about:blank#view-source");
		g_assert_true(gsurf_view_can_go_back(h.view));
		gsurf_view_go_back(h.view);
		gsurf_webkit_test_wait_finished(gsurf_webkit_test_native(h.view));
		g_assert_cmpstr(gsurf_view_get_uri(h.view), ==, plain_uri);
	}

	/* 4. max_bytes: the first 64 bytes, and a notice saying so. */
	reconfigure(&h, TRUE, 64);
	load_page(&h, "/");
	run_view_source(&h);
	for (i = 0; i < 100 && gsurf_window_get_n_views(h.window) < 2; i++)
		gsurf_webkit_test_spin(30);
	child = last_view(&h);
	wait_source_page(child, "Source: Mutated");
	{
		g_autofree gchar *notice = eval(child,
			"document.getElementById('truncated').textContent");
		g_autofree gchar *text = source_text(child);
		g_autofree gchar *first = g_strndup(fixture, 64);

		g_test_message("notice: %s", notice);
		g_assert_nonnull(strstr(notice, "Showing the first 64 bytes"));
		g_assert_nonnull(strstr(notice, "max_bytes"));
		g_assert_cmpstr(text, ==, first);
	}
	gsurf_window_remove_view(h.window, child);
	gsurf_window_set_active_view(h.window, h.view);

	/* 5. A plain-text resource: its bytes, no highlighting. */
	reconfigure(&h, TRUE, 8 * 1024 * 1024);
	load_page(&h, "/plain.txt");
	check_get_source(h.view, plain_text, "text/plain");
	run_view_source(&h);
	for (i = 0; i < 100 && gsurf_window_get_n_views(h.window) < 2; i++)
		gsurf_webkit_test_spin(30);
	child = last_view(&h);
	{
		g_autofree gchar *title = g_strdup_printf("Source: %s/plain.txt", h.base);
		g_autofree gchar *text = NULL;
		g_autofree gchar *spans = NULL;
		const gchar *page_title = gsurf_view_get_title(h.view);

		/* A text page's title is its URI (or the file name, by engine). */
		if (page_title != NULL && *page_title != '\0') {
			g_free(title);
			title = g_strdup_printf("Source: %s", page_title);
		}
		wait_source_page(child, title);
		text = source_text(child);
		spans = eval(child, "String(document.querySelectorAll('main span').length)");
		g_assert_cmpstr(text, ==, "just <plain> text & more\nsecond line");
		g_assert_cmpstr(spans, ==, "0");
	}

	/* Teardown. */
	gsurf_module_manager_deactivate_all(h.mgr);
	g_assert_false(gsurf_module_manager_has_command(h.mgr, "view-source"));
	gsurf_module_manager_set_application(h.mgr, NULL);
	gsurf_module_manager_set_config(h.mgr, NULL);
	gsurf_config_set_default(NULL);
	gtk_widget_set_visible(gsurf_window_get_native_widget(h.window), FALSE);
	g_clear_object(&h.view);
	g_clear_object(&h.window);
	g_clear_object(&h.app);
	g_clear_object(&h.config);
	g_free(h.base);
	gsurf_webkit_test_spin(50);
}

/* A view that never loaded a page has no source to give. */
static void
test_no_page(void)
{
	g_autoptr(GsurfView) view = NULL;
	g_autoptr(GMainLoop) loop = NULL;
	SourceResult result = { NULL, NULL, NULL, NULL };
	guint timeout;

	if (!gsurf_webkit_test_init())
		return;
	view = gsurf_view_new();
	loop = g_main_loop_new(NULL, FALSE);
	result.loop = loop;
	timeout = g_timeout_add_seconds(10, gsurf_webkit_test_deadline, "get_source");
	gsurf_view_get_source_async(view, NULL, on_source, &result);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_assert_null(result.bytes);
	g_assert_null(result.mime);
	g_assert_error(result.error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_clear_error(&result.error);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/view-source/webkit/no-page", test_no_page);
	g_test_add_func("/gsurf/view-source/webkit/command", test_view_source);
	return g_test_run();
}
