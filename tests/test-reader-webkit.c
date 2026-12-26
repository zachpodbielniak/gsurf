/*
 * test-reader-webkit.c - reader mode in a real WebKit view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real reader module and drives WebKit views (GTK3/4.1 or
 * GTK4/6.0) against a loopback HTTP server serving the fixtures in
 * tests/data/reader/: a realistic news article (navigation, ads, a
 * sidebar, comments, a newsletter popup around a long article with
 * headings, a quote, a figure, code, a list and a table) and a tiny
 * sign-up form page.
 *   - reader-toggle replaces the article page in place: title, site,
 *     byline, reading time and the main paragraphs are there; navigation,
 *     ads, sidebar, comments and popup are gone; the URL is unchanged;
 *     links and images stay absolute and working; code is styled;
 *   - theme: catppuccin-mocha gives the official Mocha palette through
 *     the --reader-* custom properties and the computed colours;
 *   - reader-theme-next changes the theme of the open reader page live;
 *   - a user theme from YAML applies;
 *   - toggling again reloads the original page;
 *   - the form page gives "No article found" and stays exactly as it was.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui), from the repository
 * root (fixtures are read relative to it).
 */

#include <gsurf.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

#define FIXTURE "tests/data/reader"

static guint16 server_port;

/* Serve the fixture named by the path (/article, /form, /images/x.svg);
 * anything else (the page's stylesheet) is an empty 404. */
static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	g_autofree gchar *body = NULL;
	const gchar *file = NULL;
	const gchar *type = "text/html";
	gsize length = 0;

	(void)server;
	(void)query;
	(void)data;
	if (g_str_equal(path, "/article"))
		file = FIXTURE "/article.html";
	else if (g_str_equal(path, "/form"))
		file = FIXTURE "/form.html";
	else if (g_str_equal(path, "/images/workbench.svg")) {
		file = FIXTURE "/workbench.svg";
		type = "image/svg+xml";
	}
	if (file == NULL || !g_file_get_contents(file, &body, &length, NULL)) {
		soup_server_message_set_status(msg, 404, NULL);
		return;
	}
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, type, SOUP_MEMORY_COPY, body, length);
}

static gchar *
url(const gchar *path)
{
	return g_strdup_printf("http://127.0.0.1:%u%s", server_port, path);
}

/* ------------------------------------------------------------------ */
/* A prompt provider that records messages                             */
/* ------------------------------------------------------------------ */

typedef struct {
	GObject    parent;
	GPtrArray *messages;
} TestPrompt;
typedef struct { GObjectClass parent; } TestPromptClass;

GType test_prompt_get_type(void);
static void test_prompt_iface_init(GsurfPromptProviderInterface *iface);
G_DEFINE_TYPE_WITH_CODE(TestPrompt, test_prompt, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_prompt_iface_init))
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TestPrompt, g_object_unref)

static gboolean
test_prompt_message(GsurfPromptProvider *provider, GsurfWindow *window, const gchar *text)
{
	(void)window;
	g_ptr_array_add(((TestPrompt *)provider)->messages, g_strdup(text));
	return TRUE;
}

static void
test_prompt_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->message = test_prompt_message;
}

static void
test_prompt_finalize(GObject *object)
{
	g_ptr_array_unref(((TestPrompt *)object)->messages);
	G_OBJECT_CLASS(test_prompt_parent_class)->finalize(object);
}

static void
test_prompt_class_init(TestPromptClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_prompt_finalize;
}

