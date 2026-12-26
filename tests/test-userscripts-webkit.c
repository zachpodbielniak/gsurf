/*
 * test-userscripts-webkit.c - User scripts in a real WebKit view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real userscripts module (GTK3/WebKitGTK 4.1 or GTK4/6.0) with
 * a scripts directory in a private temporary home, and a loopback HTTP
 * server (127.0.0.1, also reached as "localhost"):
 *   - @grant none runs in the page's world (the page sees what it sets);
 *     a script without a metadata block still runs everywhere; `*://`;
 *   - a granted script runs in its own isolated world: GM_setValue /
 *     GM_getValue persist across reloads (values.json, 0600), GM_addStyle
 *     styles the page, the page's own globals are invisible to it, and
 *     the page cannot reach its GM message handler at all;
 *   - GM_xmlhttpRequest: an @connect host and the page's own host
 *     succeed (without the page's cookies), any other host is refused
 *     before the network; GM.xmlHttpRequest's promise resolves;
 *   - @run-at document-start runs before the page's own scripts, and
 *     GM_addStyle works there before the root element exists;
 *     @noframes keeps a script out of iframes; @exclude wins over @match;
 *   - the `userscripts` list: RET disables a script, which then no longer
 *     runs;
 *   - a link to a *.user.js is not shown but offered in the minibuffer
 *     (name, matches, grants, y/n); y installs it, and it runs;
 *   - a file written into the scripts directory applies to the next page
 *     load by itself (GFileMonitor), and so does an edit;
 *   - GM_registerMenuCommand: `userscript-menu` lists it, RET runs it.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui). On GTK4 each case runs
 * in its own process (tests/run-gui-cases.sh).
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>

#include "test-util.h"
#include "webkit-test-util.h"
#include "../modules/userscripts/gsurf-userscripts-meta.c"

/* ------------------------------------------------------------------ */
/* The server                                                          */
/* ------------------------------------------------------------------ */

/* The page: its own script records what a document-start script left,
 * and keeps a global an isolated world must not see. */
static const gchar page_html[] =
	"<!doctype html><html><head><title>page</title>"
	"<script>window.__seen = window.__early || 'none'; window.pageOnly = 1;</script>"
	"</head><body><p id='p'>hello</p></body></html>";

static const gchar framed_html[] =
	"<!doctype html><html><body><iframe id='fr' src='/frame'></iframe></body></html>";

static const gchar frame_html[] =
	"<!doctype html><html><body><p>inner</p></body></html>";

/* What /new.user.js serves (an install from a link). */
static const gchar new_user_js[] =
	"// ==UserScript==\n"
	"// @name        New one\n"
	"// @namespace   test\n"
	"// @version     2.0\n"
	"// @match       http://127.0.0.1/*\n"
	"// @grant       none\n"
	"// ==/UserScript==\n"
	"document.documentElement.setAttribute('data-installed', 'yes');\n";

/* What /hostless.user.js serves: a @require with no host (#520). */
static const gchar hostless_user_js[] =
	"// ==UserScript==\n"
	"// @name        Hostless\n"
	"// @namespace   test\n"
	"// @match       http://127.0.0.1/*\n"
	"// @require     https:///a.js\n"
	"// @grant       none\n"
	"// ==/UserScript==\n"
	"document.documentElement.setAttribute('data-hostless', 'yes');\n";

static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	SoupMessageHeaders *out = soup_server_message_get_response_headers(msg);
	const gchar *body = page_html;
	const gchar *type = "text/html";
	g_autofree gchar *echo = NULL;

	(void)server;
	(void)query;
	(void)data;
	if (g_str_equal(path, "/api")) {
		/* Which cookies came with the request. */
		const gchar *cookie = soup_message_headers_get_one(
			soup_server_message_get_request_headers(msg), "Cookie");

		echo = g_strdup_printf("cookie=%s", cookie != NULL ? cookie : "none");
		body = echo;
		type = "text/plain";
	} else if (g_str_equal(path, "/wider.user.js")) {
		body = "// ==UserScript==\n// @name Wider\n// @namespace test\n// @version 2\n"
			"// @match http://127.0.0.1/*\n// @match https://bank.test/*\n"
			"// @grant none\n// ==/UserScript==\n";
		type = "text/javascript";
	} else if (g_str_equal(path, "/padded.user.js")) {
		/* one rule for every site behind 100 harmless ones */
		GString *text = g_string_new("// ==UserScript==\n// @name Padded\n"
			"// @namespace test\n// @version 2\n// @match http://127.0.0.1/*\n");
		guint i;

		for (i = 0; i < 100; i++)
			g_string_append_printf(text, "// @match https://pad%u.test/*\n", i);
		g_string_append(text, "// @match *://*/*\n// @grant GM_setValue\n"
			"// ==/UserScript==\n");
		echo = g_string_free(text, FALSE);
		body = echo;
		type = "text/javascript";
	} else if (g_str_equal(path, "/bytes")) {
		/* binary, a 0 byte among it */
		static const gchar bytes[] = { 'a', 0, 'b', (gchar)0x80, (gchar)0xff, 'c' };

		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "application/octet-stream", SOUP_MEMORY_STATIC,
			bytes, sizeof bytes);
		return;
	} else if (g_str_equal(path, "/echo-hex")) {
		/* the request's body, in hex */
		SoupMessageBody *sent = soup_server_message_get_request_body(msg);
		GString *hex = g_string_new("hex:");
		goffset i;

		for (i = 0; i < sent->length; i++)
			g_string_append_printf(hex, "%02x", (guint)(guchar)sent->data[i]);
		echo = g_string_free(hex, FALSE);
		body = echo;
		type = "text/plain";
	} else if (g_str_equal(path, "/framed")) {
		body = framed_html;
	} else if (g_str_equal(path, "/frame")) {
		body = frame_html;
	} else if (g_str_equal(path, "/new.user.js")) {
		body = new_user_js;
		type = "text/javascript";
	} else if (g_str_equal(path, "/hostless.user.js")) {
		body = hostless_user_js;
		type = "text/javascript";
	}
	soup_message_headers_append(out, "Set-Cookie", "sid=secret; Path=/");
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, type, SOUP_MEMORY_COPY, body, strlen(body));
}

