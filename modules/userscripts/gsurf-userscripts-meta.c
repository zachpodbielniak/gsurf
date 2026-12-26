/*
 * gsurf-userscripts-meta.c - User script metadata, URL rules, SRI, @connect
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * GLib and json-glib only (see the header): compiled into the module and,
 * through an #include, into tests/test-userscripts.c.
 */

#include "gsurf-userscripts-meta.h"

#include <gio/gio.h>
#include <json-glib/json-glib.h>
#include <string.h>

/* The longest name kept in an id. */
#define ID_NAME_MAX 40

/* The longest single value (a name, a URL, a pattern) kept. */
#define VALUE_MAX 4096

/* ================================================================== */
/* Construction                                                        */
/* ================================================================== */

static void
resource_free(gpointer data)
{
	GsurfUserscriptResource *r = data;

	g_free(r->name);
	g_free(r->url);
	g_free(r);
}

static void
pattern_free(gpointer data)
{
	GsurfUserscriptPattern *p = data;

	g_free(p->source);
	g_clear_pointer(&p->regex, g_regex_unref);
	g_free(p);
}

static GsurfUserscriptMeta *
meta_new(void)
{
	GsurfUserscriptMeta *meta = g_new0(GsurfUserscriptMeta, 1);

	meta->match = g_ptr_array_new_with_free_func(g_free);
	meta->exclude_match = g_ptr_array_new_with_free_func(g_free);
	meta->include = g_ptr_array_new_with_free_func(g_free);
	meta->exclude = g_ptr_array_new_with_free_func(g_free);
	meta->grant = g_ptr_array_new_with_free_func(g_free);
	meta->connect = g_ptr_array_new_with_free_func(g_free);
	meta->require = g_ptr_array_new_with_free_func(g_free);
	meta->resource = g_ptr_array_new_with_free_func(resource_free);
	meta->warnings = g_ptr_array_new_with_free_func(g_free);
	meta->include_patterns = g_ptr_array_new_with_free_func(pattern_free);
	meta->exclude_patterns = g_ptr_array_new_with_free_func(pattern_free);
	meta->run_at = GSURF_USERSCRIPT_RUN_AT_DOCUMENT_END;
	meta->inject_into = GSURF_USERSCRIPT_INJECT_AUTO;
	return meta;
}

void
gsurf_userscript_meta_free(GsurfUserscriptMeta *meta)
{
	if (meta == NULL)
		return;
	g_free(meta->name);
	g_free(meta->namespace_);
	g_free(meta->version);
	g_free(meta->description);
	g_free(meta->author);
	g_free(meta->homepage);
	g_free(meta->icon);
	g_free(meta->update_url);
	g_free(meta->download_url);
	g_free(meta->block_text);
	g_ptr_array_unref(meta->match);
	g_ptr_array_unref(meta->exclude_match);
	g_ptr_array_unref(meta->include);
	g_ptr_array_unref(meta->exclude);
	g_ptr_array_unref(meta->grant);
	g_ptr_array_unref(meta->connect);
	g_ptr_array_unref(meta->require);
	g_ptr_array_unref(meta->resource);
	g_ptr_array_unref(meta->warnings);
	g_ptr_array_unref(meta->include_patterns);
	g_ptr_array_unref(meta->exclude_patterns);
	g_free(meta);
}

/* A warning, also logged at debug level. */
G_GNUC_PRINTF(2, 3)
static void
warn(GsurfUserscriptMeta *meta, const gchar *format, ...)
{
	va_list args;
	gchar *text;

	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	g_debug("userscripts: %s", text);
	g_ptr_array_add(meta->warnings, text);
}

/* ================================================================== */
/* Metadata lines                                                      */
/* ================================================================== */

/* Whether @line (trimmed) is "//", optional blanks, @marker, nothing else. */
static gboolean
is_marker(const gchar *line, const gchar *marker)
{
	if (!g_str_has_prefix(line, "//"))
		return FALSE;
	line += 2;
	while (*line == ' ' || *line == '\t')
		line++;
	if (!g_str_has_prefix(line, marker))
		return FALSE;
	line += strlen(marker);
	while (*line == ' ' || *line == '\t')
		line++;
	return *line == '\0';
}

/* Keys gsurf knows and deliberately does nothing with. */
static const gchar *const ignored_keys[] = {
	"license", "copyright", "supporturl", "contributionurl", "contributionamount",
	"compatible", "incompatible", "antifeature", "unwrap", "sandbox", "top-level-await",
	"tag", "early-start", "installurl", "nocompat", "author-email", "developer",
	"contributor", "credit", "priority", "require-css", NULL
};

static gboolean
key_is(const gchar *key, const gchar *name)
{
	return g_ascii_strcasecmp(key, name) == 0;
}

/* Sets a single-valued key: the first one wins. */
static void
set_once(GsurfUserscriptMeta *meta, gchar **slot, const gchar *key, const gchar *value)
{
	if (*value == '\0') {
		warn(meta, "@%s without a value; ignored", key);
		return;
	}
	if (*slot == NULL)
		*slot = g_strdup(value);
}

/* Appends to a list key, bounded. */
static void
add_to(GsurfUserscriptMeta *meta, GPtrArray *list, const gchar *key, const gchar *value)
{
	if (*value == '\0') {
		warn(meta, "@%s without a value; ignored", key);
		return;
	}
	if (list->len >= GSURF_USERSCRIPT_MAX_ENTRIES) {
		warn(meta, "more than %d @%s lines; '%s' ignored", GSURF_USERSCRIPT_MAX_ENTRIES,
			key, value);
		return;
	}
	g_ptr_array_add(list, g_strdup(value));
}

/* The grants that are not GM functions. */
static const gchar *const plain_grants[] = {
	"none", "unsafeWindow", "window.close", "window.focus", "window.onurlchange", NULL
};

/* The GM functions, without their "GM_" / "GM." prefix. */
static const gchar *const gm_apis[] = {
	"info", "getValue", "setValue", "deleteValue", "listValues", "getValues",
	"setValues", "deleteValues", "addValueChangeListener", "removeValueChangeListener",
	"addStyle", "addElement", "setClipboard", "openInTab", "notification",
	"registerMenuCommand", "unregisterMenuCommand", "getResourceText",
	"getResourceURL", "getResourceUrl", "log", "xmlhttpRequest", "xmlHttpRequest",
	"download", "getTab", "saveTab", "getTabs", "cookie", "webRequest", "audio", NULL
};

