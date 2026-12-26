/*
 * gsurf-adblock-module.c - uBlock Origin-style content blocking
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Layers, from cheapest to most capable:
 *   - #GsurfNavigationHook vetoes top-level navigations to hosts from
 *     hosts-format lists (`host_files:` / `block_lists:`).
 *   - #GsurfScriptInjector applies WebKit content-blocker rulesets to each
 *     view: the hosts lists, pre-built JSON (`content_filters:`), and the
 *     network + element-hiding rules compiled from uBO/ABP filter lists
 *     (`filter_lists:` / `filters:`, see gsurf-adblock-filters.c).
 *   - The adblock web-process extension (webext/) handles what WebKit's
 *     content blocker cannot: `$redirect` / `$removeparam`, scriptlets and
 *     procedural cosmetic filters. The module registers it with the
 *     filter data via gsurf_web_process_extension_register().
 *   - #GsurfRequestFilter answers redirect/removeparam queries in the UI
 *     process with the same matcher the extension uses.
 */

#define _GNU_SOURCE
#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <dlfcn.h>
#include <string.h>
#include "gsurf-adblock-filters.h"
#include "gsurf-adblock-js.h"

/* One rule per host: WebKit compiles 100000 of them in about 5 seconds
 * (once; the result is cached) and refuses a list of more than 150000. */
#define GSURF_ADBLOCK_MAX_DOMAINS 100000

/* Where the web-process extension is built/installed, relative to the
 * directory holding adblock.so. */
#define GSURF_ADBLOCK_WEBEXT_SUBDIR "adblock-webext"
#define GSURF_ADBLOCK_WEBEXT_NAME   "gsurf-adblock-webext.so"

G_MODULE_EXPORT GType gsurf_module_register(void);

#define GSURF_TYPE_ADBLOCK_MODULE (gsurf_adblock_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfAdblockModule, gsurf_adblock_module,
                     GSURF, ADBLOCK_MODULE, GsurfModule)

/* A WebKit content-blocker ruleset applied to every view. */
typedef struct {
	gchar *id;    /* stable identifier for the WebKit filter store */
	gchar *json;  /* the raw content-blocker JSON */
} ContentFilter;

struct _GsurfAdblockModule
{
	GsurfModule          parent_instance;
	GHashTable          *blocked;         /* host (gchar*) -> 1 */
	GHashTable          *whitelist;       /* host (gchar*) -> 1 */
	gchar               *filter_json;     /* compiled-from-hosts content-blocker ruleset */
	GPtrArray           *content_filters; /* ContentFilter*: JSON files + compiled lists */
	GsurfAdblockMatcher *matcher;         /* redirect/removeparam rules */
	gboolean             cosmetic;
	gboolean             scriptlets;
	gboolean             redirects;
	gchar               *webext_path;     /* NULL = locate next to adblock.so */
	gchar               *webext_file;     /* the extension found by configure() */
	GVariant            *webext_data;     /* what it is handed, NULL = nothing */
	GPtrArray           *dressed;         /* GWeakRef*: views given our filters */
	gboolean             webext_registered;
};

static void
weak_ref_free(gpointer data)
{
	g_weak_ref_clear(data);
	g_free(data);
}

static void
content_filter_free(gpointer data)
{
	ContentFilter *cf = data;
	g_free(cf->id);
	g_free(cf->json);
	g_free(cf);
}

static void gsurf_adblock_nav_init(GsurfNavigationHookInterface *iface);
static void gsurf_adblock_injector_init(GsurfScriptInjectorInterface *iface);
static void gsurf_adblock_request_filter_init(GsurfRequestFilterInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfAdblockModule, gsurf_adblock_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_NAVIGATION_HOOK, gsurf_adblock_nav_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_adblock_injector_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_REQUEST_FILTER, gsurf_adblock_request_filter_init))

/* Use one DNS spelling for files, URI hosts and whitelist entries. Reject
 * non-host syntax before it can corrupt the generated JSON domain list. */
