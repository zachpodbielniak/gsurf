/*
 * gsurf-userscripts-meta.h - User script metadata, URL rules, SRI, @connect
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The pure part of the userscripts module (GLib only: no WebKit, no
 * libgsurf), so tests/test-userscripts.c compiles it in and checks it
 * headless:
 *   - the Greasemonkey metadata block (`// ==UserScript==` ...
 *     `// ==/UserScript==`) parsed into a #GsurfUserscriptMeta, every
 *     line and list bounded, unknown keys kept as warnings;
 *   - the URL rules: Chrome match patterns (@match, @exclude-match) and
 *     Greasemonkey globs and /regex/ (@include, @exclude), compiled to
 *     one regular expression each that both C (GRegex: the `userscripts`
 *     list, tests) and the page (a JS RegExp in the script's wrapper)
 *     evaluate, so the two cannot disagree on a converted pattern;
 *   - subresource integrity of @require/@resource downloads
 *     (`#sha256=`/`#sha384=`/`#sha512=` fragments, base64 or hex);
 *   - the @connect policy of GM_xmlhttpRequest.
 * See docs/userscripts.org.
 */

#ifndef GSURF_USERSCRIPTS_META_H
#define GSURF_USERSCRIPTS_META_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_USERSCRIPT_MAX_LINE:
 *
 * The longest metadata line read (8 KiB); a longer one is skipped with a
 * warning.
 *
 * Since: 0.11.0
 */
#define GSURF_USERSCRIPT_MAX_LINE (8 * 1024)

/**
 * GSURF_USERSCRIPT_MAX_ENTRIES:
 *
 * The most values one list key (@match, @grant, @require, ...) keeps
 * (256); the rest are dropped with a warning.
 *
 * Since: 0.11.0
 */
#define GSURF_USERSCRIPT_MAX_ENTRIES 256

/**
 * GsurfUserscriptRunAt:
 * @GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START: before the page's own scripts
 * @GSURF_USERSCRIPT_RUN_AT_DOCUMENT_END: once the document is parsed
 *   (Greasemonkey's default, and gsurf's)
 * @GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE: a task after document end
 * @GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU: never on its own; listed by the
 *   `userscript-menu` command for the pages it matches
 *
 * When a script runs (`@run-at`).
 *
 * Since: 0.11.0
 */
typedef enum {
	GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START,
	GSURF_USERSCRIPT_RUN_AT_DOCUMENT_END,
	GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE,
	GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU
} GsurfUserscriptRunAt;

/**
 * GsurfUserscriptInjectInto:
 * @GSURF_USERSCRIPT_INJECT_AUTO: the page's world for `@grant none`, an
 *   isolated world otherwise
 * @GSURF_USERSCRIPT_INJECT_PAGE: the page's world, always (no GM API)
 * @GSURF_USERSCRIPT_INJECT_CONTENT: an isolated world, always
 *
 * Where a script runs (`@inject-into`, Violentmonkey's key).
 *
 * Since: 0.11.0
 */
typedef enum {
	GSURF_USERSCRIPT_INJECT_AUTO,
	GSURF_USERSCRIPT_INJECT_PAGE,
	GSURF_USERSCRIPT_INJECT_CONTENT
} GsurfUserscriptInjectInto;

/**
 * GsurfUserscriptResource:
 * @name: the resource's name (`@resource NAME URL`)
 * @url: its URL, as written (an SRI fragment included)
 *
 * One `@resource`.
 *
 * Since: 0.11.0
 */
typedef struct {
	gchar *name;
	gchar *url;
} GsurfUserscriptResource;

/**
 * GsurfUserscriptPattern:
 * @source: the regular expression (the same text for GRegex and a JS
 *   RegExp)
 * @caseless: match without regard to case
 * @strip_fragment: match against the URL without its `#fragment` (a
 *   Chrome match pattern does; a glob or regex sees the whole URL)
 * @regex: (nullable): @source compiled
 *
 * One URL rule, compiled.
 *
 * Since: 0.11.0
 */
typedef struct {
	gchar    *source;
	gboolean  caseless;
	gboolean  strip_fragment;
	GRegex   *regex;
} GsurfUserscriptPattern;

