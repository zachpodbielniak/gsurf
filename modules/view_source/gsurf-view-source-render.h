/*
 * gsurf-view-source-render.h - Tokenizer and HTML renderer of the view_source module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Everything view-source does to a page's bytes, written against GLib
 * only so the very same code runs in the module and in the headless unit
 * test (tests/test-view-source.c, which #includes the .c):
 *
 *   - a small tokenizer per language: HTML (doctype, tags, attribute
 *     names and values, comments, CDATA, entities, text, and the raw
 *     contents of <script> / <style> handed to the JS / CSS tokenizers),
 *     CSS (comments, strings, at-rules, property names, numbers) and
 *     JavaScript / JSON (comments, strings, template literals, regular
 *     expressions, keywords, numbers);
 *   - a renderer that turns the bytes into a self-contained HTML page:
 *     one element per source line (line numbers come from a CSS counter,
 *     so they are never part of copied text), spans per token, a palette
 *     of CSS custom properties (Catppuccin Mocha or Latte), a strict
 *     Content-Security-Policy and no scripts at all.
 *
 * Nothing here links libgsurf, GTK or WebKit.
 */

#ifndef GSURF_VIEW_SOURCE_RENDER_H
#define GSURF_VIEW_SOURCE_RENDER_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfViewSourceLang:
 * @GSURF_VIEW_SOURCE_LANG_PLAIN: no highlighting, escaped text only
 * @GSURF_VIEW_SOURCE_LANG_HTML: HTML (also XHTML, XML and SVG)
 * @GSURF_VIEW_SOURCE_LANG_CSS: CSS
 * @GSURF_VIEW_SOURCE_LANG_JS: JavaScript and JSON
 *
 * How a body is highlighted, chosen from its MIME type
 * (gsurf_view_source_lang_for_mime()).
 *
 * Since: 0.9.0
 */
typedef enum
{
	GSURF_VIEW_SOURCE_LANG_PLAIN,
	GSURF_VIEW_SOURCE_LANG_HTML,
	GSURF_VIEW_SOURCE_LANG_CSS,
	GSURF_VIEW_SOURCE_LANG_JS
} GsurfViewSourceLang;

/**
 * GsurfViewSourceTheme:
 * @GSURF_VIEW_SOURCE_THEME_MOCHA: Catppuccin Mocha (dark)
 * @GSURF_VIEW_SOURCE_THEME_LATTE: Catppuccin Latte (light)
 *
 * The palette of the rendered page (`theme`).
 *
 * Since: 0.9.0
 */
typedef enum
{
	GSURF_VIEW_SOURCE_THEME_MOCHA,
	GSURF_VIEW_SOURCE_THEME_LATTE
} GsurfViewSourceTheme;

/**
 * GsurfViewSourceClass:
 * @GSURF_VIEW_SOURCE_TEXT: plain text (no span)
 * @GSURF_VIEW_SOURCE_COMMENT: a comment (HTML, CSS, JS)
 * @GSURF_VIEW_SOURCE_DECL: a doctype, `<!...>` declaration or `<?...?>`
 * @GSURF_VIEW_SOURCE_CDATA: a `<![CDATA[...]]>` section
 * @GSURF_VIEW_SOURCE_TAG: a tag name
 * @GSURF_VIEW_SOURCE_PUNCT: tag punctuation: `<`, `</`, `>`, `/>`, `=`
 * @GSURF_VIEW_SOURCE_ATTR: an attribute name (HTML) or property (CSS)
 * @GSURF_VIEW_SOURCE_VALUE: an attribute value, quotes included
 * @GSURF_VIEW_SOURCE_ENTITY: a character reference (`&amp;`, `&#38;`)
 * @GSURF_VIEW_SOURCE_STRING: a string or template literal (CSS, JS)
 * @GSURF_VIEW_SOURCE_REGEX: a regular expression literal (JS)
 * @GSURF_VIEW_SOURCE_KEYWORD: a keyword (JS) or `!important` (CSS)
 * @GSURF_VIEW_SOURCE_NUMBER: a number
 * @GSURF_VIEW_SOURCE_ATRULE: a CSS at-rule (`@media`)
 *
 * The kind of a token; each but TEXT is a `<span class>` in the page
 * (gsurf_view_source_class_name()).
 *
 * Since: 0.9.0
 */
typedef enum
{
	GSURF_VIEW_SOURCE_TEXT,
	GSURF_VIEW_SOURCE_COMMENT,
	GSURF_VIEW_SOURCE_DECL,
	GSURF_VIEW_SOURCE_CDATA,
	GSURF_VIEW_SOURCE_TAG,
	GSURF_VIEW_SOURCE_PUNCT,
	GSURF_VIEW_SOURCE_ATTR,
	GSURF_VIEW_SOURCE_VALUE,
	GSURF_VIEW_SOURCE_ENTITY,
	GSURF_VIEW_SOURCE_STRING,
	GSURF_VIEW_SOURCE_REGEX,
	GSURF_VIEW_SOURCE_KEYWORD,
	GSURF_VIEW_SOURCE_NUMBER,
	GSURF_VIEW_SOURCE_ATRULE
} GsurfViewSourceClass;

