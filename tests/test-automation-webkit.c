/*
 * test-automation-webkit.c - Driving a page with gsurfctl
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A real window on loopback pages, a control server on a socket and the
 * built gsurfctl run against it, so each case covers the command line,
 * the protocol, the core and the engine at once:
 *   - eval: --await, statements, thrown errors, -f, --arg (quotes stay
 *     data), a page whose CSP forbids eval(), a cross-origin frame;
 *   - wait: every condition, a load, the exit status of a timeout;
 *   - click, type --clear, key, select, check, upload, fill;
 *   - request: session and headers, bodies both ways, CORS enforced and
 *     explained, --ignore-cors, and the page still under CORS after it;
 *   - reload --ignore-cors: that document only;
 *   - cookies, HttpOnly ones included, in each form;
 *   - watch network: redacted, with --show-secrets, with --bodies, one
 *     view only, off again when the client goes;
 *   - what a secret hold and kiosk mode refuse.
 *
 * Runs only with GSURF_TEST_GUI=1 (make test-gui), on both toolkits.
 */

#include <gsurf.h>
#include <control/gsurf-control.h>
#include <signal.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

static gchar      *tmp_root;
static gchar      *ctl_path;
static SoupServer *site;        /* 127.0.0.1: the page's own */
static guint16     port;
static SoupServer *other;       /* localhost: another origin */
static guint16     other_port;
static gchar      *last_request;  /* "METHOD path|authorization|cookie|origin|body" */

/* A JSON Web Token's shape; nothing signed it. */
#define TOKEN "eyJhbGciOiJub25lIn0.eyJzdWIiOiJ6YWNoIn0.c2ln"

#define WAIT_UNTIL(cond) G_STMT_START { \
	guint wait_i_; \
	for (wait_i_ = 0; wait_i_ < 600 && !(cond); wait_i_++) \
		gsurf_webkit_test_spin(25); \
	g_assert_true(cond); \
} G_STMT_END

#define ASSERT_HAS(text, needle) G_STMT_START { \
	if (strstr((text), (needle)) == NULL) \
		g_error("'%s' not in: %s", (needle), (text)); \
} G_STMT_END

#define ASSERT_LACKS(text, needle) G_STMT_START { \
	if (strstr((text), (needle)) != NULL) \
		g_error("'%s' in: %s", (needle), (text)); \
} G_STMT_END

/* ------------------------------------------------------------------ */
/* The two sites                                                       */
/* ------------------------------------------------------------------ */

static const gchar app_page[] =
	"<!doctype html><html><head><title>app</title></head><body>"
	"<input id='user' value='old'><input id='pw' type='password'>"
	"<button id='go' onclick=\"document.title='went:'+document.getElementById('user').value\">"
	"Go</button>"
	"<select id='color'><option value='r'>Red</option><option value='g'>Green</option></select>"
	"<select id='many' multiple><option>a</option><option>b</option><option>c</option></select>"
	"<input type='checkbox' id='agree'><div id='sw' role='switch' aria-checked='false' "
	"onclick=\"this.setAttribute('aria-checked',this.getAttribute('aria-checked')!=='true')\">"
	"switch</div>"
	"<input type='file' id='file' multiple><div id='log'></div>"
	"<div id='hidden' style='display:none'>hidden</div><div id='spinner'>busy</div>"
	"<script>document.addEventListener('change',(e)=>{"
	"document.getElementById('log').textContent+=e.target.id+';';});"
	"window.start=()=>{setTimeout(()=>{document.getElementById('spinner').remove();"
	"document.getElementById('hidden').style.display='block';"
	"const d=document.createElement('p');d.id='late';d.textContent='late';"
	"document.body.append(d);window.ready={n:7};},500);};"
	"document.addEventListener('keydown',(e)=>{if(e.key==='Enter')document.title='enter';});"
	"</script></body></html>";

static void
respond(SoupServerMessage *msg, guint status, const gchar *type, const gchar *body)
{
	soup_server_message_set_status(msg, status, NULL);
	soup_server_message_set_response(msg, type, SOUP_MEMORY_COPY, body, strlen(body));
}

static gboolean
on_slow(gpointer user_data)
{
	respond(user_data, 200, "text/html", "<!doctype html><title>slow</title><p>at last</p>");
	soup_server_message_unpause(user_data);
	g_object_unref(user_data);
	return G_SOURCE_REMOVE;
}