/**
 * GsurfUserscriptMeta:
 * @has_block: a complete `// ==UserScript==` block was found
 * @name: (nullable): `@name`
 * @namespace_: (nullable): `@namespace`
 * @version: (nullable): `@version`
 * @description: (nullable): `@description`
 * @author: (nullable): `@author`
 * @homepage: (nullable): `@homepage` / `@homepageURL` / `@website`
 * @icon: (nullable): `@icon` / `@iconURL` (kept, never fetched)
 * @update_url: (nullable): `@updateURL`
 * @download_url: (nullable): `@downloadURL`
 * @match: (element-type utf8): `@match` patterns
 * @exclude_match: (element-type utf8): `@exclude-match` patterns
 * @include: (element-type utf8): `@include` globs and /regex/
 * @exclude: (element-type utf8): `@exclude` globs and /regex/
 * @grant: (element-type utf8): `@grant` values
 * @connect: (element-type utf8): `@connect` hosts
 * @require: (element-type utf8): `@require` URLs
 * @resource: (element-type GsurfUserscriptResource): `@resource` entries
 * @run_at: `@run-at`
 * @noframes: `@noframes`: the top frame only
 * @inject_into: `@inject-into`
 * @warnings: (element-type utf8): what the parser skipped or did not know
 * @include_patterns: (element-type GsurfUserscriptPattern): @match and
 *   @include, compiled (the invalid ones left out)
 * @exclude_patterns: (element-type GsurfUserscriptPattern): @exclude-match
 *   and @exclude, compiled
 * @has_include_rules: at least one @match or @include line was present,
 *   valid or not (without any, the script runs on every page)
 * @block_text: (nullable): the metadata block as written, its marker
 *   lines included (GM_info.scriptMetaStr)
 *
 * A parsed metadata block. Free with gsurf_userscript_meta_free().
 *
 * Since: 0.11.0
 */
typedef struct {
	gboolean                  has_block;
	gchar                    *name;
	gchar                    *namespace_;
	gchar                    *version;
	gchar                    *description;
	gchar                    *author;
	gchar                    *homepage;
	gchar                    *icon;
	gchar                    *update_url;
	gchar                    *download_url;
	GPtrArray                *match;
	GPtrArray                *exclude_match;
	GPtrArray                *include;
	GPtrArray                *exclude;
	GPtrArray                *grant;
	GPtrArray                *connect;
	GPtrArray                *require;
	GPtrArray                *resource;
	GsurfUserscriptRunAt      run_at;
	gboolean                  noframes;
	GsurfUserscriptInjectInto inject_into;
	GPtrArray                *warnings;
	GPtrArray                *include_patterns;
	GPtrArray                *exclude_patterns;
	gboolean                  has_include_rules;
	gchar                    *block_text;
} GsurfUserscriptMeta;

/**
 * gsurf_userscript_meta_parse:
 * @source: (nullable): the script's text
 * @length: its length in bytes, or -1 when NUL-terminated
 *
 * Reads the first metadata block of @source. Never fails: text without a
 * block (or a block without its end line) gives a #GsurfUserscriptMeta
 * whose @has_block is %FALSE (such a script runs on every page as before
 * 0.11.0). Values are trimmed and must be valid UTF-8; over-long lines,
 * lists over %GSURF_USERSCRIPT_MAX_ENTRIES, invalid patterns and unknown
 * values are skipped into @warnings. `@name:xx` (localized) keys are
 * ignored. The first of a single-valued key wins.
 *
 * Returns: (transfer full): the metadata
 *
 * Since: 0.11.0
 */
GsurfUserscriptMeta *gsurf_userscript_meta_parse(const gchar *source, gssize length);

/**
 * gsurf_userscript_meta_free:
 * @meta: (nullable) (transfer full): metadata
 *
 * Frees @meta.
 *
 * Since: 0.11.0
 */
void gsurf_userscript_meta_free(GsurfUserscriptMeta *meta);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfUserscriptMeta, gsurf_userscript_meta_free)

/**
 * gsurf_userscript_id_for:
 * @namespace_: (nullable): the script's namespace
 * @name: the script's name
 *
 * The script's identity on disk: its name made safe for a file name
 * (ASCII letters, digits, '-' and '_', at most 40), a '-', and the first
 * 12 hex digits of the SHA-256 of namespace + U+001F + name. Two scripts
 * with the same name in different namespaces get different ids.
 *
 * Returns: (transfer full): the id, e.g. "Hide_ads-3fa2b1c4d5e6"
 *
 * Since: 0.11.0
 */
gchar *gsurf_userscript_id_for(const gchar *namespace_, const gchar *name);

