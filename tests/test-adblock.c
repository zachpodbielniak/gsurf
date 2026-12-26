/*
 * test-adblock.c - adblock module: filter-list compiler, matcher, registry
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless checks of the uBO/ABP filter support in the adblock module,
 * driven through its public hooks: the content-blocker rulesets it hands
 * a view (captured by a model-only view), the redirect/removeparam
 * decisions of its #GsurfRequestFilter, and the data it registers for its
 * web-process extension. Enforcement inside WebKit is covered by
 * test-adblock-webkit (make test-gui).
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <string.h>
#include <jsc/jsc.h>

/* --- a view that records content filters instead of applying them --- */

typedef struct {
	GsurfView   parent;
	GHashTable *filters;   /* identifier -> JSON */
	gchar      *uri;
} TestFilterView;
typedef struct { GsurfViewClass parent; } TestFilterViewClass;
G_DEFINE_TYPE(TestFilterView, test_filter_view, GSURF_TYPE_VIEW)
G_DEFINE_AUTOPTR_CLEANUP_FUNC(TestFilterView, g_object_unref)

static void
test_filter_view_add_content_filter(GsurfView *view, const gchar *identifier,
                                    const gchar *json_rules)
{
	TestFilterView *self = (TestFilterView *)view;

	/* NULL rules: gsurf_view_remove_content_filter() */
	if (json_rules == NULL)
		g_hash_table_remove(self->filters, identifier);
	else
		g_hash_table_replace(self->filters, g_strdup(identifier), g_strdup(json_rules));
}

static const gchar *
test_filter_view_get_uri(GsurfView *view)
{
	return ((TestFilterView *)view)->uri;
}

static void
test_filter_view_finalize(GObject *object)
{
	TestFilterView *self = (TestFilterView *)object;

	g_hash_table_unref(self->filters);
	g_free(self->uri);
	G_OBJECT_CLASS(test_filter_view_parent_class)->finalize(object);
}

static void
test_filter_view_class_init(TestFilterViewClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_filter_view_finalize;
	GSURF_VIEW_CLASS(klass)->add_content_filter = test_filter_view_add_content_filter;
	GSURF_VIEW_CLASS(klass)->get_uri = test_filter_view_get_uri;
}

static void
test_filter_view_init(TestFilterView *self)
{
	self->filters = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

static TestFilterView *
test_filter_view_new(const gchar *uri)
{
	TestFilterView *view = g_object_new(test_filter_view_get_type(), NULL);

	view->uri = g_strdup(uri);
	return view;
}

/* --- helpers --- */

static gchar *
module_so_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);

	return g_build_filename(dir, "modules", "adblock.so", NULL);
}

/* Indent @filters as a YAML block scalar under "filters: |". */
static gchar *
yaml_with_filters(const gchar *filters, const gchar *extra)
{
	g_auto(GStrv) lines = g_strsplit(filters, "\n", -1);
	g_autofree gchar *joined = g_strjoinv("\n      ", lines);

	return g_strdup_printf("modules:\n  adblock:\n    enabled: true\n%s"
		"    filters: |\n      %s\n", extra != NULL ? extra : "", joined);
}

static GsurfModuleManager *
load_adblock(const gchar *yaml)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *so = module_so_path();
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

static gboolean
have_module(void)
{
	g_autofree gchar *so = module_so_path();

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("adblock.so not built");
		return FALSE;
	}
	return TRUE;
}

/* Parse a captured ruleset and return its rules array (owned by @parser). */
static JsonArray *
ruleset(TestFilterView *view, JsonParser *parser, const gchar *id)
{
	const gchar *json = g_hash_table_lookup(view->filters, id);
	g_autoptr(GError) error = NULL;

	g_assert_nonnull(json);
	g_assert_true(json_parser_load_from_data(parser, json, -1, &error));
	g_assert_no_error(error);
	return json_node_get_array(json_parser_get_root(parser));
}

/* Index of the first rule whose url-filter equals @filter and whose action
 * type is @action, or -1. */
static gint
find_rule(JsonArray *rules, const gchar *filter, const gchar *action)
{
	guint i;

	for (i = 0; i < json_array_get_length(rules); i++) {
		JsonObject *rule = json_array_get_object_element(rules, i);
		JsonObject *trigger = json_object_get_object_member(rule, "trigger");
		JsonObject *act = json_object_get_object_member(rule, "action");

		if (g_strcmp0(json_object_get_string_member(trigger, "url-filter"), filter) == 0 &&
		    g_strcmp0(json_object_get_string_member(act, "type"), action) == 0)
			return (gint)i;
	}
	return -1;
}

static gint
find_selector(JsonArray *rules, const gchar *selector)
{
	guint i;

	for (i = 0; i < json_array_get_length(rules); i++) {
		JsonObject *act = json_object_get_object_member(
			json_array_get_object_element(rules, i), "action");

		if (g_strcmp0(json_object_get_string_member_with_default(act, "selector", NULL), selector) == 0)
			return (gint)i;
	}
	return -1;
}

static gboolean
array_has_string(JsonArray *array, const gchar *value)
{
	guint i;

	for (i = 0; array != NULL && i < json_array_get_length(array); i++)
		if (g_strcmp0(json_array_get_string_element(array, i), value) == 0)
			return TRUE;
	return FALSE;
}

static GsurfFilterVerdict
filter_request(GsurfModuleManager *manager, const gchar *page, const gchar *uri, gchar **out)
{
	g_autoptr(TestFilterView) view = test_filter_view_new(page);

	return gsurf_module_manager_dispatch_filter_request(manager, GSURF_VIEW(view), uri, out);
}

/* --- tests --- */

/* Pattern syntax, option mapping and uBO precedence in the "net" ruleset:
 * blocks, then exceptions, then $important blocks, then whole-site
 * allowances, with $badfilter and unsupported options dropping filters. */