static void
serve(SoupServer *srv, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer user_data)
{
	SoupMessageHeaders *in = soup_server_message_get_request_headers(msg);
	SoupMessageHeaders *out = soup_server_message_get_response_headers(msg);
	SoupMessageBody *body = soup_server_message_get_request_body(msg);
	g_autofree gchar *text = NULL;

	(void)query;
	(void)user_data;
	if (g_str_has_prefix(path, "/api/")) {
		const gchar *auth = soup_message_headers_get_one(in, "Authorization");
		const gchar *cookie = soup_message_headers_get_list(in, "Cookie");
		const gchar *origin = soup_message_headers_get_one(in, "Origin");

		g_free(last_request);
		last_request = g_strdup_printf("%s %s|%s|%s|%s|%.*s",
			soup_server_message_get_method(msg), path, auth != NULL ? auth : "-",
			cookie != NULL ? cookie : "-", origin != NULL ? origin : "-",
			(gint)body->length, body->data != NULL ? body->data : "");
	}

	if (srv == other) {
		/* The other site: /api/open allows everyone, /api/closed nobody. */
		if (g_strcmp0(path, "/api/open") == 0)
			soup_message_headers_append(out, "Access-Control-Allow-Origin", "*");
		if (g_strcmp0(path, "/inner") == 0) {
			respond(msg, 200, "text/html", "<!doctype html><title>inner</title>"
				"<input id='card' value='in the frame'>");
			return;
		}
		respond(msg, 200, "application/json", "{\"from\":\"other\"}");
		return;
	}
	if (g_strcmp0(path, "/app") == 0) {
		soup_message_headers_append(out, "Set-Cookie", "sid=topsecret1; HttpOnly; Path=/");
		soup_message_headers_append(out, "Set-Cookie", "theme=dark; Path=/; Max-Age=3600");
		respond(msg, 200, "text/html", app_page);
	} else if (g_strcmp0(path, "/slow") == 0) {
		/* nothing for a while: a page that has not even started to come */
		soup_server_message_pause(msg);
		g_timeout_add(700, on_slow, g_object_ref(msg));
	} else if (g_strcmp0(path, "/csp") == 0) {
		soup_message_headers_append(out, "Content-Security-Policy",
			"default-src 'none'; script-src 'none'; connect-src 'none'");
		respond(msg, 200, "text/html", "<!doctype html><title>csp</title><p id='x'>strict</p>");
	} else if (g_strcmp0(path, "/framed") == 0) {
		text = g_strdup_printf("<!doctype html><title>framed</title>"
			"<iframe src='http://localhost:%u/inner'></iframe>", other_port);
		respond(msg, 200, "text/html", text);
	} else if (g_strcmp0(path, "/api/moved") == 0) {
		soup_message_headers_replace(out, "Location", "/api/me?token=query-secret");
		respond(msg, 302, "text/plain", "");
	} else if (g_strcmp0(path, "/api/missing") == 0) {
		respond(msg, 404, "text/plain", "no such thing");
	} else if (g_strcmp0(path, "/api/binary") == 0) {
		soup_server_message_set_status(msg, 200, NULL);
		soup_server_message_set_response(msg, "application/octet-stream", SOUP_MEMORY_STATIC,
			"\x00\x01\xff\xfe", 4);
	} else if (g_strcmp0(path, "/api/big") == 0) {
		text = g_strnfill(3 * 1024 * 1024, 'x');
		respond(msg, 200, "text/plain", text);
	} else {
		respond(msg, 200, "application/json",
			"{\"id\":42,\"name\":\"zach\",\"access_token\":\"body-secret\"}");
	}
}

/* ------------------------------------------------------------------ */
/* Harness                                                             */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfModuleManager *mgr;
	GsurfWindow        *window;
	GsurfView          *view;
	GsurfControlServer *server;
	gchar              *socket;
} H;

static gchar *
url(const gchar *path)
{
	return g_strdup_printf("http://127.0.0.1:%u%s", port, path);
}

static gchar *
other_url(const gchar *path)
{
	return g_strdup_printf("http://localhost:%u%s", other_port, path);
}

/* Loads @path in the first view and waits for it. */
static void
go(H *h, const gchar *path)
{
	g_autofree gchar *address = url(path);

	gsurf_view_load_uri(h->view, address);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(h->view), path + 1) == 0 &&
		gsurf_view_get_estimated_load_progress(h->view) >= 1.0);
}

static gboolean
h_init(H *h)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *frames = gsurf_webkit_test_module_path("frames");
	GsurfModule *module;

	memset(h, 0, sizeof(*h));
	if (!gsurf_webkit_test_init())
		return FALSE;
	if (!g_file_test(ctl_path, G_FILE_TEST_IS_EXECUTABLE) ||
	    !g_file_test(frames, G_FILE_TEST_EXISTS)) {
		g_test_skip("gsurfctl or the frames module is not built");
		return FALSE;
	}
	h->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(h->config,
		"browser:\n  homepage: about:blank\nmodules:\n  frames:\n    enabled: true\n", -1,
		&error));
	g_assert_no_error(error);
	gsurf_config_set_default(h->config);
	h->app = gsurf_application_new(h->config);

	/* frames gives the web process its extension: before the first view */
	h->mgr = g_object_ref(gsurf_module_manager_get_default());
	gsurf_module_manager_set_application(h->mgr, h->app);
	gsurf_module_manager_set_config(h->mgr, h->config);
	module = gsurf_module_manager_get_module(h->mgr, "frames");
	if (module == NULL)
		module = gsurf_module_manager_load_module(h->mgr, frames, &error);
	g_assert_no_error(error);
	gsurf_module_set_enabled(module, TRUE);
	gsurf_module_manager_activate_all(h->mgr);

	h->window = gsurf_window_new();
	h->view = gsurf_view_new_full(NULL, NULL, NULL, FALSE);
	gsurf_window_add_view(h->window, h->view);
	g_object_unref(h->view);
	gsurf_application_add_window(h->app, h->window);
	h->server = gsurf_control_server_new(h->app);
	h->socket = g_build_filename(tmp_root, "auto.sock", NULL);
	g_assert_true(gsurf_control_server_start(h->server, h->socket, &error));
	g_assert_no_error(error);
	gsurf_window_present(h->window);
	go(h, "/app");
	return TRUE;
}

