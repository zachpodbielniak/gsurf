/*
 * test-sandbox-webkit.c - The web-process sandbox on real WebKit contexts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * browser.sandbox (since 0.10.0) runs web processes in WebKit's
 * bubblewrap sandbox. With WebKitGTK 4.1 (GTK3) gsurf turns it on per
 * context; WebKitGTK 6 (GTK4) always sandboxes. This suite checks:
 *   - the default context and every container context (persistent and
 *     temporary) are sandboxed with the default config, and none is with
 *     `sandbox: false` (GTK3; on GTK4 that config only logs once);
 *   - what the sandbox could break still works with it on: a local
 *     file:// page with an image and a local iframe, an upload through
 *     <input type=file>, a download, saving the page as MHTML and
 *     printing it to PDF, and the web inspector.
 * Web-process extensions loading inside the sandbox is proved by the
 * hardening, adblock and frames suites, which run with the default
 * config. Runs only with GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <string.h>
#include <glib/gstdio.h>
#include <unistd.h>

#include "test-util.h"
#include "webkit-test-util.h"

/* The scratch directory of this run (XDG dirs and fixtures). */
static gchar *scratch_dir;

/* The web context @view browses with. */
static WebKitWebContext *
context_of(GsurfView *view)
{
	return webkit_web_view_get_context(gsurf_webkit_test_native(view));
}

/* A default config from @yaml. */
static GsurfConfig *
use_config(const gchar *yaml)
{
	g_autoptr(GError) error = NULL;
	GsurfConfig *config = gsurf_config_new();

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(config);
	return config;
}

/* Write @contents to @name in @dir; returns the path. */
static gchar *
write_file(const gchar *dir, const gchar *name, const gchar *contents)
{
	g_autoptr(GError) error = NULL;
	gchar *path = g_build_filename(dir, name, NULL);

	g_assert_true(g_file_set_contents(path, contents, -1, &error));
	g_assert_no_error(error);
	return path;
}

/* Evaluate @expression in @view until it reads @expected, for at most
 * ten seconds (things a page does after its load event). */
static void
wait_for_value(WebKitWebView *view, const gchar *expression, const gchar *expected)
{
	gint64 deadline = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;

	for (;;) {
		g_autofree gchar *value = gsurf_webkit_test_eval(view, expression);

		if (g_strcmp0(value, expected) == 0)
			return;
		if (g_get_monotonic_time() > deadline)
			g_error("'%s' reads '%s', not '%s'", expression, value, expected);
		gsurf_webkit_test_spin(50);
	}
}

/* Load @html into @view (base about:blank) and wait for it. */
static void
load_html(GsurfView *view, const gchar *html)
{
	WebKitWebView *native = gsurf_webkit_test_native(view);
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	gulong handler = g_signal_connect(native, "load-changed",
		G_CALLBACK(gsurf_webkit_test_on_load), loop);
	guint timeout = g_timeout_add_seconds(20, gsurf_webkit_test_deadline, "page load");

	gsurf_view_load_html(view, html, "about:blank");
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_signal_handler_disconnect(native, handler);
}

/* The title the page reports (read from its web process). */
static gchar *
page_title(GsurfView *view)
{
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(view), "document.title");
}

/* Whether this process has a child running a WebKit web process inside
 * bubblewrap (@in_bwrap) or directly (!@in_bwrap): a child whose command
 * line names WebKitWebProcess and whose program is, or is not, bwrap. */