static void
test_network_rules(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *yaml = NULL;
	JsonArray *rules;
	JsonObject *trigger;
	gint block, exception, important, site;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"! a comment\n"
		"[Adblock Plus 2.0]\n"
		"||ads.example.com^\n"
		"/banner/*/img^$image,third-party,domain=news.example|~sports.news.example\n"
		"@@||ads.example.com/ok.js$script\n"
		"||tracker.example^$important\n"
		"||gone.example^\n"
		"||gone.example^$badfilter\n"
		/* $badfilter first, or options in another order (#547) */
		"||img.example^$image\n"
		"||img.example^$badfilter,image\n"
		"||order.example^$image,third-party\n"
		"||order.example^$third-party,badfilter,image\n"
		"||csp.example^$csp=script-src 'none'\n"
		"0.0.0.0 hostsfile.example\n"
		"plainhost.example\n"
		"@@||allowed.example^$document\n"
		"!#if env_firefox\n"
		"||firefox-only.example^\n"
		"!#else\n"
		"||not-firefox.example^\n"
		"!#endif\n", "    whitelist: [\"mine.example\"]\n");
	manager = load_adblock(yaml);
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	rules = ruleset(view, parser, "gsurf-adblock-net");

	/* "||host^": scheme + optional subdomains, then the end of the host. */
	block = find_rule(rules, "^[^:]+://([^/]+\\.)?ads\\.example\\.com[:/]", "block");
	g_assert_cmpint(block, >=, 0);
	trigger = json_object_get_object_member(json_array_get_object_element(rules, block), "trigger");
	g_assert_false(json_object_has_member(trigger, "resource-type"));

	/* Types, party and page domains map onto WebKit trigger fields; the
	 * excluded subdomain becomes a following ignore rule. */
	{
		const gchar *f = "/banner/.*/img([^-.%a-zA-Z0-9_].*)?$";
		gint typed = find_rule(rules, f, "block");
		JsonObject *t;

		g_assert_cmpint(typed, >=, 0);
		t = json_object_get_object_member(json_array_get_object_element(rules, typed), "trigger");
		g_assert_true(array_has_string(json_object_get_array_member(t, "resource-type"), "image"));
		g_assert_false(array_has_string(json_object_get_array_member(t, "resource-type"), "script"));
		g_assert_true(array_has_string(json_object_get_array_member(t, "load-type"), "third-party"));
		g_assert_true(array_has_string(json_object_get_array_member(t, "if-domain"), "*news.example"));
		t = json_object_get_object_member(json_array_get_object_element(rules, typed + 1), "trigger");
		g_assert_true(array_has_string(json_object_get_array_member(t, "if-domain"), "*sports.news.example"));
	}

	/* Precedence: exceptions after blocks, $important after exceptions,
	 * site allowances (allowlist + $document) last. */
	exception = find_rule(rules, "^[^:]+://([^/]+\\.)?ads\\.example\\.com/ok\\.js", "ignore-previous-rules");
	important = find_rule(rules, "^[^:]+://([^/]+\\.)?tracker\\.example[:/]", "block");
	site = (gint)json_array_get_length(rules) - 1;
	g_assert_cmpint(exception, >, block);
	g_assert_cmpint(important, >, exception);
	trigger = json_object_get_object_member(json_array_get_object_element(rules, site), "trigger");
	g_assert_true(array_has_string(json_object_get_array_member(trigger, "if-domain"), "*allowed.example"));
	g_assert_true(array_has_string(json_object_get_array_member(trigger, "if-domain"), "*mine.example"));

	/* Hosts-file lines and bare hostnames are "||host^" filters. */
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?hostsfile\\.example[:/]", "block"), >=, 0);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?plainhost\\.example[:/]", "block"), >=, 0);

	/* $badfilter, unsupported options and inactive !#if branches drop out. */
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?gone\\.example[:/]", "block"), ==, -1);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?img\\.example[:/]", "block"), ==, -1);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?order\\.example[:/]", "block"), ==, -1);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?csp\\.example[:/]", "block"), ==, -1);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?firefox-only\\.example[:/]", "block"), ==, -1);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?not-firefox\\.example[:/]", "block"), >=, 0);
}

/* Generic and site-specific hiding, exceptions, and $generichide. */
static void
test_cosmetic_rules(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autoptr(JsonParser) generic_parser = json_parser_new();
	g_autoptr(JsonParser) specific_parser = json_parser_new();
	g_autofree gchar *yaml = NULL;
	JsonArray *generic, *specific;
	JsonObject *trigger;
	gint i;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"##.ad-banner\n"
		"##.sponsor\n"
		"site.example#@#.sponsor\n"
		"##.everywhere-allowed\n"
		"#@#.everywhere-allowed\n"
		"site.example,other.example##.site-ad\n"
		"other.example#@#.site-ad\n"
		"brand.*##.entity-ad\n"
		"@@||nohide.example^$generichide\n", NULL);
	manager = load_adblock(yaml);
	view = test_filter_view_new("https://site.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	generic = ruleset(view, generic_parser, "gsurf-adblock-cosmetic-generic");
	specific = ruleset(view, specific_parser, "gsurf-adblock-cosmetic-specific");

	g_assert_cmpint(find_selector(generic, ".ad-banner"), >=, 0);
	/* A site exception becomes unless-domain on the generic rule. */
	i = find_selector(generic, ".sponsor");
	g_assert_cmpint(i, >=, 0);
	trigger = json_object_get_object_member(json_array_get_object_element(generic, i), "trigger");
	g_assert_true(array_has_string(json_object_get_array_member(trigger, "unless-domain"), "*site.example"));
	/* A generic exception removes the selector entirely. */
	g_assert_cmpint(find_selector(generic, ".everywhere-allowed"), ==, -1);
	/* $generichide: a trailing ignore rule for that site. */
	trigger = json_object_get_object_member(json_array_get_object_element(generic,
		json_array_get_length(generic) - 1), "trigger");
	g_assert_true(array_has_string(json_object_get_array_member(trigger, "if-domain"), "*nohide.example"));

	/* The excepted domain is removed from the specific rule. */
	i = find_selector(specific, ".site-ad");
	g_assert_cmpint(i, >=, 0);
	trigger = json_object_get_object_member(json_array_get_object_element(specific, i), "trigger");
	g_assert_true(array_has_string(json_object_get_array_member(trigger, "if-domain"), "*site.example"));
	g_assert_false(array_has_string(json_object_get_array_member(trigger, "if-domain"), "*other.example"));
	/* Entities need a top-URL regex. */
	i = find_selector(specific, ".entity-ad");
	g_assert_cmpint(i, >=, 0);
	trigger = json_object_get_object_member(json_array_get_object_element(specific, i), "trigger");
	g_assert_true(json_object_has_member(trigger, "if-top-url"));
}

/* $redirect / $removeparam through the module's request filter, including
 * exceptions, priorities, page-domain limits and the allowlist. */