static gchar *
normalize_host(const gchar *host)
{
	gchar *normalized;
	gchar *p;
	gsize length;

	if (host == NULL || *host == '\0')
		return NULL;
	normalized = g_hostname_to_ascii(host);
	if (normalized == NULL)
		return NULL;
	length = strlen(normalized);
	if (length > 0 && normalized[length - 1] == '.')
		normalized[--length] = '\0';
	for (p = normalized; *p != '\0'; p++) {
		if (!g_ascii_isalnum(*p) && *p != '-' && *p != '.' && *p != '_') {
			g_free(normalized);
			return NULL;
		}
		*p = g_ascii_tolower(*p);
	}
	if (length == 0) {
		g_free(normalized);
		return NULL;
	}
	return normalized;
}

/* Match full domain labels, including subdomains, for both lists. */
static gboolean
host_matches(GHashTable *hosts, const gchar *host)
{
	const gchar *p;

	if (g_hash_table_contains(hosts, host))
		return TRUE;
	for (p = host; (p = strchr(p, '.')) != NULL; ) {
		p++;
		if (g_hash_table_contains(hosts, p))
			return TRUE;
	}
	return FALSE;
}

static gboolean
host_is_blocked(GsurfAdblockModule *self, const gchar *host)
{
	g_autofree gchar *normalized = normalize_host(host);

	return normalized != NULL &&
		!host_matches(self->whitelist, normalized) &&
		host_matches(self->blocked, normalized);
}

static GsurfPolicyDecision
gsurf_adblock_before_navigate(GsurfNavigationHook *hook, GsurfView *view, const gchar *uri)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(hook);
	g_autoptr(GUri) parsed = NULL;
	const gchar *host;

	if (uri == NULL)
		return GSURF_POLICY_USE;

	parsed = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
	if (parsed == NULL)
		return GSURF_POLICY_USE;

	host = g_uri_get_host(parsed);
	if (host_is_blocked(self, host)) {
		g_message("gsurf adblock: blocked %s", host);
		return GSURF_POLICY_IGNORE;
	}
	return GSURF_POLICY_USE;
}

static void
gsurf_adblock_nav_init(GsurfNavigationHookInterface *iface)
{
	iface->before_navigate = gsurf_adblock_before_navigate;
}

/* Whether a parent domain of @host is blocked too: its rule covers @host. */
static gboolean
parent_is_blocked(GsurfAdblockModule *self, const gchar *host)
{
	const gchar *dot = strchr(host, '.');

	return dot != NULL && host_matches(self->blocked, dot + 1);
}

/* Compile the blocklist into a WebKit content-blocker JSON ruleset:
 *   - one block rule per host, matched against the URL of the request (the
 *     host and all of its subdomains), whatever page makes it. The trigger's
 *     if-domain would name the page instead, and WebKit's url-filter has no
 *     alternation to put several hosts in one rule;
 *   - one ignore-previous-rules rule for the whitelist, which does name
 *     pages (if-domain): nothing is filtered on them. It is last, so it wins.
 * Returns %NULL when there is nothing to block. */
static gchar *
build_filter_json(GsurfAdblockModule *self)
{
	GHashTableIter it;
	gpointer key;
	GString *s;
	guint count = 0, left_out = 0;
	gboolean first = TRUE;

	if (g_hash_table_size(self->blocked) == 0)
		return NULL;

	s = g_string_new("[");
	g_hash_table_iter_init(&it, self->blocked);
	while (g_hash_table_iter_next(&it, &key, NULL)) {
		const gchar *p;

		if (parent_is_blocked(self, key))
			continue;
		if (count >= GSURF_ADBLOCK_MAX_DOMAINS) {
			left_out++;
			continue;
		}
		/* normalize_host() leaves letters, digits, '-', '_' and '.':
		 * only the dot means something in a regular expression. */
		g_string_append(s, count > 0 ? ",\n" : "");
		g_string_append(s, "{\"trigger\":{\"url-filter\":\"^[^:]+://([^/]+\\\\.)?");
		for (p = key; *p != '\0'; p++) {
			if (*p == '.')
				g_string_append(s, "\\\\");
			g_string_append_c(s, *p);
		}
		g_string_append(s, "[:/]\"},\"action\":{\"type\":\"block\"}}");
		count++;
	}

	if (g_hash_table_size(self->whitelist) > 0) {
		first = TRUE;
		g_string_append(s, ",{\"trigger\":{\"url-filter\":\".*\",\"if-domain\":[");
		g_hash_table_iter_init(&it, self->whitelist);
		while (g_hash_table_iter_next(&it, &key, NULL)) {
			g_string_append_printf(s, "%s\"*%s\"", first ? "" : ",", (const gchar *)key);
			first = FALSE;
		}
		g_string_append(s, "]},\"action\":{\"type\":\"ignore-previous-rules\"}}");
	}
	g_string_append_c(s, ']');

	if (left_out > 0)
		g_warning("gsurf adblock: the hosts lists name too many hosts: requests to %u of "
			"them are not blocked (at most %u are; pages on every listed host still are)",
			left_out, count);

	return g_string_free(s, FALSE);
}