static gboolean
have_web_process_child(gboolean in_bwrap)
{
	g_autoptr(GDir) proc = g_dir_open("/proc", 0, NULL);
	g_autofree gchar *self = g_strdup_printf("%ld", (long)getpid());
	const gchar *name;

	g_assert_nonnull(proc);
	while ((name = g_dir_read_name(proc)) != NULL) {
		g_autofree gchar *stat_path = g_build_filename("/proc", name, "stat", NULL);
		g_autofree gchar *cmd_path = g_build_filename("/proc", name, "cmdline", NULL);
		g_autofree gchar *stat = NULL;
		g_autofree gchar *cmdline = NULL;
		g_auto(GStrv) fields = NULL;
		gsize length = 0;
		const gchar *after_comm;
		gboolean is_bwrap;
		gboolean names_web_process = FALSE;
		gsize i;

		if (!g_ascii_isdigit(name[0]) ||
		    !g_file_get_contents(stat_path, &stat, NULL, NULL) ||
		    !g_file_get_contents(cmd_path, &cmdline, &length, NULL) || length == 0)
			continue;
		/* stat: "PID (COMM) STATE PPID ..."; COMM may hold spaces. */
		after_comm = strrchr(stat, ')');
		if (after_comm == NULL)
			continue;
		fields = g_strsplit(after_comm + 2, " ", 3);
		if (g_strv_length(fields) < 2 || g_strcmp0(fields[1], self) != 0)
			continue;
		/* cmdline: NUL-separated arguments, argv[0] first. */
		is_bwrap = g_str_has_suffix(cmdline, "bwrap");
		for (i = 0; i < length; i += strlen(cmdline + i) + 1)
			if (strstr(cmdline + i, "WebKitWebProcess") != NULL)
				names_web_process = TRUE;
		if (names_web_process && is_bwrap == in_bwrap)
			return TRUE;
	}
	return FALSE;
}

/* --- 1. Which contexts are sandboxed --- */

/* A view in the default context, one in a persistent container and one
 * in a temporary container; *out receives their three contexts. */
static void
make_views(GsurfView **views, WebKitWebContext **out)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	guint i;

	if (gsurf_container_registry_lookup(registry, "sandbox-gui") == NULL)
		g_assert_nonnull(gsurf_container_registry_define(registry, "sandbox-gui",
			"Sandbox", "#08f", NULL));
	views[0] = gsurf_view_new_full(NULL, NULL, NULL, FALSE);
	views[1] = gsurf_view_new_full(NULL, "sandbox-gui", NULL, FALSE);
	views[2] = gsurf_view_new_full(NULL, GSURF_CONTAINER_TEMPORARY, NULL, FALSE);
	for (i = 0; i < 3; i++)
		out[i] = context_of(views[i]);
}

/* The default config sandboxes every context. */
static void
test_contexts_sandboxed(void)
{
	GsurfView *views[3] = { NULL, NULL, NULL };
	WebKitWebContext *contexts[3];
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	/* No default config at all means the built-in default: on. */
	gsurf_config_set_default(NULL);
	make_views(views, contexts);
	g_assert_true(contexts[0] == webkit_web_context_get_default());
#ifdef GSURF_BACKEND_GTK3
	/* 4.1 isolates containers by context: three distinct ones. */
	g_assert_true(contexts[0] != contexts[1]);
	g_assert_true(contexts[1] != contexts[2]);
	for (i = 0; i < 3; i++)
		g_assert_true(webkit_web_context_get_sandbox_enabled(contexts[i]));
#endif
	/* The sandboxed default context still loads pages (a web process
	 * starts inside bubblewrap). */
	for (i = 0; i < 3; i++) {
		g_autofree gchar *title = NULL;

		load_html(views[i], "<title>sandboxed</title>");
		title = page_title(views[i]);
		g_assert_cmpstr(title, ==, "sandboxed");
	}
	/* Every web process started inside bubblewrap, none outside. */
	g_assert_true(have_web_process_child(TRUE));
	g_assert_false(have_web_process_child(FALSE));
	for (i = 0; i < 3; i++)
		g_clear_object(&views[i]);
}

/* browser.sandbox: false. The default context's sandbox is fixed by the
 * first view of a process, so this runs in a subprocess of its own. */
