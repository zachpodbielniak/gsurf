/*
 * test-view-source.c - The view_source module: tokenizer, renderer, options
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless (no display). Compiles the module's renderer in
 * (modules/view_source/gsurf-view-source-render.c) and checks:
 *
 *   - the HTML tokenizer: doctype and declarations, tags, attribute
 *     names and values with and without quotes, comments (abrupt and
 *     unterminated ones too), CDATA, entities, text, and the raw
 *     contents of <script> (JavaScript, or plain text for a template
 *     type), <style> (CSS) and <title>/<textarea> (entities only);
 *   - the CSS and JavaScript/JSON tokenizers: strings, comments,
 *     template literals, regular expressions against divisions,
 *     keywords, numbers, at-rules, properties;
 *   - invariants on random input for every language: tokens are sorted,
 *     do not overlap and stay inside the text;
 *   - the line writer: escaping of < > & " ', LF / CRLF / CR line
 *     counts, spans closed and reopened across lines, huge lines;
 *   - the page: invalid UTF-8 and NUL bytes, empty bodies, the
 *     max_bytes notice and its UTF-8-safe cut, the CSP, no scripts, the
 *     title, the theme and the wrap / line-number classes;
 *   - the real module (.so): the view-source command is registered on
 *     activate and removed on deactivate, options are validated (an
 *     unknown theme, a max_bytes below 1) and a second configure()
 *     replaces the first; the typed config's defaults and YAML.
 *
 * The WebKit half (the command on a real page) is
 * tests/test-view-source-webkit.c.
 */

#include <gsurf.h>
#include <string.h>

#include "test-util.h"
#include "../modules/view_source/gsurf-view-source-render.c"

/* ===================================================================
 * Helpers
 * =================================================================== */

/* The text of every token of class @klass in @text (as @lang), joined
 * with "|", for compact assertions. */
static gchar *
tokens_of(const gchar *text, GsurfViewSourceLang lang, GsurfViewSourceClass klass)
{
	g_autoptr(GArray) tokens = gsurf_view_source_tokenize(text, strlen(text), lang);
	GString *out = g_string_new(NULL);
	guint i;

	for (i = 0; i < tokens->len; i++) {
		GsurfViewSourceToken *token = &g_array_index(tokens, GsurfViewSourceToken, i);

		if (token->klass != klass)
			continue;
		if (out->len > 0)
			g_string_append_c(out, '|');
		g_string_append_len(out, text + token->start, (gssize)(token->end - token->start));
	}
	return g_string_free(out, FALSE);
}

/* Assert that the tokens of @text (as @lang) of class @klass are exactly
 * @want ("a|b|c"). */
#define assert_tokens(text, lang, klass, want) \
	do { g_autofree gchar *got_ = tokens_of((text), (lang), (klass)); \
	     g_assert_cmpstr(got_, ==, (want)); } while (0)

#define HTML GSURF_VIEW_SOURCE_LANG_HTML
#define CSS  GSURF_VIEW_SOURCE_LANG_CSS
#define JS   GSURF_VIEW_SOURCE_LANG_JS

/* How many times @needle occurs in @haystack. */
static guint
count(const gchar *haystack, const gchar *needle)
{
	const gchar *p = haystack;
	guint n = 0;

	while ((p = strstr(p, needle)) != NULL) {
		n++;
		p += strlen(needle);
	}
	return n;
}

/* The highlighted lines of @text and their count. */
static gchar *
lines_of(const gchar *text, GsurfViewSourceLang lang, guint *n_lines)
{
	return gsurf_view_source_highlight(text, strlen(text), lang, n_lines);
}

/* Default rendering options. */
static GsurfViewSourceOptions
options_default(void)
{
	GsurfViewSourceOptions options;

	memset(&options, 0, sizeof(options));
	options.title = "Example";
	options.uri = "https://example.org/";
	options.mime_type = "text/html";
	options.max_bytes = 0;
	options.wrap = TRUE;
	options.line_numbers = TRUE;
	options.theme = GSURF_VIEW_SOURCE_THEME_MOCHA;
	return options;
}

/* Strip every tag from rendered lines and unescape the five entities the
 * writer produces: the text a reader sees, one line per "\n". */
static gchar *
visible_text(const gchar *lines)
{
	GString *out = g_string_new(NULL);
	const gchar *p = lines;

	while (*p != '\0') {
		if (*p == '<') {
			const gchar *close = strchr(p, '>');

			g_assert_nonnull(close);
			p = close + 1;
			continue;
		}
		if (*p == '&') {
			static const struct { const gchar *entity; gchar c; } map[] = {
				{ "&lt;", '<' }, { "&gt;", '>' }, { "&amp;", '&' },
				{ "&quot;", '"' }, { "&#39;", '\'' },
			};
			guint i;

			for (i = 0; i < G_N_ELEMENTS(map); i++) {
				if (g_str_has_prefix(p, map[i].entity)) {
					g_string_append_c(out, map[i].c);
					p += strlen(map[i].entity);
					break;
				}
			}
			g_assert_cmpuint(i, <, G_N_ELEMENTS(map));
			continue;
		}
		g_string_append_c(out, *p++);
	}
	return g_string_free(out, FALSE);
}