static void
h_free(H *h)
{
	gsurf_control_server_stop(h->server);
	g_clear_object(&h->server);
	g_clear_pointer(&h->socket, g_free);
	gsurf_module_manager_deactivate_all(h->mgr);
	gsurf_module_manager_set_application(h->mgr, NULL);
	gsurf_module_manager_set_config(h->mgr, NULL);
	g_clear_object(&h->mgr);
	gsurf_config_set_default(NULL);
	gtk_widget_set_visible(gsurf_window_get_native_widget(h->window), FALSE);
	g_clear_object(&h->window);
	g_clear_object(&h->app);
	g_clear_object(&h->config);
	gsurf_webkit_test_spin(50);
}

static GSubprocess *
spawn_ctl(H *h, GSubprocessFlags flags, const gchar *const *args)
{
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_autoptr(GError) error = NULL;
	GSubprocess *child;
	guint i;

	g_ptr_array_add(argv, ctl_path);
	g_ptr_array_add(argv, (gpointer)"-S");
	g_ptr_array_add(argv, h->socket);
	for (i = 0; args[i] != NULL; i++)
		g_ptr_array_add(argv, (gpointer)args[i]);
	g_ptr_array_add(argv, NULL);
	child = g_subprocess_newv((const gchar *const *)argv->pdata, flags, &error);
	g_assert_no_error(error);
	return child;
}

typedef struct {
	gboolean done;
	gchar   *out;
	gchar   *err;
} Proc;

static void
on_communicated(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Proc *p = user_data;

	g_subprocess_communicate_utf8_finish(G_SUBPROCESS(source), result, &p->out, &p->err, NULL);
	p->done = TRUE;
}

/*
 * Runs gsurfctl with @input on its standard input (or NULL) and expects
 * exit status @expect. Returns standard output, or standard error when
 * the command was to fail. The last newline is cut.
 */
static gchar *
ctl_in(H *h, gint expect, const gchar *input, ...) G_GNUC_NULL_TERMINATED;

static gchar *
ctl_in(H *h, gint expect, const gchar *input, ...)
{
	g_autoptr(GPtrArray) args = g_ptr_array_new();
	g_autoptr(GSubprocess) child = NULL;
	Proc p = { FALSE, NULL, NULL };
	const gchar *arg;
	gchar *text;
	va_list ap;

	va_start(ap, input);
	while ((arg = va_arg(ap, const gchar *)) != NULL)
		g_ptr_array_add(args, (gpointer)arg);
	va_end(ap);
	g_ptr_array_add(args, NULL);
	child = spawn_ctl(h, G_SUBPROCESS_FLAGS_STDIN_PIPE | G_SUBPROCESS_FLAGS_STDOUT_PIPE |
		G_SUBPROCESS_FLAGS_STDERR_PIPE, (const gchar *const *)args->pdata);
	g_subprocess_communicate_utf8_async(child, input != NULL ? input : "", NULL,
		on_communicated, &p);
	WAIT_UNTIL(p.done);
	if (g_subprocess_get_exit_status(child) != expect) {
		g_autofree gchar *line = g_strjoinv(" ", (gchar **)args->pdata);

		g_error("gsurfctl %s: exit %d, expected %d\nstdout: %s\nstderr: %s", line,
			g_subprocess_get_exit_status(child), expect, p.out, p.err);
	}
	text = expect == 0 ? g_steal_pointer(&p.out) : g_steal_pointer(&p.err);
	g_free(p.out);
	g_free(p.err);
	return g_strchomp(text);
}

#define ctl(h, expect, ...) ctl_in((h), (expect), NULL, __VA_ARGS__, NULL)

/* Runs a command that must print exactly @wanted. */
#define CTL_IS(h, wanted, ...) G_STMT_START { \
	g_autofree gchar *is_ = ctl((h), 0, __VA_ARGS__); \
	g_assert_cmpstr(is_, ==, (wanted)); \
} G_STMT_END

/* Runs a command that must fail with @status and say @needle. */
#define CTL_FAILS(h, status, needle, ...) G_STMT_START { \
	g_autofree gchar *why_ = ctl((h), (status), __VA_ARGS__); \
	ASSERT_HAS(why_, (needle)); \
} G_STMT_END

/* ------------------------------------------------------------------ */
/* Cases                                                               */
/* ------------------------------------------------------------------ */