static void
gsurf_adblock_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(injector);
	guint i;

	(void) uri;
	if (view == NULL)
		return;
	if (self->filter_json == NULL && self->content_filters->len == 0)
		return;
	/* Apply once per view (the inject hook also fires on URI commits). */
	if (g_object_get_data(G_OBJECT(view), "gsurf-adblock-applied") != NULL)
		return;
	g_object_set_data(G_OBJECT(view), "gsurf-adblock-applied", GINT_TO_POINTER(1));
	/* remembered, so a switch off can take the filters back */
	{
		GWeakRef *weak = g_new0(GWeakRef, 1);

		g_weak_ref_init(weak, view);
		g_ptr_array_add(self->dressed, weak);
	}

	if (self->filter_json != NULL)
		gsurf_view_add_content_filter(view, "gsurf-adblock", self->filter_json);

	/* Apply each ruleset as its own native WebKit content filter. The
	 * backend compiles each one once per process and shares it. */
	for (i = 0; i < self->content_filters->len; i++) {
		ContentFilter *cf = g_ptr_array_index(self->content_filters, i);
		gsurf_view_add_content_filter(view, cf->id, cf->json);
	}
}

static void
gsurf_adblock_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_adblock_inject;
}

/* The same redirect/removeparam decision the web-process extension makes,
 * for hosts that ask the module directly. */
static GsurfFilterVerdict
gsurf_adblock_filter_request(GsurfRequestFilter *filter, GsurfView *view, const gchar *uri,
                             gchar **redirect_uri)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(filter);
	const gchar *page = view != NULL ? gsurf_view_get_uri(view) : NULL;
	gchar *target;
	gboolean blocked = FALSE;

	if (redirect_uri != NULL)
		*redirect_uri = NULL;
	if (self->matcher == NULL || uri == NULL)
		return GSURF_FILTER_ALLOW;
	target = gsurf_adblock_matcher_process(self->matcher, uri, page,
		gsurf_adblock_guess_type(uri), &blocked);
	if (blocked)
		return GSURF_FILTER_BLOCK;
	if (target == NULL)
		return GSURF_FILTER_ALLOW;
	if (redirect_uri != NULL)
		*redirect_uri = target;
	else
		g_free(target);
	return GSURF_FILTER_REDIRECT;
}

static void
gsurf_adblock_request_filter_init(GsurfRequestFilterInterface *iface)
{
	iface->filter_request = gsurf_adblock_filter_request;
}

static const gchar *gsurf_adblock_get_name(GsurfModule *m) { return "adblock"; }
static const gchar *gsurf_adblock_get_description(GsurfModule *m)
{
	return "uBlock Origin-style blocking: filter lists, cosmetics, scriptlets, redirects";
}

static gchar *
expand_path(const gchar *path)
{
	/* "~/" and relative paths (against the launch directory). */
	return gsurf_resolve_path(path);
}

/* Parse bare-domain lists and hosts files. Strip inline comments before
 * splitting, skip an optional IP address, and retain every hostname alias. */