/* ===================================================================
 * Languages and themes
 * =================================================================== */

static void
test_lang_for_mime(void)
{
	g_assert_cmpint(gsurf_view_source_lang_for_mime("text/html"), ==, HTML);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("Text/HTML; charset=UTF-8"), ==, HTML);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("application/xhtml+xml"), ==, HTML);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("image/svg+xml"), ==, HTML);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("application/xml"), ==, HTML);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("text/css"), ==, CSS);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("text/javascript"), ==, JS);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("application/javascript"), ==, JS);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("application/x-javascript"), ==, JS);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("application/json"), ==, JS);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("application/ld+json"), ==, JS);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("text/plain"), ==,
		GSURF_VIEW_SOURCE_LANG_PLAIN);
	g_assert_cmpint(gsurf_view_source_lang_for_mime("image/png"), ==,
		GSURF_VIEW_SOURCE_LANG_PLAIN);
	g_assert_cmpint(gsurf_view_source_lang_for_mime(NULL), ==, GSURF_VIEW_SOURCE_LANG_PLAIN);
}

static void
test_theme_names(void)
{
	GsurfViewSourceTheme theme = GSURF_VIEW_SOURCE_THEME_LATTE;

	g_assert_true(gsurf_view_source_theme_from_name("catppuccin-mocha", &theme));
	g_assert_cmpint(theme, ==, GSURF_VIEW_SOURCE_THEME_MOCHA);
	g_assert_true(gsurf_view_source_theme_from_name("catppuccin-latte", &theme));
	g_assert_cmpint(theme, ==, GSURF_VIEW_SOURCE_THEME_LATTE);
	g_assert_false(gsurf_view_source_theme_from_name("solarized", &theme));
	g_assert_false(gsurf_view_source_theme_from_name(NULL, &theme));
	g_assert_cmpint(theme, ==, GSURF_VIEW_SOURCE_THEME_LATTE);   /* untouched */

	/* Every highlighted class has a CSS class name; text has none. */
	g_assert_null(gsurf_view_source_class_name(GSURF_VIEW_SOURCE_TEXT));
	g_assert_cmpstr(gsurf_view_source_class_name(GSURF_VIEW_SOURCE_COMMENT), ==, "c");
	g_assert_cmpstr(gsurf_view_source_class_name(GSURF_VIEW_SOURCE_ATRULE), ==, "at");
}

/* ===================================================================
 * HTML
 * =================================================================== */

static void
test_html_tags_and_attributes(void)
{
	const gchar *html =
		"<!DOCTYPE html>\n"
		"<html lang=en><body class=\"a b\" data-x='1' hidden>\n"
		"<img src = \"x.png\" alt=''/><br/></body>";

	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_DECL, "<!DOCTYPE html>");
	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_TAG, "html|body|img|br|body");
	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_ATTR, "lang|class|data-x|hidden|src|alt");
	/* Unquoted, double- and single-quoted values; quotes are part of the
	 * value, an empty one too; "hidden" has none. */
	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_VALUE, "en|\"a b\"|'1'|\"x.png\"|''");
	/* Adjacent punctuation of two tags merges into one token ("><"). */
	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_PUNCT,
		"<|=|><|=|=|>|<|=|=|/><|/></|>");

	/* A processing instruction is a declaration too. */
	assert_tokens("<?xml version=\"1.0\"?><a/>", HTML, GSURF_VIEW_SOURCE_DECL,
		"<?xml version=\"1.0\"?>");
	/* A '<' not followed by a letter is text ("a < b", "<3", "</ >"). */
	assert_tokens("a < b <3 </ > c", HTML, GSURF_VIEW_SOURCE_TAG, "");
	assert_tokens("a < b <3 </ > c", HTML, GSURF_VIEW_SOURCE_PUNCT, "");
	/* A '>' inside a quoted value does not end the tag. */
	assert_tokens("<a title=\"1 > 0\" href=x>t</a>", HTML, GSURF_VIEW_SOURCE_ATTR, "title|href");
	/* A value may span lines. */
	assert_tokens("<a title=\"one\ntwo\">", HTML, GSURF_VIEW_SOURCE_VALUE, "\"one\ntwo\"");
}

static void
test_html_unterminated(void)
{
	/* A tag, a quoted value and a comment that never close run to the end. */
	assert_tokens("<div class=\"a\n<p>x", HTML, GSURF_VIEW_SOURCE_VALUE, "\"a\n<p>x");
	assert_tokens("<div class=\"a\n<p>x", HTML, GSURF_VIEW_SOURCE_TAG, "div");
	assert_tokens("<div id=a", HTML, GSURF_VIEW_SOURCE_VALUE, "a");
	assert_tokens("<div", HTML, GSURF_VIEW_SOURCE_TAG, "div");
	assert_tokens("x<!-- never <b>closed</b>", HTML, GSURF_VIEW_SOURCE_COMMENT,
		"<!-- never <b>closed</b>");
	assert_tokens("x<!-- never <b>closed</b>", HTML, GSURF_VIEW_SOURCE_TAG, "");
	assert_tokens("<!DOCTYPE html", HTML, GSURF_VIEW_SOURCE_DECL, "<!DOCTYPE html");
	assert_tokens("<![CDATA[ x", HTML, GSURF_VIEW_SOURCE_CDATA, "<![CDATA[ x");
	/* "a=" right before '>' has no value. */
	assert_tokens("<a b= >t", HTML, GSURF_VIEW_SOURCE_VALUE, "");
	assert_tokens("<a b= >t", HTML, GSURF_VIEW_SOURCE_PUNCT, "<|=|>");
}