static void
test_eval(void)
{
	H h;
	g_autofree gchar *file = g_build_filename(tmp_root, "script.js", NULL);
	g_autofree gchar *frame = NULL;
	g_autofree gchar *out = NULL;

	if (!h_init(&h))
		return;

	/* 1. A promise: its value, not the promise. */
	CTL_IS(&h, "42", "eval", "--await", "fetch('/api/me').then(r => r.json()).then(j => j.id)");
	CTL_IS(&h, "7", "eval", "--await", "await new Promise(r => setTimeout(() => r(7), 50));");
	CTL_IS(&h, "{\"a\":[1,\"b\"]}", "-j", "eval", "--await", "{a: [1, 'b']}");
	CTL_IS(&h, "null", "-j", "eval", "--await", "undefined");

	/* 2. Statements: `return` gives the value; nothing ran twice. */
	CTL_IS(&h, "1", "eval", "--await",
		"window.runs = (window.runs || 0) + 1; const n = window.runs; return n;");

	/* 3. What the script throws, and what is no script at all. */
	CTL_FAILS(&h, 1, "TypeError", "eval", "--await", "null.x");
	CTL_FAILS(&h, 1, "no good", "eval", "--await", "Promise.reject(new Error('no good'))");
	CTL_FAILS(&h, 1, "SyntaxError", "eval", "--await", "let let = ((");
	CTL_IS(&h, "1", "eval", "window.runs");
	CTL_FAILS(&h, 1, "SyntaxError", "eval", "--await",
		"window.runs++, JSON.parse('{bad')");
	CTL_IS(&h, "2", "eval", "window.runs");

	/* 4. Parameters are data, with and without --await. */
	CTL_IS(&h, "it's \"q\" \\ ${x}|3", "eval", "--arg", "s=it's \"q\" \\ ${x}", "--argjson",
		"n=3", "args.s + '|' + args.n");
	CTL_IS(&h, "a=b|number", "eval", "--await", "--arg=s=a=b", "--argjson", "n=3",
		"args.s + '|' + typeof args.n");
	CTL_FAILS(&h, 2, "not JSON", "eval", "--argjson", "n={", "args.n");
	CTL_FAILS(&h, 2, "NAME=VALUE", "eval", "--arg", "n", "args.n");

	/* 5. From a file and from standard input. */
	g_assert_true(g_file_set_contents(file, "const t = document.title;\nreturn t; // end",
		-1, NULL));
	CTL_IS(&h, "app", "eval", "--await", "-f", file);
	out = ctl_in(&h, 0, "document.title + '!'", "eval", "-f", "-", NULL);
	g_assert_cmpstr(out, ==, "app!");
	CTL_FAILS(&h, 2, "not both", "eval", "-f", file, "1");
	CTL_FAILS(&h, 2, "", "eval");

	/* 6. A page that forbids eval(): --await keeps exact values. */
	go(&h, "/csp");
	CTL_IS(&h, "{\"n\":1}", "-j", "eval", "--await", "({n: 1})");
	CTL_IS(&h, "strict", "eval", "--await", "--arg", "id=x",
		"document.getElementById(args.id).textContent");
	CTL_FAILS(&h, 1, "await", "eval", "--arg", "id=x", "args.id");

	/* 7. A cross-origin frame, which answers when its promise settles. */
	go(&h, "/framed");
	frame = g_strdup_printf("localhost:%u", other_port);
	CTL_IS(&h, "in the frame", "eval", "--await", "--frame", frame,
		"await new Promise(r => setTimeout(() => r(document.querySelector('#card').value), 50))");
	CTL_FAILS(&h, 1, "broke", "eval", "--await", "--frame", frame,
		"Promise.reject(new Error('broke'))");
	CTL_IS(&h, "5", "eval", "--await", "--frame", frame, "const five = 5; return five;");
	CTL_IS(&h, "", "wait", "#card", "--frame", frame);
	h_free(&h);
}

static void
test_wait(void)
{
	H h;
	g_autofree gchar *address = url("/app?second");
	g_autofree gchar *slow = url("/slow");
	g_autofree gchar *out = NULL;
	guint i;

	if (!h_init(&h))
		return;

	/* 1. What is not there yet, in every form, all at once. */
	CTL_IS(&h, "", "wait", "#user");
	CTL_IS(&h, "null", "-j", "eval", "start()");
	CTL_IS(&h, "n: 7", "wait", "#late", "--visible", "#hidden", "--gone", "#spinner",
		"--url", "*/app", "--load", "--js", "window.ready");

	/* 2. Time runs out: exit 5, whatever it waited for. */
	CTL_FAILS(&h, 5, "timed out", "-T", "0.5", "wait", "#never");
	CTL_FAILS(&h, 5, "timed out", "-T", "0.5", "wait", "--gone", "#user");
	CTL_FAILS(&h, 5, "timed out", "-T", "0.5", "wait", "--url", "*/other");
	CTL_FAILS(&h, 5, "nothere", "-T", "0.5", "wait", "--js", "nothere.x");
	CTL_FAILS(&h, 5, "timed out", "-T", "0.5", "wait", "--js", "new Promise(() => {})");

	/* 3. What can never come fails at once. */
	CTL_FAILS(&h, 1, "", "wait", "a[[");
	CTL_FAILS(&h, 1, "SyntaxError", "wait", "--js", "((");
	CTL_FAILS(&h, 2, "wait for what", "wait");

	/* 4. nav, then wait --load: the new page, not the old one. */
	CTL_IS(&h, "null", "-j", "eval", "window.old = 1, null");
	g_free(ctl(&h, 0, "nav", address));
	CTL_IS(&h, "", "wait", "--load", "--url", "*second");
	CTL_IS(&h, "undefined", "eval", "typeof window.old");
	g_free(ctl(&h, 0, "reload"));
	out = ctl(&h, 0, "-j", "wait", "--load", "--js", "document.title");
	ASSERT_HAS(out, "\"value\":\"app\"");
	ASSERT_HAS(out, "waited_ms");

	/* 5. The same against a slow server, and in a tab just opened. */
	CTL_IS(&h, "", "wait", "--load");
	g_free(ctl(&h, 0, "nav", slow));
	CTL_IS(&h, "", "wait", "--load");
	CTL_IS(&h, "at last", "text");
	for (i = 0; i < 2; i++) {
		g_autofree gchar *opened = i == 0 ? ctl(&h, 0, "-j", "open", slow)
		                                  : ctl(&h, 0, "-j", "open", slow, "--bg");
		g_autoptr(JsonNode) node = json_from_string(opened, NULL);
		g_autofree gchar *id = g_strdup_printf("%" G_GINT64_FORMAT,
			json_object_get_int_member(json_node_get_object(node), "id"));

		CTL_IS(&h, "", "wait", "--load", "--view", id);
		CTL_IS(&h, "at last", "text", "--view", id);
	}
	h_free(&h);
}