static void
test_request_filter(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *yaml = NULL;
	gchar *out = NULL;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"||cdn.example/ads.js$script,redirect=noop.js\n"
		"||cdn.example/ads.js$script,redirect=noop.txt:5\n"
		"||cdn.example/gpt.js$script,redirect=googletagservices_gpt.js,domain=news.example\n"
		"||cdn.example/unknown.png$image,redirect=no-such-resource\n"
		"||cdn.example/kept.js$script,redirect=noop.js\n"
		"@@||cdn.example/kept.js$redirect\n"
		"$removeparam=utm_source\n"
		"$removeparam=/^fbclid=/\n"
		"@@||keepparams.example^$removeparam\n",
		"    whitelist: [\"mine.example\"]\n");
	manager = load_adblock(yaml);

	/* The higher-priority redirect wins. */
	g_assert_cmpint(filter_request(manager, "https://news.example/", "https://cdn.example/ads.js", &out),
		==, GSURF_FILTER_REDIRECT);
	g_assert_true(g_str_has_prefix(out, "data:text/plain;base64,"));
	g_clear_pointer(&out, g_free);

	/* domain= limits a redirect to its pages. */
	g_assert_cmpint(filter_request(manager, "https://news.example/", "https://cdn.example/gpt.js", &out),
		==, GSURF_FILTER_REDIRECT);
	g_assert_true(g_str_has_prefix(out, "data:text/javascript;base64,"));
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(filter_request(manager, "https://elsewhere.example/", "https://cdn.example/gpt.js", &out),
		==, GSURF_FILTER_ALLOW);
	g_assert_null(out);

	/* An unknown resource cannot be served, so the request is blocked. */
	g_assert_cmpint(filter_request(manager, "https://news.example/", "https://cdn.example/unknown.png", &out),
		==, GSURF_FILTER_BLOCK);
	/* An exception to the redirect takes the stand-in away, not the block
	 * (uBO: "does not affect blocking filters"). */
	g_assert_cmpint(filter_request(manager, "https://news.example/", "https://cdn.example/kept.js", &out),
		==, GSURF_FILTER_BLOCK);
	g_assert_null(out);

	/* removeparam: names and /regex/ specs; other parameters survive. */
	g_assert_cmpint(filter_request(manager, "https://news.example/",
		"https://shop.example/item?utm_source=x&id=7&fbclid=abc#top", &out), ==, GSURF_FILTER_REDIRECT);
	g_assert_cmpstr(out, ==, "https://shop.example/item?id=7#top");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(filter_request(manager, "https://news.example/",
		"https://keepparams.example/?utm_source=x", &out), ==, GSURF_FILTER_ALLOW);
	g_assert_cmpint(filter_request(manager, "https://news.example/",
		"https://shop.example/item?id=7", &out), ==, GSURF_FILTER_ALLOW);

	/* Nothing is rewritten on allowlisted sites. */
	g_assert_cmpint(filter_request(manager, "https://www.mine.example/",
		"https://cdn.example/ads.js", &out), ==, GSURF_FILTER_ALLOW);
}

/* "$redirect-rule=" only names the stand-in for a request some other
 * filter blocks; a plain exception lifts the block of "$redirect=", unless
 * that is $important. */
static void
test_redirect_rule_and_exceptions(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *yaml = NULL;
	const gchar *page = "https://news.example/";
	gchar *out = NULL;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"*$script,redirect-rule=noop.js,domain=news.example\n"
		"||cdn.example/both.js$script,redirect=noop.js\n"
		"||cdn.example/both.js$script,redirect-rule=noop.txt:9\n"
		"||cdn.example/lifted.js$script,redirect=noop.js\n"
		"@@||cdn.example/lifted.js$script\n"
		"||cdn.example/firm.js$script,redirect=noop.js,important\n"
		"@@||cdn.example/firm.js$script\n"
		"||cdn.example/typed.js$script,redirect=noop.js\n"
		"@@||cdn.example/typed.js$image\n", NULL);
	manager = load_adblock(yaml);

	/* Nothing blocks this script: it loads. */
	g_assert_cmpint(filter_request(manager, page, "https://cdn.example/app.js", &out),
		==, GSURF_FILTER_ALLOW);
	g_assert_null(out);
	/* Blocked by "$redirect=": the rule of higher priority names the stand-in. */
	g_assert_cmpint(filter_request(manager, page, "https://cdn.example/both.js", &out),
		==, GSURF_FILTER_REDIRECT);
	g_assert_true(g_str_has_prefix(out, "data:text/plain;base64,"));
	g_clear_pointer(&out, g_free);
	/* Exceptions. */
	g_assert_cmpint(filter_request(manager, page, "https://cdn.example/lifted.js", &out),
		==, GSURF_FILTER_ALLOW);
	g_assert_cmpint(filter_request(manager, page, "https://cdn.example/firm.js", &out),
		==, GSURF_FILTER_REDIRECT);
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(filter_request(manager, page, "https://cdn.example/typed.js", &out),
		==, GSURF_FILTER_REDIRECT);
	g_clear_pointer(&out, g_free);
}

/* With redirects off, "$redirect=" is a plain block and "$redirect-rule="
 * is nothing. */
static void
test_redirects_off(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = test_filter_view_new("https://news.example/");
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *yaml = NULL;
	JsonArray *rules;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"||cdn.example/a.js$script,redirect=noop.js\n"
		"||cdn.example/b.js$script,redirect-rule=noop.js\n", "    redirects: false\n");
	manager = load_adblock(yaml);
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	rules = ruleset(view, parser, "gsurf-adblock-net");
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?cdn\\.example/a\\.js", "block"), >=, 0);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?cdn\\.example/b\\.js", "block"), ==, -1);
}

/* The options start at the '$' an option name follows: the '$' of a regex
 * value (or of a path) does not. */
static void
test_option_split(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = test_filter_view_new("https://news.example/");
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *yaml = NULL;
	gchar *out = NULL;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"$removeparam=/^utm_[a-z]+=x$/\n"
		"||shop.example^$removeparam=/^ref=.*$/,~third-party\n"
		"||cdn.example/a$b/c\n", NULL);
	manager = load_adblock(yaml);
	g_assert_cmpint(filter_request(manager, "https://news.example/",
		"https://any.example/?utm_source=x&utm_id=xy&k=1", &out), ==, GSURF_FILTER_REDIRECT);
	g_assert_cmpstr(out, ==, "https://any.example/?utm_id=xy&k=1");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(filter_request(manager, "https://shop.example/",
		"https://shop.example/?ref=abc", &out), ==, GSURF_FILTER_REDIRECT);
	g_assert_cmpstr(out, ==, "https://shop.example/");
	g_clear_pointer(&out, g_free);
	g_assert_cmpint(filter_request(manager, "https://news.example/",
		"https://shop.example/?ref=abc", &out), ==, GSURF_FILTER_ALLOW);
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	g_assert_cmpint(find_rule(ruleset(view, parser, "gsurf-adblock-net"),
		"^[^:]+://([^/]+\\.)?cdn\\.example/a\\$b/c", "block"), >=, 0);
}

/* Which sites a cosmetic filter is left on: an exception covers the
 * subdomains of its site, and an excluded domain ("~a.com") is one for
 * every filter with the selector, in whatever order they come. */