static void
test_html_comments_and_cdata(void)
{
	const gchar *html = "a<!-- one -->b<!---->c<!-->d<!--->e<!-- <p> -- -->f";

	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_COMMENT,
		"<!-- one -->|<!---->|<!-->|<!--->|<!-- <p> -- -->");
	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_TAG, "");
	assert_tokens("<svg><![CDATA[ <p> & ]]></svg>", HTML, GSURF_VIEW_SOURCE_CDATA,
		"<![CDATA[ <p> & ]]>");
	assert_tokens("<svg><![CDATA[ <p> & ]]></svg>", HTML, GSURF_VIEW_SOURCE_TAG, "svg|svg");
}

static void
test_html_entities(void)
{
	const gchar *html = "&amp; &#38; &#x26; &nbsp;x &copy & &foo &#; &#xZ; a&b;";

	/* Named ones need ';' (here); numeric ones need a digit. */
	assert_tokens(html, HTML, GSURF_VIEW_SOURCE_ENTITY, "&amp;|&#38;|&#x26;|&nbsp;|&b;");
	/* Numeric without ';' still counts, as the HTML parser reads it. */
	assert_tokens("&#169 x", HTML, GSURF_VIEW_SOURCE_ENTITY, "&#169");
	/* Inside a value the value is one token. */
	assert_tokens("<a href=\"?a=1&amp;b=2\">", HTML, GSURF_VIEW_SOURCE_ENTITY, "");
}

static void
test_html_raw_text(void)
{
	const gchar *script =
		"<script>var s = \"</div>\"; // a <b>comment</b>\n"
		"if (a < b) { x = /<p>/g; }</script ><p>after</p>";
	const gchar *tpl =
		"<script type=\"text/template\"><b>\"not js\"</b></script><i>x</i>";
	const gchar *module = "<script type=module>import x from 'y';</script>";
	const gchar *style = "<style>p { color: red } /* <b> */</style><b>bold</b>";
	const gchar *title = "<title>a &amp; <b>b</b></title><b>c</b>";
	const gchar *upper = "<SCRIPT>var a = '</SCRIPTX>';</SCRIPT><p>";

	/* Script contents are JavaScript: the string holding "</div>", the
	 * comment holding <b>, the regex holding <p>; no tag until </script>. */
	assert_tokens(script, HTML, GSURF_VIEW_SOURCE_STRING, "\"</div>\"");
	assert_tokens(script, HTML, GSURF_VIEW_SOURCE_COMMENT, "// a <b>comment</b>");
	assert_tokens(script, HTML, GSURF_VIEW_SOURCE_REGEX, "/<p>/g");
	assert_tokens(script, HTML, GSURF_VIEW_SOURCE_KEYWORD, "var|if");
	assert_tokens(script, HTML, GSURF_VIEW_SOURCE_TAG, "script|script|p|p");

	/* A template type is plain text up to its end tag. */
	assert_tokens(tpl, HTML, GSURF_VIEW_SOURCE_TAG, "script|script|i|i");
	assert_tokens(tpl, HTML, GSURF_VIEW_SOURCE_STRING, "");
	assert_tokens(module, HTML, GSURF_VIEW_SOURCE_STRING, "'y'");

	/* Style contents are CSS. */
	assert_tokens(style, HTML, GSURF_VIEW_SOURCE_ATTR, "color");
	assert_tokens(style, HTML, GSURF_VIEW_SOURCE_COMMENT, "/* <b> */");
	assert_tokens(style, HTML, GSURF_VIEW_SOURCE_TAG, "style|style|b|b");

	/* Title is text with entities, no tags. */
	assert_tokens(title, HTML, GSURF_VIEW_SOURCE_ENTITY, "&amp;");
	assert_tokens(title, HTML, GSURF_VIEW_SOURCE_TAG, "title|title|b|b");

	/* End tags match case-insensitively and need a delimiter after the
	 * name; an unclosed script runs to the end. */
	assert_tokens(upper, HTML, GSURF_VIEW_SOURCE_TAG, "SCRIPT|SCRIPT|p");
	assert_tokens(upper, HTML, GSURF_VIEW_SOURCE_STRING, "'</SCRIPTX>'");
	assert_tokens("<script>a = 1; <p>", HTML, GSURF_VIEW_SOURCE_TAG, "script");
	assert_tokens("<script>a = 1; <p>", HTML, GSURF_VIEW_SOURCE_NUMBER, "1");
}

/* ===================================================================
 * CSS and JavaScript
 * =================================================================== */