static void
load_hosts_file(GsurfAdblockModule *self, const gchar *path)
{
	g_autofree gchar *expanded = expand_path(path);
	g_autofree gchar *contents = NULL;
	gchar **lines;
	guint i;

	if (expanded == NULL ||
	    !g_file_get_contents(expanded, &contents, NULL, NULL))
		return;

	lines = g_strsplit(contents, "\n", -1);
	for (i = 0; lines[i] != NULL; i++) {
		gchar *line = g_strstrip(lines[i]);
		gchar **toks;
		gchar *comment;
		guint j;
		gboolean first = TRUE;

		comment = strchr(line, '#');
		if (comment != NULL)
			*comment = '\0';
		if (*line == '\0' || *line == '#')
			continue;
		toks = g_strsplit_set(line, " \t\r", -1);
		for (j = 0; toks[j] != NULL; j++) {
			g_autofree gchar *host = NULL;
			g_autoptr(GInetAddress) address = NULL;

			if (*toks[j] == '\0')
				continue;
			if (first) {
				first = FALSE;
				address = g_inet_address_new_from_string(toks[j]);
				if (address != NULL)
					continue;
			}
			host = normalize_host(toks[j]);
			if (host != NULL && !g_str_equal(host, "localhost"))
				g_hash_table_add(self->blocked, g_steal_pointer(&host));
		}
		g_strfreev(toks);
	}
	g_strfreev(lines);
}

/* Keep identifiers filename-safe: the WebKit filter store keys compiled
 * rulesets by them. */
static gchar *
filter_id(const gchar *suffix)
{
	gchar *id = g_strconcat("gsurf-adblock-", suffix, NULL);
	gchar *p;

	for (p = id; *p != '\0'; p++)
		if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_')
			*p = '-';
	return id;
}

static void
add_content_filter(GsurfAdblockModule *self, gchar *id, gchar *json)
{
	ContentFilter *cf = g_new0(ContentFilter, 1);

	cf->id = id;
	cf->json = json;
	g_ptr_array_add(self->content_filters, cf);
}

/* Load a pre-built WebKit content-blocker JSON file verbatim and apply it
 * natively. Kept for rulesets converted elsewhere; uBO/ABP lists can go in
 * `filter_lists:` directly. */
static void
load_content_filter(GsurfAdblockModule *self, const gchar *path)
{
	g_autofree gchar *expanded = expand_path(path);
	g_autofree gchar *base = NULL;
	g_autofree gchar *json = NULL;
	gchar *p;

	if (expanded == NULL || !g_file_get_contents(expanded, &json, NULL, NULL))
		return;
	if (json == NULL || *json == '\0')
		return;

	/* Stable identifier from the file's basename and its full path: two
	 * files of one name in different directories, or a user's net.json
	 * next to the compiled "net" ruleset, must not share an id (the
	 * second replaced the first). */
	base = g_path_get_basename(expanded);
	if ((p = strrchr(base, '.')) != NULL)
		*p = '\0';
	{
		g_autofree gchar *sum = g_compute_checksum_for_string(G_CHECKSUM_SHA256, expanded, -1);
		g_autofree gchar *suffix = g_strdup_printf("file-%s-%.12s", base, sum);

		add_content_filter(self, filter_id(suffix), g_steal_pointer(&json));
	}
}

/* Call @fn for every path of a string-list option (NULL: none). */
static void
load_sequence(gchar **items, void (*fn)(GsurfAdblockModule *, const gchar *),
              GsurfAdblockModule *self)
{
	guint i;

	for (i = 0; items != NULL && items[i] != NULL; i++)
		fn(self, items[i]);
}

static void
add_whitelist(GsurfAdblockModule *self, const gchar *host)
{
	g_autofree gchar *normalized = normalize_host(host);

	if (normalized != NULL)
		g_hash_table_add(self->whitelist, g_steal_pointer(&normalized));
}

/* --- web-process extension --- */

/* The extension ships next to adblock.so ("adblock-webext/"), wherever
 * the module was loaded from: the build tree, an install, an AppImage. */
static gchar *
find_webext(GsurfAdblockModule *self)
{
	g_autofree gchar *dir = NULL;
	gchar *path;
	Dl_info info;

	if (self->webext_path != NULL)
		return g_file_test(self->webext_path, G_FILE_TEST_IS_REGULAR)
			? g_strdup(self->webext_path) : NULL;
	if (dladdr((void *)gsurf_module_register, &info) == 0 || info.dli_fname == NULL)
		return NULL;
	dir = g_path_get_dirname(info.dli_fname);
	path = g_build_filename(dir, GSURF_ADBLOCK_WEBEXT_SUBDIR, GSURF_ADBLOCK_WEBEXT_NAME, NULL);
	if (!g_path_is_absolute(path)) {
		g_autofree gchar *cwd = gsurf_get_launch_dir();
		gchar *absolute = g_build_filename(cwd, path, NULL);

		g_free(path);
		path = absolute;
	}
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
		g_free(path);
		return NULL;
	}
	return path;
}

