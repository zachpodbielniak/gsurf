/*
 * test-tab-memory-webkit.c - Tab memory in a real WebKit: discarding and
 *                            restoring a page, scroll positions in the session
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Needs a display and WebKit: run by `make test-gui` (GSURF_TEST_GUI=1),
 * one process per case on GTK4 ($(GUI_RUN_CASES)). A libsoup loopback
 * server serves tall pages, a page with typed form input, one with a
 * beforeunload listener and one playing a generated tone.
 *
 *  1. discard-restore: a background tab with history, scrolled down, is
 *     discarded by the tab_discard module's `tab-discard ID`: its web
 *     view shows about:blank (the page is gone) while the tab keeps its
 *     URI, title and history; activating it loads the page again, with
 *     its title, its scroll position and a working Back;
 *  2. kept: unsaved form input, a beforeunload listener and sound keep a
 *     tab; `tab-discard` without an argument takes only the clean one;
 *  3. session-scroll-saved: a real page scrolled down is saved with its
 *     scroll_y (the page's own report, then the save key);
 *  4. session-scroll-restored: a saved session restores the page and
 *     scrolls it to the saved scroll_y.
 *
 * A display that leaves a WebKitGTK 6 view a non-finite devicePixelRatio
 * leaves no usable scroll position: the scroll checks then skip with
 * that reason (gsurf_webkit_test_display_unusable(); the test init gives
 * GTK the font resolution whose absence caused it); the rest still runs.
 */

#include <gsurf.h>
#include <string.h>
#include <libsoup/soup.h>
#include <yaml-glib.h>

#include "test-util.h"
#include "webkit-test-util.h"

#define WAIT_UNTIL(cond) G_STMT_START { \
	guint wait_i_; \
	for (wait_i_ = 0; wait_i_ < 600 && !(cond); wait_i_++) \
		gsurf_webkit_test_spin(25); \
	if (!(cond)) \
		g_error("%s:%d: timed out waiting for %s", __FILE__, __LINE__, #cond); \
} G_STMT_END

/* ------------------------------------------------------------------ */
/* The server                                                          */
/* ------------------------------------------------------------------ */

static guint16 server_port;
static GBytes *tone;

static void
put_le(guint8 *out, gsize at, guint32 value, guint bytes)
{
	guint i;

	for (i = 0; i < bytes; i++)
		out[at + i] = (guint8)((value >> (8 * i)) & 0xff);
}

/* One second of a 400 Hz square wave, 8 kHz mono 16-bit PCM WAV (as in
 * test-media-webkit.c): an audible track WebKit decodes. */
static GBytes *
make_tone(void)
{
	const guint rate = 8000;
	gsize size = 44 + rate * 2;
	guint8 *wav = g_malloc0(size);
	guint i;

	memcpy(wav, "RIFF", 4);
	put_le(wav, 4, (guint32)(size - 8), 4);
	memcpy(wav + 8, "WAVEfmt ", 8);
	put_le(wav, 16, 16, 4);
	put_le(wav, 20, 1, 2);
	put_le(wav, 22, 1, 2);
	put_le(wav, 24, rate, 4);
	put_le(wav, 28, rate * 2, 4);
	put_le(wav, 32, 2, 2);
	put_le(wav, 34, 16, 2);
	memcpy(wav + 36, "data", 4);
	put_le(wav, 40, rate * 2, 4);
	for (i = 0; i < rate; i++)
		put_le(wav, 44 + i * 2, (guint16)(gint16)(((i / 10) % 2) == 0 ? 8000 : -8000), 2);
	return g_bytes_new_take(wav, size);
}

/* A page 6000 px tall titled @title. */
static gchar *
tall_page(const gchar *title, const gchar *extra)
{
	return g_strdup_printf("<!DOCTYPE html><html><head><title>%s</title></head>"
		"<body style='margin:0'><div style='height:6000px'>%s</div>%s</body></html>",
		title, title, extra != NULL ? extra : "");
}