static void
test_css(void)
{
	const gchar *css =
		"@media (min-width: 600px) {\n"
		"  h1, .a::before { content: \"a \\\" b\"; color: #1e1e2e !important; }\n"
		"}\n"
		"/* a\n   comment */ p{margin:0 -2px 1.5em;font-family:'X'}";

	assert_tokens(css, CSS, GSURF_VIEW_SOURCE_ATRULE, "@media");
	assert_tokens(css, CSS, GSURF_VIEW_SOURCE_STRING, "\"a \\\" b\"|'X'");
	assert_tokens(css, CSS, GSURF_VIEW_SOURCE_COMMENT, "/* a\n   comment */");
	assert_tokens(css, CSS, GSURF_VIEW_SOURCE_KEYWORD, "!important");
	/* Properties are names followed by ':' inside a block; "min-width"
	 * in the media query is at depth 0 and "before" is a selector. */
	assert_tokens(css, CSS, GSURF_VIEW_SOURCE_ATTR, "content|color|margin|font-family");
	/* Numbers with units; not the 1 of h1 nor the digits of #1e1e2e. */
	assert_tokens(css, CSS, GSURF_VIEW_SOURCE_NUMBER, "600px|0|2px|1.5em");
	/* Unterminated: a string ends at the line, a comment at the end. */
	assert_tokens("a{content:'x\n}", CSS, GSURF_VIEW_SOURCE_STRING, "'x");
	assert_tokens("a{} /* x", CSS, GSURF_VIEW_SOURCE_COMMENT, "/* x");
}

static void
test_js(void)
{
	const gchar *js =
		"const a = \"it's\", b = 'say \\\"hi\\'', c = `multi\nline ${x}`;\n"
		"// line comment\n"
		"/* block\n comment */ let r = /[/]\\/x/gi.test(s) ? a / 2 / b : 0x1F + 1e-3 + .5;\n"
		"return /re/;";

	assert_tokens(js, JS, GSURF_VIEW_SOURCE_STRING,
		"\"it's\"|'say \\\"hi\\''|`multi\nline ${x}`");
	assert_tokens(js, JS, GSURF_VIEW_SOURCE_COMMENT, "// line comment|/* block\n comment */");
	/* A '/' starts a regex after '=' or "return", but is a division
	 * after a name or a number. */
	assert_tokens(js, JS, GSURF_VIEW_SOURCE_REGEX, "/[/]\\/x/gi|/re/");
	assert_tokens(js, JS, GSURF_VIEW_SOURCE_KEYWORD, "const|let|return");
	assert_tokens(js, JS, GSURF_VIEW_SOURCE_NUMBER, "2|0x1F|1e-3|.5");
	/* A division after ')' and ']'. */
	assert_tokens("f(a) / 2 / g[0] / 3", JS, GSURF_VIEW_SOURCE_REGEX, "");
	/* An unterminated string ends at the line; a '/' with no closing
	 * '/' on its line is a division. */
	assert_tokens("x = 'abc\ny = 1", JS, GSURF_VIEW_SOURCE_STRING, "'abc");
	assert_tokens("x = / 2\n", JS, GSURF_VIEW_SOURCE_REGEX, "");
	/* JSON: strings, numbers, keywords. */
	assert_tokens("{\"a\": [1, -2.5e3, true, null]}", JS, GSURF_VIEW_SOURCE_STRING, "\"a\"");
	assert_tokens("{\"a\": [1, -2.5e3, true, null]}", JS, GSURF_VIEW_SOURCE_NUMBER, "1|2.5e3");
	assert_tokens("{\"a\": [1, -2.5e3, true, null]}", JS, GSURF_VIEW_SOURCE_KEYWORD, "true|null");
	/* Identifiers that contain keywords are not keywords. */
	assert_tokens("format(newer, iffy)", JS, GSURF_VIEW_SOURCE_KEYWORD, "");
}

/* Random bytes through every tokenizer: tokens stay sorted, disjoint,
 * non-empty and inside the text, and highlighting never loses a line. */
static void
test_tokenizer_invariants(void)
{
	static const gchar alphabet[] = "<>/!-=\"'`&#;*{}()[]:@\\ \n\rabcxyzSCRIPTstyle0123.ex";
	GsurfViewSourceLang langs[] = { GSURF_VIEW_SOURCE_LANG_PLAIN, HTML, CSS, JS };
	guint round;

	for (round = 0; round < 400; round++) {
		gsize length = (gsize)g_test_rand_int_range(0, 300);
		g_autofree gchar *text = g_malloc(length + 1);
		gsize i;
		guint l;

		for (i = 0; i < length; i++)
			text[i] = alphabet[g_test_rand_int_range(0, sizeof(alphabet) - 1)];
		text[length] = '\0';

		for (l = 0; l < G_N_ELEMENTS(langs); l++) {
			g_autoptr(GArray) tokens = gsurf_view_source_tokenize(text, length, langs[l]);
			g_autofree gchar *lines = NULL;
			g_autofree gchar *visible = NULL;
			gsize last = 0;
			guint n_lines = 0;
			guint t;

			for (t = 0; t < tokens->len; t++) {
				GsurfViewSourceToken *token = &g_array_index(tokens,
					GsurfViewSourceToken, t);

				g_assert_cmpuint(token->start, >=, last);
				g_assert_cmpuint(token->end, >, token->start);
				g_assert_cmpuint(token->end, <=, length);
				g_assert_cmpint(token->klass, !=, GSURF_VIEW_SOURCE_TEXT);
				last = token->end;
			}

			/* Every byte survives escaping (line breaks become lines). */
			lines = gsurf_view_source_highlight(text, length, langs[l], &n_lines);
			g_assert_cmpuint(count(lines, "<div class=\"l\">"), ==, n_lines);
			g_assert_cmpuint(count(lines, "<span"), ==, count(lines, "</span>"));
			visible = visible_text(lines);
			{
				g_autofree gchar *want = g_strdup(text);
				GString *norm = g_string_new(NULL);
				gsize k;

				/* CRLF and CR become the writer's "\n". */
				for (k = 0; want[k] != '\0'; k++) {
					if (want[k] == '\r') {
						g_string_append_c(norm, '\n');
						if (want[k + 1] == '\n')
							k++;
					} else {
						g_string_append_c(norm, want[k]);
					}
				}
				/* An empty line holds nothing but its own "\n"; the
				 * writer ends every line with one, so compare that way. */
				if (norm->len > 0 && norm->str[norm->len - 1] != '\n')
					g_string_append_c(norm, '\n');
				g_assert_cmpstr(visible, ==, norm->str);
				g_string_free(norm, TRUE);
			}
		}
	}
}