/* ------------------------------------------------------------------ */
/* The harness: a private home, one window, one view, the module       */
/* ------------------------------------------------------------------ */

typedef struct {
	SoupServer  *server;
	guint16      port;
	gchar       *home;
	gchar       *scripts;
	gchar       *data;
	GsurfConfig *config;
	GsurfApplication *app;
	GsurfWindow *window;
	GsurfView   *view;
} H;

static H *harness_state = NULL;

static gchar *
url(H *h, const gchar *path)
{
	return g_strdup_printf("http://127.0.0.1:%u%s", h->port, path);
}

static gchar *
eval(H *h, const gchar *expression)
{
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(h->view), expression);
}

static void
assert_eval(H *h, const gchar *expression, const gchar *want)
{
	g_autofree gchar *got = eval(h, expression);

	if (g_strcmp0(got, want) != 0)
		g_test_message("%s -> %s", expression, got);
	g_assert_cmpstr(got, ==, want);
}

/* Polls @expression (page world) until it is @want (bounded). */
static void
wait_for(H *h, const gchar *expression, const gchar *want)
{
	g_autofree gchar *last = NULL;
	guint i;

	for (i = 0; i < 200; i++) {
		g_clear_pointer(&last, g_free);
		last = eval(h, expression);
		if (g_strcmp0(last, want) == 0)
			return;
		gsurf_webkit_test_spin(25);
	}
	g_test_message("%s -> %s", expression, last);
	g_assert_cmpstr(last, ==, want);
}

static void
load(H *h, const gchar *path)
{
	g_autofree gchar *u = url(h, path);

	gsurf_webkit_test_load(gsurf_webkit_test_native(h->view), u);
}

static void
run(H *h, const gchar *command)
{
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		h->window, h->view, command, &error));
	g_assert_no_error(error);
}

/* The attribute @name of the page's root element ("null" when unset). */
#define ATTR(name) "String(document.documentElement.getAttribute('" name "'))"

/* Writes a script file into the scripts directory. */
static void
put_script(H *h, const gchar *file, const gchar *text)
{
	g_autofree gchar *path = g_build_filename(h->scripts, file, NULL);

	g_assert_true(g_file_set_contents(path, text, -1, NULL));
}