/* "GM_setValue" / "GM.setValue" -> "setValue"; anything else unchanged. */
static const gchar *
grant_base(const gchar *grant)
{
	if (g_str_has_prefix(grant, "GM_") || g_str_has_prefix(grant, "GM."))
		return grant + 3;
	return grant;
}

static void
add_grant(GsurfUserscriptMeta *meta, const gchar *value)
{
	const gchar *base = grant_base(value);
	gboolean known = base != value ? g_strv_contains(gm_apis, base)
	                               : g_strv_contains(plain_grants, value);

	/* Kept anyway: an unknown grant still means "not @grant none". */
	if (!known)
		warn(meta, "@grant %s is not an API gsurf knows; kept", value);
	add_to(meta, meta->grant, "grant", value);
}

static void
parse_line(GsurfUserscriptMeta *meta, const gchar *line)
{
	g_autofree gchar *key = NULL;
	g_autofree gchar *value = NULL;
	const gchar *p, *k;

	/* 1. "// @key value": anything else in the block is a comment. */
	if (!g_str_has_prefix(line, "//"))
		return;
	p = line + 2;
	while (*p == ' ' || *p == '\t')
		p++;
	if (*p != '@')
		return;
	k = ++p;
	while (*p != '\0' && *p != ' ' && *p != '\t')
		p++;
	key = g_strndup(k, (gsize)(p - k));
	value = g_strstrip(g_strdup(p));
	if (*key == '\0')
		return;
	if (strlen(value) > VALUE_MAX) {
		warn(meta, "@%s value longer than %d bytes; ignored", key, VALUE_MAX);
		return;
	}

	/* 2. Localized variants (@name:de, @description:fr) are not used. */
	if (strchr(key, ':') != NULL)
		return;

	/* 3. Single values. */
	if (key_is(key, "name"))
		set_once(meta, &meta->name, key, value);
	else if (key_is(key, "namespace"))
		set_once(meta, &meta->namespace_, key, value);
	else if (key_is(key, "version"))
		set_once(meta, &meta->version, key, value);
	else if (key_is(key, "description"))
		set_once(meta, &meta->description, key, value);
	else if (key_is(key, "author"))
		set_once(meta, &meta->author, key, value);
	else if (key_is(key, "homepage") || key_is(key, "homepageURL") || key_is(key, "website") ||
	         key_is(key, "source"))
		set_once(meta, &meta->homepage, key, value);
	else if (key_is(key, "icon") || key_is(key, "iconURL") || key_is(key, "defaulticon") ||
	         key_is(key, "icon64") || key_is(key, "icon64URL"))
		set_once(meta, &meta->icon, key, value);
	else if (key_is(key, "updateURL"))
		set_once(meta, &meta->update_url, key, value);
	else if (key_is(key, "downloadURL"))
		set_once(meta, &meta->download_url, key, value);
	/* 4. Lists. */
	else if (key_is(key, "match"))
		add_to(meta, meta->match, key, value);
	else if (key_is(key, "exclude-match"))
		add_to(meta, meta->exclude_match, key, value);
	else if (key_is(key, "include"))
		add_to(meta, meta->include, key, value);
	else if (key_is(key, "exclude"))
		add_to(meta, meta->exclude, key, value);
	else if (key_is(key, "grant"))
		add_grant(meta, value);
	else if (key_is(key, "connect"))
		add_to(meta, meta->connect, key, value);
	else if (key_is(key, "require"))
		add_to(meta, meta->require, key, value);
	else if (key_is(key, "resource")) {
		g_auto(GStrv) parts = g_regex_split_simple("[ \t]+", value, 0, 0);

		if (g_strv_length(parts) != 2 || *parts[0] == '\0' || *parts[1] == '\0') {
			warn(meta, "@resource needs a name and a URL: '%s'; ignored", value);
		} else if (meta->resource->len >= GSURF_USERSCRIPT_MAX_ENTRIES) {
			warn(meta, "more than %d @resource lines; '%s' ignored",
				GSURF_USERSCRIPT_MAX_ENTRIES, value);
		} else {
			GsurfUserscriptResource *r = g_new0(GsurfUserscriptResource, 1);

			r->name = g_strdup(parts[0]);
			r->url = g_strdup(parts[1]);
			g_ptr_array_add(meta->resource, r);
		}
	}
	/* 5. Switches. */
	else if (key_is(key, "run-at")) {
		if (g_ascii_strcasecmp(value, "document-start") == 0)
			meta->run_at = GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START;
		else if (g_ascii_strcasecmp(value, "document-end") == 0 ||
		         g_ascii_strcasecmp(value, "document-body") == 0)
			meta->run_at = GSURF_USERSCRIPT_RUN_AT_DOCUMENT_END;
		else if (g_ascii_strcasecmp(value, "document-idle") == 0)
			meta->run_at = GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE;
		else if (g_ascii_strcasecmp(value, "context-menu") == 0)
			meta->run_at = GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU;
		else
			warn(meta, "@run-at %s is not document-start, document-end, document-idle "
				"or context-menu; document-end used", value);
	} else if (key_is(key, "noframes")) {
		meta->noframes = TRUE;
	} else if (key_is(key, "inject-into")) {
		if (g_ascii_strcasecmp(value, "page") == 0)
			meta->inject_into = GSURF_USERSCRIPT_INJECT_PAGE;
		else if (g_ascii_strcasecmp(value, "content") == 0)
			meta->inject_into = GSURF_USERSCRIPT_INJECT_CONTENT;
		else if (g_ascii_strcasecmp(value, "auto") == 0)
			meta->inject_into = GSURF_USERSCRIPT_INJECT_AUTO;
		else
			warn(meta, "@inject-into %s is not page, content or auto; auto used", value);
	} else {
		g_autofree gchar *lower = g_ascii_strdown(key, -1);

		if (!g_strv_contains(ignored_keys, lower))
			warn(meta, "unknown key @%s; ignored", key);
	}
}

/* ================================================================== */
/* URL rules                                                           */
/* ================================================================== */

/* Appends @text with every ASCII punctuation character escaped, so the
 * result is literal in both PCRE and a (non-unicode) JS RegExp. */
static void
append_escaped(GString *out, const gchar *text, gssize length)
{
	const gchar *end = text + (length < 0 ? (gssize)strlen(text) : length);

	for (; text < end; text++) {
		if (g_ascii_ispunct(*text))
			g_string_append_c(out, '\\');
		g_string_append_c(out, *text);
	}
}