static void
test_prompt_init(TestPrompt *self)
{
	self->messages = g_ptr_array_new_with_free_func(g_free);
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* A manager with only reader, configured from @section (lines indented
 * under modules: reader:). */
static GsurfModuleManager *
manager_with(const gchar *section)
{
	g_autofree gchar *so = gsurf_webkit_test_module_path("reader");
	g_autofree gchar *yaml = g_strdup_printf("modules:\n  reader:\n    enabled: true\n%s",
		section);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *manager;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(manager, config);
	g_assert_nonnull(gsurf_module_manager_load_module(manager, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(manager);
	return manager;
}

static void
load(GsurfView *view, const gchar *path)
{
	g_autofree gchar *uri = url(path);

	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);
}

static gchar *
eval(GsurfView *view, const gchar *expression)
{
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(view), expression);
}

/* Assert @expression (page world) evaluates to @want. */
static void
assert_eval(GsurfView *view, const gchar *expression, const gchar *want)
{
	g_autofree gchar *got = eval(view, expression);

	if (g_strcmp0(got, want) != 0)
		g_test_message("%s -> %s", expression, got);
	g_assert_cmpstr(got, ==, want);
}

/* Poll @expression until it equals @want (bounded). */
static void
wait_for(GsurfView *view, const gchar *expression, const gchar *want)
{
	g_autofree gchar *last = NULL;
	guint i;

	for (i = 0; i < 200; i++) {
		g_clear_pointer(&last, g_free);
		last = eval(view, expression);
		if (g_strcmp0(last, want) == 0)
			return;
		gsurf_webkit_test_spin(25);
	}
	g_test_message("%s -> %s", expression, last);
	g_assert_cmpstr(last, ==, want);
}

static void
run(GsurfView *view, const gchar *command)
{
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		NULL, view, command, &error));
	g_assert_no_error(error);
}

/* reader-toggle and wait until the reader page is up. */
static void
enter_reader(GsurfView *view)
{
	run(view, "reader-toggle");
	wait_for(view, "String(document.documentElement.hasAttribute('data-gsurf-reader'))",
		"true");
}

#define IN_TEXT(needle) \
	"String(document.body.innerText.indexOf(" needle ") >= 0)"
#define CSS_VAR(name) \
	"getComputedStyle(document.documentElement).getPropertyValue('" name "').trim()"