static void
test_input(void)
{
	H h;
	g_autofree gchar *one = g_build_filename(tmp_root, "one.txt", NULL);
	g_autofree gchar *two = g_build_filename(tmp_root, "two.bin", NULL);
	g_autofree gchar *out = NULL;

	if (!h_init(&h))
		return;

	/* 1. Typing, over what is there and instead of it. */
	CTL_IS(&h, "", "type", "#user", "new", "--clear");
	CTL_IS(&h, "new", "eval", "document.querySelector('#user').value");
	CTL_IS(&h, "", "type", "er");
	CTL_IS(&h, "newer", "eval", "document.querySelector('#user').value");
	CTL_IS(&h, "", "click", "#go");
	CTL_IS(&h, "", "wait", "--js", "document.title === 'went:newer'");
	CTL_IS(&h, "", "type", "#user", "", "--clear");
	CTL_IS(&h, "", "eval", "document.querySelector('#user').value");
	CTL_IS(&h, "", "key", "Enter");
	CTL_IS(&h, "", "wait", "--js", "document.title === 'enter'");
	CTL_FAILS(&h, 1, "nothing on the page", "click", "#nope");
	CTL_FAILS(&h, 2, "X,Y", "click", "--at", "5");
	CTL_IS(&h, "", "click", "--at", "3,3", "--button", "left");

	/* 2. Lists. */
	CTL_IS(&h, "g", "select", "#color", "Green");
	CTL_IS(&h, "r", "select", "#color", "r");
	CTL_IS(&h, "a\nc", "select", "#many", "a", "c");
	CTL_IS(&h, "a,c", "eval",
		"Array.from(document.querySelector('#many').selectedOptions).map(o => o.value).join()");
	CTL_FAILS(&h, 1, "no option", "select", "#color", "Blue");
	CTL_FAILS(&h, 1, "one value", "select", "#color", "r", "g");
	CTL_FAILS(&h, 1, "nothing on the page", "select", "#nope", "x");

	/* 3. Checkboxes and switches: set, not flipped. */
	CTL_IS(&h, "", "check", "#agree");
	CTL_IS(&h, "{\"checked\":true,\"changed\":false}", "-j", "check", "#agree", "on");
	CTL_IS(&h, "{\"checked\":false,\"changed\":true}", "-j", "check", "#agree", "off");
	CTL_IS(&h, "", "check", "#sw");
	CTL_IS(&h, "true", "eval", "document.querySelector('#sw').getAttribute('aria-checked')");
	CTL_FAILS(&h, 1, "not a checkbox", "check", "#user");

	/* 4. Files, byte for byte, and only files. */
	g_assert_true(g_file_set_contents(one, "hello", -1, NULL));
	g_assert_true(g_file_set_contents(two, "\x00\xff\x10", 3, NULL));
	CTL_IS(&h, "one.txt\ntwo.bin", "upload", "#file", one, two);
	CTL_IS(&h, "hello|0,255,16|text/plain", "eval", "--await",
		"const f = document.querySelector('#file').files;"
		"return await f[0].text() + '|' + new Uint8Array(await f[1].arrayBuffer()).join()"
		" + '|' + f[0].type;");
	CTL_FAILS(&h, 1, "no such file", "upload", "#file", "/nonexistent");
	CTL_FAILS(&h, 1, "no such file", "upload", "#file", tmp_root);
	CTL_FAILS(&h, 1, "not a file field", "upload", "#user", one);
	out = ctl(&h, 0, "eval", "document.querySelector('#log').textContent");
	ASSERT_HAS(out, "color;color;many;agree;agree;file;");
	h_free(&h);
}