/* @text with '*' as ".*" and everything else literal. */
static void
append_wild(GString *out, const gchar *text, gssize length)
{
	const gchar *end = text + (length < 0 ? (gssize)strlen(text) : length);
	const gchar *run = text;

	for (; text < end; text++) {
		if (*text != '*')
			continue;
		append_escaped(out, run, text - run);
		g_string_append(out, ".*");
		run = text + 1;
	}
	append_escaped(out, run, end - run);
}

gchar *
gsurf_userscript_glob_to_regex(const gchar *glob)
{
	GString *out = g_string_new("^");

	g_return_val_if_fail(glob != NULL, NULL);
	append_wild(out, glob, -1);
	g_string_append_c(out, '$');
	return g_string_free(out, FALSE);
}

static gboolean
scheme_char(gchar c, gboolean first)
{
	return g_ascii_isalpha(c) || (!first && (g_ascii_isdigit(c) || c == '+' || c == '-' ||
		c == '.'));
}

gchar *
gsurf_userscript_match_to_regex(const gchar *pattern, GError **error)
{
	g_autoptr(GString) out = NULL;
	g_autofree gchar *scheme = NULL;
	g_autofree gchar *host = NULL;
	const gchar *sep, *rest, *slash;
	guint i;

	g_return_val_if_fail(pattern != NULL, NULL);

	/* 1. <all_urls>: every web, ftp and file URL (as Chrome). */
	if (strcmp(pattern, "<all_urls>") == 0)
		return g_strdup("^(?:https?|wss?|ftp|file)://.*$");

	/* 2. The scheme: '*' (http or https) or a scheme name. */
	sep = strstr(pattern, "://");
	if (sep == NULL || sep == pattern) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' has no scheme://", pattern);
		return NULL;
	}
	scheme = g_ascii_strdown(pattern, sep - pattern);
	if (strcmp(scheme, "*") != 0) {
		for (i = 0; scheme[i] != '\0'; i++)
			if (!scheme_char(scheme[i], i == 0)) {
				g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
					"'%s': '%s' is not a scheme", pattern, scheme);
				return NULL;
			}
	}
	out = g_string_new("^");
	if (strcmp(scheme, "*") == 0)
		g_string_append(out, "https?");
	else
		append_escaped(out, scheme, -1);
	g_string_append(out, "://");

	/* 3. The host: '*', '*.domain', or a host (with an optional port);
	 *    file: URLs have none. A path is required. */
	rest = sep + 3;
	slash = strchr(rest, '/');
	if (slash == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' has no path (add '/' or '/*')", pattern);
		return NULL;
	}
	host = g_ascii_strdown(rest, slash - rest);
	if (strcmp(scheme, "file") == 0) {
		if (*host != '\0') {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"'%s': a file pattern has no host (file:///...)", pattern);
			return NULL;
		}
	} else if (*host == '\0') {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' has no host", pattern);
		return NULL;
	} else if (strcmp(host, "*") == 0) {
		g_string_append(out, "[^/]*");
	} else {
		const gchar *name = host;
		gboolean has_port;

		if (g_str_has_prefix(host, "*.")) {
			g_string_append(out, "(?:[^/:@]+\\.)?");
			name = host + 2;
		}
		if (*name == '\0' || strchr(name, '*') != NULL || strchr(name, '@') != NULL) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"'%s': '*' may only be the whole host or its first label", pattern);
			return NULL;
		}
		append_escaped(out, name, -1);
		/* No port in the pattern: any port (as Chrome). An IPv6 host is
		 * bracketed, so its port follows "]:". */
		has_port = name[0] == '[' ? strstr(name, "]:") != NULL : strchr(name, ':') != NULL;
		if (!has_port)
			g_string_append(out, "(?::[0-9]+)?");
	}

	/* 4. The path (with the query): '*' is any text. */
	append_wild(out, slash, -1);
	g_string_append_c(out, '$');
	return g_string_free(g_steal_pointer(&out), FALSE);
}

/* Compiles @source into @list, or warns. */
static void
add_pattern(GsurfUserscriptMeta *meta, GPtrArray *list, const gchar *what,
            const gchar *written, gchar *source, gboolean caseless, gboolean strip)
{
	g_autoptr(GError) error = NULL;
	GsurfUserscriptPattern *p;
	GRegex *regex;

	regex = g_regex_new(source, (caseless ? G_REGEX_CASELESS : 0) | G_REGEX_OPTIMIZE, 0,
		&error);
	if (regex == NULL) {
		warn(meta, "@%s %s: not a valid regular expression (%s); ignored", what, written,
			error->message);
		g_free(source);
		return;
	}
	p = g_new0(GsurfUserscriptPattern, 1);
	p->source = source;
	p->caseless = caseless;
	p->strip_fragment = strip;
	p->regex = regex;
	g_ptr_array_add(list, p);
}

/* An @include/@exclude value: /regex/flags or a glob. */
static void
add_include_like(GsurfUserscriptMeta *meta, GPtrArray *list, const gchar *what,
                 const gchar *value)
{
	gsize len = strlen(value);
	const gchar *close = len > 1 && value[0] == '/' ? strrchr(value, '/') : NULL;

	if (close != NULL && close > value) {
		const gchar *flags = close + 1;
		gboolean caseless = FALSE;

		for (; *flags != '\0'; flags++) {
			if (*flags == 'i')
				caseless = TRUE;
			else if (strchr("gmsuy", *flags) == NULL)
				break;
		}
		if (*flags == '\0' && close - value > 1) {
			add_pattern(meta, list, what, value, g_strndup(value + 1, close - value - 1),
				caseless, FALSE);
			return;
		}
	}
	/* Globs are case-insensitive, as in Greasemonkey. */
	add_pattern(meta, list, what, value, gsurf_userscript_glob_to_regex(value), TRUE, FALSE);
}