static void
test_cosmetic_domains(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = test_filter_view_new("https://news.example/");
	g_autoptr(JsonParser) generic_parser = json_parser_new();
	g_autoptr(JsonParser) specific_parser = json_parser_new();
	g_autoptr(GVariant) all = NULL;
	g_autoptr(GVariant) adblock = NULL;
	g_autoptr(GVariant) page = NULL;
	g_autoptr(GVariant) cosmetic = NULL;
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *table = NULL;
	JsonArray *generic, *specific;
	JsonObject *trigger;
	JsonArray *unless;
	guint i, hits = 0;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"sub.site.example##.covered\n"
		"sub.site.example,other.example##.partly\n"
		"site.example#@#.covered\n"
		"site.example#@#.partly\n"
		"shop.brand.*##.entity\n"
		"brand.*#@#.entity\n"
		"google.*,~google.com##.mixed\n"
		"plain.example##.native\n"
		"unrelated.*#@#.native\n"
		"~a.example##.twice\n"
		"##.twice\n"
		"~b.example##.twice\n", NULL);
	manager = load_adblock(yaml);
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	generic = ruleset(view, generic_parser, "gsurf-adblock-cosmetic-generic");
	specific = ruleset(view, specific_parser, "gsurf-adblock-cosmetic-specific");

	g_assert_cmpint(find_selector(specific, ".covered"), ==, -1);
	g_assert_cmpint(find_selector(specific, ".entity"), ==, -1);
	i = (guint)find_selector(specific, ".partly");
	g_assert_cmpuint(i, <, json_array_get_length(specific));
	trigger = json_object_get_object_member(json_array_get_object_element(specific, i), "trigger");
	g_assert_cmpuint(json_array_get_length(json_object_get_array_member(trigger, "if-domain")), ==, 1);
	g_assert_true(array_has_string(json_object_get_array_member(trigger, "if-domain"),
		"*other.example"));

	/* An exception for other sites leaves a filter native. */
	g_assert_cmpint(find_selector(specific, ".native"), >=, 0);

	/* One generic rule that spares both excluded sites. */
	for (i = 0; i < json_array_get_length(generic); i++) {
		JsonObject *rule = json_array_get_object_element(generic, i);

		if (g_strcmp0(json_object_get_string_member_with_default(
		        json_object_get_object_member(rule, "action"), "selector", NULL), ".twice") != 0)
			continue;
		hits++;
		unless = json_object_get_array_member(
			json_object_get_object_member(rule, "trigger"), "unless-domain");
		g_assert_true(array_has_string(unless, "*a.example"));
		g_assert_true(array_has_string(unless, "*b.example"));
	}
	g_assert_cmpuint(hits, ==, 1);

	/* Entity with an exclusion: not native (it would hide on google.com),
	 * but in the web process's table when the extension was built. */
	g_assert_cmpint(find_selector(specific, ".mixed"), ==, -1);
	all = gsurf_web_process_extension_get_user_data();
	adblock = g_variant_lookup_value(all, "adblock", G_VARIANT_TYPE_VARDICT);
	if (adblock != NULL) {
		page = g_variant_lookup_value(adblock, "page", G_VARIANT_TYPE_VARDICT);
		g_assert_nonnull(page);
		cosmetic = g_variant_lookup_value(page, "cosmetic", G_VARIANT_TYPE("a(asass)"));
		table = g_variant_print(cosmetic, FALSE);
		g_assert_cmpstr(table, ==, "[(['google.*'], ['google.com'], '.mixed')]");
	}
	g_clear_object(&manager);
	gsurf_web_process_extension_unregister("adblock");
}

/* Does a ruleset switch everything off on pages of @domain ("*host")? */
static gboolean
site_is_ignored(JsonArray *rules, const gchar *domain)
{
	guint i;

	for (i = 0; i < json_array_get_length(rules); i++) {
		JsonObject *rule = json_array_get_object_element(rules, i);
		JsonObject *trigger = json_object_get_object_member(rule, "trigger");

		if (g_strcmp0(json_object_get_string_member(trigger, "url-filter"), ".*") == 0 &&
		    json_object_has_member(trigger, "if-domain") &&
		    array_has_string(json_object_get_array_member(trigger, "if-domain"), domain))
			return TRUE;
	}
	return FALSE;
}

/* The types of an exception: a negated one is every other sub-resource,
 * never the page, and "document" next to others keeps those. */
static void
test_exception_types(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = test_filter_view_new("https://news.example/");
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(JsonParser) generic_parser = json_parser_new();
	g_autofree gchar *yaml = NULL;
	JsonArray *rules, *generic;
	JsonObject *trigger;
	JsonArray *types;
	gint i;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"||cdn.example^\n"
		"##.ad\n"
		"@@||cdn.example^$~image\n"
		"@@||both.example^$script,document\n"
		"@@||page.example^$document\n"
		"@@*$ghide,domain=quiet.example\n", NULL);
	manager = load_adblock(yaml);
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	rules = ruleset(view, parser, "gsurf-adblock-net");

	g_assert_false(site_is_ignored(rules, "*cdn.example"));
	i = find_rule(rules, "^[^:]+://([^/]+\\.)?cdn\\.example[:/]", "ignore-previous-rules");
	g_assert_cmpint(i, >=, 0);
	trigger = json_object_get_object_member(json_array_get_object_element(rules, i), "trigger");
	types = json_object_get_array_member(trigger, "resource-type");
	g_assert_true(array_has_string(types, "script"));
	g_assert_false(array_has_string(types, "image"));

	g_assert_true(site_is_ignored(rules, "*both.example"));
	i = find_rule(rules, "^[^:]+://([^/]+\\.)?both\\.example[:/]", "ignore-previous-rules");
	g_assert_cmpint(i, >=, 0);
	trigger = json_object_get_object_member(json_array_get_object_element(rules, i), "trigger");
	types = json_object_get_array_member(trigger, "resource-type");
	g_assert_cmpuint(json_array_get_length(types), ==, 1);
	g_assert_true(array_has_string(types, "script"));

	/* "document" alone is no network exception for other pages. */
	g_assert_true(site_is_ignored(rules, "*page.example"));
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?page\\.example[:/]",
		"ignore-previous-rules"), ==, -1);

	/* A site switch that names its pages by domain= only is about them, not
	 * about every page. */
	generic = ruleset(view, generic_parser, "gsurf-adblock-cosmetic-generic");
	g_assert_true(site_is_ignored(generic, "*quiet.example"));
	for (i = 0; i < (gint)json_array_get_length(generic); i++) {
		trigger = json_object_get_object_member(
			json_array_get_object_element(generic, i), "trigger");
		g_assert_false(json_object_has_member(trigger, "if-top-url"));
	}
}

/* "@@...$document" switches off redirects and removeparam as well, by site
 * and by page URL. */