/* ===================================================================
 * Lines and escaping
 * =================================================================== */

static void
test_escaping(void)
{
	guint n = 0;
	g_autofree gchar *plain = lines_of("<a href=\"x\">Tom & 'Jerry'</a>",
		GSURF_VIEW_SOURCE_LANG_PLAIN, &n);
	g_autofree gchar *html = lines_of("<a href=\"x\">Tom & 'Jerry'</a>", HTML, NULL);

	g_assert_cmpuint(n, ==, 1);
	g_assert_cmpstr(plain, ==,
		"<div class=\"l\">&lt;a href=&quot;x&quot;&gt;Tom &amp; &#39;Jerry&#39;&lt;/a&gt;</div>\n");
	/* Highlighted, the same text in spans. */
	g_assert_cmpstr(html, ==,
		"<div class=\"l\"><span class=\"p\">&lt;</span><span class=\"t\">a</span> "
		"<span class=\"a\">href</span><span class=\"p\">=</span>"
		"<span class=\"v\">&quot;x&quot;</span><span class=\"p\">&gt;</span>"
		"Tom &amp; &#39;Jerry&#39;<span class=\"p\">&lt;/</span><span class=\"t\">a</span>"
		"<span class=\"p\">&gt;</span></div>\n");
	/* No raw markup character survives anywhere. */
	g_assert_null(strstr(plain, "<a"));
	g_assert_null(strstr(html, "\"x\""));
}

static void
test_line_numbering(void)
{
	static const struct {
		const gchar *text;
		guint        lines;
	} cases[] = {
		{ "", 0 },
		{ "a", 1 },
		{ "a\n", 1 },          /* a final break adds no empty line */
		{ "a\nb", 2 },
		{ "a\nb\n", 2 },
		{ "\n", 1 },
		{ "\n\n", 2 },
		{ "a\n\nb", 3 },
		{ "a\r\nb\r\n", 2 },   /* CRLF */
		{ "a\rb\rc", 3 },      /* lone CR */
		{ "a\r\n\r\nb", 3 },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		guint n = 99;
		g_autofree gchar *lines = lines_of(cases[i].text, GSURF_VIEW_SOURCE_LANG_PLAIN, &n);

		g_test_message("case %u: %u lines", i, n);
		g_assert_cmpuint(n, ==, cases[i].lines);
		g_assert_cmpuint(count(lines, "<div class=\"l\">"), ==, cases[i].lines);
		g_assert_null(strchr(lines, '\r'));
	}
}

static void
test_spans_across_lines(void)
{
	guint n = 0;
	g_autofree gchar *lines = lines_of("<!-- a\nb\n\nc -->x", HTML, &n);

	/* The comment's span is closed at each line end and reopened on the
	 * next line; the empty line gets no empty span. */
	g_assert_cmpuint(n, ==, 4);
	g_assert_cmpstr(lines, ==,
		"<div class=\"l\"><span class=\"c\">&lt;!-- a</span></div>\n"
		"<div class=\"l\"><span class=\"c\">b</span></div>\n"
		"<div class=\"l\"></div>\n"
		"<div class=\"l\"><span class=\"c\">c --&gt;</span>x</div>\n");

	/* A CRLF a token boundary splits ("...\r" | "\n...") is one break. */
	{
		Writer w = { NULL, NULL, FALSE, FALSE, FALSE, 0 };

		w.out = g_string_new(NULL);
		write_range(&w, "a\r", 0, 2);
		set_class(&w, GSURF_VIEW_SOURCE_COMMENT);
		write_range(&w, "\nb", 0, 2);
		set_class(&w, GSURF_VIEW_SOURCE_TEXT);
		close_line(&w);
		g_assert_cmpuint(w.lines, ==, 2);
		g_assert_cmpstr(w.out->str, ==,
			"<div class=\"l\">a</div>\n<div class=\"l\"><span class=\"c\">b</span></div>\n");
		g_string_free(w.out, TRUE);
	}
}