/* Compile @match/@include and @exclude-match/@exclude. */
static void
compile_rules(GsurfUserscriptMeta *meta)
{
	guint i;

	for (i = 0; i < meta->match->len; i++) {
		const gchar *value = g_ptr_array_index(meta->match, i);
		g_autoptr(GError) error = NULL;
		gchar *source = gsurf_userscript_match_to_regex(value, &error);

		if (source == NULL)
			warn(meta, "@match %s; ignored", error->message);
		else
			add_pattern(meta, meta->include_patterns, "match", value, source, FALSE, TRUE);
	}
	for (i = 0; i < meta->include->len; i++)
		add_include_like(meta, meta->include_patterns, "include",
			g_ptr_array_index(meta->include, i));
	for (i = 0; i < meta->exclude_match->len; i++) {
		const gchar *value = g_ptr_array_index(meta->exclude_match, i);
		g_autoptr(GError) error = NULL;
		gchar *source = gsurf_userscript_match_to_regex(value, &error);

		if (source == NULL)
			warn(meta, "@exclude-match %s; ignored", error->message);
		else
			add_pattern(meta, meta->exclude_patterns, "exclude-match", value, source, FALSE,
				TRUE);
	}
	for (i = 0; i < meta->exclude->len; i++)
		add_include_like(meta, meta->exclude_patterns, "exclude",
			g_ptr_array_index(meta->exclude, i));
	meta->has_include_rules = meta->match->len + meta->include->len > 0;
}

/* ================================================================== */
/* Parsing                                                             */
/* ================================================================== */

GsurfUserscriptMeta *
gsurf_userscript_meta_parse(const gchar *source, gssize length)
{
	GsurfUserscriptMeta *meta = meta_new();
	const gchar *p, *end, *block_start = NULL, *block_end = NULL;
	gboolean in_block = FALSE, closed = FALSE;

	if (source == NULL)
		return meta;
	end = source + (length < 0 ? (gssize)strlen(source) : length);
	/* A UTF-8 byte order mark (editors on some systems write one) is not
	 * part of the first line: with it, "// ==UserScript==" was not found
	 * and the script ran on every page as one without a block. */
	if (end - source >= 3 && memcmp(source, "\xef\xbb\xbf", 3) == 0)
		source += 3;

	/* 1. Line by line up to the end of the first block. */
	for (p = source; p < end && !closed;) {
		const gchar *nl = memchr(p, '\n', (gsize)(end - p));
		const gchar *line_end = nl != NULL ? nl : end;
		g_autofree gchar *line = NULL;

		if (line_end - p > GSURF_USERSCRIPT_MAX_LINE) {
			if (in_block)
				warn(meta, "a metadata line longer than %d bytes; ignored",
					GSURF_USERSCRIPT_MAX_LINE);
		} else {
			line = g_strndup(p, (gsize)(line_end - p));
			g_strstrip(line);
			if (!g_utf8_validate(line, -1, NULL)) {
				if (in_block)
					warn(meta, "a metadata line that is not UTF-8; ignored");
			} else if (!in_block) {
				in_block = is_marker(line, "==UserScript==");
				block_start = p;
			} else if (is_marker(line, "==/UserScript==")) {
				closed = TRUE;
				block_end = line_end;
			} else {
				parse_line(meta, line);
			}
		}
		p = nl != NULL ? nl + 1 : end;
	}

	/* 2. A block that never ends is no block: start over empty. */
	if (in_block && !closed) {
		gsurf_userscript_meta_free(meta);
		meta = meta_new();
		warn(meta, "'// ==UserScript==' without '// ==/UserScript=='; no metadata used");
		return meta;
	}
	meta->has_block = closed;
	if (closed)
		meta->block_text = g_strndup(block_start, (gsize)(block_end - block_start));

	/* 3. The URL rules, compiled. */
	compile_rules(meta);
	return meta;
}

/* ================================================================== */
/* Queries                                                             */
/* ================================================================== */

gchar *
gsurf_userscript_id_for(const gchar *namespace_, const gchar *name)
{
	g_autoptr(GString) slug = g_string_new(NULL);
	g_autofree gchar *key = NULL;
	g_autofree gchar *digest = NULL;
	const gchar *p;

	g_return_val_if_fail(name != NULL, NULL);

	/* 1. The name, readable and safe for a file name. */
	for (p = name; *p != '\0' && slug->len < ID_NAME_MAX; p++) {
		if (g_ascii_isalnum(*p) || *p == '-' || *p == '_')
			g_string_append_c(slug, *p);
		else if (slug->len > 0 && slug->str[slug->len - 1] != '_')
			g_string_append_c(slug, '_');
	}
	while (slug->len > 0 && slug->str[slug->len - 1] == '_')
		g_string_truncate(slug, slug->len - 1);
	if (slug->len == 0)
		g_string_append(slug, "script");

	/* 2. The identity (namespace + name), hashed. */
	key = g_strdup_printf("%s\x1f%s", namespace_ != NULL ? namespace_ : "", name);
	digest = g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
	return g_strdup_printf("%s-%.12s", slug->str, digest);
}

gboolean
gsurf_userscript_meta_is_granted(const GsurfUserscriptMeta *meta)
{
	guint i;

	g_return_val_if_fail(meta != NULL, FALSE);

	for (i = 0; i < meta->grant->len; i++)
		if (g_strcmp0(g_ptr_array_index(meta->grant, i), "none") != 0)
			return TRUE;
	return FALSE;
}

gboolean
gsurf_userscript_meta_has_grant(const GsurfUserscriptMeta *meta, const gchar *api)
{
	const gchar *want;
	guint i;

	g_return_val_if_fail(meta != NULL, FALSE);
	g_return_val_if_fail(api != NULL, FALSE);

	want = grant_base(api);
	for (i = 0; i < meta->grant->len; i++) {
		const gchar *grant = g_ptr_array_index(meta->grant, i);

		if (strcmp(grant, api) == 0)
			return TRUE;
		/* GM_x and GM.x name the same capability. */
		if (want != api && grant_base(grant) != grant && strcmp(grant_base(grant), want) == 0)
			return TRUE;
	}
	return FALSE;
}

/* Whether any pattern of @list matches @url (@bare: without fragment). */
static gboolean
any_matches(GPtrArray *list, const gchar *url, const gchar *bare)
{
	guint i;

	for (i = 0; i < list->len; i++) {
		GsurfUserscriptPattern *p = g_ptr_array_index(list, i);

		if (g_regex_match(p->regex, p->strip_fragment ? bare : url, 0, NULL))
			return TRUE;
	}
	return FALSE;
}

gboolean
gsurf_userscript_meta_matches(const GsurfUserscriptMeta *meta, const gchar *url)
{
	g_autofree gchar *bare = NULL;
	const gchar *hash;

	g_return_val_if_fail(meta != NULL, FALSE);

	if (url == NULL || !g_utf8_validate(url, -1, NULL))
		return FALSE;
	/* A match pattern sees the URL without its fragment, the scheme and
	 * host in lower case (as a browser's location.href has them). */
	hash = strchr(url, '#');
	bare = hash != NULL ? g_strndup(url, hash - url) : g_strdup(url);
	{
		gchar *sep = strstr(bare, "://");
		gchar *p;

		for (p = bare; sep != NULL && *p != '\0'; p++) {
			if (p >= sep + 3 && (*p == '/' || *p == '?'))
				break;
			*p = g_ascii_tolower(*p);
		}
	}
	if (meta->has_include_rules && !any_matches(meta->include_patterns, url, bare))
		return FALSE;
	return !any_matches(meta->exclude_patterns, url, bare);
}