static void
test_document_exception_everywhere(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autofree gchar *yaml = NULL;
	gchar *out = NULL;

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"||cdn.example/ads.js$script,redirect=noop.js\n"
		"$removeparam=utm_source\n"
		"@@||off.example^$document\n"
		"@@||news.example/open/$document\n", NULL);
	manager = load_adblock(yaml);
	g_assert_cmpint(filter_request(manager, "https://www.off.example/", "https://cdn.example/ads.js",
		&out), ==, GSURF_FILTER_ALLOW);
	g_assert_cmpint(filter_request(manager, "https://off.example/",
		"https://shop.example/?utm_source=x", &out), ==, GSURF_FILTER_ALLOW);
	g_assert_cmpint(filter_request(manager, "https://news.example/open/1",
		"https://cdn.example/ads.js", &out), ==, GSURF_FILTER_ALLOW);
	g_assert_null(out);
	g_assert_cmpint(filter_request(manager, "https://news.example/closed/1",
		"https://cdn.example/ads.js", &out), ==, GSURF_FILTER_REDIRECT);
	g_clear_pointer(&out, g_free);
}

/* host_files: one rule per host, on the URL of the request; a host under a
 * blocked parent needs none; the whitelist names pages. */
static void
test_hosts_ruleset(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = test_filter_view_new("https://news.example/");
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GString) many = g_string_new(NULL);
	g_autofree gchar *dir = NULL;
	g_autofree gchar *hosts = NULL;
	g_autofree gchar *yaml = NULL;
	JsonArray *rules;
	guint i;

	if (!have_module())
		return;
	dir = g_dir_make_tmp("gsurf-adblock-XXXXXX", NULL);
	hosts = g_build_filename(dir, "hosts", NULL);
	g_assert_true(g_file_set_contents(hosts,
		"0.0.0.0 ads.example\n0.0.0.0 www.ads.example\ntrack-er.example.net\n", -1, NULL));
	yaml = g_strdup_printf("modules:\n  adblock:\n    enabled: true\n"
		"    host_files: [\"%s\"]\n    whitelist: [mine.example]\n", hosts);
	manager = load_adblock(yaml);
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	rules = ruleset(view, parser, "gsurf-adblock");
	g_assert_cmpuint(json_array_get_length(rules), ==, 3);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?ads\\.example[:/]", "block"), >=, 0);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?track-er\\.example\\.net[:/]", "block"),
		>=, 0);
	g_assert_true(site_is_ignored(rules, "*mine.example"));
	g_assert_cmpint(find_rule(rules, ".*", "ignore-previous-rules"), ==, 2);
	g_clear_object(&manager);

	/* More hosts than WebKit should compile: capped, and said so. */
	for (i = 0; i < 100007; i++)
		g_string_append_printf(many, "h%u.example\n", i);
	g_assert_true(g_file_set_contents(hosts, many->str, -1, NULL));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*requests to 7 of them are not blocked*");
	manager = load_adblock(yaml);
	g_test_assert_expected_messages();
	g_clear_object(&view);
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	g_assert_cmpuint(json_array_get_length(ruleset(view, parser, "gsurf-adblock")), ==, 100001);
	g_assert_cmpint(gsurf_module_manager_dispatch_before_navigate(manager, GSURF_VIEW(view),
		"https://h100006.example/"), ==, GSURF_POLICY_IGNORE);
	g_unlink(hosts);
	g_rmdir(dir);
}

/* Scriptlets and procedural cosmetics are compiled into the data the
 * module registers for its web-process extension, honouring exceptions
 * and the trusted-list gate. */
/* The runtime toggle (#508): switched off, the open views lose the
 * module's content filters and new web processes get no extension data;
 * switched on again, both come back. */
/* "!#if" nesting is bounded (#516): a line of 100000 "(" (or "!")
 * used to recurse once per character and overflow the stack while the
 * module configured. Too deep is false; normal nesting still works. */
/* /regex/ filters WebKit's parser would refuse -- and with them the
 * whole ruleset -- are dropped; a good one is kept (#519). */
static void
test_regex_filters(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *yaml = NULL;
	JsonArray *rules;
	guint i;
	static const gchar *const bad[] = {
		"ad(s", "ads)x", "()x", "*lead", "x**", "a(+)", "[]x", "a(?:b)", "a{2}", "a|b",
	};

	if (!have_module())
		return;
	yaml = yaml_with_filters(
		"/ad(s/\n/ads)x/\n/()x/\n/*lead/\n/x**/\n/a(+)/\n/[]x/\n"
		"/a(?:b)/\n/a{2}/\n/a|b/\n"
		"/good[0-9]+\\.example/\n", NULL);
	manager = load_adblock(yaml);
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	rules = ruleset(view, parser, "gsurf-adblock-net");
	g_assert_cmpint(find_rule(rules, "good[0-9]+\\.example", "block"), >=, 0);
	for (i = 0; i < G_N_ELEMENTS(bad); i++)
		g_assert_cmpint(find_rule(rules, bad[i], "block"), <, 0);
	/* every url-filter left compiles */
	for (i = 0; i < json_array_get_length(rules); i++) {
		JsonObject *trigger = json_object_get_object_member(
			json_array_get_object_element(rules, i), "trigger");
		g_autoptr(GRegex) re = g_regex_new(json_object_get_string_member(trigger, "url-filter"),
			G_REGEX_DEFAULT, G_REGEX_MATCH_DEFAULT, NULL);

		g_assert_nonnull(re);
	}
}

/* Content-filter files get distinct ids (#561): two files of one name in
 * different directories, and a user's net.json next to the compiled
 * "net" ruleset, all apply. */
static void
test_content_filter_ids(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-adblock-cf-XXXXXX", NULL);
	g_autofree gchar *a = g_build_filename(dir, "a", NULL);
	g_autofree gchar *b = g_build_filename(dir, "b", NULL);
	g_autofree gchar *fa = g_build_filename(a, "list.json", NULL);
	g_autofree gchar *fb = g_build_filename(b, "list.json", NULL);
	g_autofree gchar *fn = g_build_filename(dir, "net.json", NULL);
	g_autofree gchar *extra = NULL;
	g_autofree gchar *yaml = NULL;
	const gchar *rules = "[{\"trigger\":{\"url-filter\":\"x\"},\"action\":{\"type\":\"block\"}}]";

	if (!have_module())
		return;
	g_assert_cmpint(g_mkdir_with_parents(a, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(b, 0700), ==, 0);
	g_assert_true(g_file_set_contents(fa, rules, -1, NULL));
	g_assert_true(g_file_set_contents(fb, rules, -1, NULL));
	g_assert_true(g_file_set_contents(fn, rules, -1, NULL));
	extra = g_strdup_printf("    content_filters:\n      - \"%s\"\n      - \"%s\"\n"
		"      - \"%s\"\n", fa, fb, fn);
	yaml = yaml_with_filters("||ads.example^\n", extra);
	manager = load_adblock(yaml);
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	/* three files and the compiled network ruleset, four ids */
	g_assert_true(g_hash_table_contains(view->filters, "gsurf-adblock-net"));
	g_assert_cmpuint(g_hash_table_size(view->filters), >=, 4);
	g_unlink(fa);
	g_unlink(fb);
	g_unlink(fn);
	g_rmdir(a);
	g_rmdir(b);
	g_rmdir(dir);
}

static void
test_if_depth(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GString) filters = g_string_new(NULL);
	g_autofree gchar *yaml = NULL;
	JsonArray *rules;
	guint i;

	if (!have_module())
		return;
	g_string_append(filters, "!#if ");
	for (i = 0; i < 100000; i++)
		g_string_append_c(filters, '(');
	g_string_append(filters, "true\n||deep.example^\n!#endif\n!#if ");
	for (i = 0; i < 100000; i++)
		g_string_append_c(filters, '!');
	g_string_append(filters, "false\n||bang.example^\n!#endif\n"
		"!#if ((!(false) && (ext_ublock)))\n||shallow.example^\n!#endif\n");
	yaml = yaml_with_filters(filters->str, NULL);
	manager = load_adblock(yaml);
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	rules = ruleset(view, parser, "gsurf-adblock-net");
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?deep\\.example[:/]", "block"), <, 0);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?bang\\.example[:/]", "block"), <, 0);
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?shallow\\.example[:/]", "block"),
		>=, 0);
}