static void
test_huge_line(void)
{
	gsize length = 2 * 1024 * 1024;
	g_autofree gchar *text = g_malloc(length + 1);
	g_autofree gchar *lines = NULL;
	gint64 start;
	guint n = 0;
	gsize i;

	/* 2 MiB of minified script on one line, full of strings, divisions
	 * and '&': still one line, and linear. */
	for (i = 0; i < length; i++)
		text[i] = "a='&';b=c/2;"[i % 12];
	text[length] = '\0';
	start = g_get_monotonic_time();
	lines = gsurf_view_source_highlight(text, length, JS, &n);
	g_assert_cmpuint(n, ==, 1);
	g_assert_true(g_str_has_suffix(lines, "</div>\n"));
	g_free(g_steal_pointer(&lines));
	lines = gsurf_view_source_highlight(text, length, HTML, &n);
	g_assert_cmpuint(n, ==, 1);
	/* Generous: a quadratic scan would take minutes. */
	g_assert_cmpint(g_get_monotonic_time() - start, <, 20 * G_USEC_PER_SEC);

	/* "/[/[/[..." with no ']': every '/' could open a regular expression
	 * whose class never closes; each used to rescan the rest of the line
	 * (#515). 256 KiB took minutes; linear, it is instant. */
	length = 256 * 1024;
	for (i = 0; i < length; i++)
		text[i] = "/["[i % 2];
	text[length] = '\0';
	start = g_get_monotonic_time();
	g_free(g_steal_pointer(&lines));
	lines = gsurf_view_source_highlight(text, length, JS, &n);
	g_assert_cmpuint(n, ==, 1);
	g_assert_cmpint(g_get_monotonic_time() - start, <, 5 * G_USEC_PER_SEC);
	/* a regular expression on a later line is still one */
	assert_tokens("x = /[/ y;\nz = /re/g;", JS, GSURF_VIEW_SOURCE_REGEX, "/re/g");
}

/* ===================================================================
 * The page
 * =================================================================== */

static void
test_render_page(void)
{
	GsurfViewSourceOptions options = options_default();
	const gchar *source = "<p onclick=\"alert(1)\">x</p><script>alert(2)</script>";
	g_autofree gchar *page = NULL;

	options.title = "A <b>bold</b> & title";
	page = gsurf_view_source_render((const guint8 *)source, strlen(source), &options);

	/* A strict CSP, no script element, the escaped title. */
	g_assert_nonnull(strstr(page, "<meta http-equiv=\"Content-Security-Policy\" "
		"content=\"default-src 'none'; style-src 'unsafe-inline'"));
	g_assert_null(strstr(page, "<script"));
	g_assert_null(strstr(page, "<p "));
	g_assert_nonnull(strstr(page, "<title>Source: A &lt;b&gt;bold&lt;/b&gt; &amp; title</title>"));
	g_assert_nonnull(strstr(page, "https://example.org/"));
	g_assert_nonnull(strstr(page, "text/html"));
	g_assert_true(g_str_has_prefix(page, "<!DOCTYPE html>"));
	g_assert_true(g_utf8_validate(page, -1, NULL));

	/* Mocha, wrapped, numbered; the gutter fits the digits. */
	g_assert_nonnull(strstr(page, "--bg:#1e1e2e"));
	g_assert_nonnull(strstr(page, "<body class=\"wrap numbers\" style=\"--gutter:1ch\">"));
	g_assert_null(strstr(page, "id=\"truncated\""));

	/* Latte, not wrapped, no numbers. */
	options.theme = GSURF_VIEW_SOURCE_THEME_LATTE;
	options.wrap = FALSE;
	options.line_numbers = FALSE;
	options.title = NULL;
	g_free(page);
	page = gsurf_view_source_render((const guint8 *)source, strlen(source), &options);
	g_assert_nonnull(strstr(page, "--bg:#eff1f5"));
	g_assert_null(strstr(page, "--bg:#1e1e2e"));
	g_assert_nonnull(strstr(page, "<body class=\"nowrap\""));
	/* Without a title, the URI names the page. */
	g_assert_nonnull(strstr(page, "<title>Source: https://example.org/</title>"));
}

static void
test_render_invalid_utf8(void)
{
	GsurfViewSourceOptions options = options_default();
	/* A lone continuation byte, an overlong encoding, a NUL, a cut
	 * three-byte sequence at the very end. */
	static const guint8 bytes[] = { 'a', 0x80, 'b', 0xC0, 0xAF, 'c', 0x00, 'd', 0xE2, 0x82 };
	g_autofree gchar *page = NULL;
	g_autofree gchar *lines = NULL;

	page = gsurf_view_source_render(bytes, sizeof(bytes), &options);
	g_assert_true(g_utf8_validate(page, -1, NULL));
	lines = g_strdup(strstr(page, "<div class=\"l\">"));
	g_assert_nonnull(lines);
	/* Every invalid sequence and the NUL show as U+FFFD; the valid
	 * letters are all there, in order, on one line. */
	g_assert_nonnull(strstr(lines, "a" REPLACEMENT_CHAR "b"));
	g_assert_nonnull(strstr(lines, "c" REPLACEMENT_CHAR "d" REPLACEMENT_CHAR));
	g_assert_cmpuint(count(page, "<div class=\"l\">"), ==, 1);
	g_assert_nonnull(strstr(page, "1 line \xC2\xB7"));

	/* A NUL handed straight to the writer is U+FFFD as well. */
	{
		guint n = 0;
		g_autofree gchar *direct = gsurf_view_source_highlight("x\0y", 3,
			GSURF_VIEW_SOURCE_LANG_PLAIN, &n);

		g_assert_cmpstr(direct, ==, "<div class=\"l\">x" REPLACEMENT_CHAR "y</div>\n");
	}
}