static void
test_contexts_not_sandboxed(void)
{
	if (!gsurf_webkit_test_init())
		return;
	if (g_test_subprocess()) {
		g_autoptr(GsurfConfig) config = use_config("browser:\n  sandbox: false\n");
		GsurfView *views[3] = { NULL, NULL, NULL };
		WebKitWebContext *contexts[3];
		guint i;

		g_assert_false(config->sandbox);
		make_views(views, contexts);
#ifdef GSURF_BACKEND_GTK3
		for (i = 0; i < 3; i++)
			g_assert_false(webkit_web_context_get_sandbox_enabled(contexts[i]));
#endif
		/* Pages load unsandboxed as well. */
		for (i = 0; i < 3; i++) {
			g_autofree gchar *title = NULL;

			load_html(views[i], "<title>plain</title>");
			title = page_title(views[i]);
			g_assert_cmpstr(title, ==, "plain");
		}
#ifdef GSURF_BACKEND_GTK3
		/* Web processes run directly, none inside bubblewrap. */
		g_assert_true(have_web_process_child(FALSE));
		g_assert_false(have_web_process_child(TRUE));
#else
		g_assert_true(have_web_process_child(TRUE));
#endif
		for (i = 0; i < 3; i++)
			g_clear_object(&views[i]);
		gsurf_config_set_default(NULL);
		return;
	}
	g_test_trap_subprocess(NULL, 60 * G_USEC_PER_SEC, G_TEST_SUBPROCESS_DEFAULT);
	g_test_trap_assert_passed();
#ifdef GSURF_BACKEND_GTK4
	/* WebKitGTK 6 cannot turn it off: said once, not per context. */
	g_test_trap_assert_stderr("*browser.sandbox: false is ignored*");
	g_test_trap_assert_stderr_unmatched("*is ignored*is ignored*");
#else
	g_test_trap_assert_stderr_unmatched("*browser.sandbox*");
#endif
}

#ifdef GSURF_BACKEND_GTK3
/* A session bus WebKit's sandbox cannot start with: every context runs
 * without it and pages load, where WebKit would abort (since 0.11.6). */
static void
test_contexts_cannot_sandbox(void)
{
	if (!gsurf_webkit_test_init())
		return;
	if (g_test_subprocess()) {
		GsurfView *views[3] = { NULL, NULL, NULL };
		WebKitWebContext *contexts[3];
		guint i;

		g_setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", TRUE);
		gsurf_config_set_default(NULL);
		make_views(views, contexts);
		for (i = 0; i < 3; i++) {
			g_autofree gchar *title = NULL;

			g_assert_false(webkit_web_context_get_sandbox_enabled(contexts[i]));
			load_html(views[i], "<title>fallback</title>");
			title = page_title(views[i]);
			g_assert_cmpstr(title, ==, "fallback");
		}
		g_assert_false(have_web_process_child(TRUE));
		for (i = 0; i < 3; i++)
			g_clear_object(&views[i]);
		return;
	}
	g_test_trap_subprocess(NULL, 60 * G_USEC_PER_SEC, G_TEST_SUBPROCESS_DEFAULT);
	g_test_trap_assert_passed();
	/* Said once, not per context. */
	g_test_trap_assert_stderr("*sandbox cannot start on this system*");
	g_test_trap_assert_stderr_unmatched("*cannot start*cannot start*");
}
#endif

/* --- 2. What the sandbox could break --- */

/* A local page with a local image and a local iframe: both load, and
 * the iframe reports back through postMessage. */