static void
test_request(void)
{
	H h;
	g_autofree gchar *open = other_url("/api/open");
	g_autofree gchar *closed = other_url("/api/closed");
	g_autofree gchar *dead = g_strdup("http://127.0.0.1:1/");
	g_autofree gchar *file = g_build_filename(tmp_root, "answer.bin", NULL);
	g_autofree gchar *fetch = NULL;
	g_autofree gchar *out = NULL;
	g_autofree gchar *data = NULL;
	gsize length = 0;

	if (!h_init(&h))
		return;

	/* 1. The session's cookies, HttpOnly ones too, and headers of ours. */
	out = ctl(&h, 0, "request", "/api/me", "-H", "Authorization: Bearer " TOKEN);
	ASSERT_HAS(out, "\"id\":42");
	ASSERT_HAS(last_request, "GET /api/me|Bearer " TOKEN "|");
	ASSERT_HAS(last_request, "sid=topsecret1");
	g_free(ctl(&h, 0, "request", "/api/me", "--credentials", "omit"));
	ASSERT_LACKS(last_request, "sid=");

	/* 2. Bodies: given, from standard input, binary. */
	g_free(ctl(&h, 0, "request", "-X", "PUT", "/api/me", "-d", "-j"));
	ASSERT_HAS(last_request, "PUT /api/me|");
	g_assert_true(g_str_has_suffix(last_request, "|-j"));
	g_free(ctl_in(&h, 0, "a=1&b=2", "request", "POST", "/api/me", "-d", "-", NULL));
	g_assert_true(g_str_has_suffix(last_request, "|a=1&b=2"));
	g_free(ctl(&h, 0, "request", "/api/binary", "-o", file));
	g_assert_true(g_file_get_contents(file, &data, &length, NULL));
	g_assert_cmpmem(data, length, "\x00\x01\xff\xfe", 4);
	g_free(ctl(&h, 0, "request", "/api/big", "-o", file));
	g_clear_pointer(&data, g_free);
	g_assert_true(g_file_get_contents(file, &data, &length, NULL));
	g_assert_cmpuint(length, ==, 3 * 1024 * 1024);

	/* 3. The status. */
	CTL_IS(&h, "no such thing", "request", "/api/missing");
	CTL_FAILS(&h, 1, "404", "request", "--fail", "/api/missing");
	g_free(out);
	out = ctl(&h, 0, "request", "--include", "/api/me");
	g_assert_true(g_str_has_prefix(out, "200 OK\n"));
	ASSERT_HAS(out, "content-type: application/json");

	/* 4. CORS: enforced, and the reason given; off when asked. */
	CTL_IS(&h, "{\"from\":\"other\"}", "request", open);
	CTL_FAILS(&h, 1, "CORS refused the answer", "request", closed);
	CTL_FAILS(&h, 1, "Access-Control-Allow-Origin", "request", closed);
	CTL_IS(&h, "{\"from\":\"other\"}", "request", "--ignore-cors", closed);
	g_free(out);
	out = ctl(&h, 0, "-j", "request", "--ignore-cors", "/api/me");
	ASSERT_HAS(out, "\"cors\":\"ignored\"");
	ASSERT_HAS(last_request, "sid=topsecret1");
	fetch = g_strdup_printf("fetch('%s').then(() => 'read', () => 'refused')", closed);
	CTL_IS(&h, "refused", "eval", "--await", fetch);

	/* 5. A page's own CSP does not stop it. */
	go(&h, "/csp");
	g_free(out);
	out = ctl(&h, 0, "request", "/api/me");
	ASSERT_HAS(out, "\"id\":42");

	/* 6. Errors. */
	CTL_FAILS(&h, 1, "the request failed", "request", dead);
	CTL_FAILS(&h, 1, "sets the header", "request", "/api/me", "-H", "Cookie: a=b");
	CTL_FAILS(&h, 1, "http or https", "request", "file:///etc/passwd");
	CTL_FAILS(&h, 1, "http or https", "request", "--ignore-cors", "file:///etc/passwd");
	CTL_FAILS(&h, 2, "NAME: VALUE", "request", "/api/me", "-H", "nocolon");
	h_free(&h);
}

static void
test_reload_ignoring_cors(void)
{
	H h;
	g_autofree gchar *closed = other_url("/api/closed");
	g_autofree gchar *fetch = NULL;

	if (!h_init(&h))
		return;
	fetch = g_strdup_printf("fetch('%s').then(() => 'read', () => 'refused')", closed);
	CTL_IS(&h, "refused", "eval", "--await", fetch);
	g_free(ctl(&h, 0, "reload", "--ignore-cors"));
	CTL_IS(&h, "", "wait", "--load");
	CTL_IS(&h, "read", "eval", "--await", fetch);

	/* The next document is under CORS again, and so is a plain reload. */
	g_free(ctl(&h, 0, "reload"));
	CTL_IS(&h, "", "wait", "--load");
	CTL_IS(&h, "refused", "eval", "--await", fetch);
	g_free(ctl(&h, 0, "reload", "--ignore-cors"));
	CTL_IS(&h, "", "wait", "--load");
	go(&h, "/framed");
	CTL_IS(&h, "refused", "eval", "--await", fetch);
	h_free(&h);
}

static void
test_cookies(void)
{
	H h;
	g_autofree gchar *out = NULL;
	g_autofree gchar *elsewhere = other_url("/");

	if (!h_init(&h))
		return;
	out = ctl(&h, 0, "cookies");
	ASSERT_HAS(out, "sid\ttopsecret1\t127.0.0.1\t/\t");
	ASSERT_HAS(out, "httponly");
	g_free(out);
	out = ctl(&h, 0, "cookies", "--header");
	ASSERT_HAS(out, "sid=topsecret1");
	ASSERT_HAS(out, "theme=dark");
	g_free(out);
	out = ctl(&h, 0, "cookies", "--netscape", "--all");
	ASSERT_HAS(out, "# Netscape HTTP Cookie File\n");
	ASSERT_HAS(out, "#HttpOnly_127.0.0.1\tFALSE\t/\tFALSE\t0\tsid\ttopsecret1");
	CTL_IS(&h, "[]", "-j", "cookies", elsewhere);
	CTL_FAILS(&h, 2, "not both", "cookies", "--all", elsewhere);
	h_free(&h);
}

/* ----- watch network ----- */

