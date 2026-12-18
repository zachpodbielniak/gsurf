/*
 * gsurf-view-source-render.c - Tokenizer and HTML renderer of the view_source module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * See gsurf-view-source-render.h. The tokenizers are hand-written,
 * single-pass scanners over a byte range: every loop advances by at least
 * one byte and no construct is searched for twice, so a body of any size
 * (and any line length) costs linear time. They are forgiving, as
 * browsers are: an unterminated tag, comment or string simply runs to the
 * end of the range it was given.
 */

#include "gsurf-view-source-render.h"

#include <string.h>

/* U+FFFD REPLACEMENT CHARACTER, written for NUL bytes (an HTML document
 * cannot carry U+0000). */
#define REPLACEMENT_CHAR "\xEF\xBF\xBD"

/* Longest named character reference we accept (`&CounterClockwiseContourIntegral;`
 * is 33 bytes); a longer run is text. */
#define MAX_ENTITY_NAME (40)

/* ===================================================================
 * Small helpers
 * =================================================================== */

/* The token list being built, over @text. */
typedef struct
{
	const gchar *text;
	GArray      *tokens;
} Tokens;

/* Append a token for [start, end); empty ranges are dropped and a token
 * of the same class right after the previous one extends it. */
static void
add(Tokens *t, GsurfViewSourceClass klass, gsize start, gsize end)
{
	GsurfViewSourceToken token;

	if (end <= start || klass == GSURF_VIEW_SOURCE_TEXT)
		return;
	if (t->tokens->len > 0) {
		GsurfViewSourceToken *last = &g_array_index(t->tokens, GsurfViewSourceToken,
			t->tokens->len - 1);

		if (last->klass == klass && last->end == start) {
			last->end = end;
			return;
		}
	}
	token.start = start;
	token.end = end;
	token.klass = klass;
	g_array_append_val(t->tokens, token);
}

static gboolean
is_space(gchar c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f';
}