static void
test_file_page(void)
{
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *image = NULL;
	g_autofree gchar *frame = NULL;
	g_autofree gchar *page = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *size = NULL;
	g_autofree gchar *title = NULL;
	WebKitWebView *native;

	if (!gsurf_webkit_test_init())
		return;
	dir = g_build_filename(scratch_dir, "pages", NULL);
	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	image = write_file(dir, "box.svg",
		"<svg xmlns='http://www.w3.org/2000/svg' width='7' height='5'>"
		"<rect width='7' height='5' fill='red'/></svg>");
	frame = write_file(dir, "frame.html",
		"<!doctype html><p id=t>inner</p><script>"
		"parent.postMessage('frame:' + document.getElementById('t').textContent, '*');"
		"</script>");
	page = write_file(dir, "page.html",
		"<!doctype html><title>local</title>"
		"<script>window.got = '';"
		"addEventListener('message', function (e) { window.got = e.data; });</script>"
		"<img id=img src='box.svg'><iframe src='frame.html'></iframe>");
	uri = g_filename_to_uri(page, NULL, NULL);

	view = gsurf_view_new();
	native = gsurf_webkit_test_native(view);
	gsurf_webkit_test_load(native, uri);
	title = page_title(view);
	g_assert_cmpstr(title, ==, "local");
	/* The image was read and decoded. */
	size = gsurf_webkit_test_eval(native,
		"(function () { var i = document.getElementById('img');"
		" return i.complete + ':' + i.naturalWidth + 'x' + i.naturalHeight; })()");
	g_assert_cmpstr(size, ==, "true:7x5");
	/* The iframe loaded and ran. */
	wait_for_value(native, "String(window.got)", "frame:inner");
}

/* The loopback server: /form serves an upload form, /upload answers
 * with what the multipart body carried, /file serves a download. */
static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer user_data)
{
	(void)server;
	(void)query;
	(void)user_data;
	if (g_str_equal(path, "/form")) {
		static const gchar form[] =
			"<!doctype html><title>form</title>"
			"<form method=post enctype=multipart/form-data action=/upload>"
			"<input type=file name=f></form>";

		soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC,
			form, strlen(form));
	} else if (g_str_equal(path, "/upload")) {
		SoupMessageBody *body = soup_server_message_get_request_body(msg);
		g_autoptr(GBytes) bytes = soup_message_body_flatten(body);
		gsize n = 0;
		const gchar *data = g_bytes_get_data(bytes, &n);
		g_autofree gchar *text = g_strndup(data != NULL ? data : "", n);
		const gchar *found = strstr(text, "sandbox-upload-");
		g_autofree gchar *reply = g_strdup_printf("<title>%s</title>",
			found != NULL ? "uploaded" : "empty");

		soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
		soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY,
			reply, strlen(reply));
	} else if (g_str_equal(path, "/file")) {
		static const gchar payload[] = "sandbox-download-payload\n";

		soup_message_headers_append(soup_server_message_get_response_headers(msg),
			"Content-Disposition", "attachment; filename=\"payload.txt\"");
		soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
		soup_server_message_set_response(msg, "application/octet-stream",
			SOUP_MEMORY_STATIC, payload, strlen(payload));
	} else {
		soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
	}
}

/* The file chooser answers with the file in @user_data, as a user would. */
static gboolean
on_run_file_chooser(WebKitWebView *view, WebKitFileChooserRequest *request,
                    gpointer user_data)
{
	const gchar *files[] = { user_data, NULL };

	(void)view;
	webkit_file_chooser_request_select_files(request, files);
	return TRUE;
}

/* <input type=file>: the chooser runs in the UI process, the file is
 * read and sent from outside the sandbox. */
static void
test_upload(void)
{
	g_autoptr(SoupServer) server = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *title = NULL;
	WebKitWebView *native;
	guint16 port;

	if (!gsurf_webkit_test_init())
		return;
	file = write_file(scratch_dir, "upload.txt", "sandbox-upload-contents\n");
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	port = gsurf_webkit_test_listen(server);
	uri = g_strdup_printf("http://127.0.0.1:%u/form", port);

	view = gsurf_view_new();
	native = gsurf_webkit_test_native(view);
	g_signal_connect(native, "run-file-chooser", G_CALLBACK(on_run_file_chooser), file);
	gsurf_webkit_test_load(native, uri);
	/* Scripts run by the UI count as a user gesture: the chooser opens. */
	g_free(gsurf_webkit_test_eval(native, "document.querySelector('input').click(); 'ok'"));
	wait_for_value(native, "String(document.querySelector('input').files.length)", "1");
	webkit_web_view_evaluate_javascript(native, "document.forms[0].submit()", -1,
		NULL, NULL, NULL, NULL, NULL);
	gsurf_webkit_test_wait_finished(native);
	title = page_title(view);
	g_assert_cmpstr(title, ==, "uploaded");
	g_signal_handlers_disconnect_by_data(native, file);
}