/* Empties the scripts directory. */
static void
clear_scripts(H *h)
{
	g_autoptr(GDir) dir = g_dir_open(h->scripts, 0, NULL);
	const gchar *name;

	while (dir != NULL && (name = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *path = g_build_filename(h->scripts, name, NULL);

		g_assert_cmpint(g_unlink(path), ==, 0);
	}
}

static GsurfMinibuffer *
minibuffer(H *h)
{
	return gsurf_minibuffer_get_for_window(h->window);
}

static void
press(H *h, guint keyval)
{
	g_assert_true(gsurf_minibuffer_handle_key(minibuffer(h), keyval, 0));
}

/* The shared harness, made on first use; each case starts with an empty
 * scripts directory. Returns NULL when GUI tests are off. */
static H *
harness(void)
{
	H *h = harness_state;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *so = NULL;
	g_autofree gchar *yaml = NULL;
	GsurfModuleManager *mgr;

	if (!gsurf_webkit_test_init())
		return NULL;
	if (h == NULL) {
		h = g_new0(H, 1);

		/* 1. The server; the private home (set before main's first use
		 *    of the user directories). */
		h->server = soup_server_new(NULL, NULL);
		soup_server_add_handler(h->server, NULL, serve, NULL, NULL);
		h->port = gsurf_webkit_test_listen(h->server);
		h->home = g_strdup(g_getenv("GSURF_US_TEST_HOME"));
		h->scripts = g_build_filename(h->home, "scripts", NULL);
		h->data = g_build_filename(g_get_user_data_dir(), "gsurf", "userscripts", NULL);
		g_assert_cmpint(g_mkdir_with_parents(h->scripts, 0700), ==, 0);

		/* 2. Config with the module on and `dir` set; the application,
		 *    one window, one view. */
		yaml = g_strdup_printf("modules:\n  userscripts:\n    enabled: true\n"
			"    dir: %s\n", h->scripts);
		h->config = gsurf_config_new();
		g_assert_true(gsurf_config_load_from_data(h->config, yaml, -1, &error));
		g_assert_no_error(error);
		gsurf_config_set_default(h->config);
		h->app = gsurf_application_new(h->config);
		mgr = gsurf_module_manager_get_default();
		gsurf_module_manager_set_application(mgr, h->app);
		gsurf_module_manager_set_config(mgr, h->config);
		so = gsurf_webkit_test_module_path("userscripts");
		g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
		g_assert_no_error(error);
		gsurf_module_manager_activate_all(mgr);
		h->window = gsurf_window_new();
		h->view = gsurf_view_new();
		gsurf_window_add_view(h->window, h->view);
		gsurf_application_add_window(h->app, h->window);
		gsurf_window_present(h->window);
		harness_state = h;
	}
	clear_scripts(h);
	run(h, "userscripts-reload");
	return h;
}

static void
harness_free(void)
{
	H *h = harness_state;

	if (h == NULL)
		return;
	gsurf_module_manager_deactivate_all(gsurf_module_manager_get_default());
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	gsurf_module_manager_set_config(gsurf_module_manager_get_default(), NULL);
	gsurf_config_set_default(NULL);
	gtk_widget_set_visible(gsurf_window_get_native_widget(h->window), FALSE);
	g_clear_object(&h->view);
	g_clear_object(&h->window);
	g_clear_object(&h->app);
	g_clear_object(&h->config);
	g_clear_object(&h->server);
	g_free(h->scripts);
	g_free(h->data);
	g_free(h->home);
	g_free(h);
	harness_state = NULL;
}

/* ------------------------------------------------------------------ */
/* Cases                                                               */
/* ------------------------------------------------------------------ */

/* @grant none: the page's own world; a script without metadata still runs
 * everywhere; `*://` matches http. */
static void
test_grant_none(void)
{
	H *h = harness();

	if (h == NULL)
		return;
	put_script(h, "a.user.js",
		"// ==UserScript==\n// @name Page world\n// @match *://127.0.0.1/*\n"
		"// @grant none\n// ==/UserScript==\n"
		"window.fromScript = typeof window.pageOnly + ':' + typeof GM_info;\n"
		"document.documentElement.setAttribute('data-none', GM_info.script.name);\n");
	put_script(h, "legacy.js", "document.documentElement.setAttribute('data-legacy', 'yes');\n");
	run(h, "userscripts-reload");
	load(h, "/");
	assert_eval(h, ATTR("data-none"), "Page world");
	assert_eval(h, ATTR("data-legacy"), "yes");
	/* The page sees the script's global: the same world. */
	assert_eval(h, "String(window.fromScript)", "number:object");
}

/* A granted script: its own world, values across reloads, styles; the
 * page cannot reach its handler. */
static void
test_granted(void)
{
	H *h = harness();
	g_autofree gchar *id = NULL;
	g_autofree gchar *digest = NULL;
	g_autofree gchar *handler = NULL;
	g_autofree gchar *world = NULL;
	g_autofree gchar *probe = NULL;
	g_autofree gchar *values_path = NULL;
	g_autofree gchar *values = NULL;
	g_autofree gchar *in_world = NULL;
	GStatBuf st;
	guint i;

	if (h == NULL)
		return;
	put_script(h, "counter.user.js",
		"// ==UserScript==\n// @name Counter\n// @namespace gsurf-test\n"
		"// @match http://127.0.0.1/*\n// @grant GM_getValue\n// @grant GM_setValue\n"
		"// @grant GM_addStyle\n// ==/UserScript==\n"
		"var n = GM_getValue('n', 0) + 1;\nGM_setValue('n', n);\n"
		"document.documentElement.setAttribute('data-n', String(n));\n"
		"document.documentElement.setAttribute('data-sees', typeof window.pageOnly);\n"
		"GM_addStyle('body { color: rgb(1, 2, 3) }');\n");
	run(h, "userscripts-reload");

	/* 1. Values survive a reload; the page's globals are not its own. */
	load(h, "/");
	assert_eval(h, ATTR("data-n"), "1");
	assert_eval(h, ATTR("data-sees"), "undefined");
	assert_eval(h, "getComputedStyle(document.body).color", "rgb(1, 2, 3)");
	load(h, "/");
	assert_eval(h, ATTR("data-n"), "2");

	/* 2. The page has no GM API and cannot reach the script's handler;
	 *    the script's own world can. */
	id = gsurf_userscript_id_for("gsurf-test", "Counter");
	digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, id, -1);
	handler = g_strdup_printf("gsurfUS%.16s", digest);
	world = g_strdup_printf("gsurf-us-%.16s", digest);
	assert_eval(h, "typeof GM_setValue", "undefined");
	probe = g_strdup_printf("String(typeof (window.webkit && window.webkit.messageHandlers && "
		"window.webkit.messageHandlers['%s']))", handler);
	assert_eval(h, probe, "undefined");
	in_world = gsurf_webkit_test_eval_in(gsurf_webkit_test_native(h->view), world, probe);
	g_assert_cmpstr(in_world, ==, "object");

	/* 3. Stored privately (written within the save delay). */
	values_path = g_build_filename(h->data, id, "values.json", NULL);
	for (i = 0; i < 100 && !g_file_test(values_path, G_FILE_TEST_EXISTS); i++)
		gsurf_webkit_test_spin(25);
	gsurf_webkit_test_spin(700);
	g_assert_true(g_file_get_contents(values_path, &values, NULL, NULL));
	g_assert_cmpstr(values, ==, "{\"n\":2}");
	g_assert_cmpint(g_stat(values_path, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
}

/* GM_xmlhttpRequest: @connect and the page's host pass, without cookies;
 * other hosts are refused before any network. */
static void
test_xhr(void)
{
	H *h = harness();
	g_autofree gchar *script = NULL;

	if (h == NULL)
		return;
	script = g_strdup_printf(
		"// ==UserScript==\n// @name Requests\n// @match http://127.0.0.1/*\n"
		"// @grant GM_xmlhttpRequest\n// @grant GM.xmlHttpRequest\n// @connect localhost\n"
		"// ==/UserScript==\n"
		"function set(k, v) { document.documentElement.setAttribute(k, v); }\n"
		"GM_xmlhttpRequest({url: 'http://localhost:%u/api',\n"
		"  onload: function (r) { set('data-allowed', r.status + ':' + r.responseText); },\n"
		"  onerror: function (r) { set('data-allowed', 'error:' + r.error); }});\n"
		"GM_xmlhttpRequest({url: '/api', onload: function (r) { set('data-self', "
		"r.responseText); }});\n"
		"GM_xmlhttpRequest({url: 'http://denied.invalid/x', onload: function () {"
		" set('data-denied', 'loaded'); }, onerror: function (r) { set('data-denied', "
		"r.error); }});\n"
		"GM.xmlHttpRequest({url: '/api'}).then(function (r) { set('data-promise', "
		"String(r.status)); });\n", h->port);
	put_script(h, "xhr.user.js", script);
	run(h, "userscripts-reload");
	load(h, "/");
	wait_for(h, ATTR("data-allowed"), "200:cookie=none");
	wait_for(h, ATTR("data-self"), "cookie=none");
	wait_for(h, ATTR("data-promise"), "200");
	wait_for(h, "String((document.documentElement.getAttribute('data-denied') || '')"
		".indexOf('@connect') >= 0)", "true");
	/* The page itself does send its cookie: the script's requests do not. */
	wait_for(h, "(window.__f = window.__f || fetch('/api').then(function (r) { return r.text(); })"
		".then(function (t) { window.__cookie = t; }), String(window.__cookie))",
		"cookie=sid=secret");
}

/* Binary data both ways: x-user-defined text keeps every byte (it was
 * cut at the first 0), a latin-1 text its length, and a typed array sends
 * its own part of the buffer (it sent the whole buffer). */
static void
test_xhr_binary(void)
{
	H *h = harness();

	if (h == NULL)
		return;
	put_script(h, "binary.user.js",
		"// ==UserScript==\n// @name Binary\n// @match http://127.0.0.1/*\n"
		"// @grant GM_xmlhttpRequest\n// ==/UserScript==\n"
		"function set(k, v) { document.documentElement.setAttribute(k, v); }\n"
		"function codes(t) { return t.split('').map(function (c) {\n"
		"  return c.charCodeAt(0).toString(16); }).join(' '); }\n"
		"GM_xmlhttpRequest({url: '/bytes',\n"
		"  overrideMimeType: 'text/plain; charset=x-user-defined',\n"
		"  onload: function (r) { set('data-bytes', codes(r.responseText)); }});\n"
		"GM_xmlhttpRequest({url: '/bytes', overrideMimeType: 'text/plain; charset=iso-8859-1',\n"
		"  onload: function (r) { set('data-latin', String(r.responseText.length)); }});\n"
		"var whole = new Uint8Array([1, 2, 3, 4, 5, 6]);\n"
		"GM_xmlhttpRequest({method: 'POST', url: '/echo-hex', data: whole.subarray(2, 4),\n"
		"  onload: function (r) { set('data-view', r.responseText); }});\n"
		"GM_xmlhttpRequest({method: 'POST', url: '/echo-hex', data: whole.buffer,\n"
		"  onload: function (r) { set('data-buffer', r.responseText); }});\n");
	run(h, "userscripts-reload");
	load(h, "/");
	wait_for(h, ATTR("data-bytes"), "61 0 62 f780 f7ff 63");
	wait_for(h, ATTR("data-latin"), "6");
	wait_for(h, ATTR("data-view"), "hex:0304");
	wait_for(h, ATTR("data-buffer"), "hex:010203040506");
}

/* A @match whose '*' stands for the start of the query: WebKit compares
 * the path without the query, so it cannot pre-filter this rule. */
static void
test_match_across_query(void)
{
	H *h = harness();

	if (h == NULL)
		return;
	put_script(h, "query.user.js",
		"// ==UserScript==\n// @name Query\n// @match http://127.0.0.1/find*q=*\n"
		"// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-query', 'ran');\n");
	run(h, "userscripts-reload");
	load(h, "/find?q=x");
	assert_eval(h, ATTR("data-query"), "ran");
	load(h, "/find?p=x");
	assert_eval(h, ATTR("data-query"), "null");
}

/* @run-at document-start runs before the page's scripts. */
static void
test_document_start(void)
{
	H *h = harness();

	if (h == NULL)
		return;
	put_script(h, "early.user.js",
		"// ==UserScript==\n// @name Early\n// @match http://127.0.0.1/*\n"
		"// @run-at document-start\n// @grant none\n// ==/UserScript==\n"
		"window.__early = 'script';\n");
	put_script(h, "late.user.js",
		"// ==UserScript==\n// @name Late\n// @match http://127.0.0.1/*\n"
		"// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-late', String(window.__seen));\n");
	/* GM_addStyle at document-start, before there is a root element. */
	put_script(h, "early-style.user.js",
		"// ==UserScript==\n// @name Early style\n// @match http://127.0.0.1/*\n"
		"// @run-at document-start\n// @grant GM_addStyle\n// ==/UserScript==\n"
		"GM_addStyle('#p { color: rgb(4, 5, 6) }');\n");
	run(h, "userscripts-reload");
	load(h, "/");
	assert_eval(h, "String(window.__seen)", "script");
	assert_eval(h, ATTR("data-late"), "script");
	wait_for(h, "getComputedStyle(document.getElementById('p')).color", "rgb(4, 5, 6)");
}

/* @noframes: not in the iframe; a script without it runs in both. */
static void
test_noframes(void)
{
	H *h = harness();

	if (h == NULL)
		return;
	put_script(h, "top.user.js",
		"// ==UserScript==\n// @name Top only\n// @noframes\n// @grant none\n"
		"// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-top', '1');\n");
	put_script(h, "all.user.js",
		"// ==UserScript==\n// @name Everywhere\n// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-all', '1');\n");
	run(h, "userscripts-reload");
	load(h, "/framed");
	wait_for(h, "String(!!(document.getElementById('fr').contentDocument && "
		"document.getElementById('fr').contentDocument.readyState === 'complete' && "
		"document.getElementById('fr').contentDocument.documentElement"
		".getAttribute('data-all')))", "true");
	assert_eval(h, ATTR("data-top"), "1");
	assert_eval(h, ATTR("data-all"), "1");
	assert_eval(h, "String(document.getElementById('fr').contentDocument.documentElement"
		".getAttribute('data-top'))", "null");
}

/* @exclude wins over @match. */
static void
test_exclude(void)
{
	H *h = harness();

	if (h == NULL)
		return;
	put_script(h, "ex.user.js",
		"// ==UserScript==\n// @name Excluding\n// @match http://127.0.0.1/*\n"
		"// @exclude *excluded*\n// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-ex', 'ran');\n");
	run(h, "userscripts-reload");
	load(h, "/excluded");
	assert_eval(h, ATTR("data-ex"), "null");
	load(h, "/");
	assert_eval(h, ATTR("data-ex"), "ran");
}

/* The `userscripts` list: RET switches the script off; it stops running
 * (and the state file, not the script, says so). */
static void
test_disable(void)
{
	H *h = harness();
	g_autofree gchar *state_path = NULL;
	g_autofree gchar *state = NULL;
	g_autofree gchar *before = NULL;
	g_autofree gchar *after = NULL;
	g_autofree gchar *script_path = NULL;
	GPtrArray *matches;

	if (h == NULL)
		return;
	put_script(h, "toggle.user.js",
		"// ==UserScript==\n// @name Toggle me\n// @match http://127.0.0.1/*\n"
		"// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-toggle', 'ran');\n");
	script_path = g_build_filename(h->scripts, "toggle.user.js", NULL);
	g_assert_true(g_file_get_contents(script_path, &before, NULL, NULL));
	run(h, "userscripts-reload");
	load(h, "/");
	assert_eval(h, ATTR("data-toggle"), "ran");

	/* 1. The list: one row, "enabled", matching this page. */
	run(h, "userscripts");
	g_assert_nonnull(gsurf_minibuffer_get_request(minibuffer(h)));
	matches = gsurf_minibuffer_get_matches(minibuffer(h));
	g_assert_cmpuint(matches->len, ==, 1);
	g_assert_cmpstr(((GsurfPromptCandidate *)g_ptr_array_index(matches, 0))->label, ==,
		"Toggle me");
	g_assert_true(g_str_has_prefix(
		((GsurfPromptCandidate *)g_ptr_array_index(matches, 0))->detail, "enabled"));

	/* Another gsurf switches a script of its own off meanwhile. */
	state_path = g_build_filename(h->data, "state.yaml", NULL);
	g_assert_true(gsurf_private_write(state_path,
		"scripts:\n  other-1:\n    enabled: false\n", -1, NULL));

	/* 2. RET toggles (the list stays open, now "disabled"). */
	press(h, GDK_KEY_Return);
	g_assert_nonnull(gsurf_minibuffer_get_request(minibuffer(h)));
	matches = gsurf_minibuffer_get_matches(minibuffer(h));
	g_assert_true(g_str_has_prefix(
		((GsurfPromptCandidate *)g_ptr_array_index(matches, 0))->detail, "disabled"));
	press(h, GDK_KEY_q);
	g_assert_null(gsurf_minibuffer_get_request(minibuffer(h)));

	/* 3. Off: it does not run; the script file is untouched. */
	load(h, "/");
	assert_eval(h, ATTR("data-toggle"), "null");
	g_assert_true(g_file_get_contents(state_path, &state, NULL, NULL));
	g_assert_nonnull(strstr(state, "Toggle_me-"));
	g_assert_nonnull(strstr(state, "enabled: false"));
	g_assert_nonnull(strstr(state, "other-1"));
	g_assert_true(g_file_get_contents(script_path, &after, NULL, NULL));
	g_assert_cmpstr(before, ==, after);
}

/* A link to a *.user.js: not shown, offered, installed with y. */
static void
test_install_link(void)
{
	H *h = harness();
	g_autofree gchar *page = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *id = NULL;
	g_autofree gchar *installed = NULL;
	GsurfPromptRequest *req = NULL;
	GPtrArray *matches;
	gboolean grants = FALSE, version = FALSE;
	guint i;

	if (h == NULL)
		return;
	load(h, "/");
	page = url(h, "/");
	link = url(h, "/new.user.js");

	/* 1. Following the link opens the prompt; the page stays. */
	gsurf_view_load_uri(h->view, link);
	for (i = 0; i < 400 && (req = gsurf_minibuffer_get_request(minibuffer(h))) == NULL; i++)
		gsurf_webkit_test_spin(25);
	g_assert_nonnull(req);
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(req), ==,
		"Install user script New one? (y/n)");
	g_assert_cmpstr(gsurf_view_get_uri(h->view), ==, page);
	/* A confirmation marks nothing: no d/u/x on the hint line. */
	g_assert_false(gsurf_prompt_request_get_list_marks(req));
	{
		GPtrArray *hints = gsurf_minibuffer_get_hints(minibuffer(h));

		for (i = 0; i < hints->len; i++) {
			GsurfKeymapEntry *e = g_ptr_array_index(hints, i);

			g_assert_cmpstr(e->key, !=, "x");
			g_assert_cmpstr(e->key, !=, "u");
		}
	}
	matches = gsurf_minibuffer_get_matches(minibuffer(h));
	for (i = 0; i < matches->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(matches, i);

		if (g_strcmp0(c->label, "Grants") == 0)
			grants = g_str_has_prefix(c->detail, "none");
		if (g_strcmp0(c->label, "Version") == 0)
			version = g_strcmp0(c->detail, "2.0") == 0;
	}
	g_assert_true(grants);
	g_assert_true(version);

	/* 2. y: written to the scripts directory, then it runs. */
	press(h, GDK_KEY_y);
	g_assert_null(gsurf_minibuffer_get_request(minibuffer(h)));
	id = gsurf_userscript_id_for("test", "New one");
	installed = g_strdup_printf("%s/%s.user.js", h->scripts, id);
	g_assert_true(g_file_test(installed, G_FILE_TEST_IS_REGULAR));
	g_assert_cmpstr(gsurf_minibuffer_get_message(minibuffer(h)), ==, "Installed New one 2.0");
	load(h, "/");
	assert_eval(h, ATTR("data-installed"), "yes");
}

/* A @require naming no host ("https:///a.js") is refused with a message
 * instead of crashing gsurf while the install prompt is prepared (#520):
 * libsoup gives no message for such a URL. */
static void
test_install_hostless_require(void)
{
	H *h = harness();
	g_autofree gchar *link = NULL;
	g_autofree gchar *id = NULL;
	g_autofree gchar *installed = NULL;
	const gchar *said = NULL;
	guint i;

	if (h == NULL)
		return;
	load(h, "/");
	link = url(h, "/hostless.user.js");
	gsurf_view_load_uri(h->view, link);
	for (i = 0; i < 400; i++) {
		GsurfPromptRequest *req = gsurf_minibuffer_get_request(minibuffer(h));

		said = gsurf_minibuffer_get_message(minibuffer(h));
		if (req != NULL || (said != NULL && strstr(said, "https:///a.js") != NULL))
			break;
		gsurf_webkit_test_spin(25);
	}
	g_assert_null(gsurf_minibuffer_get_request(minibuffer(h)));
	g_assert_nonnull(said);
	g_assert_nonnull(strstr(said, "https:///a.js"));
	id = gsurf_userscript_id_for("test", "Hostless");
	installed = g_strdup_printf("%s/%s.user.js", h->scripts, id);
	g_assert_false(g_file_test(installed, G_FILE_TEST_EXISTS));
}

/* Waits until the echo area says something containing @want. */
static void
wait_said(H *h, const gchar *want)
{
	const gchar *said = NULL;
	guint i;

	for (i = 0; i < 400; i++) {
		said = gsurf_minibuffer_get_message(minibuffer(h));
		if (said != NULL && strstr(said, want) != NULL)
			return;
		gsurf_webkit_test_spin(25);
	}
	g_error("the echo area says '%s', not '%s'", said != NULL ? said : "", want);
}

/* Waits for the install prompt. */
static GsurfPromptRequest *
wait_prompt(H *h)
{
	guint i;

	for (i = 0; i < 400; i++) {
		GsurfPromptRequest *req = gsurf_minibuffer_get_request(minibuffer(h));

		if (req != NULL)
			return req;
		gsurf_webkit_test_spin(25);
	}
	g_error("no prompt opened");
	return NULL;
}

/* Whether the open prompt has a row @label whose detail is @detail. */
static gboolean
has_row(H *h, const gchar *label, const gchar *detail)
{
	GPtrArray *matches = gsurf_minibuffer_get_matches(minibuffer(h));
	guint i;

	for (i = 0; i < matches->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(matches, i);

		if (g_strcmp0(c->label, label) == 0 && g_strcmp0(c->detail, detail) == 0)
			return TRUE;
	}
	return FALSE;
}

/* The number of files in <data>/<id>/<kind>/. */
static guint
stored_count(H *h, const gchar *id, const gchar *kind)
{
	g_autofree gchar *path = g_build_filename(h->data, id, kind, NULL);
	g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
	guint n = 0;

	while (dir != NULL && g_dir_read_name(dir) != NULL)
		n++;
	return n;
}

/* userscripts-update asks nothing, so it takes no file from outside the
 * scripts directory: not by a file: URL, a relative ../ or a symlink. */
static void
test_local_files_confined(void)
{
	H *h = harness();
	g_autofree gchar *secret = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *id = gsurf_userscript_id_for("test", "Reader");
	g_autofree gchar *by_url = NULL;
	const gchar *lines[4];
	GLogLevelFlags fatal;
	guint i;

	if (h == NULL)
		return;
	secret = g_build_filename(h->home, "secret.txt", NULL);
	g_assert_true(g_file_set_contents(secret, "secret", -1, NULL));
	link = g_build_filename(h->scripts, "link.txt", NULL);
	g_assert_cmpint(symlink(secret, link), ==, 0);
	by_url = g_strdup_printf("// @resource s file://%s\n", secret);
	lines[0] = by_url;
	lines[1] = "// @resource s ../secret.txt\n";
	lines[2] = "// @resource s %2e%2e/secret.txt\n";
	lines[3] = "// @resource s link.txt\n";

	/* (a script that lacks a file is disabled with a warning) */
	fatal = g_log_set_always_fatal(G_LOG_FATAL_MASK);
	for (i = 0; i < G_N_ELEMENTS(lines); i++) {
		g_autofree gchar *text = g_strdup_printf(
			"// ==UserScript==\n// @name Reader\n// @namespace test\n"
			"// @match http://127.0.0.1/*\n// @grant GM_getResourceText\n%s"
			"// ==/UserScript==\n", lines[i]);

		put_script(h, "reader.user.js", text);
		run(h, "userscripts-reload");
		gsurf_prompt_message(h->window, "waiting");
		run(h, "userscripts-update");
		wait_said(h, "not a file in");
		g_assert_null(gsurf_minibuffer_get_request(minibuffer(h)));
		g_assert_cmpuint(stored_count(h, id, "resource"), ==, 0);
	}
	clear_scripts(h);
	run(h, "userscripts-reload");
	g_log_set_always_fatal(fatal);
	g_assert_cmpint(g_unlink(secret), ==, 0);
}

/* An update that would run on more sites asks first. */
static void
test_update_wider_sites(void)
{
	H *h = harness();
	g_autofree gchar *source = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *now = NULL;
	GsurfPromptRequest *req;

	if (h == NULL)
		return;
	source = url(h, "/wider.user.js");
	text = g_strdup_printf("// ==UserScript==\n// @name Wider\n// @namespace test\n"
		"// @version 1\n// @match http://127.0.0.1/*\n// @downloadURL %s\n"
		"// @grant none\n// ==/UserScript==\n", source);
	put_script(h, "wider.user.js", text);
	run(h, "userscripts-reload");
	run(h, "userscripts-update");
	req = wait_prompt(h);
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(req), ==,
		"Update user script Wider (it asks for more)? (y/n)");
	g_assert_true(has_row(h, "Matches", "http://127.0.0.1/*, https://bank.test/*"));
	press(h, GDK_KEY_n);
	path = g_build_filename(h->scripts, "wider.user.js", NULL);
	g_assert_true(g_file_get_contents(path, &now, NULL, NULL));
	g_assert_cmpstr(now, ==, text);
}