static void
unregister_webext(GsurfAdblockModule *self)
{
	if (self->webext_registered)
		gsurf_web_process_extension_unregister("adblock");
	self->webext_registered = FALSE;
}

/* Hand the web-process data configure() built to every web process
 * started from now on; called only while the module runs (or starts). */
static void
register_webext(GsurfAdblockModule *self)
{
	if (self->webext_registered || self->webext_file == NULL || self->webext_data == NULL)
		return;
	gsurf_web_process_extension_register("adblock", self->webext_file,
		g_variant_ref(self->webext_data));
	self->webext_registered = TRUE;
}

/* --- filter lists --- */

/* `filter_lists:` entries (#GsurfAdblockConfigFilterList): a path, and
 * whether the list is trusted. Only trusted lists may use trusted-*
 * scriptlets. An entry without a path is skipped. */
static void
load_filter_lists(GsurfAdblockCompiler *compiler, GPtrArray *lists)
{
	guint i;

	for (i = 0; lists != NULL && i < lists->len; i++) {
		const GsurfAdblockConfigFilterList *entry = g_ptr_array_index(lists, i);
		g_autofree gchar *path = NULL;
		g_autoptr(GError) error = NULL;

		if (entry == NULL)
			continue;
		path = expand_path(entry->path);
		if (path == NULL || *path == '\0')
			continue;
		if (!gsurf_adblock_compiler_add_file(compiler, path, entry->trusted, &error))
			g_message("gsurf adblock: filter list %s: %s", path, error->message);
	}
}

/* Compile `filter_lists:` and `filters:` into content-blocker rulesets
 * plus the request matcher and the web-process page data. */
static void
compile_filter_lists(GsurfAdblockModule *self, const GsurfAdblockConfig *opts)
{
	g_autoptr(GsurfAdblockCompiler) compiler = NULL;
	g_autoptr(GsurfAdblockResult) result = NULL;
	g_autofree gchar *webext = NULL;
	GsurfAdblockCompileFlags flags = GSURF_ADBLOCK_COMPILE_NONE;
	GHashTableIter it;
	gpointer host;
	const gchar *inline_filters;
	guint i;

	/* Nothing to compile: no list and no inline filter. */
	inline_filters = opts->filters;
	if ((opts->filter_lists == NULL || opts->filter_lists->len == 0) &&
	    (inline_filters == NULL || *inline_filters == '\0'))
		return;

	compiler = gsurf_adblock_compiler_new(gsurf_adblock_scriptlets_js, gsurf_adblock_cosmetic_js);
	load_filter_lists(compiler, opts->filter_lists);
	/* Hand-written filters are the user's own, so they are trusted. */
	if (inline_filters != NULL && *inline_filters != '\0')
		gsurf_adblock_compiler_add_text(compiler, inline_filters, NULL, TRUE);
	g_hash_table_iter_init(&it, self->whitelist);
	while (g_hash_table_iter_next(&it, &host, NULL))
		gsurf_adblock_compiler_add_allowed_site(compiler, host);

	webext = find_webext(self);
	if (self->cosmetic)
		flags |= GSURF_ADBLOCK_COMPILE_COSMETIC;
	if (self->scriptlets)
		flags |= GSURF_ADBLOCK_COMPILE_SCRIPTLETS;
	if (self->redirects)
		flags |= GSURF_ADBLOCK_COMPILE_REDIRECTS;
	if (webext != NULL)
		flags |= GSURF_ADBLOCK_COMPILE_WEB_PROCESS;
	else if (self->scriptlets || self->redirects)
		g_message("gsurf adblock: web-process extension not found next to adblock.so; "
			"scriptlets, procedural cosmetics and $removeparam are disabled");
	result = gsurf_adblock_compiler_compile(compiler, flags);

	for (i = 0; i < result->rulesets->len; i++) {
		GsurfAdblockRuleset *rs = g_ptr_array_index(result->rulesets, i);

		add_content_filter(self, filter_id(rs->id), g_steal_pointer(&rs->json));
	}
	gsurf_adblock_matcher_free(self->matcher);
	self->matcher = g_steal_pointer(&result->matcher);

	/* Hand the web process everything it needs, once per web process. */
	if (webext != NULL &&
	    (gsurf_adblock_matcher_get_size(self->matcher) > 0 || result->page_data != NULL)) {
		g_autoptr(GVariant) serialized = gsurf_adblock_matcher_serialize(self->matcher);
		GVariantDict dict;

		g_variant_dict_init(&dict, NULL);
		g_variant_dict_insert_value(&dict, "matcher", serialized);
		if (result->page_data != NULL)
			g_variant_dict_insert_value(&dict, "page", result->page_data);
		self->webext_file = g_steal_pointer(&webext);
		self->webext_data = g_variant_ref_sink(g_variant_dict_end(&dict));
		/* in force now if the module runs, else from activate() */
		if (gsurf_module_is_active(GSURF_MODULE(self)))
			register_webext(self);
	}

	g_message("gsurf adblock: %u network rule(s) + %u exception(s), %u generic + %u specific "
		"cosmetic, %u procedural, %u scriptlet(s), %u redirect(s), %u removeparam; "
		"%u unsupported, %u invalid",
		result->stats.network, result->stats.network_exceptions,
		result->stats.cosmetic_generic, result->stats.cosmetic_specific,
		result->stats.procedural, result->stats.scriptlets, result->stats.redirects,
		result->stats.removeparams, result->stats.unsupported, result->stats.invalid);
}