typedef struct {
	GMainLoop *loop;
	gchar     *destination;   /* file:// URI */
	gboolean   finished;
	gboolean   failed;
} DownloadWait;

static gboolean
on_decide_destination(WebKitDownload *download, const gchar *suggested, gpointer user_data)
{
	DownloadWait *wait = user_data;

	(void)suggested;
	webkit_download_set_destination(download, wait->destination);
	return TRUE;
}

static void
on_download_finished(WebKitDownload *download, gpointer user_data)
{
	DownloadWait *wait = user_data;

	(void)download;
	wait->finished = TRUE;
	g_main_loop_quit(wait->loop);
}

static void
on_download_failed(WebKitDownload *download, GError *error, gpointer user_data)
{
	DownloadWait *wait = user_data;

	(void)download;
	g_test_message("download failed: %s", error->message);
	wait->failed = TRUE;
}

/* A download is written by WebKit outside the web process. */
static void
test_download(void)
{
	g_autoptr(SoupServer) server = NULL;
	g_autoptr(GsurfView) view = NULL;
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	g_autoptr(WebKitDownload) download = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *contents = NULL;
	DownloadWait wait = { loop, NULL, FALSE, FALSE };
	guint timeout;
	guint16 port;

	if (!gsurf_webkit_test_init())
		return;
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	port = gsurf_webkit_test_listen(server);
	uri = g_strdup_printf("http://127.0.0.1:%u/file", port);
	path = g_build_filename(scratch_dir, "payload.txt", NULL);
	g_unlink(path);
#ifdef GSURF_BACKEND_GTK4
	wait.destination = g_strdup(path);
#else
	wait.destination = g_filename_to_uri(path, NULL, NULL);
#endif

	view = gsurf_view_new();
	download = webkit_web_view_download_uri(gsurf_webkit_test_native(view), uri);
	g_signal_connect(download, "decide-destination", G_CALLBACK(on_decide_destination), &wait);
	g_signal_connect(download, "finished", G_CALLBACK(on_download_finished), &wait);
	g_signal_connect(download, "failed", G_CALLBACK(on_download_failed), &wait);
	timeout = g_timeout_add_seconds(20, gsurf_webkit_test_deadline, "download");
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_signal_handlers_disconnect_by_data(download, &wait);

	g_assert_false(wait.failed);
	g_assert_true(wait.finished);
	g_assert_true(g_file_get_contents(path, &contents, NULL, NULL));
	g_assert_cmpstr(contents, ==, "sandbox-download-payload\n");
	g_free(wait.destination);
}

static void
on_exported(GObject *source, GAsyncResult *result, gpointer user_data)
{
	GsurfWebkitTestResult *out = user_data;

	gsurf_view_export_finish(GSURF_VIEW(source), result, &out->error);
	g_main_loop_quit(out->loop);
}

/* Export the page of @view as @kind into @path, waiting (bounded). */
static void
export_page(GsurfView *view, GsurfViewExport kind, const gchar *path)
{
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	GsurfWebkitTestResult out = { loop, NULL, NULL };
	guint timeout = g_timeout_add_seconds(30, gsurf_webkit_test_deadline, (gpointer)path);

	gsurf_view_export_async(view, kind, path, NULL, on_exported, &out);
	g_main_loop_run(loop);
	g_source_remove(timeout);
	g_assert_no_error(out.error);
}

/* save-page (MHTML) and print-pdf: both are written by the UI process
 * from what the web process hands back. */