static void
test_render_empty(void)
{
	GsurfViewSourceOptions options = options_default();
	g_autofree gchar *page = gsurf_view_source_render(NULL, 0, &options);
	g_autofree gchar *page2 = gsurf_view_source_render((const guint8 *)"", 0, &options);

	g_assert_nonnull(strstr(page, "class=\"empty\""));
	g_assert_nonnull(strstr(page, "0 lines"));
	g_assert_null(strstr(page, "<div class=\"l\">"));
	g_assert_cmpstr(page, ==, page2);
}

static void
test_render_max_bytes(void)
{
	GsurfViewSourceOptions options = options_default();
	g_autofree gchar *source = NULL;
	g_autofree gchar *page = NULL;
	guint i;

	/* 100 lines of "line NN\n" = 800 bytes; show 80 (10 lines). */
	{
		GString *s = g_string_new(NULL);

		for (i = 0; i < 100; i++)
			g_string_append_printf(s, "line %02u\n", i);
		source = g_string_free(s, FALSE);
	}
	options.mime_type = "text/plain";
	options.max_bytes = 80;
	page = gsurf_view_source_render((const guint8 *)source, strlen(source), &options);
	g_assert_nonnull(strstr(page, "<p class=\"notice\" id=\"truncated\">"));
	g_assert_nonnull(strstr(page, "(80 of 800 bytes)"));
	g_assert_nonnull(strstr(page, "modules.view_source.max_bytes"));
	g_assert_cmpuint(count(page, "<div class=\"l\">"), ==, 10);
	g_assert_nonnull(strstr(page, "line 09"));
	g_assert_null(strstr(page, "line 10"));
	g_assert_nonnull(strstr(page, "--gutter:2ch"));

	/* Exactly max_bytes: no notice. */
	options.max_bytes = 800;
	g_free(page);
	page = gsurf_view_source_render((const guint8 *)source, strlen(source), &options);
	g_assert_null(strstr(page, "id=\"truncated\""));
	g_assert_cmpuint(count(page, "<div class=\"l\">"), ==, 100);

	/* The cut never splits a character: "aé€" cut at 2 or 3 bytes keeps
	 * "a" or "aé" whole, with no U+FFFD. */
	{
		static const gchar utf8[] = "a\xC3\xA9\xE2\x82\xAC";   /* a é € */
		static const struct { gsize max; const gchar *want; gsize shown; } cuts[] = {
			{ 2, "a", 1 }, { 3, "a\xC3\xA9", 3 }, { 4, "a\xC3\xA9", 3 }, { 5, "a\xC3\xA9", 3 },
		};

		for (i = 0; i < G_N_ELEMENTS(cuts); i++) {
			g_autofree gchar *want_line = g_strdup_printf("<div class=\"l\">%s</div>",
				cuts[i].want);
			g_autofree gchar *want_count = g_strdup_printf("(%" G_GSIZE_FORMAT " of 6 bytes)",
				cuts[i].shown);

			options.max_bytes = cuts[i].max;
			g_free(page);
			page = gsurf_view_source_render((const guint8 *)utf8, 6, &options);
			g_assert_nonnull(strstr(page, want_line));
			g_assert_nonnull(strstr(page, want_count));
			g_assert_null(strstr(page, REPLACEMENT_CHAR));
		}
	}
}

/* ===================================================================
 * The module and its typed config
 * =================================================================== */

static gchar *
module_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = NULL;

	g_assert_nonnull(exe);
	dir = g_path_get_dirname(exe);
	return g_build_filename(dir, "modules", "view_source.so", NULL);
}

static GsurfConfig *
config_from(const gchar *yaml)
{
	g_autoptr(GError) error = NULL;
	GsurfConfig *config = gsurf_config_new();

	if (yaml != NULL) {
		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
		g_assert_no_error(error);
	}
	return config;
}