/* One @match as WebKit URL patterns (appended to @out), or FALSE when
 * WebKit cannot express it exactly. */
static gboolean
match_to_webkit(const gchar *pattern, GPtrArray *out)
{
	const gchar *sep = strstr(pattern, "://");
	const gchar *rest, *slash, *star;
	g_autofree gchar *host = NULL;

	if (sep == NULL)
		return FALSE;
	rest = sep + 3;
	slash = strchr(rest, '/');
	if (slash == NULL)
		return FALSE;
	host = g_strndup(rest, slash - rest);
	/* WebKit compares the host without the port and the path without the
	 * query: a port or a '?' would never match there. */
	if (strchr(host, ':') != NULL || strchr(slash, '?') != NULL)
		return FALSE;
	/* A '*' of the path may match across the '?': "/search*q=*" is
	 * "/search?q=x", whose path alone ("/search") WebKit would refuse. Only
	 * a '*' that ends the pattern asks nothing of what follows it. */
	star = strchr(slash, '*');
	if (star != NULL && star[strspn(star, "*")] != '\0')
		return FALSE;
	/* Scheme '*': spelled out (older WebKit compares the scheme as is). */
	if (sep - pattern == 1 && pattern[0] == '*') {
		g_ptr_array_add(out, g_strdup_printf("http://%s", rest));
		g_ptr_array_add(out, g_strdup_printf("https://%s", rest));
	} else {
		g_ptr_array_add(out, g_strdup(pattern));
	}
	return TRUE;
}

gchar **
gsurf_userscript_meta_webkit_allow(const GsurfUserscriptMeta *meta)
{
	g_autoptr(GPtrArray) out = NULL;
	guint i;

	g_return_val_if_fail(meta != NULL, NULL);

	/* Only @match rules, all valid: anything else needs every page. */
	if (meta->include->len > 0 || meta->match->len == 0 ||
	    meta->include_patterns->len != meta->match->len)
		return NULL;
	out = g_ptr_array_new_with_free_func(g_free);
	for (i = 0; i < meta->match->len; i++) {
		const gchar *pattern = g_ptr_array_index(meta->match, i);

		if (strcmp(pattern, "<all_urls>") == 0 || !match_to_webkit(pattern, out))
			return NULL;
	}
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&out), FALSE);
}

static void
add_patterns_json(JsonBuilder *b, GPtrArray *list)
{
	guint i;

	json_builder_begin_array(b);
	for (i = 0; i < list->len; i++) {
		GsurfUserscriptPattern *p = g_ptr_array_index(list, i);

		json_builder_begin_array(b);
		json_builder_add_string_value(b, p->source);
		json_builder_add_string_value(b, p->caseless ? "i" : "");
		json_builder_add_boolean_value(b, p->strip_fragment);
		json_builder_end_array(b);
	}
	json_builder_end_array(b);
}

gchar *
gsurf_userscript_meta_patterns_json(const GsurfUserscriptMeta *meta)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;

	g_return_val_if_fail(meta != NULL, NULL);

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "all");
	json_builder_add_boolean_value(b, !meta->has_include_rules);
	json_builder_set_member_name(b, "i");
	add_patterns_json(b, meta->include_patterns);
	json_builder_set_member_name(b, "e");
	add_patterns_json(b, meta->exclude_patterns);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	return json_to_string(root, FALSE);
}

/* Whether @value (a grant or a connect) is in @list, by @equal. */
static gboolean
list_has(GPtrArray *list, const gchar *value, gboolean grants)
{
	guint i;

	for (i = 0; i < list->len; i++) {
		const gchar *item = g_ptr_array_index(list, i);

		if (grants ? strcmp(grant_base(item), grant_base(value)) == 0
		           : g_ascii_strcasecmp(item, value) == 0)
			return TRUE;
	}
	return FALSE;
}

/* Whether the match pattern @pattern matches nothing that @wider does not:
 * @wider, applied to @pattern taken literally, can only match a '*' of it
 * with a '*' of its own. A "*" scheme is both http and https. */
static gboolean
match_covered(const gchar *pattern, const gchar *wider)
{
	g_autofree gchar *source = NULL;
	g_autofree gchar *http = NULL;
	g_autofree gchar *https = NULL;

	if (strcmp(pattern, wider) == 0)
		return TRUE;
	source = gsurf_userscript_match_to_regex(wider, NULL);
	if (source == NULL)
		return FALSE;
	if (!g_str_has_prefix(pattern, "*://"))
		return g_regex_match_simple(source, pattern, G_REGEX_CASELESS, 0);
	http = g_strconcat("http", pattern + 1, NULL);
	https = g_strconcat("https", pattern + 1, NULL);
	return g_regex_match_simple(source, http, G_REGEX_CASELESS, 0) &&
	       g_regex_match_simple(source, https, G_REGEX_CASELESS, 0);
}

/* Whether the rule @value (@glob: an @include or @exclude, else a match
 * pattern) is covered by @in_matches and @in_globs. A glob or a regex
 * only counts as covered by itself or by "*"; an invalid match pattern
 * matches nothing. */
static gboolean
rule_covered(const gchar *value, gboolean glob, GPtrArray *in_matches, GPtrArray *in_globs)
{
	g_autofree gchar *valid = NULL;
	guint i;

	if (g_ptr_array_find_with_equal_func(in_globs, "*", g_str_equal, NULL))
		return TRUE;
	if (glob)
		return g_ptr_array_find_with_equal_func(in_globs, value, g_str_equal, NULL);
	valid = gsurf_userscript_match_to_regex(value, NULL);
	if (valid == NULL)
		return TRUE;
	for (i = 0; i < in_matches->len; i++)
		if (match_covered(value, g_ptr_array_index(in_matches, i)))
			return TRUE;
	return FALSE;
}

/* Whether @domain is one nobody owns alone: a top-level domain, or a
 * registry's usual second level such as "co.uk" (there is no public
 * suffix list here). */