static void
test_runtime_toggle(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autoptr(GVariant) data = NULL;
	g_autoptr(GVariant) adblock = NULL;
	g_autofree gchar *yaml = NULL;
	gboolean had_webext;
	GsurfModule *module;

	if (!have_module())
		return;
	yaml = yaml_with_filters("||ads.example.com^\nexample.com##.ad\n", NULL);
	manager = load_adblock(yaml);
	module = gsurf_module_manager_get_module(manager, "adblock");
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	g_assert_cmpuint(g_hash_table_size(view->filters), >, 0);
	/* the extension data is there when the extension was built */
	data = gsurf_web_process_extension_get_user_data();
	adblock = g_variant_lookup_value(data, "adblock", G_VARIANT_TYPE_VARDICT);
	had_webext = adblock != NULL;
	g_clear_pointer(&adblock, g_variant_unref);
	g_clear_pointer(&data, g_variant_unref);

	/* off: no filters on the view, no extension data */
	g_assert_true(gsurf_module_manager_set_module_active(manager, module, FALSE));
	g_assert_cmpuint(g_hash_table_size(view->filters), ==, 0);
	data = gsurf_web_process_extension_get_user_data();
	adblock = g_variant_lookup_value(data, "adblock", G_VARIANT_TYPE_VARDICT);
	g_assert_null(adblock);
	g_clear_pointer(&data, g_variant_unref);
	/* and nothing new is filtered while off */
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	g_assert_cmpuint(g_hash_table_size(view->filters), ==, 0);

	/* on again: the open view is filtered again */
	g_assert_true(gsurf_module_manager_set_module_active(manager, module, TRUE));
	g_assert_cmpuint(g_hash_table_size(view->filters), >, 0);
	data = gsurf_web_process_extension_get_user_data();
	adblock = g_variant_lookup_value(data, "adblock", G_VARIANT_TYPE_VARDICT);
	g_assert_true((adblock != NULL) == had_webext);
	g_clear_object(&manager);
	gsurf_web_process_extension_unregister("adblock");
}

static void
test_web_process_data(void)
{
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(GVariant) all = NULL;
	g_autoptr(GVariant) adblock = NULL;
	g_autoptr(GVariant) page = NULL;
	g_autoptr(GVariant) scriptlets = NULL;
	g_autoptr(GVariant) cosmetic = NULL;
	g_autoptr(GString) calls = g_string_new(NULL);
	g_autoptr(GString) selectors = g_string_new(NULL);
	g_autofree gchar *yaml = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *untrusted = NULL;
	g_autofree gchar *list_yaml = NULL;
	g_autoptr(GError) error = NULL;
	GVariantDict dict;
	gsize i;

	if (!have_module())
		return;
	dir = g_dir_make_tmp("gsurf-adblock-XXXXXX", &error);
	g_assert_no_error(error);
	untrusted = g_build_filename(dir, "untrusted.txt", NULL);
	g_assert_true(g_file_set_contents(untrusted,
		"site.example##+js(trusted-set, foo, '{\"a\":1}')\n"
		"site.example##+js(aopr, fromUntrusted)\n", -1, &error));
	g_assert_no_error(error);
	list_yaml = g_strdup_printf("    filter_lists:\n      - \"%s\"\n", untrusted);
	yaml = yaml_with_filters(
		"site.example##+js(set, ads.enabled, false)\n"
		"site.example##+js(aopr, adblockDetector)\n"
		"sub.site.example#@#+js(aopr, adblockDetector)\n"
		"site.example##+js(nostif, adcheck, 1000)\n"
		"site.example#@#+js(nostif, adcheck, 1000)\n"
		"site.example##+js(no-such-scriptlet)\n"
		/* empty scriptlet calls name nothing: skipped, no crash (#500) */
		"site.example##+js()\n"
		"site.example##+js(  )\n"
		"site.example##.box:has-text(Sponsored)\n"
		"site.example##.panel:style(top: 0 !important)\n"
		"##.generic:has-text(x)\n", list_yaml);
	manager = load_adblock(yaml);

	all = gsurf_web_process_extension_get_user_data();
	g_variant_dict_init(&dict, all);
	adblock = g_variant_dict_lookup_value(&dict, "adblock", G_VARIANT_TYPE_VARDICT);
	g_variant_dict_clear(&dict);
	if (adblock == NULL) {
		/* Only registered when the extension was built next to the module. */
		g_test_skip("adblock web-process extension not built");
		return;
	}
	g_variant_dict_init(&dict, adblock);
	page = g_variant_dict_lookup_value(&dict, "page", G_VARIANT_TYPE_VARDICT);
	g_variant_dict_clear(&dict);
	g_assert_nonnull(page);
	g_variant_dict_init(&dict, page);
	scriptlets = g_variant_dict_lookup_value(&dict, "scriptlets", G_VARIANT_TYPE("a(asasss)"));
	cosmetic = g_variant_dict_lookup_value(&dict, "cosmetic", G_VARIANT_TYPE("a(asass)"));
	g_variant_dict_clear(&dict);
	g_assert_nonnull(scriptlets);
	g_assert_nonnull(cosmetic);

	for (i = 0; i < g_variant_n_children(scriptlets); i++) {
		g_autofree const gchar **neg = NULL;
		const gchar *call;

		g_variant_get_child(scriptlets, i, "(^a&s^a&s&s&s)", NULL, &neg, NULL, &call);
		g_string_append_printf(calls, "%s|%s\n", call,
			neg[0] != NULL ? neg[0] : "");
	}
	for (i = 0; i < g_variant_n_children(cosmetic); i++) {
		const gchar *sel;

		g_variant_get_child(cosmetic, i, "(^a&s^a&s&s)", NULL, NULL, &sel);
		g_string_append_printf(selectors, "%s\n", sel);
	}

	/* Aliases resolve to the library function, arguments become literals. */
	g_assert_nonnull(strstr(calls->str, "setConstant(\"ads.enabled\",\"false\")|\n"));
	/* A subdomain exception becomes a negated domain. */
	g_assert_nonnull(strstr(calls->str, "abortOnPropertyRead(\"adblockDetector\")|sub.site.example\n"));
	/* An exact-domain exception removes the scriptlet; unknown names and
	 * trusted-only scriptlets from untrusted lists are skipped, while
	 * ordinary scriptlets from those lists are kept. */
	g_assert_null(strstr(calls->str, "noSetTimeoutIf"));
	g_assert_null(strstr(calls->str, "trustedSetConstant"));
	g_assert_nonnull(strstr(calls->str, "abortOnPropertyRead(\"fromUntrusted\")"));

	/* Procedural and :style() filters go to the engine; generic procedural
	 * filters are refused, as uBO does. */
	g_assert_nonnull(strstr(selectors->str, ".box:has-text(Sponsored)\n"));
	g_assert_nonnull(strstr(selectors->str, ".panel:style(top: 0 !important)\n"));
	g_assert_null(strstr(selectors->str, ".generic"));

	g_unlink(untrusted);
	g_rmdir(dir);
	g_clear_object(&manager);
	gsurf_web_process_extension_unregister("adblock");
}