static gboolean
is_alpha(gchar c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static gboolean
is_digit(gchar c)
{
	return c >= '0' && c <= '9';
}

static gboolean
is_alnum(gchar c)
{
	return is_alpha(c) || is_digit(c);
}

/* A byte of an identifier (JS/CSS): ASCII letters, digits, '_', '$'
 * and any non-ASCII byte (identifiers may use Unicode letters). */
static gboolean
is_ident(gchar c)
{
	return is_alnum(c) || c == '_' || c == '$' || (guchar)c >= 0x80;
}

/* Whether [p, end) starts with @prefix, comparing ASCII case-insensitively
 * when @fold. */
static gboolean
starts_with(const gchar *s, gsize p, gsize end, const gchar *prefix, gboolean fold)
{
	gsize n = strlen(prefix);

	if (end - p < n)
		return FALSE;
	return fold ? g_ascii_strncasecmp(s + p, prefix, n) == 0
	            : memcmp(s + p, prefix, n) == 0;
}

/* The offset of the first @needle in [p, end), or @end when there is
 * none. */
static gsize
find(const gchar *s, gsize p, gsize end, const gchar *needle)
{
	gsize n = strlen(needle);

	while (p + n <= end) {
		const gchar *hit = memchr(s + p, needle[0], end - p - n + 1);

		if (hit == NULL)
			return end;
		p = (gsize)(hit - s);
		if (memcmp(s + p, needle, n) == 0)
			return p;
		p++;
	}
	return end;
}

/* The end of the construct that starts at @p and closes with @close:
 * just past @close, or @end when it is unterminated. */
static gsize
until_after(const gchar *s, gsize p, gsize end, const gchar *close)
{
	gsize at = find(s, p, end, close);

	return at >= end ? end : at + strlen(close);
}

/* ===================================================================
 * Character references (HTML)
 * =================================================================== */

/* The length of the character reference at @p (which is '&'): `&name;`
 * (a ';' is required, as the HTML parser does for anything but a few
 * legacy names), `&#123;` or `&#x1F;` (the ';' optional). 0 when it is
 * not one, and the '&' is plain text. */
static gsize
entity_length(const gchar *s, gsize p, gsize end)
{
	gsize q = p + 1;
	gsize digits_start;

	/* 1. Numeric: decimal or hexadecimal digits, then an optional ';'. */
	if (q < end && s[q] == '#') {
		q++;
		if (q < end && (s[q] == 'x' || s[q] == 'X')) {
			q++;
			digits_start = q;
			while (q < end && g_ascii_isxdigit(s[q]))
				q++;
		} else {
			digits_start = q;
			while (q < end && is_digit(s[q]))
				q++;
		}
		if (q == digits_start)
			return 0;
		if (q < end && s[q] == ';')
			q++;
		return q - p;
	}

	/* 2. Named: a letter, then letters and digits, then ';'. */
	if (q >= end || !is_alpha(s[q]))
		return 0;
	while (q < end && is_alnum(s[q]) && q - p <= MAX_ENTITY_NAME)
		q++;
	if (q < end && s[q] == ';')
		return q + 1 - p;
	return 0;
}

/* Character references in text that has no tags (RCDATA: <title>,
 * <textarea>). */
static void
tokenize_entities(Tokens *t, gsize p, gsize end)
{
	const gchar *s = t->text;

	while (p < end) {
		const gchar *amp = memchr(s + p, '&', end - p);
		gsize n;

		if (amp == NULL)
			return;
		p = (gsize)(amp - s);
		n = entity_length(s, p, end);
		if (n > 0) {
			add(t, GSURF_VIEW_SOURCE_ENTITY, p, p + n);
			p += n;
		} else {
			p++;
		}
	}
}

/* ===================================================================
 * JavaScript and JSON
 * =================================================================== */

static const gchar *const js_keywords[] = {
	"async", "await", "break", "case", "catch", "class", "const", "continue",
	"debugger", "default", "delete", "do", "else", "export", "extends", "false",
	"finally", "for", "function", "if", "import", "in", "instanceof", "let", "new",
	"null", "of", "return", "static", "super", "switch", "this", "throw", "true",
	"try", "typeof", "undefined", "var", "void", "while", "with", "yield", NULL
};

/* Keywords after which a '/' starts a regular expression, not a
 * division ("return /x/.test(s)"). */
static const gchar *const js_regex_keywords[] = {
	"await", "case", "delete", "do", "else", "in", "instanceof", "new", "of",
	"return", "throw", "typeof", "void", "yield", NULL
};

static gboolean
word_in(const gchar *s, gsize start, gsize end, const gchar *const *words)
{
	gsize n = end - start;
	guint i;

	for (i = 0; words[i] != NULL; i++)
		if (strlen(words[i]) == n && memcmp(s + start, words[i], n) == 0)
			return TRUE;
	return FALSE;
}

/* The end of a quoted string that opens at @p: past the matching
 * unescaped quote. A backslash escapes the next byte (a line
 * continuation included). When @multiline is %FALSE an unescaped line
 * break ends an unterminated string there (JS and CSS strings cannot
 * span lines); otherwise it runs to @end. */
static gsize
string_end(const gchar *s, gsize p, gsize end, gboolean multiline)
{
	gchar quote = s[p];
	gsize q = p + 1;

	while (q < end) {
		gchar c = s[q];

		if (c == '\\') {
			q += 2;
			continue;
		}
		if (c == quote)
			return q + 1;
		if (!multiline && (c == '\n' || c == '\r'))
			return q;
		q++;
	}
	return end;
}

/* The end of a regular expression literal opening at @p ('/'), flags
 * included, or 0 when the line ends first (then the '/' was a division
 * after all); *@line_end is then where the scan stopped. A '/' inside a
 * character class does not close it. */
static gsize
regex_end(const gchar *s, gsize p, gsize end, gsize *line_end)
{
	gboolean in_class = FALSE;
	gsize q = p + 1;

	*line_end = end;
	while (q < end) {
		gchar c = s[q];

		if (c == '\n' || c == '\r') {
			*line_end = q;
			return 0;
		}
		if (c == '\\') {
			q += 2;
			continue;
		}
		if (c == '[')
			in_class = TRUE;
		else if (c == ']')
			in_class = FALSE;
		else if (c == '/' && !in_class) {
			q++;
			while (q < end && is_alpha(s[q]))
				q++;
			return q;
		}
		q++;
	}
	return 0;
}

static void
tokenize_js(Tokens *t, gsize p, gsize end)
{
	const gchar *s = t->text;
	/* Whether a '/' here would start a regular expression: true at the
	 * start, after an operator or opening bracket, or after one of
	 * js_regex_keywords; false after a value (a name, a number, a
	 * string, ')' or ']'). */
	gboolean regex_ok = TRUE;
	/* After a '/' that opened no regular expression, none is looked for
	 * again before this offset (the end of that line): a long line of
	 * "/[/[/[..." would otherwise rescan the rest of the line at every
	 * '/', quadratic time on the main loop. */
	gsize no_regex_before = 0;

	while (p < end) {
		gchar c = s[p];
		gchar next = p + 1 < end ? s[p + 1] : '\0';
		gsize q;

		/* 1. Comments: // to the end of the line, block to its close. */
		if (c == '/' && next == '/') {
			q = p + 2;
			while (q < end && s[q] != '\n' && s[q] != '\r')
				q++;
			add(t, GSURF_VIEW_SOURCE_COMMENT, p, q);
			p = q;
			continue;
		}
		if (c == '/' && next == '*') {
			q = until_after(s, p + 2, end, "*/");
			add(t, GSURF_VIEW_SOURCE_COMMENT, p, q);
			p = q;
			continue;
		}

		/* 2. Strings; template literals may span lines. */
		if (c == '"' || c == '\'' || c == '`') {
			q = string_end(s, p, end, c == '`');
			add(t, GSURF_VIEW_SOURCE_STRING, p, q);
			p = q;
			regex_ok = FALSE;
			continue;
		}

		/* 3. A regular expression where an operand may start. */
		if (c == '/' && regex_ok && p >= no_regex_before) {
			gsize line_end;

			q = regex_end(s, p, end, &line_end);
			if (q > 0) {
				add(t, GSURF_VIEW_SOURCE_REGEX, p, q);
				p = q;
				regex_ok = FALSE;
				continue;
			}
			no_regex_before = line_end;
		}

		/* 4. Numbers (12, 0x1F, 1e-3, .5, 10n). */
		if (is_digit(c) || (c == '.' && is_digit(next))) {
			q = p + 1;
			while (q < end && (is_ident(s[q]) || s[q] == '.' ||
			       ((s[q] == '+' || s[q] == '-') && (s[q - 1] == 'e' || s[q - 1] == 'E'))))
				q++;
			add(t, GSURF_VIEW_SOURCE_NUMBER, p, q);
			p = q;
			regex_ok = FALSE;
			continue;
		}

		/* 5. Names and keywords. */
		if (is_ident(c)) {
			q = p + 1;
			while (q < end && is_ident(s[q]))
				q++;
			if (word_in(s, p, q, js_keywords))
				add(t, GSURF_VIEW_SOURCE_KEYWORD, p, q);
			regex_ok = word_in(s, p, q, js_regex_keywords);
			p = q;
			continue;
		}

		/* 6. Whitespace keeps the state; punctuation sets it. */
		if (!is_space(c))
			regex_ok = !(c == ')' || c == ']');
		p++;
	}
}

/* ===================================================================
 * CSS
 * =================================================================== */

static void
tokenize_css(Tokens *t, gsize p, gsize end)
{
	const gchar *s = t->text;
	/* A property is a name at the start of a declaration (after '{',
	 * ';' or '}') inside a block, followed by ':', whose statement ends
	 * in ';' or '}' rather than '{' (which makes it a nested selector,
	 * "a:hover {" inside @media). */
	guint depth = 0;
	gboolean decl_start = FALSE;

	while (p < end) {
		gchar c = s[p];
		gchar next = p + 1 < end ? s[p + 1] : '\0';
		gsize q;

		/* 1. Comments and strings. */
		if (c == '/' && next == '*') {
			q = until_after(s, p + 2, end, "*/");
			add(t, GSURF_VIEW_SOURCE_COMMENT, p, q);
			p = q;
			continue;
		}
		if (is_space(c)) {
			p++;
			continue;
		}
		if (c == '"' || c == '\'') {
			q = string_end(s, p, end, FALSE);
			add(t, GSURF_VIEW_SOURCE_STRING, p, q);
			p = q;
			decl_start = FALSE;
			continue;
		}

		/* 2. At-rules (@media, @font-face) and !important. */
		if (c == '@' && (is_alpha(next) || next == '-')) {
			q = p + 1;
			while (q < end && (is_ident(s[q]) || s[q] == '-'))
				q++;
			add(t, GSURF_VIEW_SOURCE_ATRULE, p, q);
			p = q;
			continue;
		}
		if (c == '!' && starts_with(s, p + 1, end, "important", TRUE)) {
			add(t, GSURF_VIEW_SOURCE_KEYWORD, p, p + 10);
			p += 10;
			continue;
		}

		/* 3. Block depth and declaration starts. */
		if (c == '{' || c == '}' || c == ';') {
			if (c == '{')
				depth++;
			else if (c == '}' && depth > 0)
				depth--;
			decl_start = TRUE;
			p++;
			continue;
		}

		/* 4. Numbers with their unit (12px, 1.5em, 50%), not the digits
		 *    of a name (h1) or of a hex colour (#1e1e2e). */
		if ((is_digit(c) || (c == '.' && is_digit(next))) &&
		    (p == 0 || (!is_ident(s[p - 1]) && s[p - 1] != '#'))) {
			q = p + 1;
			while (q < end && (is_alnum(s[q]) || s[q] == '.' || s[q] == '%'))
				q++;
			add(t, GSURF_VIEW_SOURCE_NUMBER, p, q);
			p = q;
			decl_start = FALSE;
			continue;
		}

		/* 5. Names (custom properties "--x" included; a '-' before a
		 *    digit is a sign, left to the number). */
		if (is_ident(c) || (c == '-' && !is_digit(next) && next != '.')) {
			gsize colon;

			q = p + 1;
			while (q < end && (is_ident(s[q]) || s[q] == '-'))
				q++;
			colon = q;
			while (colon < end && (s[colon] == ' ' || s[colon] == '\t'))
				colon++;
			if (depth > 0 && decl_start && colon < end && s[colon] == ':') {
				gsize stop = colon;

				while (stop < end && s[stop] != ';' && s[stop] != '{' && s[stop] != '}')
					stop++;
				if (stop >= end || s[stop] != '{')
					add(t, GSURF_VIEW_SOURCE_ATTR, p, q);
			}
			p = q;
			decl_start = FALSE;
			continue;
		}
		decl_start = FALSE;
		p++;
	}
}

/* ===================================================================
 * HTML
 * =================================================================== */

/* The elements whose contents are not markup, and how to read them. */
typedef enum
{
	RAW_NONE,
	RAW_SCRIPT,     /* JavaScript (or plain text for a non-JS type) */
	RAW_STYLE,      /* CSS */
	RAW_RCDATA      /* text with character references: title, textarea */
} RawKind;

/* What the tag at hand turned out to be. */
typedef struct
{
	gchar     name[16];       /* lowercased, truncated tag name */
	gboolean  end_tag;
	gboolean  script_is_js;   /* a <script> whose type is JavaScript/JSON */
} TagInfo;

/* Whether a <script type> value is a script WebKit runs (or JSON data),
 * which the JS tokenizer can read; anything else ("text/template",
 * "text/x-handlebars") is shown as plain text. */
static gboolean
script_type_is_js(const gchar *value, gsize n)
{
	g_autofree gchar *lower = g_ascii_strdown(value, (gssize)n);

	g_strstrip(lower);
	return *lower == '\0' || strstr(lower, "javascript") != NULL ||
		strstr(lower, "ecmascript") != NULL || strstr(lower, "json") != NULL ||
		g_str_equal(lower, "module");
}

/* Tokenize the tag at @p ('<' or '</' followed by a letter) and return
 * the offset after it (its '>' included; @end when unterminated). */
static gsize
tokenize_tag(Tokens *t, gsize p, gsize end, TagInfo *info)
{
	const gchar *s = t->text;
	gsize q;
	gsize n;
	gsize k;

	memset(info, 0, sizeof(*info));
	info->script_is_js = TRUE;
	info->end_tag = s[p + 1] == '/';

	/* 1. "<" or "</", then the name. */
	q = p + (info->end_tag ? 2 : 1);
	add(t, GSURF_VIEW_SOURCE_PUNCT, p, q);
	p = q;
	while (q < end && !is_space(s[q]) && s[q] != '/' && s[q] != '>')
		q++;
	add(t, GSURF_VIEW_SOURCE_TAG, p, q);
	n = MIN(q - p, sizeof(info->name) - 1);
	for (k = 0; k < n; k++)
		info->name[k] = g_ascii_tolower(s[p + k]);
	info->name[n] = '\0';
	p = q;

	/* 2. Attributes until '>' (or "/>"). */
	while (p < end) {
		gsize name_start;
		gsize name_end;
		gboolean is_type;

		while (p < end && is_space(s[p]))
			p++;
		if (p >= end)
			break;
		if (s[p] == '>') {
			add(t, GSURF_VIEW_SOURCE_PUNCT, p, p + 1);
			return p + 1;
		}
		if (s[p] == '/') {
			if (p + 1 < end && s[p + 1] == '>') {
				add(t, GSURF_VIEW_SOURCE_PUNCT, p, p + 2);
				return p + 2;
			}
			p++;                     /* a stray '/' between attributes */
			continue;
		}

		/* 2a. The name: up to whitespace, '=', '>' or '/'; a leading
		 *     '=' belongs to the name, as in the HTML parser. */
		name_start = p;
		p++;
		while (p < end && !is_space(s[p]) && s[p] != '=' && s[p] != '>' && s[p] != '/')
			p++;
		name_end = p;
		add(t, GSURF_VIEW_SOURCE_ATTR, name_start, name_end);
		is_type = name_end - name_start == 4 &&
			g_ascii_strncasecmp(s + name_start, "type", 4) == 0;

		/* 2b. An optional "= value": quoted (it may span lines), or
		 *     unquoted up to whitespace or '>'. */
		q = p;
		while (q < end && is_space(s[q]))
			q++;
		if (q >= end || s[q] != '=')
			continue;
		add(t, GSURF_VIEW_SOURCE_PUNCT, q, q + 1);
		p = q + 1;
		while (p < end && is_space(s[p]))
			p++;
		if (p >= end)
			break;
		if (s[p] == '"' || s[p] == '\'') {
			gsize close = find(s, p + 1, end, s[p] == '"' ? "\"" : "'");

			if (is_type)
				info->script_is_js = script_type_is_js(s + p + 1, close - (p + 1));
			q = close >= end ? end : close + 1;
		} else if (s[p] == '>') {
			continue;                /* "a= >": no value */
		} else {
			q = p;
			while (q < end && !is_space(s[q]) && s[q] != '>')
				q++;
			if (is_type)
				info->script_is_js = script_type_is_js(s + p, q - p);
		}
		add(t, GSURF_VIEW_SOURCE_VALUE, p, q);
		p = q;
	}
	return end;
}

/* The offset of the end tag "</@name" that closes a raw-text element
 * (followed by whitespace, '/' or '>' or the end), or @end. */
static gsize
find_raw_end(const gchar *s, gsize p, gsize end, const gchar *name)
{
	gsize n = strlen(name);

	while (p < end) {
		const gchar *lt = memchr(s + p, '<', end - p);
		gsize q;

		if (lt == NULL)
			return end;
		p = (gsize)(lt - s);
		q = p + 2 + n;
		if (p + 1 < end && s[p + 1] == '/' && q <= end &&
		    g_ascii_strncasecmp(s + p + 2, name, n) == 0 &&
		    (q == end || is_space(s[q]) || s[q] == '/' || s[q] == '>'))
			return p;
		p++;
	}
	return end;
}

static RawKind
raw_kind(const TagInfo *info)
{
	if (info->end_tag)
		return RAW_NONE;
	if (g_str_equal(info->name, "script"))
		return RAW_SCRIPT;
	if (g_str_equal(info->name, "style"))
		return RAW_STYLE;
	if (g_str_equal(info->name, "title") || g_str_equal(info->name, "textarea"))
		return RAW_RCDATA;
	return RAW_NONE;
}

static void
tokenize_html(Tokens *t, gsize p, gsize end)
{
	const gchar *s = t->text;

	while (p < end) {
		gchar c;
		gchar next;
		gsize q;

		/* Skip plain text: only '<' and '&' start anything. One forward
		 *  scan, so text full of either stays linear. */
		while (p < end && s[p] != '<' && s[p] != '&')
			p++;
		if (p >= end)
			return;
		c = s[p];
		next = p + 1 < end ? s[p + 1] : '\0';

		/* 1. Character references in text. */
		if (c == '&') {
			q = entity_length(s, p, end);
			if (q > 0)
				add(t, GSURF_VIEW_SOURCE_ENTITY, p, p + q);
			p += q > 0 ? q : 1;
			continue;
		}

		/* 2. Comments, including the abrupt "<!-->" and "<!--->". */
		if (starts_with(s, p, end, "<!--", FALSE)) {
			if (starts_with(s, p + 4, end, ">", FALSE))
				q = p + 5;
			else if (starts_with(s, p + 4, end, "->", FALSE))
				q = p + 6;
			else
				q = until_after(s, p + 4, end, "-->");
			add(t, GSURF_VIEW_SOURCE_COMMENT, p, q);
			p = q;
			continue;
		}

		/* 3. CDATA sections, then other declarations (<!DOCTYPE html>)
		 *    and processing instructions (<?xml ...?>) up to '>'. */
		if (starts_with(s, p, end, "<![CDATA[", FALSE)) {
			q = until_after(s, p + 9, end, "]]>");
			add(t, GSURF_VIEW_SOURCE_CDATA, p, q);
			p = q;
			continue;
		}
		if (next == '!' || next == '?') {
			q = until_after(s, p + 2, end, ">");
			add(t, GSURF_VIEW_SOURCE_DECL, p, q);
			p = q;
			continue;
		}

		/* 4. Tags; anything else after '<' ("a < b") is text. */
		if (is_alpha(next) || (next == '/' && p + 2 < end && is_alpha(s[p + 2]))) {
			TagInfo info;
			RawKind kind;
			gsize close;

			p = tokenize_tag(t, p, end, &info);
			kind = raw_kind(&info);
			if (kind == RAW_NONE)
				continue;

			/* 4a. A raw-text element: its contents up to the matching
			 *     end tag belong to another language. */
			close = find_raw_end(s, p, end, info.name);
			if (kind == RAW_SCRIPT && info.script_is_js)
				tokenize_js(t, p, close);
			else if (kind == RAW_STYLE)
				tokenize_css(t, p, close);
			else if (kind == RAW_RCDATA)
				tokenize_entities(t, p, close);
			p = close;
			continue;
		}
		p++;
	}
}

/* ===================================================================
 * Public: languages, themes, classes, tokens
 * =================================================================== */

GsurfViewSourceLang
gsurf_view_source_lang_for_mime(const gchar *mime_type)
{
	g_autofree gchar *type = NULL;
	gchar *semicolon;

	if (mime_type == NULL)
		return GSURF_VIEW_SOURCE_LANG_PLAIN;

	/* "Text/HTML; charset=utf-8" -> "text/html". */
	type = g_ascii_strdown(mime_type, -1);
	semicolon = strchr(type, ';');
	if (semicolon != NULL)
		*semicolon = '\0';
	g_strstrip(type);

	if (g_str_equal(type, "text/html") || g_str_equal(type, "application/xhtml+xml") ||
	    g_str_equal(type, "text/xml") || g_str_equal(type, "application/xml") ||
	    g_str_equal(type, "image/svg+xml") || g_str_has_suffix(type, "+xml"))
		return GSURF_VIEW_SOURCE_LANG_HTML;
	if (g_str_equal(type, "text/css"))
		return GSURF_VIEW_SOURCE_LANG_CSS;
	if (strstr(type, "javascript") != NULL || strstr(type, "ecmascript") != NULL ||
	    g_str_equal(type, "application/json") || g_str_equal(type, "text/json") ||
	    g_str_has_suffix(type, "+json"))
		return GSURF_VIEW_SOURCE_LANG_JS;
	return GSURF_VIEW_SOURCE_LANG_PLAIN;
}

gboolean
gsurf_view_source_theme_from_name(const gchar *name, GsurfViewSourceTheme *theme)
{
	if (g_strcmp0(name, "catppuccin-mocha") == 0) {
		*theme = GSURF_VIEW_SOURCE_THEME_MOCHA;
		return TRUE;
	}
	if (g_strcmp0(name, "catppuccin-latte") == 0) {
		*theme = GSURF_VIEW_SOURCE_THEME_LATTE;
		return TRUE;
	}
	return FALSE;
}

const gchar *
gsurf_view_source_class_name(GsurfViewSourceClass klass)
{
	switch (klass) {
	case GSURF_VIEW_SOURCE_COMMENT: return "c";
	case GSURF_VIEW_SOURCE_DECL:    return "d";
	case GSURF_VIEW_SOURCE_CDATA:   return "cd";
	case GSURF_VIEW_SOURCE_TAG:     return "t";
	case GSURF_VIEW_SOURCE_PUNCT:   return "p";
	case GSURF_VIEW_SOURCE_ATTR:    return "a";
	case GSURF_VIEW_SOURCE_VALUE:   return "v";
	case GSURF_VIEW_SOURCE_ENTITY:  return "e";
	case GSURF_VIEW_SOURCE_STRING:  return "s";
	case GSURF_VIEW_SOURCE_REGEX:   return "r";
	case GSURF_VIEW_SOURCE_KEYWORD: return "k";
	case GSURF_VIEW_SOURCE_NUMBER:  return "n";
	case GSURF_VIEW_SOURCE_ATRULE:  return "at";
	case GSURF_VIEW_SOURCE_TEXT:
	default:
		return NULL;
	}
}

GArray *
gsurf_view_source_tokenize(const gchar *text, gsize length, GsurfViewSourceLang lang)
{
	Tokens t;

	t.text = text;
	t.tokens = g_array_new(FALSE, FALSE, sizeof(GsurfViewSourceToken));
	if (text == NULL || length == 0)
		return t.tokens;

	switch (lang) {
	case GSURF_VIEW_SOURCE_LANG_HTML:
		tokenize_html(&t, 0, length);
		break;
	case GSURF_VIEW_SOURCE_LANG_CSS:
		tokenize_css(&t, 0, length);
		break;
	case GSURF_VIEW_SOURCE_LANG_JS:
		tokenize_js(&t, 0, length);
		break;
	case GSURF_VIEW_SOURCE_LANG_PLAIN:
	default:
		break;
	}
	return t.tokens;
}

/* ===================================================================
 * Lines
 * =================================================================== */

/* The writer of the line elements: which span is open on this line. */
typedef struct
{
	GString     *out;
	const gchar *span;        /* class of the current token, or NULL */
	gboolean     span_open;   /* its <span> was written on this line */
	gboolean     line_open;   /* a <div class="l"> is open */
	gboolean     after_cr;    /* the last byte written was a CR line break */
	guint        lines;
} Writer;

static void
open_line(Writer *w)
{
	g_string_append(w->out, "<div class=\"l\">");
	w->line_open = TRUE;
	w->lines++;
}

static void
close_line(Writer *w)
{
	if (w->span_open)
		g_string_append(w->out, "</span>");
	w->span_open = FALSE;
	g_string_append(w->out, "</div>\n");
	w->line_open = FALSE;
}

/* Write [p, end) of @s in the current token class. A span is opened
 * lazily before the first character on a line, so no line holds an empty
 * span, and a token that crosses lines is closed and reopened. */
static void
write_range(Writer *w, const gchar *s, gsize p, gsize end)
{
	while (p < end) {
		gchar c = s[p];

		/* 1. Line breaks: LF, CRLF, lone CR. The next line opens only
		 *    when something is written on it, so a final break adds no
		 *    empty line. A CRLF split between two ranges is still one
		 *    break (after_cr). */
		if (c == '\n' && w->after_cr) {
			w->after_cr = FALSE;
			p++;
			continue;
		}
		w->after_cr = FALSE;
		if (c == '\n' || c == '\r') {
			if (!w->line_open)
				open_line(w);
			close_line(w);
			if (c == '\r' && p + 1 < end && s[p + 1] == '\n')
				p += 2;
			else {
				w->after_cr = c == '\r';
				p++;
			}
			continue;
		}

		if (!w->line_open)
			open_line(w);
		if (w->span != NULL && !w->span_open) {
			g_string_append_printf(w->out, "<span class=\"%s\">", w->span);
			w->span_open = TRUE;
		}

		/* 2. Everything else, escaped; NUL cannot appear in HTML. */
		switch (c) {
		case '<':  g_string_append(w->out, "&lt;"); break;
		case '>':  g_string_append(w->out, "&gt;"); break;
		case '&':  g_string_append(w->out, "&amp;"); break;
		case '"':  g_string_append(w->out, "&quot;"); break;
		case '\'': g_string_append(w->out, "&#39;"); break;
		case '\0': g_string_append(w->out, REPLACEMENT_CHAR); break;
		default:   g_string_append_c(w->out, c); break;
		}
		p++;
	}
}

/* Switch the writer to token class @klass (closing the open span). */
static void
set_class(Writer *w, GsurfViewSourceClass klass)
{
	if (w->span_open)
		g_string_append(w->out, "</span>");
	w->span_open = FALSE;
	w->span = gsurf_view_source_class_name(klass);
}

gchar *
gsurf_view_source_highlight(const gchar *text, gsize length, GsurfViewSourceLang lang,
                            guint *n_lines)
{
	g_autoptr(GArray) tokens = gsurf_view_source_tokenize(text, length, lang);
	Writer w = { NULL, NULL, FALSE, FALSE, FALSE, 0 };
	gsize p = 0;
	guint i;

	/* Roughly twice the input once escaped and wrapped in spans. */
	w.out = g_string_sized_new(length * 2 + 64);

	/* Alternate plain text and tokens. */
	for (i = 0; i < tokens->len; i++) {
		GsurfViewSourceToken *token = &g_array_index(tokens, GsurfViewSourceToken, i);

		set_class(&w, GSURF_VIEW_SOURCE_TEXT);
		write_range(&w, text, p, token->start);
		set_class(&w, token->klass);
		write_range(&w, text, token->start, token->end);
		p = token->end;
	}
	set_class(&w, GSURF_VIEW_SOURCE_TEXT);
	write_range(&w, text, p, length);
	if (w.line_open)
		close_line(&w);

	if (n_lines != NULL)
		*n_lines = w.lines;
	return g_string_free(w.out, FALSE);
}

/* ===================================================================
 * The page
 * =================================================================== */

/* Catppuccin palettes (https://catppuccin.com/palette), as the custom
 * properties the style sheet below uses. */
static const gchar mocha_palette[] =
	"--bg:#1e1e2e;--bar:#181825;--gutter-bg:#181825;--line-hover:#313244;"
	"--border:#313244;--fg:#cdd6f4;--muted:#7f849c;--gutter-fg:#585b70;"
	"--comment:#7f849c;--decl:#cba6f7;--cdata:#f5c2e7;--tag:#89b4fa;--punct:#94e2d5;"
	"--attr:#f9e2af;--value:#a6e3a1;--entity:#fab387;--string:#a6e3a1;--regex:#f5c2e7;"
	"--keyword:#cba6f7;--number:#fab387;--atrule:#f38ba8;--notice-bg:#45475a;"
	"--notice-fg:#f9e2af;--selection:#45475a;color-scheme:dark;";
static const gchar latte_palette[] =
	"--bg:#eff1f5;--bar:#e6e9ef;--gutter-bg:#e6e9ef;--line-hover:#dce0e8;"
	"--border:#ccd0da;--fg:#4c4f69;--muted:#6c6f85;--gutter-fg:#9ca0b0;"
	"--comment:#8c8fa1;--decl:#8839ef;--cdata:#ea76cb;--tag:#1e66f5;--punct:#179299;"
	"--attr:#df8e1d;--value:#40a02b;--entity:#fe640b;--string:#40a02b;--regex:#ea76cb;"
	"--keyword:#8839ef;--number:#fe640b;--atrule:#d20f39;--notice-bg:#dce0e8;"
	"--notice-fg:#df8e1d;--selection:#bcc0cc;color-scheme:light;";

/* The style sheet: a sticky header, a notice, and the lines. Line numbers
 * are a CSS counter in ::before, positioned in a gutter the line's
 * padding leaves free, so wrapped lines stay clear of it and selecting
 * text never copies a number. */
static const gchar style_sheet[] =
	"*{box-sizing:border-box}"
	"html,body{margin:0;padding:0;background:var(--bg);color:var(--fg)}"
	"body{font:13px/1.55 \"JetBrains Mono\",\"Fira Code\",\"Source Code Pro\","
	"\"DejaVu Sans Mono\",\"Liberation Mono\",monospace;"
	"-webkit-font-smoothing:antialiased}"
	"::selection{background:var(--selection)}"
	"header{position:sticky;top:0;z-index:1;display:flex;gap:1.5em;align-items:baseline;"
	"padding:.55em 1.25em;background:var(--bar);border-bottom:1px solid var(--border);"
	"font-family:system-ui,sans-serif;font-size:12.5px}"
	"header .label{font-weight:600;color:var(--tag);white-space:nowrap}"
	"header .uri{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
	"header .meta{color:var(--muted);white-space:nowrap}"
	".notice{margin:0;padding:.5em 1.25em;background:var(--notice-bg);color:var(--notice-fg);"
	"font-family:system-ui,sans-serif;font-size:12.5px;border-bottom:1px solid var(--border)}"
	".empty{padding:1em 1.25em;color:var(--muted);font-style:italic}"
	"main{counter-reset:ln;padding:.5em 0 2em;min-width:max-content}"
	"body.wrap main{min-width:0}"
	".l{position:relative;min-height:1.55em;padding:0 1.25em 0 1em;white-space:pre;tab-size:4}"
	"body.wrap .l{white-space:pre-wrap;overflow-wrap:anywhere}"
	"body.numbers .l{padding-left:calc(var(--gutter) + 2.25em)}"
	"body.numbers .l::before{counter-increment:ln;content:counter(ln);position:absolute;"
	"left:0;top:0;bottom:0;width:calc(var(--gutter) + 1em);padding-right:.75em;"
	"text-align:right;color:var(--gutter-fg);background:var(--gutter-bg);"
	"border-right:1px solid var(--border);-webkit-user-select:none;user-select:none}"
	".l:hover{background:var(--line-hover)}"
	".c{color:var(--comment);font-style:italic}"
	".d{color:var(--decl)}"
	".cd{color:var(--cdata)}"
	".t{color:var(--tag)}"
	".p{color:var(--punct)}"
	".a{color:var(--attr)}"
	".v{color:var(--value)}"
	".e{color:var(--entity)}"
	".s{color:var(--string)}"
	".r{color:var(--regex)}"
	".k{color:var(--keyword)}"
	".n{color:var(--number)}"
	".at{color:var(--atrule)}";

/* HTML-escape a short string for an attribute or element. */
static gchar *
escape(const gchar *text)
{
	return g_markup_escape_text(text != NULL ? text : "", -1);
}

/* How many bytes of @data to show: all, or @max cut back to the start of
 * a UTF-8 sequence so no character is split (a continuation byte at the
 * cut belongs to the character before it). */
static gsize
shown_length(const guint8 *data, gsize length, gsize max)
{
	gsize n;
	guint back;

	if (max == 0 || length <= max)
		return length;
	n = max;
	for (back = 0; back < 3 && n > 0 && (data[n] & 0xC0) == 0x80; back++)
		n--;
	return n;
}

/* The digits of @n, for the width of the gutter. */
static guint
digits(guint n)
{
	guint d = 1;

	while (n >= 10) {
		n /= 10;
		d++;
	}
	return d;
}

gchar *
gsurf_view_source_render(const guint8 *data, gsize length,
                         const GsurfViewSourceOptions *options)
{
	g_autofree gchar *text = NULL;
	g_autofree gchar *lines = NULL;
	g_autofree gchar *title = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *mime = NULL;
	g_autofree gchar *size = NULL;
	GString *page;
	gsize shown;
	guint n_lines = 0;
	GsurfViewSourceLang lang;

	g_return_val_if_fail(options != NULL, NULL);
	if (data == NULL)
		length = 0;

	/* 1. The bytes to show, made valid UTF-8 (a page in another charset,
	 *    or binary data, shows U+FFFD for what is not UTF-8). NUL bytes
	 *    are invalid to g_utf8_make_valid() too, so @text is a C string. */
	shown = shown_length(data, length, options->max_bytes);
	text = g_utf8_make_valid(shown > 0 ? (const gchar *)data : "", (gssize)shown);

	/* 2. The highlighted lines. */
	lang = gsurf_view_source_lang_for_mime(options->mime_type);
	lines = gsurf_view_source_highlight(text, strlen(text), lang, &n_lines);

	/* 3. The document: a strict CSP (no script, no network, inline
	 *    style only), the palette, the header, the notice, the lines. */
	title = escape(options->title != NULL && *options->title != '\0' ? options->title
		: options->uri != NULL && *options->uri != '\0' ? options->uri : "page");
	uri = escape(options->uri);
	mime = escape(options->mime_type != NULL ? options->mime_type : "unknown type");
	size = g_format_size(length);
	page = g_string_sized_new(strlen(lines) + sizeof(style_sheet) + 1024);
	g_string_append_printf(page,
		"<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\">"
		"<meta http-equiv=\"Content-Security-Policy\" content=\"default-src 'none'; "
		"style-src 'unsafe-inline'; base-uri 'none'; form-action 'none'\">"
		"<meta name=\"referrer\" content=\"no-referrer\">"
		"<title>Source: %s</title>"
		"<style>:root{%s}%s</style></head>\n"
		"<body class=\"%s%s\" style=\"--gutter:%uch\">"
		"<header><span class=\"label\">Source</span><span class=\"uri\">%s</span>"
		"<span class=\"meta\">%s \xC2\xB7 %u line%s \xC2\xB7 %s</span></header>\n",
		title,
		options->theme == GSURF_VIEW_SOURCE_THEME_LATTE ? latte_palette : mocha_palette,
		style_sheet,
		options->wrap ? "wrap" : "nowrap",
		options->line_numbers ? " numbers" : "",
		digits(n_lines),
		uri, mime, n_lines, n_lines == 1 ? "" : "s", size);

	/* 3a. Bytes left out (max_bytes). */
	if (shown < length) {
		g_autofree gchar *shown_size = g_format_size(shown);

		g_string_append_printf(page,
			"<p class=\"notice\" id=\"truncated\">Showing the first %s of %s "
			"(%" G_GSIZE_FORMAT " of %" G_GSIZE_FORMAT " bytes): the rest is beyond "
			"modules.view_source.max_bytes.</p>\n",
			shown_size, size, shown, length);
	}

	/* 3b. The lines, or a note for an empty body. */
	if (n_lines == 0)
		g_string_append(page, "<p class=\"empty\">The response body is empty.</p>\n");
	g_string_append(page, "<main>\n");
	g_string_append(page, lines);
	g_string_append(page, "</main></body></html>\n");
	return g_string_free(page, FALSE);
}