static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	g_autofree gchar *body = NULL;

	(void)server;
	(void)query;
	(void)data;
	soup_server_message_set_status(msg, 200, NULL);
	if (g_str_equal(path, "/tone.wav")) {
		gsize size = 0;
		gconstpointer bytes = g_bytes_get_data(tone, &size);

		soup_server_message_set_response(msg, "audio/wav", SOUP_MEMORY_COPY, bytes, size);
		return;
	}
	if (g_str_equal(path, "/one"))
		body = tall_page("One", NULL);
	else if (g_str_equal(path, "/two"))
		body = tall_page("Two", NULL);
	else if (g_str_equal(path, "/clean"))
		body = tall_page("Clean", NULL);
	else if (g_str_equal(path, "/form"))
		body = tall_page("Form", "<input id=f value='initial'>");
	else if (g_str_equal(path, "/editor"))
		body = tall_page("Editor", "<div id=ed contenteditable>draft: </div>");
	else if (g_str_equal(path, "/framed"))
		body = tall_page("Framed", "<iframe id=fr src='/form'></iframe>");
	else if (g_str_equal(path, "/select"))
		/* every way a list gets a choice without the user's doing */
		body = tall_page("Select",
			"<select id=first><option>a<option>b</select>"
			"<select id=skip><option disabled>pick<option>b<option>c</select>"
			"<select id=group><optgroup disabled><option>a</optgroup><option>b</select>"
			"<select id=last><option selected>a<option selected>b<option>c</select>"
			"<select id=dead><option disabled>a<option disabled>b</select>"
			"<select id=none></select>"
			"<select id=list size=3><option>a<option>b</select>"
			"<select id=many multiple><option selected>a<option>b</select>");
	else if (g_str_equal(path, "/unload"))
		body = tall_page("Unload", "<script>window.addEventListener('beforeunload',"
			"function (e) { e.preventDefault(); });</script>");
	else if (g_str_equal(path, "/audio"))
		body = tall_page("Audio", "<audio src='/tone.wav' autoplay loop></audio>");
	else
		body = g_strdup("<!DOCTYPE html><html><head><title>blank</title></head></html>");
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body, strlen(body));
}

/* Whether @expression evaluates to @want in @view's page. */
static gboolean
eval_is(GsurfView *view, const gchar *expression, const gchar *want)
{
	g_autofree gchar *got = gsurf_webkit_test_eval(gsurf_webkit_test_native(view), expression);

	return g_strcmp0(got, want) == 0;
}
#define WAIT_UNTIL_EVAL(view, expression, want) WAIT_UNTIL(eval_is((view), (expression), (want)))

static gchar *
url(const gchar *path)
{
	return g_strdup_printf("http://127.0.0.1:%u%s", server_port, path);
}

/* ------------------------------------------------------------------ */
/* The host: an application, one presented window, the modules        */
/* ------------------------------------------------------------------ */

typedef struct {
	gchar              *dir;      /* temp dir (session file) */
	gchar              *file;
	GsurfConfig        *config;
	GsurfApplication   *app;
	GsurfWindow        *window;
	GsurfModuleManager *mgr;
} Host;

/* The application and a presented window on the default manager, and a
 * manager with @modules (names, NULL-terminated) configured from @yaml
 * ("%s" in it becomes the session file). FALSE (skipped) when a module
 * is not built. */
static gboolean
host_init(Host *host, const gchar *const *modules, const gchar *yaml_template)
{
	g_autofree gchar *yaml = NULL;
	g_autoptr(GError) error = NULL;
	guint i;

	memset(host, 0, sizeof(*host));
	for (i = 0; modules[i] != NULL; i++) {
		g_autofree gchar *so = gsurf_webkit_test_module_path(modules[i]);

		if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
			g_test_skip("a module this test needs is not built");
			return FALSE;
		}
	}
	host->dir = g_dir_make_tmp("gsurf-tab-memory-XXXXXX", NULL);
	host->file = g_build_filename(host->dir, "session.yaml", NULL);
	yaml = g_strdup_printf(yaml_template, host->file);
	host->config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(host->config, yaml, -1, &error));
	g_assert_no_error(error);
	/* The default config too: the media module hands autoplay to the
	 * page only for views made while it is enabled there. */
	gsurf_config_set_default(host->config);
	host->app = gsurf_application_new(host->config);
	host->window = gsurf_window_new();
	gsurf_window_set_default_size(host->window, 800, 600);
	gsurf_application_add_window(host->app, host->window);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), host->app);
	gsurf_window_present(host->window);
	host->mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(host->mgr, host->config);
	for (i = 0; modules[i] != NULL; i++) {
		g_autofree gchar *so = gsurf_webkit_test_module_path(modules[i]);

		g_assert_nonnull(gsurf_module_manager_load_module(host->mgr, so, &error));
		g_assert_no_error(error);
	}
	return TRUE;
}