static gboolean
domain_is_shared(const gchar *domain)
{
	static const gchar *const second[] = {
		"ac", "co", "com", "edu", "gob", "gov", "ne", "net", "or", "org", NULL
	};
	const gchar *dot = strchr(domain, '.');
	g_autofree gchar *label = NULL;

	if (*domain == '\0' || strchr(domain, ':') != NULL)   /* (an IPv6 address) */
		return FALSE;
	if (dot == NULL)
		return g_ascii_strcasecmp(domain, "localhost") != 0 &&
			g_ascii_strcasecmp(domain, "self") != 0;
	label = g_ascii_strdown(domain, dot - domain);
	return g_strv_contains(second, label) && strlen(dot + 1) == 2;
}

gboolean
gsurf_userscript_connect_is_broad(const gchar *connect)
{
	g_return_val_if_fail(connect != NULL, FALSE);

	return strcmp(connect, "*") == 0 || domain_is_shared(connect);
}

/* How far a site rule reaches: 0 every site, or every one of a top-level
 * domain; 1 not known (a regex, or a '*' in the middle of the host); 2
 * the sites it names. */
static guint
rule_reach(const gchar *rule, gboolean glob)
{
	/* hosts no script would name */
	static const gchar *const probes[] = {
		"https://gsurf-probe.invalid/", "http://q7-gsurf-probe.example/a/b?c=d",
		"https://www.gsurf-probe.com/", NULL
	};
	const gchar *sep = strstr(rule, "://");
	g_autoptr(GsurfUserscriptMeta) alone = NULL;
	g_autofree gchar *block = NULL;
	g_autofree gchar *host = NULL;
	guint i;

	/* 1. A rule that matches such a host. */
	block = g_strdup_printf("// ==UserScript==\n// @name x\n// @%s %s\n// ==/UserScript==\n",
		glob ? "include" : "match", rule);
	alone = gsurf_userscript_meta_parse(block, -1);
	for (i = 0; probes[i] != NULL; i++)
		if (gsurf_userscript_meta_matches(alone, probes[i]))
			return 0;
	/* 2. A regex, or a glob whose host cannot be told. */
	if (glob && (rule[0] == '/' || sep == NULL))
		return 1;
	if (sep == NULL)
		return 2;
	/* 3. By the host: "*", "*.com", "*.co.uk"; the path does not matter. */
	host = g_strndup(sep + 3, strcspn(sep + 3, "/"));
	if (strcmp(host, "*") == 0)
		return 0;
	if (g_str_has_prefix(host, "*.")) {
		gchar *port = strrchr(host, ':');

		if (port != NULL)
			*port = '\0';
		if (strchr(host + 2, '*') == NULL)
			return domain_is_shared(host + 2) ? 0 : 2;
	}
	return strchr(host, '*') != NULL ? 1 : 2;
}

gboolean
gsurf_userscript_rule_is_broad(const gchar *rule, gboolean glob)
{
	g_return_val_if_fail(rule != NULL, FALSE);

	return rule_reach(rule, glob) == 0;
}

static void
news_free(gpointer data)
{
	GsurfUserscriptNews *n = data;

	g_free(n->value);
	g_free(n);
}

static void
add_news(GPtrArray *news, GsurfUserscriptNewsKind kind, const gchar *value, guint rank)
{
	GsurfUserscriptNews *n = g_new0(GsurfUserscriptNews, 1);

	n->kind = kind;
	n->value = g_strdup(value);
	n->broad = rank == 0;
	n->rank = rank;
	g_ptr_array_add(news, n);
}

/* The rules of @list that @in_matches and @in_globs do not cover. */
static void
add_rule_news(GPtrArray *news, GsurfUserscriptNewsKind kind, GPtrArray *list, gboolean glob,
              GPtrArray *in_matches, GPtrArray *in_globs)
{
	guint i;

	for (i = 0; i < list->len; i++) {
		const gchar *rule = g_ptr_array_index(list, i);

		if (!rule_covered(rule, glob, in_matches, in_globs))
			add_news(news, kind, rule, rule_reach(rule, glob));
	}
}

static gint
compare_news(gconstpointer a, gconstpointer b)
{
	const GsurfUserscriptNews *x = a;
	const GsurfUserscriptNews *y = b;

	return (x->rank > y->rank) - (x->rank < y->rank);
}

GPtrArray *
gsurf_userscript_meta_news(const GsurfUserscriptMeta *old_meta,
                           const GsurfUserscriptMeta *new_meta)
{
	GPtrArray *news = g_ptr_array_new_with_free_func(news_free);
	guint i;

	g_return_val_if_fail(old_meta != NULL, news);
	g_return_val_if_fail(new_meta != NULL, news);

	/* 1. Grants. The ones gsurf knows are few, so they go before what can
	 *    be listed by the hundred; the others grant nothing. */
	for (i = 0; i < new_meta->grant->len; i++) {
		const gchar *grant = g_ptr_array_index(new_meta->grant, i);
		const gchar *base = grant_base(grant);
		gboolean known = base != grant ? g_strv_contains(gm_apis, base)
		                               : g_strv_contains(plain_grants, grant);

		if (strcmp(grant, "none") != 0 && !list_has(old_meta->grant, grant, TRUE))
			add_news(news, GSURF_USERSCRIPT_NEWS_GRANT, grant, known ? 1 : 3);
	}
	/* 2. The pages it runs in: every page now, or a rule the old ones do
	 *    not cover; or an exclusion that is gone. */
	if (old_meta->has_include_rules && !new_meta->has_include_rules)
		add_news(news, GSURF_USERSCRIPT_NEWS_SITE, "every page (no @match or @include)", 0);
	else if (old_meta->has_include_rules) {
		add_rule_news(news, GSURF_USERSCRIPT_NEWS_SITE, new_meta->match, FALSE,
			old_meta->match, old_meta->include);
		add_rule_news(news, GSURF_USERSCRIPT_NEWS_SITE, new_meta->include, TRUE,
			old_meta->match, old_meta->include);
	}
	add_rule_news(news, GSURF_USERSCRIPT_NEWS_EXCLUSION_GONE, old_meta->exclude_match, FALSE,
		new_meta->exclude_match, new_meta->exclude);
	add_rule_news(news, GSURF_USERSCRIPT_NEWS_EXCLUSION_GONE, old_meta->exclude, TRUE,
		new_meta->exclude_match, new_meta->exclude);
	/* 3. Hosts it may send requests to. */
	for (i = 0; i < new_meta->connect->len; i++) {
		const gchar *connect = g_ptr_array_index(new_meta->connect, i);

		if (!list_has(old_meta->connect, connect, FALSE))
			add_news(news, GSURF_USERSCRIPT_NEWS_CONNECT, connect,
				gsurf_userscript_connect_is_broad(connect) ? 0 : 2);
	}
	/* 4. The farthest reaching first (a stable sort). */
	g_ptr_array_sort_values(news, compare_news);
	return news;
}