/* The core registry: one extension points at its own directory, several
 * get a link directory, and the init data is keyed by name. */
static void
test_web_process_registry(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-webext-XXXXXX", &error);
	g_autofree gchar *a = NULL;
	g_autofree gchar *b = NULL;
	g_autofree gchar *single = NULL;
	g_autofree gchar *links = NULL;
	g_autofree gchar *link = NULL;
	g_autoptr(GVariant) data = NULL;
	g_autofree gchar *value = NULL;

	g_assert_no_error(error);
	a = g_build_filename(dir, "a.so", NULL);
	b = g_build_filename(dir, "b.so", NULL);
	g_assert_true(g_file_set_contents(a, "", 0, NULL));
	g_assert_true(g_file_set_contents(b, "", 0, NULL));

	g_assert_null(gsurf_web_process_extension_get_directory());
	gsurf_web_process_extension_register("first", a, g_variant_new_string("one"));
	single = gsurf_web_process_extension_get_directory();
	g_assert_cmpstr(single, ==, dir);

	gsurf_web_process_extension_register("second", b, NULL);
	links = gsurf_web_process_extension_get_directory();
	g_assert_cmpstr(links, !=, dir);
	link = g_build_filename(links, "second-b.so", NULL);
	g_assert_true(g_file_test(link, G_FILE_TEST_IS_SYMLINK));

	/* Extensions without data are omitted from the dictionary. */
	data = gsurf_web_process_extension_get_user_data();
	g_assert_true(g_variant_lookup(data, "first", "s", &value));
	g_assert_cmpstr(value, ==, "one");
	g_assert_false(g_variant_lookup(data, "second", "s", NULL));

	gsurf_web_process_extension_unregister("first");
	gsurf_web_process_extension_unregister("second");
	g_assert_null(gsurf_web_process_extension_get_directory());
	g_unlink(link);
	g_rmdir(links);
	g_unlink(a);
	g_unlink(b);
	g_rmdir(dir);
}

/* Options set from C, as a config.c does (config->modules.adblock): a
 * hosts file, a whitelist and a filter_lists entry, honoured like YAML. */