/* Finalize a view and check it really went away (bounded). */
static void
drop_view(GsurfView *view)
{
	gpointer weak = view;
	guint i;

	g_object_add_weak_pointer(G_OBJECT(view), &weak);
	g_object_unref(view);
	for (i = 0; i < 100 && weak != NULL; i++)
		gsurf_webkit_test_spin(50);
	g_assert_null(weak);
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/* The article page becomes the reader page, in place. */
static void
test_article(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *article_url = NULL;
	g_autofree gchar *link = NULL;
	g_autofree gchar *img = NULL;
	g_autofree gchar *uri = NULL;
	GsurfView *view;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    theme: light\n");
	view = gsurf_view_new();
	load(view, "/article");
	article_url = url("/article");

	/* Before: the clutter is on the page. */
	assert_eval(view, IN_TEXT("'Subscribe now and save 40%'"), "true");
	assert_eval(view, IN_TEXT("'ADVERTISEMENT'"), "true");

	enter_reader(view);

	/* 1. Header: title (also the document title), site, byline, time. */
	assert_eval(view, "document.querySelector('.gsurf-reader-title').textContent",
		"The Quiet Engineering of Long-Lived Software");
	assert_eval(view, "document.title", "The Quiet Engineering of Long-Lived Software");
	assert_eval(view, "document.querySelector('.gsurf-reader-site').textContent",
		"The Workshop Gazette");
	assert_eval(view, "document.querySelector('.gsurf-reader-byline').textContent",
		"Ada Marsh");
	assert_eval(view, "String(/^\\d+ min read$/.test("
		"document.querySelector('.gsurf-reader-time').textContent))", "true");

	/* 2. The body: paragraphs from the start, middle and end. */
	assert_eval(view, IN_TEXT("'Most software dies young.'"), "true");
	assert_eval(view, IN_TEXT("'The first habit is a deliberate preference'"), "true");
	assert_eval(view, IN_TEXT("'Boring choices, loud errors and small, honest changes'"),
		"true");
	assert_eval(view, "String(document.querySelectorAll('.gsurf-reader-content p').length >= 12)",
		"true");
	assert_eval(view, "String(document.querySelectorAll('.gsurf-reader-content h2').length >= 2)",
		"true");

	/* 3. The clutter is gone. */
	assert_eval(view, IN_TEXT("'Subscribe now and save 40%'"), "false");
	assert_eval(view, IN_TEXT("'ADVERTISEMENT'"), "false");
	assert_eval(view, IN_TEXT("'SPONSORED CONTENT'"), "false");
	assert_eval(view, IN_TEXT("'42 Comments'"), "false");
	assert_eval(view, IN_TEXT("'grumpy_dev'"), "false");
	assert_eval(view, IN_TEXT("'Subscribe to our newsletter'"), "false");
	assert_eval(view, IN_TEXT("'Share on Twitter'"), "false");
	assert_eval(view, "String(document.querySelectorAll('nav, form, aside, script').length)", "0");

	/* 4. No navigation: same URL; links and images absolute and live. */
	uri = g_strdup(gsurf_view_get_uri(view));
	g_assert_cmpstr(uri, ==, article_url);
	assert_eval(view, "location.href", article_url);
	link = url("/features/innovation-tokens");
	assert_eval(view, "document.querySelector('.gsurf-reader-content a').href", link);
	assert_eval(view, "document.querySelectorAll('.gsurf-reader-content a')[1].href",
		"https://example.org/essays/choose-boring");
	img = url("/images/workbench.svg");
	assert_eval(view, "document.querySelector('.gsurf-reader-content img').src", img);
	wait_for(view, "String(document.querySelector('.gsurf-reader-content img').naturalWidth)",
		"640");
	assert_eval(view, "document.querySelector('.gsurf-reader-content figcaption') !== null ? "
		"'yes' : 'no'", "yes");

	/* 5. Styled: code blocks in the mono font on the code background, the
	 *    quote with its accent bar, a readable measure. */
	assert_eval(view, "String(getComputedStyle(document.querySelector("
		"'.gsurf-reader-content pre')).fontFamily.indexOf('monospace') >= 0)", "true");
	assert_eval(view, "getComputedStyle(document.querySelector('.gsurf-reader-content pre'))"
		".backgroundColor", "rgb(243, 244, 246)");
	assert_eval(view, "getComputedStyle(document.querySelector("
		"'.gsurf-reader-content blockquote')).borderLeftStyle", "solid");
	assert_eval(view, "String(document.querySelector('.gsurf-reader-page')"
		".getBoundingClientRect().width < 900)", "true");

	/* 5b. Script URLs the URL parser would still run, with a tab, a
	 *     newline or a control character in or before the scheme, are
	 *     stripped (#582; an SVG link is not rewritten by Readability). */
	assert_eval(view, "String(document.getElementById('care-mark') !== null)", "true");
	assert_eval(view, "String(document.getElementById('care-link')"
		".hasAttributeNS('http://www.w3.org/1999/xlink', 'href'))", "false");
	assert_eval(view, "String(document.getElementById('care-link-2').hasAttribute('href'))",
		"false");

	/* 6. Readability and the engine ran in the isolated world: the page's
	 *    own world never sees them. */
	assert_eval(view, "typeof window.__gsurf_reader + typeof window.Readability",
		"undefinedundefined");

	/* 7. The guard removes the page's late overlays but not gsurf's own
	 *    UI (link hints, autofill, the fallback minibuffer: #564). */
	assert_eval(view, "var o=document.createElement('div');o.id='page-overlay';"
		"document.documentElement.appendChild(o);"
		"var g=document.createElement('div');g.id='gsurf-hint';"
		"g.setAttribute('data-gsurf-ui','hint');document.documentElement.appendChild(g);'ok'",
		"ok");
	wait_for(view, "String(!!document.getElementById('page-overlay'))", "false");
	assert_eval(view, "String(!!document.getElementById('gsurf-hint'))", "true");

	drop_view(view);
}

/* theme: catppuccin-mocha is Mocha, as custom properties and colours. */
static void
test_mocha(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	GsurfView *view;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    theme: catppuccin-mocha\n");
	view = gsurf_view_new();
	load(view, "/article");
	enter_reader(view);

	assert_eval(view, CSS_VAR("--reader-bg"), "#1e1e2e");
	assert_eval(view, CSS_VAR("--reader-fg"), "#cdd6f4");
	assert_eval(view, CSS_VAR("--reader-muted"), "#a6adc8");
	assert_eval(view, CSS_VAR("--reader-accent"), "#cba6f7");
	assert_eval(view, CSS_VAR("--reader-link"), "#89b4fa");
	assert_eval(view, CSS_VAR("--reader-code-bg"), "#181825");
	assert_eval(view, CSS_VAR("--reader-selection"), "#45475a");
	assert_eval(view, CSS_VAR("--reader-heading"), "#b4befe");
	assert_eval(view, "getComputedStyle(document.body).backgroundColor", "rgb(30, 30, 46)");
	assert_eval(view, "getComputedStyle(document.body).color", "rgb(205, 214, 244)");
	assert_eval(view, "getComputedStyle(document.querySelector('.gsurf-reader-content a')).color",
		"rgb(137, 180, 250)");
	assert_eval(view, "document.documentElement.getAttribute('data-gsurf-reader-theme')",
		"catppuccin-mocha");
	/* A dark background makes the page's color-scheme dark. */
	assert_eval(view, "document.documentElement.style.colorScheme", "dark");
	drop_view(view);
}

/* reader-theme-next restyles the open reader page. */
static void
test_theme_next(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestPrompt) prompt = g_object_new(test_prompt_get_type(), NULL);
	GsurfView *view;

	if (!gsurf_webkit_test_init())
		return;
	gsurf_prompt_set_provider(G_OBJECT(prompt));
	manager = manager_with("    theme: catppuccin-macchiato\n");
	view = gsurf_view_new();
	load(view, "/article");
	enter_reader(view);
	assert_eval(view, CSS_VAR("--reader-bg"), "#24273a");

	run(view, "reader-theme-next");
	wait_for(view, CSS_VAR("--reader-bg"), "#1e1e2e");
	assert_eval(view, "getComputedStyle(document.body).backgroundColor", "rgb(30, 30, 46)");
	g_assert_cmpstr(g_ptr_array_index(prompt->messages, prompt->messages->len - 1), ==,
		"Reader theme: catppuccin-mocha");

	/* It wraps to light, whose background is light again. */
	run(view, "reader-theme-next");
	wait_for(view, CSS_VAR("--reader-bg"), "#fdfdfc");
	assert_eval(view, "document.documentElement.style.colorScheme", "light");

	gsurf_prompt_set_provider(NULL);
	drop_view(view);
}