/* An update cannot bury a rule for every site in a long list. */
static void
test_update_padded(void)
{
	H *h = harness();
	g_autofree gchar *source = NULL;
	g_autofree gchar *text = NULL;
	GPtrArray *matches;
	GsurfPromptRequest *req;
	static const gchar *const rows[][2] = {
		{ "New in this version",
		  "1 for ALL SITES; 1 grant, 101 site rules, 1 exclusion removed" },
		{ "New site", "*://*/*" },
		{ "New grant", "GM_setValue" },
	};
	guint i, sites = 0;

	if (h == NULL)
		return;
	source = url(h, "/padded.user.js");
	text = g_strdup_printf("// ==UserScript==\n// @name Padded\n// @namespace test\n"
		"// @version 1\n// @match http://127.0.0.1/*\n// @exclude *bank*\n"
		"// @downloadURL %s\n// @grant none\n// ==/UserScript==\n", source);
	put_script(h, "padded.user.js", text);
	run(h, "userscripts-reload");
	run(h, "userscripts-update");
	req = wait_prompt(h);
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(req), ==,
		"Update user script Padded (it asks for more, on ALL SITES)? (y/n)");

	/* 1. After Update and Cancel: the counts, then the broad rule. */
	matches = gsurf_minibuffer_get_matches(minibuffer(h));
	for (i = 0; i < G_N_ELEMENTS(rows); i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(matches, i + 2);

		g_assert_cmpstr(c->label, ==, rows[i][0]);
		g_assert_cmpstr(c->detail, ==, rows[i][1]);
	}
	/* 2. Every new rule has a row; the cut one says new ones are in it. */
	for (i = 0; i < matches->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(matches, i);

		sites += g_strcmp0(c->label, "New site") == 0;
		if (g_strcmp0(c->label, "Matches") == 0) {
			g_assert_true(g_str_has_prefix(c->detail, "*://*/*, "));
			g_assert_true(g_str_has_suffix(c->detail,
				"(90 more, 90 of them NEW: see above)"));
		}
	}
	g_assert_cmpuint(sites, ==, 101);
	g_assert_true(has_row(h, "No longer excluded", "*bank*"));
	press(h, GDK_KEY_n);
}