static void
host_free(Host *host)
{
	gsurf_webkit_test_spin(50);
	g_clear_object(&host->mgr);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	gsurf_config_set_default(NULL);
	g_clear_object(&host->window);
	g_clear_object(&host->app);
	g_clear_object(&host->config);
	gsurf_webkit_test_spin(50);
	gsurf_test_rmtree(host->dir);
	g_free(host->dir);
	g_free(host->file);
}

/* A new tab in the host's window (scripts injected as main.c does),
 * loaded with @path and waited for. */
static GsurfView *
open_tab(Host *host, const gchar *path)
{
	g_autofree gchar *uri = url(path);
	GsurfView *view = gsurf_view_new();

	gsurf_module_manager_dispatch_inject_scripts(host->mgr, view, NULL);
	gsurf_window_add_view(host->window, view);
	g_object_unref(view);
	gsurf_window_set_active_view(host->window, view);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);
	return view;
}

/* The page's vertical scroll position. */
static gint
scroll_y(GsurfView *view)
{
	g_autofree gchar *text = gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
		"String(Math.round(window.scrollY))");

	return (gint)g_ascii_strtoll(text, NULL, 10);
}

/* Scroll the page to @y and wait until it is there. */
static void
scroll_to(GsurfView *view, gint y)
{
	g_autofree gchar *script = g_strdup_printf("window.scrollTo(0, %d); 'ok'", y);
	g_autofree gchar *done = gsurf_webkit_test_eval(gsurf_webkit_test_native(view), script);

	WAIT_UNTIL(scroll_y(view) == y);
}

/* `tab-discard ID` on the default manager. */
static gboolean
discard_by_id(Host *host, GsurfView *view, GError **error)
{
	g_autofree gchar *command = g_strdup_printf("tab-discard %" G_GUINT64_FORMAT,
		gsurf_view_get_id(view));

	return gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		host->window, NULL, command, error);
}

/* The web view's current URI is about:blank and it has stopped loading. */
static gboolean
native_blank(GsurfView *view)
{
	WebKitWebView *native = gsurf_webkit_test_native(view);

	return g_strcmp0(webkit_web_view_get_uri(native), "about:blank") == 0 &&
	       !webkit_web_view_is_loading(native);
}

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	(void)object;
	(void)pspec;
	(*(guint *)user_data)++;
}

/* ------------------------------------------------------------------ */
/* 1. Discard and restore                                              */
/* ------------------------------------------------------------------ */

static void
test_discard_restore(void)
{
	static const gchar *const modules[] = { "tab_discard", NULL };
	g_autofree gchar *one = url("/one");
	g_autofree gchar *two = url("/two");
	g_autofree gchar *page_title = NULL;
	gboolean scroll_usable;
	WebKitWebView *native;
	GsurfView *bg, *front;
	guint notified = 0;
	Host host;

	if (!gsurf_webkit_test_init())
		return;
	if (!host_init(&host, modules,
	    "modules:\n  tab_discard:\n    enabled: true\n    after_minutes: 0\n"))
		return;
	gsurf_module_manager_activate_all(host.mgr);

	/* 1. The tab to discard: /one, then /two (history), scrolled down
	 *    while it is on screen. */
	bg = open_tab(&host, "/one");
	native = gsurf_webkit_test_native(bg);
	gsurf_webkit_test_load(native, two);
	scroll_usable = !gsurf_webkit_test_display_unusable(native);
	if (scroll_usable)
		scroll_to(bg, 1500);
	else
		g_test_message("this display gives the view an unusable layout "
			"(devicePixelRatio is not finite): scroll checks skipped");
	g_signal_connect(bg, "notify::discarded", G_CALLBACK(count_notify), &notified);

	/* 2. Another tab in front; the first is now a background tab. */
	front = open_tab(&host, "/clean");
	g_assert_true(gsurf_window_get_active_view(host.window) == front);

	/* 3. Discard it: the page is asked, then replaced by about:blank,
	 *    while the tab keeps what it showed. */
	g_assert_true(discard_by_id(&host, bg, NULL));
	WAIT_UNTIL(gsurf_view_get_discarded(bg));
	g_assert_cmpuint(notified, ==, 1);
	WAIT_UNTIL(native_blank(bg));
	page_title = gsurf_webkit_test_eval(native, "document.title + '|' + document.body.innerHTML");
	g_assert_cmpstr(page_title, ==, "|");
	g_assert_cmpstr(gsurf_view_get_uri(bg), ==, two);
	g_assert_cmpstr(gsurf_view_get_title(bg), ==, "Two");
	g_assert_true(gsurf_view_can_go_back(bg));
	g_assert_false(gsurf_view_can_go_forward(bg));
	/* The back/forward cache is on again once the blank page loaded. */
	WAIT_UNTIL(webkit_settings_get_enable_page_cache(webkit_web_view_get_settings(native)));
	if (scroll_usable) {
		gdouble y = 0;

		g_assert_true(gsurf_view_get_discarded_scroll(bg, NULL, &y));
		g_assert_cmpfloat(y, ==, 1500.0);
	}

	/* 4. Activating it brings the page back: URI, title, scroll. */
	gsurf_window_set_active_view(host.window, bg);
	g_assert_false(gsurf_view_get_discarded(bg));
	g_assert_cmpuint(notified, ==, 2);
	WAIT_UNTIL(g_strcmp0(webkit_web_view_get_uri(native), two) == 0 &&
		!webkit_web_view_is_loading(native));
	g_assert_cmpstr(gsurf_view_get_uri(bg), ==, two);
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(bg), "Two") == 0);
	if (scroll_usable)
		WAIT_UNTIL(scroll_y(bg) == 1500);

	/* 5. The history survived: Back goes to /one. */
	g_assert_true(gsurf_view_can_go_back(bg));
	gsurf_view_go_back(bg);
	WAIT_UNTIL(g_strcmp0(webkit_web_view_get_uri(native), one) == 0 &&
		!webkit_web_view_is_loading(native));
	WAIT_UNTIL(g_strcmp0(gsurf_view_get_title(bg), "One") == 0);
	g_assert_true(gsurf_view_can_go_forward(bg));
	host_free(&host);
}