gboolean
gsurf_userscript_meta_widens(const GsurfUserscriptMeta *old_meta,
                             const GsurfUserscriptMeta *new_meta)
{
	g_autoptr(GPtrArray) news = NULL;

	g_return_val_if_fail(old_meta != NULL, TRUE);
	g_return_val_if_fail(new_meta != NULL, TRUE);

	news = gsurf_userscript_meta_news(old_meta, new_meta);
	return news->len > 0;
}

/* ================================================================== */
/* Subresource integrity                                               */
/* ================================================================== */

/* @text as bytes: hex of exactly @want bytes, else base64 (standard or
 * URL-safe, padding optional). NULL when it is neither. */
static guint8 *
decode_digest(const gchar *text, gsize want, gsize *out_len)
{
	gsize len = strlen(text), i;
	g_autoptr(GString) b64 = NULL;
	guint8 *bytes;

	/* 1. Hex. */
	if (len == want * 2) {
		gboolean hex = TRUE;

		for (i = 0; i < len && hex; i++)
			hex = g_ascii_isxdigit(text[i]);
		if (hex) {
			bytes = g_malloc(want);
			for (i = 0; i < want; i++)
				bytes[i] = (guint8)(g_ascii_xdigit_value(text[2 * i]) * 16 +
					g_ascii_xdigit_value(text[2 * i + 1]));
			*out_len = want;
			return bytes;
		}
	}

	/* 2. Base64: URL-safe letters mapped back, padding restored. */
	b64 = g_string_new(NULL);
	for (i = 0; i < len; i++) {
		gchar c = text[i];

		if (c == '-')
			c = '+';
		else if (c == '_')
			c = '/';
		else if (c == '=')
			continue;
		else if (!g_ascii_isalnum(c) && c != '+' && c != '/')
			return NULL;
		g_string_append_c(b64, c);
	}
	while (b64->len % 4 != 0)
		g_string_append_c(b64, '=');
	bytes = g_base64_decode(b64->str, out_len);
	if (*out_len != want) {
		g_free(bytes);
		return NULL;
	}
	return bytes;
}

gboolean
gsurf_userscript_sri_verify(const gchar *url, GBytes *data, GError **error)
{
	g_auto(GStrv) items = NULL;
	const gchar *fragment;
	gboolean checked = FALSE;
	guint i;

	g_return_val_if_fail(url != NULL, FALSE);
	g_return_val_if_fail(data != NULL, FALSE);

	fragment = strchr(url, '#');
	if (fragment == NULL)
		return TRUE;
	items = g_strsplit_set(fragment + 1, ",;", -1);
	for (i = 0; items[i] != NULL; i++) {
		gchar *item = g_strstrip(items[i]);
		const gchar *value = NULL;
		GChecksumType type;
		gsize want, have = 0, got_len = 0;
		g_autofree guint8 *want_bytes = NULL;
		guint8 got[64];
		g_autoptr(GChecksum) sum = NULL;
		g_autofree gchar *algo = NULL;
		const gchar *cut = strpbrk(item, "=-");

		/* 1. "algo=value" or "algo-value"; other fragments are not ours. */
		if (cut == NULL)
			continue;
		algo = g_ascii_strdown(item, cut - item);
		value = cut + 1;
		if (strcmp(algo, "sha256") == 0) {
			type = G_CHECKSUM_SHA256;
			want = 32;
		} else if (strcmp(algo, "sha384") == 0) {
			type = G_CHECKSUM_SHA384;
			want = 48;
		} else if (strcmp(algo, "sha512") == 0) {
			type = G_CHECKSUM_SHA512;
			want = 64;
		} else if (strcmp(algo, "md5") == 0 || strcmp(algo, "sha1") == 0) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
				"%s: %s integrity hashes are too weak; use sha256, sha384 or sha512",
				url, algo);
			return FALSE;
		} else {
			continue;
		}
		checked = TRUE;

		/* 2. The expected digest. */
		want_bytes = decode_digest(value, want, &have);
		if (want_bytes == NULL) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
				"%s: '%s' is not a %s digest (hex or base64)", url, value, algo);
			return FALSE;
		}

		/* 3. The data's digest; one match is enough. */
		sum = g_checksum_new(type);
		g_checksum_update(sum, g_bytes_get_data(data, NULL), g_bytes_get_size(data));
		got_len = sizeof got;
		g_checksum_get_digest(sum, got, &got_len);
		if (got_len == have && memcmp(got, want_bytes, have) == 0)
			return TRUE;
	}
	if (!checked)
		return TRUE;
	g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		"%s: the download does not match its integrity hash", url);
	return FALSE;
}

gboolean
gsurf_userscript_sri_has_hash(const gchar *url)
{
	g_auto(GStrv) items = NULL;
	const gchar *fragment;
	guint i;

	if (url == NULL || (fragment = strchr(url, '#')) == NULL)
		return FALSE;
	items = g_strsplit_set(fragment + 1, ",;", -1);
	for (i = 0; items[i] != NULL; i++) {
		gchar *item = g_strstrip(items[i]);
		const gchar *cut = strpbrk(item, "=-");
		g_autofree gchar *algo = NULL;
		g_autofree guint8 *digest = NULL;
		gsize want = 0;
		gsize have = 0;

		/* the same reading as gsurf_userscript_sri_verify() */
		if (cut == NULL)
			continue;
		algo = g_ascii_strdown(item, cut - item);
		if (strcmp(algo, "sha256") == 0)
			want = 32;
		else if (strcmp(algo, "sha384") == 0)
			want = 48;
		else if (strcmp(algo, "sha512") == 0)
			want = 64;
		else
			continue;
		digest = decode_digest(cut + 1, want, &have);
		if (digest != NULL)
			return TRUE;
	}
	return FALSE;
}

/* ================================================================== */
/* @connect                                                            */
/* ================================================================== */