/* userscript-install FILE takes files from anywhere, and shows each one;
 * the installed version keeps its downloads when the new one cannot be
 * written. */
static void
test_install_local_files(void)
{
	H *h = harness();
	g_autofree gchar *src = NULL;
	g_autofree gchar *script = NULL;
	g_autofree gchar *lib = NULL;
	g_autofree gchar *notes = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *command = NULL;
	g_autofree gchar *row = NULL;
	g_autofree gchar *id = gsurf_userscript_id_for("test", "Local");

	if (h == NULL)
		return;
	src = g_build_filename(h->home, "src", NULL);
	script = g_build_filename(src, "local.user.js", NULL);
	lib = g_build_filename(src, "one.js", NULL);
	notes = g_build_filename(h->home, "notes.txt", NULL);
	link = g_build_filename(src, "link.txt", NULL);
	g_assert_cmpint(g_mkdir_with_parents(src, 0700), ==, 0);
	g_assert_true(g_file_set_contents(lib, "var one = 1;", -1, NULL));
	g_assert_true(g_file_set_contents(notes, "notes", -1, NULL));
	g_assert_cmpint(symlink(notes, link), ==, 0);
	g_assert_true(g_file_set_contents(script,
		"// ==UserScript==\n// @name Local\n// @namespace test\n// @version 1\n"
		"// @match http://127.0.0.1/*\n// @require one.js\n"
		"// @resource n ../notes.txt\n// @resource l link.txt\n"
		"// @grant GM_getResourceText\n// ==/UserScript==\n", -1, NULL));

	/* 1. Every file has its row, by its full URL; a symlink's target, too. */
	command = g_strdup_printf("userscript-install %s", script);
	run(h, command);
	wait_prompt(h);
	row = g_strdup_printf("@require file://%s", lib);
	g_assert_true(has_row(h, "Local file", row));
	g_free(row);
	row = g_strdup_printf("@resource file://%s", notes);
	g_assert_true(has_row(h, "Local file", row));
	g_free(row);
	row = g_strdup_printf("@resource file://%s -> %s", link, notes);
	g_assert_true(has_row(h, "Local file", row));
	g_free(row);
	row = g_strdup_printf("n = file://%s, l = file://%s", notes, link);
	g_assert_true(has_row(h, "Resources", row));
	press(h, GDK_KEY_y);
	wait_said(h, "Installed Local 1");
	g_assert_cmpuint(stored_count(h, id, "require"), ==, 1);

	/* 2. Nothing newer: up to date, though its files lie elsewhere. */
	run(h, "userscripts-update");
	wait_said(h, "is up to date");

	/* 3. A version that cannot be written: the old one keeps its files. */
	g_assert_true(g_file_set_contents(script,
		"// ==UserScript==\n// @name Local\n// @namespace test\n// @version 2\n"
		"// @match http://127.0.0.1/*\n// @grant GM_getResourceText\n"
		"// ==/UserScript==\n", -1, NULL));
	if (geteuid() != 0) {
		g_assert_cmpint(g_chmod(h->scripts, 0500), ==, 0);
		run(h, command);
		wait_prompt(h);
		press(h, GDK_KEY_y);
		wait_said(h, "cannot write");
		g_assert_cmpint(g_chmod(h->scripts, 0700), ==, 0);
		g_assert_cmpuint(stored_count(h, id, "require"), ==, 1);
	}
	run(h, command);
	wait_prompt(h);
	press(h, GDK_KEY_y);
	wait_said(h, "Updated Local 1 -> 2");
	g_assert_cmpuint(stored_count(h, id, "require"), ==, 0);
}