/* ------------------------------------------------------------------ */
/* 2. What keeps a tab                                                 */
/* ------------------------------------------------------------------ */

static void
test_kept(void)
{
	static const gchar *const modules[] = { "media", "tab_discard", NULL };
	g_autoptr(GError) error = NULL;
	GsurfView *audio, *form, *unload, *clean, *front, *editor, *framed;
	g_autofree gchar *typed = NULL;
	g_autofree gchar *drafted = NULL;
	g_autofree gchar *framed_typed = NULL;
	Host host;

	if (!gsurf_webkit_test_init())
		return;
	if (!host_init(&host, modules,
	    "modules:\n  media:\n    enabled: true\n    autoplay: allow\n"
	    "  tab_discard:\n    enabled: true\n    after_minutes: 0\n"))
		return;
	gsurf_module_manager_activate_all(host.mgr);

	/* 1. A tab that plays (started while on screen), one with typed
	 *    input, one with a beforeunload listener, a clean one, and the
	 *    tab in front. */
	audio = open_tab(&host, "/audio");
	WAIT_UNTIL(gsurf_view_get_playing_audio(audio));
	form = open_tab(&host, "/form");
	typed = gsurf_webkit_test_eval(gsurf_webkit_test_native(form),
		"document.getElementById('f').value = 'typed, not sent'; 'ok'");
	unload = open_tab(&host, "/unload");
	/* rich text typed into a contenteditable, a field typed into in a
	 * frame of the page's own origin (#517) */
	editor = open_tab(&host, "/editor");
	drafted = gsurf_webkit_test_eval(gsurf_webkit_test_native(editor),
		"var d=document.getElementById('ed');d.focus();"
		"document.getSelection().selectAllChildren(d);document.getSelection().collapseToEnd();"
		"document.execCommand('insertText',false,'unsent');d.blur();d.textContent");
	g_assert_true(g_str_has_suffix(drafted, "unsent"));
	/* left the composer: only the probe can tell it holds a draft */
	WAIT_UNTIL(!gsurf_view_get_editing(editor));
	framed = open_tab(&host, "/framed");
	WAIT_UNTIL_EVAL(framed, "String(!!(document.getElementById('fr').contentDocument&&"
		"document.getElementById('fr').contentDocument.getElementById('f')))", "true");
	framed_typed = gsurf_webkit_test_eval(gsurf_webkit_test_native(framed),
		"document.getElementById('fr').contentDocument.getElementById('f').value='typed';'ok'");
	clean = open_tab(&host, "/clean");
	front = open_tab(&host, "/one");
	g_assert_true(gsurf_window_get_active_view(host.window) == front);
	g_assert_true(gsurf_view_get_playing_audio(audio));

	/* 2. Sound is a rule: refused at once, with the reason. */
	g_assert_false(discard_by_id(&host, audio, &error));
	g_assert_nonnull(strstr(error->message, "playing audio"));

	/* 3. The page vetoes: unsaved input, a beforeunload listener. */
	g_assert_true(discard_by_id(&host, form, NULL));
	g_assert_true(discard_by_id(&host, unload, NULL));
	g_assert_true(discard_by_id(&host, editor, NULL));
	g_assert_true(discard_by_id(&host, framed, NULL));
	gsurf_webkit_test_spin(1000);
	g_assert_false(gsurf_view_get_discarded(form));
	g_assert_false(gsurf_view_get_discarded(unload));
	g_assert_false(gsurf_view_get_discarded(editor));
	g_assert_false(gsurf_view_get_discarded(framed));

	/* 4. `tab-discard`: every background tab the rules allow, which is
	 *    only the clean one. */
	g_assert_true(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		host.window, NULL, "tab-discard", NULL));
	WAIT_UNTIL(gsurf_view_get_discarded(clean));
	gsurf_webkit_test_spin(500);
	g_assert_false(gsurf_view_get_discarded(audio));
	g_assert_false(gsurf_view_get_discarded(form));
	g_assert_false(gsurf_view_get_discarded(unload));
	g_assert_false(gsurf_view_get_discarded(editor));
	g_assert_false(gsurf_view_get_discarded(framed));
	g_assert_false(gsurf_view_get_discarded(front));
	host_free(&host);
}