/**
 * gsurf_userscript_meta_is_granted:
 * @meta: metadata
 *
 * Returns: whether the script asks for any API (a @grant other than
 *   `none`), so it runs in an isolated world with the GM API
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_meta_is_granted(const GsurfUserscriptMeta *meta);

/**
 * gsurf_userscript_meta_has_grant:
 * @meta: metadata
 * @api: an API name, either spelling ("GM_setValue" or "GM.setValue")
 *
 * Returns: whether @meta grants @api (`@grant GM_setValue` and
 *   `@grant GM.setValue` grant both spellings)
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_meta_has_grant(const GsurfUserscriptMeta *meta, const gchar *api);

/**
 * gsurf_userscript_meta_matches:
 * @meta: metadata
 * @url: (nullable): a page URL
 *
 * The Greasemonkey/Tampermonkey rule: @url matches when any @match or
 * @include matches it (or there are none at all) and no @exclude-match
 * or @exclude does.
 *
 * Returns: whether the script runs on @url
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_meta_matches(const GsurfUserscriptMeta *meta, const gchar *url);

/**
 * gsurf_userscript_match_to_regex:
 * @pattern: a Chrome match pattern ("https://www.example.org/path", "<all_urls>")
 * @error: return location for a #GError
 *
 * Converts a match pattern: scheme `*` is http or https; host `*` any
 * host, `*.example.org` the domain and its subdomains; a host without a
 * port matches any port; `*` in the path any text (the query included).
 *
 * Returns: (transfer full) (nullable): the anchored regular expression,
 *   or %NULL with @error set when @pattern is not a match pattern
 *
 * Since: 0.11.0
 */
gchar *gsurf_userscript_match_to_regex(const gchar *pattern, GError **error);

/**
 * gsurf_userscript_glob_to_regex:
 * @glob: an @include/@exclude glob ("http*://example.org/page*")
 *
 * Converts a glob: `*` is any text (slashes included), everything else
 * is literal, and the glob must match the whole URL.
 *
 * Returns: (transfer full): the anchored regular expression
 *
 * Since: 0.11.0
 */
gchar *gsurf_userscript_glob_to_regex(const gchar *glob);

/**
 * gsurf_userscript_meta_webkit_allow:
 * @meta: metadata
 *
 * The WebKit URL patterns that pre-filter where WebKit injects the
 * script at all: the @match patterns, when the script has only @match
 * rules (globs and regexes cannot be expressed). The wrapper's own check
 * (gsurf_userscript_meta_patterns_json()) still decides.
 *
 * Returns: (transfer full) (nullable) (array zero-terminated=1): the
 *   patterns, or %NULL for every page
 *
 * Since: 0.11.0
 */
gchar **gsurf_userscript_meta_webkit_allow(const GsurfUserscriptMeta *meta);

/**
 * gsurf_userscript_meta_patterns_json:
 * @meta: metadata
 *
 * The compiled rules for the script's wrapper:
 * `{"all":bool,"i":[[source,flags,strip],...],"e":[...]}` (`all`: no
 * @match/@include line at all; `flags`: "i" or ""; `strip`: drop the
 * fragment first).
 *
 * Returns: (transfer full): the JSON text
 *
 * Since: 0.11.0
 */
gchar *gsurf_userscript_meta_patterns_json(const GsurfUserscriptMeta *meta);

/**
 * gsurf_userscript_meta_widens:
 * @old_meta: the installed version's metadata
 * @new_meta: the update's metadata
 *
 * Returns: whether @new_meta asks for more than @old_meta did (an update
 *   then needs confirming): a new @grant or @connect or, since 0.11.3, a
 *   @match or @include the old rules do not cover, no such rule at all
 *   where there was one (every page), or an @exclude or @exclude-match
 *   that is gone
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_meta_widens(const GsurfUserscriptMeta *old_meta,
                                      const GsurfUserscriptMeta *new_meta);

/**
 * GsurfUserscriptNewsKind:
 * @GSURF_USERSCRIPT_NEWS_GRANT: a new `@grant`
 * @GSURF_USERSCRIPT_NEWS_SITE: a `@match` or `@include` the old rules do
 *   not cover (or none at all any more: every page)
 * @GSURF_USERSCRIPT_NEWS_EXCLUSION_GONE: an `@exclude` or
 *   `@exclude-match` that is gone
 * @GSURF_USERSCRIPT_NEWS_CONNECT: a new `@connect`
 *
 * What an update asks for that the installed version did not.
 *
 * Since: 0.11.3
 */
typedef enum {
	GSURF_USERSCRIPT_NEWS_GRANT,
	GSURF_USERSCRIPT_NEWS_SITE,
	GSURF_USERSCRIPT_NEWS_EXCLUSION_GONE,
	GSURF_USERSCRIPT_NEWS_CONNECT
} GsurfUserscriptNewsKind;

/**
 * GsurfUserscriptNews:
 * @kind: what it is
 * @value: the rule, grant or host, as written
 * @broad: it reaches every site, or every one of a top-level domain
 * @rank: its place in the list (0: @broad)
 *
 * One thing an update asks for that the installed version did not.
 *
 * Since: 0.11.3
 */
typedef struct {
	GsurfUserscriptNewsKind  kind;
	gchar                   *value;
	gboolean                 broad;
	guint                    rank;
} GsurfUserscriptNews;