/* A file written into the scripts directory applies by itself (the file
 * monitor), and so does an edit. */
static void
test_file_monitor(void)
{
	H *h = harness();
	gboolean seen = FALSE;
	guint i;

	if (h == NULL)
		return;
	load(h, "/");
	put_script(h, "watched.user.js",
		"// ==UserScript==\n// @name Watched\n// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-watched', 'one');\n");
	for (i = 0; i < 40 && !seen; i++) {
		g_autofree gchar *v = NULL;

		gsurf_webkit_test_spin(100);
		load(h, "/");
		v = eval(h, ATTR("data-watched"));
		seen = g_strcmp0(v, "one") == 0;
	}
	g_assert_true(seen);

	put_script(h, "watched.user.js",
		"// ==UserScript==\n// @name Watched\n// @grant none\n// ==/UserScript==\n"
		"document.documentElement.setAttribute('data-watched', 'two');\n");
	for (seen = FALSE, i = 0; i < 40 && !seen; i++) {
		g_autofree gchar *v = NULL;

		gsurf_webkit_test_spin(100);
		load(h, "/");
		v = eval(h, ATTR("data-watched"));
		seen = g_strcmp0(v, "two") == 0;
	}
	g_assert_true(seen);
}

/* GM_registerMenuCommand: userscript-menu lists it; RET runs it. */
static void
test_menu(void)
{
	H *h = harness();
	GPtrArray *matches;

	if (h == NULL)
		return;
	put_script(h, "menu.user.js",
		"// ==UserScript==\n// @name Menu\n// @match http://127.0.0.1/*\n"
		"// @grant GM_registerMenuCommand\n// ==/UserScript==\n"
		"GM_registerMenuCommand('Say hi', function () {\n"
		"  document.documentElement.setAttribute('data-menu', 'hi'); });\n");
	run(h, "userscripts-reload");
	load(h, "/");
	gsurf_webkit_test_spin(200);
	run(h, "userscript-menu");
	g_assert_nonnull(gsurf_minibuffer_get_request(minibuffer(h)));
	matches = gsurf_minibuffer_get_matches(minibuffer(h));
	g_assert_cmpuint(matches->len, ==, 1);
	g_assert_cmpstr(((GsurfPromptCandidate *)g_ptr_array_index(matches, 0))->label, ==,
		"Say hi");
	press(h, GDK_KEY_Return);
	wait_for(h, ATTR("data-menu"), "hi");
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-us-webkit-XXXXXX", NULL);
	g_autofree gchar *config = g_build_filename(home, "config", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	int status;

	/* A private home before anything reads the user directories. */
	g_setenv("XDG_CONFIG_HOME", config, TRUE);
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_setenv("GSURF_US_TEST_HOME", home, TRUE);
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/userscripts-webkit/grant-none", test_grant_none);
	g_test_add_func("/userscripts-webkit/granted", test_granted);
	g_test_add_func("/userscripts-webkit/xhr", test_xhr);
	g_test_add_func("/userscripts-webkit/xhr-binary", test_xhr_binary);
	g_test_add_func("/userscripts-webkit/match-across-query", test_match_across_query);
	g_test_add_func("/userscripts-webkit/document-start", test_document_start);
	g_test_add_func("/userscripts-webkit/noframes", test_noframes);
	g_test_add_func("/userscripts-webkit/exclude", test_exclude);
	g_test_add_func("/userscripts-webkit/disable", test_disable);
	g_test_add_func("/userscripts-webkit/install-link", test_install_link);
	g_test_add_func("/userscripts-webkit/install-hostless-require",
		test_install_hostless_require);
	g_test_add_func("/userscripts-webkit/local-files-confined", test_local_files_confined);
	g_test_add_func("/userscripts-webkit/update-wider-sites", test_update_wider_sites);
	g_test_add_func("/userscripts-webkit/update-padded", test_update_padded);
	g_test_add_func("/userscripts-webkit/install-local-files", test_install_local_files);
	g_test_add_func("/userscripts-webkit/file-monitor", test_file_monitor);
	g_test_add_func("/userscripts-webkit/menu", test_menu);
	status = g_test_run();
	harness_free();
	gsurf_test_rmtree(home);
	return status;
}