/* A list the user has not touched is no unsaved input, whatever its markup
 * leaves chosen; a changed one is. */
static void
test_select(void)
{
	static const gchar *const modules[] = { "tab_discard", NULL };
	static const gchar *const changes[] = {
		"document.getElementById('first').selectedIndex=1;'ok'",
		"document.getElementById('skip').selectedIndex=2;'ok'",
		"document.getElementById('group').selectedIndex=1;'ok'",
		"document.getElementById('last').selectedIndex=0;'ok'",
		"document.getElementById('list').selectedIndex=0;'ok'",
		"document.getElementById('many').options[1].selected=true;'ok'",
	};
	GsurfView *untouched;
	GsurfView *changed[G_N_ELEMENTS(changes)];
	Host host;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	if (!host_init(&host, modules,
	    "modules:\n  tab_discard:\n    enabled: true\n    after_minutes: 0\n"))
		return;
	gsurf_module_manager_activate_all(host.mgr);
	untouched = open_tab(&host, "/select");
	for (i = 0; i < G_N_ELEMENTS(changes); i++) {
		g_autofree gchar *done = NULL;

		changed[i] = open_tab(&host, "/select");
		done = gsurf_webkit_test_eval(gsurf_webkit_test_native(changed[i]), changes[i]);
		g_assert_cmpstr(done, ==, "ok");
	}
	open_tab(&host, "/one");

	for (i = 0; i < G_N_ELEMENTS(changes); i++)
		g_assert_true(discard_by_id(&host, changed[i], NULL));
	g_assert_true(discard_by_id(&host, untouched, NULL));
	WAIT_UNTIL(gsurf_view_get_discarded(untouched));
	gsurf_webkit_test_spin(500);
	for (i = 0; i < G_N_ELEMENTS(changes); i++) {
		g_test_message("%s", changes[i]);
		g_assert_false(gsurf_view_get_discarded(changed[i]));
	}
	host_free(&host);
}

/* ------------------------------------------------------------------ */
/* 3./4. Scroll positions in the session                               */
/* ------------------------------------------------------------------ */

#define SESSION_SECTION \
	"modules:\n  session:\n    enabled: true\n    slots: false\n" \
	"    autosave_interval: 0\n    auto_restore: %s\n    file: '%s'\n"

/* The saved scroll_y of tab @index of the first window, or -1. */
static gint
saved_scroll_y(const gchar *path, guint index)
{
	g_autoptr(YamlParser) parser = yaml_parser_new();
	YamlMapping *root;
	YamlMapping *tab;

	if (!yaml_parser_load_from_file(parser, path, NULL))
		return -1;
	root = yaml_node_get_mapping(yaml_parser_get_root(parser));
	tab = yaml_sequence_get_mapping_element(yaml_mapping_get_sequence_member(
		yaml_sequence_get_mapping_element(yaml_mapping_get_sequence_member(root, "windows"),
		0), "tabs"), index);
	if (!yaml_mapping_has_member(tab, "scroll_y"))
		return -1;
	return (gint)yaml_mapping_get_int_member(tab, "scroll_y");
}