/**
 * gsurf_adblock_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.adblock, #GsurfAdblockConfig),
 * from YAML or a C config alike, and rebuilds every layer from them:
 * the hosts lists, the content-blocker rulesets, the compiled filter
 * lists and the web-process data. Without a config every option is its
 * default (nothing is blocked).
 */
static void
gsurf_adblock_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(module);
	GsurfConfig *config = config_ptr;
	GsurfAdblockConfig defaults = { 0 };
	const GsurfAdblockConfig *opts;

	/* 1. The typed options, or the compiled defaults without a config. */
	if (config != NULL) {
		opts = &config->modules.adblock;
	} else {
		defaults.cosmetic = TRUE;
		defaults.scriptlets = TRUE;
		defaults.redirects = TRUE;
		opts = &defaults;
	}

	/* 2. Start from a clean slate so a reconfigure does not accumulate. */
	g_hash_table_remove_all(self->blocked);
	g_hash_table_remove_all(self->whitelist);
	g_ptr_array_set_size(self->content_filters, 0);
	g_clear_pointer(&self->matcher, gsurf_adblock_matcher_free);
	unregister_webext(self);
	g_clear_pointer(&self->webext_file, g_free);
	g_clear_pointer(&self->webext_data, g_variant_unref);

	self->cosmetic = opts->cosmetic;
	self->scriptlets = opts->scriptlets;
	self->redirects = opts->redirects;
	g_clear_pointer(&self->webext_path, g_free);
	if (opts->web_process_extension != NULL && *opts->web_process_extension != '\0')
		self->webext_path = expand_path(opts->web_process_extension);

	/* 3. Hosts lists and the whitelist. */
	load_sequence(opts->host_files, load_hosts_file, self);
	load_sequence(opts->block_lists, load_hosts_file, self);
	load_sequence(opts->whitelist, add_whitelist, self);

	/* 4. Pre-converted WebKit content-blocker JSON files. */
	load_sequence(opts->content_filters, load_content_filter, self);

	/* 5. uBO/ABP filter lists, compiled natively. */
	compile_filter_lists(self, opts);

	/* 6. Compile the hosts ruleset once, up front. */
	g_clear_pointer(&self->filter_json, g_free);
	self->filter_json = build_filter_json(self);

	g_message("gsurf adblock: %u blocked host(s), %u content filter(s)",
		g_hash_table_size(self->blocked), self->content_filters->len);
}

/* Each live view this module gave its filters to, for @func; views
 * gone since are dropped from the list. */