typedef struct {
	GSubprocess  *child;
	GInputStream *stream;
	GString      *text;
	guint8        buffer[4096];
	gboolean      ended;
	GCancellable *cancel;
} Watch;

static void
on_watch_read(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Watch *w = user_data;
	gssize n = g_input_stream_read_finish(G_INPUT_STREAM(source), result, NULL);

	if (n <= 0) {
		w->ended = TRUE;
		return;
	}
	g_string_append_len(w->text, (const gchar *)w->buffer, n);
	g_input_stream_read_async(w->stream, w->buffer, sizeof(w->buffer), G_PRIORITY_DEFAULT,
		w->cancel, on_watch_read, w);
}

static void
watch_start(H *h, Watch *w, ...)
{
	g_autoptr(GPtrArray) args = g_ptr_array_new();
	const gchar *arg;
	va_list ap;

	memset(w, 0, sizeof(*w));
	g_ptr_array_add(args, (gpointer)"watch");
	g_ptr_array_add(args, (gpointer)"network");
	va_start(ap, w);
	while ((arg = va_arg(ap, const gchar *)) != NULL)
		g_ptr_array_add(args, (gpointer)arg);
	va_end(ap);
	g_ptr_array_add(args, NULL);
	w->text = g_string_new(NULL);
	w->cancel = g_cancellable_new();
	w->child = spawn_ctl(h, G_SUBPROCESS_FLAGS_STDOUT_PIPE, (const gchar *const *)args->pdata);
	w->stream = g_subprocess_get_stdout_pipe(w->child);
	g_input_stream_read_async(w->stream, w->buffer, sizeof(w->buffer), G_PRIORITY_DEFAULT,
		w->cancel, on_watch_read, w);
	WAIT_UNTIL(gsurf_view_get_network_capture(h->view));
}

static gchar *
watch_stop(H *h, Watch *w)
{
	g_subprocess_send_signal(w->child, SIGTERM);
	WAIT_UNTIL(w->ended);
	/* The client is gone: nothing watches the page any more. */
	WAIT_UNTIL(!gsurf_view_get_network_capture(h->view));
	g_clear_object(&w->child);
	g_clear_object(&w->cancel);
	return g_string_free(w->text, FALSE);
}

#define CALL_API \
	"fetch('/api/moved?key=param-secret&page=2', {headers: {" \
	"Authorization: 'Bearer " TOKEN "', 'X-Api-Key': 'header-secret', 'X-Plain': 'seen'}})" \
	".then(r => r.text()).then(() => 1)"

static void
test_network(void)
{
	H h;
	Watch w;
	g_autofree gchar *closed = other_url("/api/closed");
	g_autofree gchar *refused = NULL;
	g_autofree gchar *id = NULL;
	gchar *text;

	if (!h_init(&h))
		return;
	refused = g_strdup_printf("fetch('%s').catch(() => 1)", closed);

	/* 1. By default no credential is in it, wherever it stands. */
	watch_start(&h, &w, NULL);
	CTL_IS(&h, "1", "eval", "--await", CALL_API);
	CTL_IS(&h, "1", "eval", "--await", refused);
	WAIT_UNTIL(strstr(w.text->str, "CORS: ") != NULL);
	WAIT_UNTIL(strstr(w.text->str, "[cookies]") != NULL);
	text = watch_stop(&h, &w);
	ASSERT_HAS(text, " GET http://127.0.0.1:");
	ASSERT_HAS(text, "/api/moved?key=[redacted]&page=2");
	ASSERT_HAS(text, " 302 ");
	ASSERT_HAS(text, "/api/me?token=[redacted]");
	ASSERT_HAS(text, " 200 ");
	ASSERT_HAS(text, "Authorization: Bearer [redacted]");
	ASSERT_HAS(text, "X-Plain: seen");
	ASSERT_HAS(text, "sid=[redacted]");
	ASSERT_LACKS(text, TOKEN);
	ASSERT_LACKS(text, "-secret");
	ASSERT_LACKS(text, "topsecret1");
	g_free(text);

	/* 2. With --show-secrets all of it is, and still no body. */
	id = g_strdup_printf("%" G_GUINT64_FORMAT, gsurf_view_get_id(h.view));
	watch_start(&h, &w, "--show-secrets", "--view", id, NULL);
	CTL_IS(&h, "1", "eval", "--await", CALL_API);
	WAIT_UNTIL(strstr(w.text->str, "sid=topsecret1") != NULL);
	WAIT_UNTIL(strstr(w.text->str, " 200 ") != NULL);
	text = watch_stop(&h, &w);
	ASSERT_HAS(text, "Bearer " TOKEN);
	ASSERT_HAS(text, "header-secret");
	ASSERT_HAS(text, "key=param-secret");
	ASSERT_HAS(text, "token=query-secret");
	ASSERT_LACKS(text, "body-secret");
	g_free(text);

	/* 3. Bodies, both ways, of fetch() and XMLHttpRequest, in this
	 *    document and the next. */
	watch_start(&h, &w, "--show-secrets", "--bodies", NULL);
	CTL_IS(&h, "1", "eval", "--await",
		"fetch('/api/me', {method: 'POST', body: 'sent=1'}).then(r => r.text()).then(() => 1)");
	WAIT_UNTIL(strstr(w.text->str, "=< {\"id\":42") != NULL);
	ASSERT_HAS(w.text->str, "=> sent=1");
	g_string_truncate(w.text, 0);
	go(&h, "/framed");
	CTL_IS(&h, "42", "eval", "--await",
		"await new Promise((done) => {const x = new XMLHttpRequest();x.open('POST', '/api/me');"
		"x.responseType = 'json';x.onload = () => done(x.response.id);x.send('xhr=2');})");
	WAIT_UNTIL(strstr(w.text->str, "=< {\"id\":42") != NULL);
	ASSERT_HAS(w.text->str, "=> xhr=2");
	g_free(watch_stop(&h, &w));

	/* 4. What makes no sense is refused. */
	CTL_FAILS(&h, 1, "show_secrets", "watch", "network", "--bodies");
	CTL_FAILS(&h, 1, "network", "watch", "view", "--show-secrets");
	CTL_FAILS(&h, 1, "unknown view", "watch", "network", "--view", "99999");
	h_free(&h);
}