/**
 * gsurf_userscript_meta_news:
 * @old_meta: the installed version's metadata
 * @new_meta: the update's metadata
 *
 * Everything gsurf_userscript_meta_widens() finds, ordered so that padding
 * hides nothing: the broad rules and hosts, then the grants gsurf knows
 * and the rules whose reach is not known (a regex, a '*' within the
 * host), then the rest.
 *
 * Returns: (transfer full) (element-type GsurfUserscriptNews): the list,
 *   empty when @new_meta asks for nothing more
 *
 * Since: 0.11.3
 */
GPtrArray *gsurf_userscript_meta_news(const GsurfUserscriptMeta *old_meta,
                                      const GsurfUserscriptMeta *new_meta);

/**
 * gsurf_userscript_rule_is_broad:
 * @rule: a @match pattern or an @include value
 * @glob: @rule is an @include (or @exclude) value
 *
 * Returns: whether @rule matches every site, or every one of a top-level
 *   domain (a host of `*`, `*.com` or `*.co.uk`), whatever its path
 *
 * Since: 0.11.3
 */
gboolean gsurf_userscript_rule_is_broad(const gchar *rule, gboolean glob);

/**
 * gsurf_userscript_connect_is_broad:
 * @connect: a @connect value
 *
 * Returns: whether @connect is `*` or a top-level domain
 *
 * Since: 0.11.3
 */
gboolean gsurf_userscript_connect_is_broad(const gchar *connect);

/**
 * gsurf_userscript_sri_verify:
 * @url: a @require/@resource URL, possibly with an integrity fragment
 *   (`#sha256=BASE64-OR-HEX`, also `sha384`, `sha512`, `md5`/`sha1`
 *   refused; several separated by ',' or ';', any one may match)
 * @data: the downloaded bytes
 * @error: return location for a #GError
 *
 * Checks @data against the integrity fragment of @url. A URL without one
 * passes.
 *
 * Returns: %TRUE when @data matches (or there is nothing to check),
 *   %FALSE with @error set otherwise (a mismatch, an unusable fragment)
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_sri_verify(const gchar *url, GBytes *data, GError **error);

/**
 * gsurf_userscript_sri_has_hash:
 * @url: a @require/@resource URL
 *
 * Whether @url's fragment names a digest gsurf_userscript_sri_verify()
 * will check: a `sha256`, `sha384` or `sha512` item whose value decodes
 * to a digest of that size. An http (not https) download is allowed
 * only with one; a fragment that merely contains "sha" ("#sharp") is
 * not one, and verifying it would check nothing.
 *
 * Returns: %TRUE when the download will be checked against a hash
 *
 * Since: 0.11.2
 */
gboolean gsurf_userscript_sri_has_hash(const gchar *url);

/**
 * gsurf_userscript_connect_allowed:
 * @connect: (nullable) (array zero-terminated=1): the script's @connect
 *   values
 * @page_uri: (nullable): the page the script runs on (its host is
 *   always allowed, as `self`)
 * @target_uri: the URL GM_xmlhttpRequest asks for
 * @error: return location for a #GError
 *
 * The @connect policy: only http(s) URLs; the page's own host; a host
 * equal to a @connect value or a subdomain of it ("example.org" allows
 * "api.example.org"); `self` (the page's host); `localhost`; an IP
 * address equal to the value; `*` (any host). Hosts compare without case
 * and a trailing dot. Without @connect only the page's host is allowed.
 *
 * Returns: %TRUE when allowed, %FALSE with @error set otherwise
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_connect_allowed(const gchar *const *connect, const gchar *page_uri,
                                          const gchar *target_uri, GError **error);

/**
 * gsurf_userscript_version_compare:
 * @a: (nullable): a version ("1.2.10")
 * @b: (nullable): another
 *
 * Compares dotted versions part by part, numbers as numbers ("1.10" >
 * "1.9"), other text by bytes; a missing version is the lowest.
 *
 * Returns: negative, 0 or positive as @a is lower, equal or higher
 *
 * Since: 0.11.0
 */
gint gsurf_userscript_version_compare(const gchar *a, const gchar *b);

/**
 * gsurf_userscript_update_source:
 * @meta: the installed script's metadata
 * @path: the script's file
 *
 * Where an update of the script is fetched from: @meta's @downloadURL,
 * else its @updateURL (a Greasy Fork style *.meta.js swapped for its
 * *.user.js), else the file itself (which fetches missing downloads
 * only). Only http(s) URLs count: a @downloadURL or @updateURL naming a
 * file: (or any other) URL is ignored, since an update fetched from
 * file: would turn a downloaded script into a local one, allowed file:
 * @require and @resource without a prompt. Since 0.11.3 an http: URL is
 * returned as https: (unless its host is localhost or a loopback
 * address), since an update is installed without a question.
 *
 * Returns: (transfer full): the URL
 *
 * Since: 0.11.2
 */
gchar *gsurf_userscript_update_source(const GsurfUserscriptMeta *meta, const gchar *path);

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_META_H */