/* A user theme from YAML, with typography and extra CSS. */
static void
test_custom_theme(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	GsurfView *view;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with(
		"    theme: paper\n"
		"    font_size: 24\n"
		"    text_align: justify\n"
		"    css: '.gsurf-reader-title { text-transform: uppercase; }'\n"
		"    themes:\n"
		"      paper:\n"
		"        background: '#fbfaf7'\n"
		"        foreground: '#222222'\n"
		"        link: '#0b62c4'\n");
	view = gsurf_view_new();
	load(view, "/article");
	enter_reader(view);

	assert_eval(view, "getComputedStyle(document.body).backgroundColor", "rgb(251, 250, 247)");
	assert_eval(view, "getComputedStyle(document.body).color", "rgb(34, 34, 34)");
	assert_eval(view, "getComputedStyle(document.querySelector('.gsurf-reader-content a')).color",
		"rgb(11, 98, 196)");
	/* Unset colours come from light. */
	assert_eval(view, CSS_VAR("--reader-muted"), "#656d76");
	/* The size is checked as the custom property: a WebKitGTK 6 view
	 * after the first in a process reported devicePixelRatio Infinity on
	 * displays without a font resolution (gsurf_webkit_test_init() now
	 * sets one), which made every computed px font size 1px, so a
	 * computed size is not relied on here. */
	assert_eval(view, CSS_VAR("--reader-font-size"), "24px");
	assert_eval(view, "getComputedStyle(document.querySelector('.gsurf-reader-content'))"
		".textAlign", "justify");
	assert_eval(view, "getComputedStyle(document.querySelector('.gsurf-reader-title'))"
		".textTransform", "uppercase");
	drop_view(view);
}

/* Toggling again reloads the original page. */
static void
test_toggle_back(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *before = NULL;
	g_autofree gchar *after = NULL;
	GsurfView *view;
	guint active = 0;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    theme: sepia\n");
	view = gsurf_view_new();
	load(view, "/article");
	before = eval(view, "document.body.innerHTML.length + ':' + document.title");
	enter_reader(view);
	g_object_get(gsurf_module_manager_get_module(manager, "reader"), "active-views", &active,
		NULL);
	g_assert_cmpuint(active, ==, 1);

	run(view, "reader-toggle");
	wait_for(view, "String(document.documentElement.hasAttribute('data-gsurf-reader'))",
		"false");
	wait_for(view, "document.readyState", "complete");
	after = eval(view, "document.body.innerHTML.length + ':' + document.title");
	g_assert_cmpstr(after, ==, before);
	assert_eval(view, IN_TEXT("'Subscribe now and save 40%'"), "true");
	assert_eval(view, "String(document.querySelectorAll('nav, aside').length)", "2");
	g_object_get(gsurf_module_manager_get_module(manager, "reader"), "active-views", &active,
		NULL);
	g_assert_cmpuint(active, ==, 0);

	/* And in again from the restored page. */
	enter_reader(view);
	drop_view(view);
}