static void
test_refusals(void)
{
	H h;
	Watch w;
	gchar *text;

	if (!h_init(&h))
		return;

	/* 1. A page holding a secret: nothing that could read it back, and
	 *    its traffic is not told. */
	watch_start(&h, &w, "--show-secrets", NULL);
	g_free(ctl_in(&h, 0, "hunter2\n", "fill", "#pw", NULL));
	g_assert_true(gsurf_view_get_secret_hold(h.view));
	g_string_truncate(w.text, 0);
	CTL_FAILS(&h, 4, "", "eval", "--await", "1");
	CTL_FAILS(&h, 4, "", "wait", "--js", "1");
	CTL_FAILS(&h, 4, "", "request", "/api/me");
	CTL_FAILS(&h, 4, "", "cookies");
	CTL_FAILS(&h, 4, "", "reload", "--ignore-cors");
	CTL_IS(&h, "", "wait", "#pw");
	gsurf_view_run_javascript_async(h.view, "fetch('/api/held');0", NULL, NULL, NULL);
	WAIT_UNTIL(strstr(last_request != NULL ? last_request : "", "/api/held") != NULL);
	gsurf_webkit_test_spin(300);
	text = watch_stop(&h, &w);
	g_assert_cmpstr(text, ==, "");
	g_free(text);
	text = ctl_in(&h, 2, "", "fill", "#pw", NULL);
	ASSERT_HAS(text, "no secret");
	g_free(text);

	/* 2. Kiosk mode: the page is not driven and not read. */
	go(&h, "/csp");
	h.config->kiosk = TRUE;
	CTL_FAILS(&h, 4, "kiosk", "eval", "--await", "1");
	CTL_FAILS(&h, 4, "kiosk", "wait", "--js", "1");
	CTL_FAILS(&h, 4, "kiosk", "request", "/api/me");
	CTL_FAILS(&h, 4, "kiosk", "cookies");
	CTL_FAILS(&h, 4, "kiosk", "select", "#x", "1");
	CTL_FAILS(&h, 4, "kiosk", "check", "#x");
	CTL_FAILS(&h, 4, "kiosk", "upload", "#x", "/etc/hostname");
	CTL_FAILS(&h, 4, "kiosk", "watch", "network");
	CTL_FAILS(&h, 4, "kiosk", "reload", "--ignore-cors");
	CTL_IS(&h, "", "wait", "#x");
	h.config->kiosk = FALSE;
	h_free(&h);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *self = g_canonicalize_filename(argv[0], NULL);
	g_autofree gchar *dir = g_path_get_dirname(self);
	int ret;

	g_test_init(&argc, &argv, NULL);
	ctl_path = g_build_filename(dir, "gsurfctl", NULL);
	tmp_root = g_dir_make_tmp("gsurf-automation-XXXXXX", NULL);
	g_assert_nonnull(tmp_root);
	g_setenv("XDG_DATA_HOME", tmp_root, TRUE);
	g_setenv("XDG_CACHE_HOME", tmp_root, TRUE);
	g_setenv("XDG_CONFIG_HOME", tmp_root, TRUE);

	site = soup_server_new(NULL, NULL);
	soup_server_add_handler(site, NULL, serve, NULL, NULL);
	port = gsurf_webkit_test_listen(site);
	other = soup_server_new(NULL, NULL);
	soup_server_add_handler(other, NULL, serve, NULL, NULL);
	other_port = gsurf_webkit_test_listen(other);

	g_test_add_func("/gsurf/automation/webkit/eval", test_eval);
	g_test_add_func("/gsurf/automation/webkit/wait", test_wait);
	g_test_add_func("/gsurf/automation/webkit/input", test_input);
	g_test_add_func("/gsurf/automation/webkit/request", test_request);
	g_test_add_func("/gsurf/automation/webkit/reload-ignoring-cors",
		test_reload_ignoring_cors);
	g_test_add_func("/gsurf/automation/webkit/cookies", test_cookies);
	g_test_add_func("/gsurf/automation/webkit/network", test_network);
	g_test_add_func("/gsurf/automation/webkit/refusals", test_refusals);

	ret = g_test_run();
	g_clear_object(&site);
	g_clear_object(&other);
	gsurf_test_rmtree(tmp_root);
	g_free(tmp_root);
	g_free(ctl_path);
	g_free(last_request);
	return ret;
}