/* The host of @uri, lower case, without brackets or a trailing dot. */
static gchar *
host_of(const gchar *uri, gchar **scheme)
{
	g_autoptr(GUri) parsed = NULL;
	const gchar *host;
	gchar *lower;
	gsize len;

	if (uri == NULL)
		return NULL;
	parsed = g_uri_parse(uri, G_URI_FLAGS_ENCODED | G_URI_FLAGS_SCHEME_NORMALIZE, NULL);
	if (parsed == NULL)
		return NULL;
	if (scheme != NULL)
		*scheme = g_ascii_strdown(g_uri_get_scheme(parsed), -1);
	host = g_uri_get_host(parsed);
	if (host == NULL || *host == '\0')
		return NULL;
	lower = g_ascii_strdown(host, -1);
	len = strlen(lower);
	if (len > 0 && lower[len - 1] == '.')
		lower[len - 1] = '\0';
	return lower;
}

/* A @connect value as a bare host (a URL's host, "*." dropped). */
static gchar *
connect_host(const gchar *value)
{
	g_autofree gchar *trimmed = g_strstrip(g_ascii_strdown(value, -1));
	gsize len;

	if (strstr(trimmed, "://") != NULL)
		return host_of(trimmed, NULL);
	if (g_str_has_prefix(trimmed, "*."))
		memmove(trimmed, trimmed + 2, strlen(trimmed + 2) + 1);
	len = strlen(trimmed);
	if (len > 0 && trimmed[len - 1] == '.')
		trimmed[len - 1] = '\0';
	return g_steal_pointer(&trimmed);
}

gboolean
gsurf_userscript_connect_allowed(const gchar *const *connect, const gchar *page_uri,
                                 const gchar *target_uri, GError **error)
{
	g_autofree gchar *scheme = NULL;
	g_autofree gchar *target = NULL;
	g_autofree gchar *page = NULL;
	guint i;

	g_return_val_if_fail(target_uri != NULL, FALSE);

	/* 1. Only http(s) URLs with a host. */
	target = host_of(target_uri, &scheme);
	if (target == NULL || (g_strcmp0(scheme, "http") != 0 && g_strcmp0(scheme, "https") != 0)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"'%s' is not an http(s) URL", target_uri);
		return FALSE;
	}

	/* 2. The page's own host. */
	page = host_of(page_uri, NULL);
	if (page != NULL && strcmp(page, target) == 0)
		return TRUE;

	/* 3. The @connect values. */
	for (i = 0; connect != NULL && connect[i] != NULL; i++) {
		g_autofree gchar *host = NULL;
		gsize hlen, tlen;

		if (strcmp(connect[i], "*") == 0)
			return TRUE;
		if (g_ascii_strcasecmp(connect[i], "self") == 0) {
			if (page != NULL && strcmp(page, target) == 0)
				return TRUE;
			continue;
		}
		host = connect_host(connect[i]);
		if (host == NULL || *host == '\0')
			continue;
		if (strcmp(host, target) == 0)
			return TRUE;
		/* A subdomain of a domain (an IP address is never one). */
		hlen = strlen(host);
		tlen = strlen(target);
		if (!g_hostname_is_ip_address(host) && !g_hostname_is_ip_address(target) &&
		    tlen > hlen + 1 &&
		    target[tlen - hlen - 1] == '.' && strcmp(target + tlen - hlen, host) == 0)
			return TRUE;
	}
	g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
		"%s is not allowed by the script's @connect", target);
	return FALSE;
}

/* ================================================================== */
/* Versions                                                            */
/* ================================================================== */

gint
gsurf_userscript_version_compare(const gchar *a, const gchar *b)
{
	g_auto(GStrv) pa = NULL;
	g_auto(GStrv) pb = NULL;
	guint i, na, nb;

	if (a == NULL || b == NULL)
		return (a != NULL) - (b != NULL);
	pa = g_strsplit(a, ".", -1);
	pb = g_strsplit(b, ".", -1);
	na = g_strv_length(pa);
	nb = g_strv_length(pb);
	for (i = 0; i < MAX(na, nb); i++) {
		const gchar *x = i < na ? pa[i] : "0";
		const gchar *y = i < nb ? pb[i] : "0";
		gchar *xe, *ye;
		guint64 xn = g_ascii_strtoull(x, &xe, 10);
		guint64 yn = g_ascii_strtoull(y, &ye, 10);
		gint c;

		if (xn != yn)
			return xn < yn ? -1 : 1;
		c = strcmp(xe, ye);
		if (c != 0)
			return c < 0 ? -1 : 1;
	}
	return 0;
}

/* Whether @host is this machine: what is fetched from it crosses no
 * network. */
static gboolean
host_is_loopback(const gchar *host)
{
	g_autoptr(GInetAddress) address = NULL;

	if (host == NULL)
		return FALSE;
	if (g_ascii_strcasecmp(host, "localhost") == 0)
		return TRUE;
	address = g_inet_address_new_from_string(host);
	return address != NULL && g_inet_address_get_is_loopback(address);
}

/* @url as an update may be fetched from it, or NULL when it is no http(s)
 * URL. An update is code installed without a question, so it never comes
 * over plain http, where anyone on the way could replace it: an http URL
 * is asked for over https (this machine's own excepted). */
static gchar *
update_url(const gchar *url)
{
	g_autoptr(GUri) parsed = url != NULL ? g_uri_parse(url, G_URI_FLAGS_ENCODED, NULL) : NULL;

	if (parsed == NULL)
		return NULL;
	if (strcmp(g_uri_get_scheme(parsed), "https") == 0)
		return g_strdup(url);
	if (strcmp(g_uri_get_scheme(parsed), "http") != 0)
		return NULL;
	if (host_is_loopback(g_uri_get_host(parsed)))
		return g_strdup(url);
	return g_strconcat("https", url + strlen("http"), NULL);
}

gchar *
gsurf_userscript_update_source(const GsurfUserscriptMeta *meta, const gchar *path)
{
	g_autofree gchar *url = NULL;

	/* 1. @downloadURL, an http(s) one only. */
	url = update_url(meta != NULL ? meta->download_url : NULL);
	if (url != NULL)
		return g_steal_pointer(&url);
	/* 2. @updateURL, the *.meta.js form swapped for its *.user.js. */
	url = update_url(meta != NULL ? meta->update_url : NULL);
	if (url != NULL && g_str_has_suffix(url, ".meta.js"))
		return g_strdup_printf("%.*s.user.js", (int)(strlen(url) - strlen(".meta.js")), url);
	if (url != NULL)
		return g_steal_pointer(&url);
	/* 3. The file itself. */
	return g_filename_to_uri(path, NULL, NULL);
}