static void
test_export(void)
{
	g_autoptr(GsurfView) view = NULL;
	g_autofree gchar *mhtml = g_build_filename(scratch_dir, "page.mhtml", NULL);
	g_autofree gchar *pdf = g_build_filename(scratch_dir, "page.pdf", NULL);
	g_autofree gchar *contents = NULL;
	gsize length = 0;

	if (!gsurf_webkit_test_init())
		return;
	view = gsurf_view_new();
	load_html(view, "<title>export</title><p>sandbox-export-text</p>");

	export_page(view, GSURF_VIEW_EXPORT_MHTML, mhtml);
	g_assert_true(g_file_get_contents(mhtml, &contents, &length, NULL));
	g_assert_nonnull(g_strstr_len(contents, length, "multipart/related"));
	g_clear_pointer(&contents, g_free);

	export_page(view, GSURF_VIEW_EXPORT_PDF, pdf);
	g_assert_true(g_file_get_contents(pdf, &contents, &length, NULL));
	g_assert_cmpuint(length, >, 4);
	g_assert_true(memcmp(contents, "%PDF", 4) == 0);
}

/* The inspector: its front end (a web view of its own, in a web process
 * of its own) opens for a page of the sandboxed context and stays up. */
static void
test_inspector(void)
{
	g_autoptr(GsurfView) view = NULL;
	WebKitWebView *native;
	WebKitWebInspector *inspector;
	gint64 deadline;

	if (!gsurf_webkit_test_init())
		return;
	view = gsurf_view_new();
	native = gsurf_webkit_test_native(view);
	webkit_settings_set_enable_developer_extras(webkit_web_view_get_settings(native), TRUE);
	load_html(view, "<title>inspected</title>");
	inspector = webkit_web_view_get_inspector(native);
	webkit_web_inspector_show(inspector);

	/* 1. The front end is created. */
	deadline = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;
	while (webkit_web_inspector_get_web_view(inspector) == NULL) {
		if (g_get_monotonic_time() > deadline)
			g_error("the inspector front end did not open");
		gsurf_webkit_test_spin(100);
	}
	/* 2. It survives its load (a crash would close it) and inspects
	 * the page. */
	gsurf_webkit_test_spin(1500);
	g_assert_nonnull(webkit_web_inspector_get_web_view(inspector));
	g_assert_cmpstr(webkit_web_inspector_get_inspected_uri(inspector), ==, "about:blank");
	webkit_web_inspector_close(inspector);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *data = NULL;
	g_autofree gchar *cache = NULL;
	g_autofree gchar *config = NULL;
	gint result;

	/* Keep profiles out of the user's real directories. */
	scratch_dir = g_dir_make_tmp("gsurf-sandbox-gui-XXXXXX", NULL);
	data = g_build_filename(scratch_dir, "data", NULL);
	cache = g_build_filename(scratch_dir, "cache", NULL);
	config = g_build_filename(scratch_dir, "config", NULL);
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_setenv("XDG_CONFIG_HOME", config, TRUE);
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/sandbox/webkit/contexts-sandboxed", test_contexts_sandboxed);
	g_test_add_func("/gsurf/sandbox/webkit/contexts-not-sandboxed",
		test_contexts_not_sandboxed);
#ifdef GSURF_BACKEND_GTK3
	g_test_add_func("/gsurf/sandbox/webkit/contexts-cannot-sandbox",
		test_contexts_cannot_sandbox);
#endif
	g_test_add_func("/gsurf/sandbox/webkit/file-page", test_file_page);
	g_test_add_func("/gsurf/sandbox/webkit/upload", test_upload);
	g_test_add_func("/gsurf/sandbox/webkit/download", test_download);
	g_test_add_func("/gsurf/sandbox/webkit/export", test_export);
	g_test_add_func("/gsurf/sandbox/webkit/inspector", test_inspector);
	result = g_test_run();
	/* A subprocess made (and removes) a scratch directory of its own. */
	gsurf_test_rmtree(scratch_dir);
	g_free(scratch_dir);
	return result;
}