static void
test_config_struct(void)
{
	g_autoptr(GsurfConfig) defaults = config_from(NULL);
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n  view_source:\n    enabled: true\n    new_tab: false\n"
		"    max_bytes: 1024\n    wrap: false\n    line_numbers: false\n"
		"    theme: catppuccin-latte\n");
	g_autofree gchar *json = NULL;

	/* Defaults. */
	g_assert_false(defaults->modules.view_source.enabled);
	g_assert_true(defaults->modules.view_source.new_tab);
	g_assert_cmpint(defaults->modules.view_source.max_bytes, ==, 8 * 1024 * 1024);
	g_assert_true(defaults->modules.view_source.wrap);
	g_assert_true(defaults->modules.view_source.line_numbers);
	g_assert_cmpstr(defaults->modules.view_source.theme, ==, "catppuccin-mocha");

	/* YAML overlays every key. */
	g_assert_true(config->modules.view_source.enabled);
	g_assert_false(config->modules.view_source.new_tab);
	g_assert_cmpint(config->modules.view_source.max_bytes, ==, 1024);
	g_assert_false(config->modules.view_source.wrap);
	g_assert_false(config->modules.view_source.line_numbers);
	g_assert_cmpstr(config->modules.view_source.theme, ==, "catppuccin-latte");

	/* A later document changes only what it names. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  view_source:\n    wrap: true\n", -1, NULL));
	g_assert_true(config->modules.view_source.wrap);
	g_assert_cmpint(config->modules.view_source.max_bytes, ==, 1024);

	/* A wrong type is reported and the value kept; so is an unknown key. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.view_source.max_bytes*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  view_source:\n    max_bytes: lots\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpint(config->modules.view_source.max_bytes, ==, 1024);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.view_source*colour*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  view_source:\n    colour: red\n", -1, NULL));
	g_test_assert_expected_messages();

	/* gsurfctl config get modules.view_source. */
	json = gsurf_config_dup_module_json(config, "view_source");
	g_assert_nonnull(json);
	g_assert_nonnull(strstr(json, "\"theme\""));
	g_assert_nonnull(strstr(json, "catppuccin-latte"));
	g_assert_nonnull(strstr(json, "\"max_bytes\""));
}

static void
test_module_lifecycle(void)
{
	g_autofree gchar *so = module_path();
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n  view_source:\n    enabled: true\n");
	g_autoptr(GsurfModuleManager) manager = NULL;
	GsurfModuleManager *commands = gsurf_module_manager_get_default();
	g_autoptr(GError) error = NULL;
	GsurfModule *module;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("view_source module not built");
		return;
	}

	/* 1. Activated, it registers view-source (with a description) in
	 *    the default manager, where every command lives. */
	manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(manager, config);
	module = gsurf_module_manager_load_module(manager, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(module);
	g_assert_cmpstr(gsurf_module_get_name(module), ==, "view_source");
	g_assert_nonnull(gsurf_module_get_description(module));
	g_assert_false(gsurf_module_manager_has_command(commands, "view-source"));
	gsurf_module_manager_activate_all(manager);
	g_assert_true(gsurf_module_is_active(module));
	g_assert_true(gsurf_module_manager_has_command(commands, "view-source"));
	g_assert_nonnull(gsurf_module_manager_get_command_description(commands, "view-source"));

	/* 2. Without a view the command fails cleanly. */
	g_assert_false(gsurf_module_manager_execute_command(commands, NULL, NULL,
		"view-source", &error));
	g_assert_nonnull(error);
	g_clear_error(&error);

	/* 3. Bad values are reported (and fall back); a second configure()
	 *    with good values replaces them without a word. */
	config->modules.view_source.max_bytes = 0;
	GSURF_CONFIG_SET_STRING(config->modules.view_source.theme, "solarized");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*view_source.max_bytes: 0*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*unknown theme 'solarized'*");
	gsurf_module_configure(module, config);
	g_test_assert_expected_messages();
	config->modules.view_source.max_bytes = 4096;
	GSURF_CONFIG_SET_STRING(config->modules.view_source.theme, "");
	gsurf_module_configure(module, config);
	GSURF_CONFIG_SET_STRING(config->modules.view_source.theme, NULL);
	gsurf_module_configure(module, config);
	gsurf_module_configure(module, NULL);

	/* 4. Deactivated, the command is gone. */
	gsurf_module_manager_deactivate_all(manager);
	g_assert_false(gsurf_module_manager_has_command(commands, "view-source"));
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/view-source/lang-for-mime", test_lang_for_mime);
	g_test_add_func("/gsurf/view-source/theme-names", test_theme_names);
	g_test_add_func("/gsurf/view-source/html/tags-attributes", test_html_tags_and_attributes);
	g_test_add_func("/gsurf/view-source/html/unterminated", test_html_unterminated);
	g_test_add_func("/gsurf/view-source/html/comments-cdata", test_html_comments_and_cdata);
	g_test_add_func("/gsurf/view-source/html/entities", test_html_entities);
	g_test_add_func("/gsurf/view-source/html/raw-text", test_html_raw_text);
	g_test_add_func("/gsurf/view-source/css", test_css);
	g_test_add_func("/gsurf/view-source/js", test_js);
	g_test_add_func("/gsurf/view-source/tokenizer-invariants", test_tokenizer_invariants);
	g_test_add_func("/gsurf/view-source/escaping", test_escaping);
	g_test_add_func("/gsurf/view-source/line-numbering", test_line_numbering);
	g_test_add_func("/gsurf/view-source/spans-across-lines", test_spans_across_lines);
	g_test_add_func("/gsurf/view-source/huge-line", test_huge_line);
	g_test_add_func("/gsurf/view-source/render/page", test_render_page);
	g_test_add_func("/gsurf/view-source/render/invalid-utf8", test_render_invalid_utf8);
	g_test_add_func("/gsurf/view-source/render/empty", test_render_empty);
	g_test_add_func("/gsurf/view-source/render/max-bytes", test_render_max_bytes);
	g_test_add_func("/gsurf/view-source/config", test_config_struct);
	g_test_add_func("/gsurf/view-source/module", test_module_lifecycle);

	return g_test_run();
}