/* Press the session's save key. */
static void
press_save(GsurfModule *session)
{
	g_assert_true(gsurf_input_handler_handle_key_event(GSURF_INPUT_HANDLER(session), NULL,
		'S', 0, GSURF_MOD_CTRL | GSURF_MOD_SHIFT, GSURF_MODE_NORMAL));
}

static void
test_session_scroll_saved(void)
{
	static const gchar *const modules[] = { "session", NULL };
	g_autofree gchar *yaml = NULL;
	GsurfModule *session;
	GsurfView *view;
	guint i;
	Host host;

	if (!gsurf_webkit_test_init())
		return;
	yaml = g_strdup_printf(SESSION_SECTION, "false", "%s");
	if (!host_init(&host, modules, yaml))
		return;
	gsurf_module_manager_activate_all(host.mgr);
	session = g_ptr_array_index(gsurf_module_manager_get_modules(host.mgr), 0);

	/* 1. A tall page, scrolled down by the user. */
	view = open_tab(&host, "/one");
	if (gsurf_webkit_test_display_unusable(gsurf_webkit_test_native(view))) {
		g_test_skip("this display gives the view an unusable layout "
			"(devicePixelRatio is not finite)");
		host_free(&host);
		return;
	}
	scroll_to(view, 1200);

	/* 2. The page reports its position (throttled); the save has it. */
	for (i = 0; i < 100; i++) {
		press_save(session);
		if (saved_scroll_y(host.file, 0) == 1200)
			break;
		gsurf_webkit_test_spin(50);
	}
	g_assert_cmpint(saved_scroll_y(host.file, 0), ==, 1200);
	host_free(&host);
}

static void
test_session_scroll_restored(void)
{
	static const gchar *const modules[] = { "session", NULL };
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *one = url("/one");
	g_autofree gchar *two = url("/two");
	g_autofree gchar *file = NULL;
	WebKitWebView *native;
	GsurfView *initial;
	GsurfView *first;
	Host host;

	if (!gsurf_webkit_test_init())
		return;
	yaml = g_strdup_printf(SESSION_SECTION, "true", "%s");
	if (!host_init(&host, modules, yaml))
		return;

	/* 1. A version 2 session: /one scrolled to 900, /two at the top. */
	file = g_strdup_printf("version: 2\nwindows:\n  - active: 0\n    tabs:\n"
		"      - uri: %s\n        scroll_y: 900\n      - uri: %s\n", one, two);
	g_assert_true(g_file_set_contents(host.file, file, -1, NULL));

	/* 2. The startup view, then the restore (as main.c does). */
	initial = gsurf_view_new_full(NULL, NULL, NULL, FALSE);
	gsurf_window_add_view(host.window, initial);
	g_object_unref(initial);
	gsurf_module_manager_activate_all(host.mgr);
	g_assert_cmpuint(gsurf_window_get_n_views(host.window), ==, 2);
	first = gsurf_window_get_nth_view(host.window, 0);
	g_assert_true(gsurf_window_get_active_view(host.window) == first);
	native = gsurf_webkit_test_native(first);
	WAIT_UNTIL(g_strcmp0(webkit_web_view_get_uri(native), one) == 0 &&
		!webkit_web_view_is_loading(native));

	/* 3. The page is scrolled to where it was. */
	if (gsurf_webkit_test_display_unusable(native)) {
		g_test_skip("this display gives the view an unusable layout "
			"(devicePixelRatio is not finite)");
		host_free(&host);
		return;
	}
	WAIT_UNTIL(scroll_y(first) == 900);
	host_free(&host);
}

int
main(int argc, char **argv)
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-tab-memory-test-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	g_autoptr(SoupServer) server = NULL;
	gint result;

	/* Keep session files and web data out of the user's directories. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);

	tone = make_tone();
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	server_port = gsurf_webkit_test_listen(server);

	g_test_add_func("/gsurf/tab-memory/webkit/discard-restore", test_discard_restore);
	g_test_add_func("/gsurf/tab-memory/webkit/kept", test_kept);
	g_test_add_func("/gsurf/tab-memory/webkit/select", test_select);
	g_test_add_func("/gsurf/tab-memory/webkit/session-scroll-saved", test_session_scroll_saved);
	g_test_add_func("/gsurf/tab-memory/webkit/session-scroll-restored",
		test_session_scroll_restored);
	result = g_test_run();
	g_bytes_unref(tone);
	gsurf_test_rmtree(home);
	return result;
}