/**
 * GsurfViewSourceToken:
 * @start: the byte offset of the token's first byte
 * @end: the byte offset just past its last byte
 * @klass: what it is
 *
 * One highlighted run of the text. A tokenizer emits them in order and
 * without overlap; the bytes between two tokens are plain text.
 *
 * Since: 0.9.0
 */
typedef struct
{
	gsize                 start;
	gsize                 end;
	GsurfViewSourceClass  klass;
} GsurfViewSourceToken;

/**
 * GsurfViewSourceOptions:
 * @title: (nullable): the page's title ("Source: <title>")
 * @uri: (nullable): the page's address, shown in the header
 * @mime_type: (nullable): the response's MIME type; picks the language
 * @max_bytes: show at most this many bytes (0: all), with a notice
 * @wrap: wrap long lines (%FALSE: scroll sideways)
 * @line_numbers: show a line-number gutter
 * @theme: the palette
 *
 * What gsurf_view_source_render() needs besides the bytes.
 *
 * Since: 0.9.0
 */
typedef struct
{
	const gchar           *title;
	const gchar           *uri;
	const gchar           *mime_type;
	gsize                  max_bytes;
	gboolean               wrap;
	gboolean               line_numbers;
	GsurfViewSourceTheme   theme;
} GsurfViewSourceOptions;

/**
 * gsurf_view_source_lang_for_mime:
 * @mime_type: (nullable): a MIME type, parameters allowed
 *   ("text/html; charset=utf-8")
 *
 * Returns: the language to highlight a body of @mime_type as
 *
 * Since: 0.9.0
 */
GsurfViewSourceLang  gsurf_view_source_lang_for_mime(const gchar *mime_type);

/**
 * gsurf_view_source_theme_from_name:
 * @name: (nullable): "catppuccin-mocha" or "catppuccin-latte"
 * @theme: (out): the theme, when known
 *
 * Returns: %TRUE when @name is a known theme
 *
 * Since: 0.9.0
 */
gboolean             gsurf_view_source_theme_from_name(const gchar *name,
                                                       GsurfViewSourceTheme *theme);

/**
 * gsurf_view_source_class_name:
 * @klass: a token class
 *
 * Returns: (nullable): the CSS class of @klass's spans ("c" for
 *   comments, ...), or %NULL for plain text
 *
 * Since: 0.9.0
 */
const gchar         *gsurf_view_source_class_name(GsurfViewSourceClass klass);

/**
 * gsurf_view_source_tokenize:
 * @text: valid UTF-8 (need not be NUL-terminated)
 * @length: the bytes of @text to read
 * @lang: the language
 *
 * Splits @text into highlighted tokens. Linear in @length; unterminated
 * constructs (a tag, a comment, a string) run to the end of @text.
 *
 * Returns: (transfer full) (element-type GsurfViewSourceToken): the tokens
 *
 * Since: 0.9.0
 */
GArray              *gsurf_view_source_tokenize(const gchar *text, gsize length,
                                                GsurfViewSourceLang lang);

/**
 * gsurf_view_source_highlight:
 * @text: valid UTF-8 (need not be NUL-terminated)
 * @length: the bytes of @text to read
 * @lang: the language
 * @n_lines: (out) (optional): the number of source lines
 *
 * The highlighted lines of @text: one `<div class="l">` per line (LF,
 * CRLF and lone CR end a line; a final line break does not start an
 * empty line), every character HTML-escaped, every token a span that is
 * closed at the end of each line and reopened on the next.
 *
 * Returns: (transfer full): the HTML of the lines
 *
 * Since: 0.9.0
 */
gchar               *gsurf_view_source_highlight(const gchar *text, gsize length,
                                                 GsurfViewSourceLang lang, guint *n_lines);

/**
 * gsurf_view_source_render:
 * @data: (array length=length) (nullable): the page's bytes, any encoding
 * @length: their length
 * @options: how to render
 *
 * The whole view-source page: the first @options->max_bytes bytes made
 * valid UTF-8 (invalid sequences become U+FFFD), highlighted for the
 * language of @options->mime_type, under a header naming the page, with
 * a notice when bytes were left out. The page has no scripts and a
 * Content-Security-Policy that allows only its own inline style.
 *
 * Returns: (transfer full): the HTML document
 *
 * Since: 0.9.0
 */
gchar               *gsurf_view_source_render(const guint8 *data, gsize length,
                                              const GsurfViewSourceOptions *options);

G_END_DECLS

#endif /* GSURF_VIEW_SOURCE_RENDER_H */