/* Back to a page left in reader mode: whether the page cache brings the
 * reader page back or the article loads again, one toggle changes it. */
static void
test_toggle_after_back(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *was = NULL;
	g_autofree gchar *article = url("/article");
	const gchar *marked = "String(document.documentElement.hasAttribute('data-gsurf-reader'))";
	GsurfView *view;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    theme: sepia\n");
	view = gsurf_view_new();
	load(view, "/article");
	enter_reader(view);
	load(view, "/form");
	gsurf_view_go_back(view);
	for (i = 0; i < 200 && (g_strcmp0(gsurf_view_get_uri(view), article) != 0 ||
	     webkit_web_view_is_loading(gsurf_webkit_test_native(view))); i++)
		gsurf_webkit_test_spin(25);
	g_assert_cmpstr(gsurf_view_get_uri(view), ==, article);
	gsurf_webkit_test_spin(200);
	was = eval(view, marked);
	g_test_message("after Back the page is the reader page: %s", was);
	run(view, "reader-toggle");
	wait_for(view, marked, g_strcmp0(was, "true") == 0 ? "false" : "true");
	drop_view(view);
}

/* A page that sets data-gsurf-reader itself (#581) is not taken for the
 * reader page: reader-toggle still builds the real one, whose marker is
 * the module's random token, not the page's value. */
static void
test_faked_marker(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *mark = NULL;
	GsurfView *view;

	if (!gsurf_webkit_test_init())
		return;
	manager = manager_with("    theme: light\n");
	view = gsurf_view_new();
	load(view, "/article");
	assert_eval(view, "document.documentElement.setAttribute('data-gsurf-reader', '1'), "
		"'set'", "set");
	run(view, "reader-toggle");
	wait_for(view, "String(document.querySelector('.gsurf-reader-page') !== null)", "true");
	mark = eval(view, "document.documentElement.getAttribute('data-gsurf-reader')");
	g_assert_nonnull(mark);
	g_assert_cmpstr(mark, !=, "1");
	g_assert_cmpuint(strlen(mark), ==, 32);
	drop_view(view);
}

/* A page with no article: the message, and not one byte changed. */
static void
test_no_article(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestPrompt) prompt = g_object_new(test_prompt_get_type(), NULL);
	g_autofree gchar *before = NULL;
	g_autofree gchar *after = NULL;
	GsurfView *view;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	gsurf_prompt_set_provider(G_OBJECT(prompt));
	manager = manager_with("");
	view = gsurf_view_new();
	load(view, "/form");
	before = eval(view, "document.documentElement.outerHTML");

	run(view, "reader-toggle");
	for (i = 0; i < 200 && prompt->messages->len == 0; i++)
		gsurf_webkit_test_spin(25);
	g_assert_cmpuint(prompt->messages->len, ==, 1);
	g_assert_cmpstr(g_ptr_array_index(prompt->messages, 0), ==, "No article found");

	after = eval(view, "document.documentElement.outerHTML");
	g_assert_cmpstr(after, ==, before);
	assert_eval(view, "document.title", "Sign up");

	gsurf_prompt_set_provider(NULL);
	drop_view(view);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-reader-gui-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	g_autoptr(SoupServer) server = NULL;
	gint result;

	/* Keep WebKit data out of the user's home. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);

	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	server_port = gsurf_webkit_test_listen(server);

	g_test_add_func("/gsurf/reader/webkit/article", test_article);
	g_test_add_func("/gsurf/reader/webkit/mocha", test_mocha);
	g_test_add_func("/gsurf/reader/webkit/theme-next", test_theme_next);
	g_test_add_func("/gsurf/reader/webkit/custom-theme", test_custom_theme);
	g_test_add_func("/gsurf/reader/webkit/toggle-back", test_toggle_back);
	g_test_add_func("/gsurf/reader/webkit/toggle-after-back", test_toggle_after_back);
	g_test_add_func("/gsurf/reader/webkit/no-article", test_no_article);
	g_test_add_func("/gsurf/reader/webkit/faked-marker", test_faked_marker);
	result = g_test_run();
	gsurf_test_rmtree(home);
	return result;
}