static void
test_c_config(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(TestFilterView) view = NULL;
	g_autoptr(TestFilterView) page = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *so = module_so_path();
	g_autofree gchar *dir = NULL;
	g_autofree gchar *hosts = NULL;
	g_autofree gchar *list = NULL;
	GsurfAdblockConfig *opts = &config->modules.adblock;
	JsonArray *rules;

	if (!have_module())
		return;
	dir = g_dir_make_tmp("gsurf-adblock-XXXXXX", &error);
	g_assert_no_error(error);
	hosts = g_build_filename(dir, "hosts", NULL);
	list = g_build_filename(dir, "list.txt", NULL);
	g_assert_true(g_file_set_contents(hosts, "0.0.0.0 bad.example\n", -1, NULL));
	g_assert_true(g_file_set_contents(list, "||ads.example.com^\n", -1, NULL));

	opts->enabled = TRUE;
	GSURF_CONFIG_SET_STRV(opts->host_files, ((const gchar *[]){ hosts, NULL }));
	GSURF_CONFIG_SET_STRV(opts->whitelist, ((const gchar *[]){ "mine.example", NULL }));
	g_ptr_array_add(opts->filter_lists, gsurf_adblock_config_filter_list_new(list, FALSE));
	opts->cosmetic = FALSE;

	manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(manager, config);
	g_assert_nonnull(gsurf_module_manager_load_module(manager, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(manager);

	/* The hosts file vetoes navigation; the list's rule is compiled. */
	page = test_filter_view_new("https://news.example/");
	g_assert_cmpint(gsurf_module_manager_dispatch_before_navigate(manager, GSURF_VIEW(page),
		"https://bad.example/"), ==, GSURF_POLICY_IGNORE);
	g_assert_cmpint(gsurf_module_manager_dispatch_before_navigate(manager, GSURF_VIEW(page),
		"https://good.example/"), ==, GSURF_POLICY_USE);
	view = test_filter_view_new("https://news.example/");
	gsurf_module_manager_dispatch_inject_scripts(manager, GSURF_VIEW(view), NULL);
	g_assert_nonnull(g_hash_table_lookup(view->filters, "gsurf-adblock"));
	rules = ruleset(view, parser, "gsurf-adblock-net");
	g_assert_cmpint(find_rule(rules, "^[^:]+://([^/]+\\.)?ads\\.example\\.com[:/]", "block"),
		>=, 0);

	g_assert_cmpint(g_unlink(hosts), ==, 0);
	g_assert_cmpint(g_unlink(list), ==, 0);
	g_assert_cmpint(g_rmdir(dir), ==, 0);
}

/* `filter_lists:` entries, short and long, load into the struct and read
 * back as JSON (what `gsurfctl config get modules.adblock` shows). */
static void
test_filter_lists_round_trip(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfConfig) copy = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *json = NULL;
	g_autofree gchar *copy_json = NULL;
	GsurfAdblockConfigFilterList *entry;
	JsonArray *lists;
	JsonObject *second;

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  adblock:\n    filter_lists:\n"
		"      - a.txt\n"
		"      - { path: b.txt, trusted: true }\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(config->modules.adblock.filter_lists->len, ==, 2);
	entry = g_ptr_array_index(config->modules.adblock.filter_lists, 0);
	g_assert_cmpstr(entry->path, ==, "a.txt");
	g_assert_false(entry->trusted);
	entry = g_ptr_array_index(config->modules.adblock.filter_lists, 1);
	g_assert_cmpstr(entry->path, ==, "b.txt");
	g_assert_true(entry->trusted);

	json = gsurf_config_dup_module_json(config, "adblock");
	g_assert_true(json_parser_load_from_data(parser, json, -1, NULL));
	lists = json_object_get_array_member(json_node_get_object(json_parser_get_root(parser)),
		"filter_lists");
	g_assert_cmpuint(json_array_get_length(lists), ==, 2);
	second = json_array_get_object_element(lists, 1);
	g_assert_cmpstr(json_object_get_string_member(second, "path"), ==, "b.txt");
	g_assert_true(json_object_get_boolean_member(second, "trusted"));

	/* The same entries built from C read back the same. */
	g_ptr_array_add(copy->modules.adblock.filter_lists,
		gsurf_adblock_config_filter_list_new("a.txt", FALSE));
	g_ptr_array_add(copy->modules.adblock.filter_lists,
		gsurf_adblock_config_filter_list_new("b.txt", TRUE));
	copy_json = gsurf_config_dup_module_json(copy, "adblock");
	g_assert_cmpstr(copy_json, ==, json);
}

/* Evaluates the adblock scriptlet helpers (modules/adblock/js/
 * scriptlets.js, run from the source root) and then @expression in a
 * bare JavaScriptCore context; returns the result as a string. */
static gchar *
eval_scriptlets(const gchar *expression)
{
	g_autoptr(JSCContext) ctx = jsc_context_new();
	g_autoptr(JSCValue) value = NULL;
	g_autoptr(JSCException) exception = NULL;
	g_autofree gchar *source = NULL;

	g_assert_true(g_file_get_contents("modules/adblock/js/scriptlets.js", &source, NULL,
		NULL));
	value = jsc_context_evaluate(ctx, source, -1);
	g_clear_object(&value);
	value = jsc_context_evaluate(ctx, expression, -1);
	exception = jsc_context_get_exception(ctx);
	if (exception != NULL)
		g_error("%s: %s", expression, jsc_exception_get_message(exception));
	return jsc_value_to_string(value);
}

/* A /re/g or /re/y pattern matches every time, not every other time
 * (#585: test() kept lastIndex between calls). */
static void
test_pattern_stateless(void)
{
	g_autofree gchar *g = eval_scriptlets(
		"var r = gsurfPattern('/ad/g'); [r.test('ad'), r.test('ad'), r.test('ad')].join()");
	g_autofree gchar *y = eval_scriptlets(
		"var r = gsurfPattern('/ad/y'); [r.test('ad'), r.test('ad')].join()");
	g_autofree gchar *flags = eval_scriptlets("gsurfPattern('/ad/gimy').flags");
	g_autofree gchar *asked = eval_scriptlets("gsurfPattern('/ad/i', 'gi').flags");

	g_assert_cmpstr(g, ==, "true,true,true");
	g_assert_cmpstr(y, ==, "true,true");
	g_assert_cmpstr(flags, ==, "im");
	/* a caller asking for g (a global replace) still gets it */
	g_assert_cmpstr(asked, ==, "gi");
}

/* trusted-set-cookie's offset makes a persistent cookie (#586: it was
 * ignored, every cookie a session one). document.cookie is stubbed to
 * record what is written. */
static void
test_trusted_cookie_offset(void)
{
	const gchar *stub =
		"var written = []; var document = {};"
		"Object.defineProperty(document, 'cookie', {get: function () { return ''; },"
		" set: function (v) { written.push(v); }});";
	g_autofree gchar *day = NULL;
	g_autofree gchar *secs = NULL;
	g_autofree gchar *none = NULL;
	g_autofree gchar *expr = NULL;

	expr = g_strconcat(stub, "var t0 = Date.now(); trustedSetCookie('c', 'v', '1day');"
		"var m = /; expires=([^;]+)/.exec(written[0]);"
		"var d = m ? Date.parse(m[1]) - t0 : -1;"
		"String(d > 86390000 && d < 86410000)", NULL);
	day = eval_scriptlets(expr);
	g_free(expr);
	expr = g_strconcat(stub, "var t0 = Date.now(); trustedSetCookie('c', 'v', '3600', 'none');"
		"var m = /; expires=([^;]+)/.exec(written[0]);"
		"var d = m ? Date.parse(m[1]) - t0 : -1;"
		"String(d > 3590000 && d < 3610000 && written[0].indexOf('path') < 0)", NULL);
	secs = eval_scriptlets(expr);
	g_free(expr);
	expr = g_strconcat(stub, "trustedSetCookie('c', 'v'); trustedSetCookie('d', 'v', 'bogus');"
		"written.join('|')", NULL);
	none = eval_scriptlets(expr);

	g_assert_cmpstr(day, ==, "true");
	g_assert_cmpstr(secs, ==, "true");
	g_assert_cmpstr(none, ==, "c=v; path=/|d=v; path=/");
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
	g_test_add_func("/gsurf/adblock/network-rules", test_network_rules);
	g_test_add_func("/gsurf/adblock/cosmetic-rules", test_cosmetic_rules);
	g_test_add_func("/gsurf/adblock/request-filter", test_request_filter);
	g_test_add_func("/gsurf/adblock/redirect-rule-and-exceptions", test_redirect_rule_and_exceptions);
	g_test_add_func("/gsurf/adblock/redirects-off", test_redirects_off);
	g_test_add_func("/gsurf/adblock/exception-types", test_exception_types);
	g_test_add_func("/gsurf/adblock/document-exception-everywhere", test_document_exception_everywhere);
	g_test_add_func("/gsurf/adblock/option-split", test_option_split);
	g_test_add_func("/gsurf/adblock/cosmetic-domains", test_cosmetic_domains);
	g_test_add_func("/gsurf/adblock/hosts-ruleset", test_hosts_ruleset);
	g_test_add_func("/gsurf/adblock/web-process-data", test_web_process_data);
	g_test_add_func("/gsurf/adblock/web-process-registry", test_web_process_registry);
	g_test_add_func("/gsurf/adblock/c-config", test_c_config);
	g_test_add_func("/gsurf/adblock/filter-lists-round-trip", test_filter_lists_round_trip);
	g_test_add_func("/gsurf/adblock/runtime-toggle", test_runtime_toggle);
	g_test_add_func("/gsurf/adblock/if-depth", test_if_depth);
	g_test_add_func("/gsurf/adblock/content-filter-ids", test_content_filter_ids);
	g_test_add_func("/gsurf/adblock/regex-filters", test_regex_filters);
	g_test_add_func("/gsurf/adblock/scriptlets/pattern-stateless", test_pattern_stateless);
	g_test_add_func("/gsurf/adblock/scriptlets/trusted-cookie-offset", test_trusted_cookie_offset);
	return g_test_run();
}