static void
foreach_view(GsurfAdblockModule *self, void (*func)(GsurfAdblockModule *, GsurfView *))
{
	g_autoptr(GPtrArray) views = g_ptr_array_new_with_free_func(g_object_unref);
	guint i = 0;

	/* 1. The live ones (collected first: @func may change the list). */
	while (i < self->dressed->len) {
		GsurfView *view = g_weak_ref_get(g_ptr_array_index(self->dressed, i));

		if (view == NULL) {
			g_ptr_array_remove_index(self->dressed, i);
			continue;
		}
		g_ptr_array_add(views, view);
		i++;
	}
	/* 2. @func on each. */
	for (i = 0; i < views->len; i++)
		func(self, g_ptr_array_index(views, i));
}

/* Take this module's content filters off @view (switched off). */
static void
strip_view(GsurfAdblockModule *self, GsurfView *view)
{
	guint i;

	if (g_object_get_data(G_OBJECT(view), "gsurf-adblock-applied") == NULL)
		return;
	g_object_set_data(G_OBJECT(view), "gsurf-adblock-applied", NULL);
	gsurf_view_remove_content_filter(view, "gsurf-adblock");
	for (i = 0; i < self->content_filters->len; i++) {
		ContentFilter *cf = g_ptr_array_index(self->content_filters, i);

		gsurf_view_remove_content_filter(view, cf->id);
	}
}

/* Put them on @view (switched on with views already open). */
static void
dress_view(GsurfAdblockModule *self, GsurfView *view)
{
	gsurf_adblock_inject(GSURF_SCRIPT_INJECTOR(self), view, NULL);
}

static gboolean
gsurf_adblock_activate(GsurfModule *m)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(m);
	g_autoptr(GPtrArray) before = NULL;
	guint i;

	register_webext(self);
	/* the views stripped by a switch off get the filters back (each is
	 * recorded again as it is dressed) */
	before = g_steal_pointer(&self->dressed);
	self->dressed = g_ptr_array_new_with_free_func(weak_ref_free);
	for (i = 0; i < before->len; i++) {
		g_autoptr(GsurfView) view = g_weak_ref_get(g_ptr_array_index(before, i));

		if (view != NULL)
			dress_view(self, view);
	}
	return TRUE;
}

/* Switched off at run time: open views lose the content filters, new
 * web processes get no extension data (running ones keep theirs until
 * they end: WebKit has no way to take it back). */
static void
gsurf_adblock_deactivate(GsurfModule *m)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(m);

	unregister_webext(self);
	foreach_view(self, strip_view);
}

static void
gsurf_adblock_module_finalize(GObject *object)
{
	GsurfAdblockModule *self = GSURF_ADBLOCK_MODULE(object);

	unregister_webext(self);
	g_clear_pointer(&self->webext_file, g_free);
	g_clear_pointer(&self->webext_data, g_variant_unref);
	g_clear_pointer(&self->dressed, g_ptr_array_unref);
	g_clear_pointer(&self->blocked, g_hash_table_unref);
	g_clear_pointer(&self->whitelist, g_hash_table_unref);
	g_clear_pointer(&self->filter_json, g_free);
	g_clear_pointer(&self->content_filters, g_ptr_array_unref);
	g_clear_pointer(&self->matcher, gsurf_adblock_matcher_free);
	g_clear_pointer(&self->webext_path, g_free);

	G_OBJECT_CLASS(gsurf_adblock_module_parent_class)->finalize(object);
}

static void
gsurf_adblock_module_class_init(GsurfAdblockModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_adblock_module_finalize;
	module_class->activate = gsurf_adblock_activate;
	module_class->deactivate = gsurf_adblock_deactivate;
	module_class->get_name = gsurf_adblock_get_name;
	module_class->get_description = gsurf_adblock_get_description;
	module_class->configure = gsurf_adblock_configure;
}

static void
gsurf_adblock_module_init(GsurfAdblockModule *self)
{
	self->blocked = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->whitelist = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->content_filters = g_ptr_array_new_with_free_func(content_filter_free);
	self->dressed = g_ptr_array_new_with_free_func(weak_ref_free);
	self->cosmetic = TRUE;
	self->scriptlets = TRUE;
	self->redirects = TRUE;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_ADBLOCK_MODULE;
}
