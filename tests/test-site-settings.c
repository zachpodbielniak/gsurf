/*
 * test-site-settings.c - Per-site settings (GsurfSiteSettings), headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Without a toolkit or a web engine:
 *
 *  1. keys and values: the key list, value and pattern normalization,
 *     "*.domain" matching;
 *  2. the layers: config (`sites:`, YAML and C) < site < session, the
 *     most specific pattern within a layer, sources;
 *  3. the file: written on a change (0600 in a 0700 directory, nothing
 *     else left behind), read back, bad entries skipped with a warning,
 *     loose permissions reported, an unreadable file kept as .bad;
 *  4. memory only: an ephemeral store, temporary (session) choices;
 *  5. the changed signal; zoom through the zoom store;
 *  6. applying: engine switches and user agents (presets), over the
 *     uri_params module (the store wins), describe() and its sources, the
 *     query-default signal;
 *  7. permissions: geolocation / notifications answered before the
 *     modules;
 *  8. the dark_mode module: the old sites.yaml migrated once, toggling
 *     writes the store, the page state carries the site rules;
 *  9. the commands: site-settings (RET cycles, d resets, the list
 *     follows), site-toggle-javascript / -images, site-settings-reset,
 *     site-settings-list, list keys in the minibuffer;
 * 10. the control methods site.get / site.set / site.reset / site.list.
 * The engine side (a page without scripts, images off, zoom, dark mode,
 * user agent) is test-site-settings-webkit.c.
 */

#include <gsurf.h>
#include <unistd.h>
#include <control/gsurf-control.h>
#include <gdk/gdk.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

#include "test-util.h"

static gchar *tmp_root;

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

/* A fresh directory under the test root. */
static gchar *
fresh_dir(const gchar *name)
{
	static guint n = 0;
	g_autofree gchar *leaf = g_strdup_printf("%s-%u", name, ++n);

	return g_build_filename(tmp_root, leaf, NULL);
}

/* A config with @yaml loaded (asserting it parses). */
static GsurfConfig *
config_with(const gchar *yaml)
{
	GsurfConfig *config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	if (yaml != NULL)
		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	return config;
}

/* The file's mode bits. */
static guint
mode_of(const gchar *path)
{
	struct stat st;

	g_assert_cmpint(g_stat(path, &st), ==, 0);
	return st.st_mode & 0777;
}

/* --- A headless view with a URI, a zoom and a reload count --- */

typedef struct {
	GsurfView  parent;
	gchar     *uri;
	gdouble    zoom;
	guint      reloads;
} SiteView;
typedef struct { GsurfViewClass parent; } SiteViewClass;

GType site_view_get_type(void);
G_DEFINE_TYPE(SiteView, site_view, GSURF_TYPE_VIEW)

static const gchar *
site_view_get_uri(GsurfView *view)
{
	return ((SiteView *)view)->uri;
}

static void
site_view_set_zoom(GsurfView *view, gdouble level)
{
	((SiteView *)view)->zoom = level;
}

static gdouble
site_view_get_zoom(GsurfView *view)
{
	return ((SiteView *)view)->zoom;
}

static void
site_view_reload(GsurfView *view, gboolean bypass)
{
	(void)bypass;
	((SiteView *)view)->reloads++;
}

static gboolean
site_view_discard(GsurfView *view, GError **error)
{
	(void)view;
	(void)error;
	return TRUE;
}

static gboolean
site_view_undiscard(GsurfView *view, gboolean load)
{
	(void)view;
	(void)load;
	return TRUE;
}

static void
site_view_finalize(GObject *object)
{
	g_free(((SiteView *)object)->uri);
	G_OBJECT_CLASS(site_view_parent_class)->finalize(object);
}

static void
site_view_class_init(SiteViewClass *klass)
{
	GsurfViewClass *view_class = GSURF_VIEW_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = site_view_finalize;
	view_class->get_uri = site_view_get_uri;
	view_class->set_zoom_level = site_view_set_zoom;
	view_class->get_zoom_level = site_view_get_zoom;
	view_class->reload = site_view_reload;
	view_class->discard = site_view_discard;
	view_class->undiscard = site_view_undiscard;
}

static void
site_view_init(SiteView *self)
{
	self->zoom = 1.0;
}

static GsurfView *
view_at(const gchar *uri)
{
	SiteView *view = g_object_new(site_view_get_type(), NULL);

	view->uri = g_strdup(uri);
	/* The page is there, not only on its way. */
	gsurf_view_emit_load_changed(GSURF_VIEW(view), GSURF_LOAD_COMMITTED);
	return GSURF_VIEW(view);
}

/* --- A prompt provider that keeps what it is shown --- */

#define TEST_TYPE_PROMPT (test_prompt_get_type())
G_DECLARE_FINAL_TYPE(TestPrompt, test_prompt, TEST, PROMPT, GObject)

struct _TestPrompt
{
	GObject             parent_instance;
	GsurfPromptRequest *request;    /* the last read, left open */
	GPtrArray          *messages;   /* gchar* */
};

static void test_prompt_iface_init(GsurfPromptProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestPrompt, test_prompt, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_prompt_iface_init))

static gboolean
prompt_read(GsurfPromptProvider *p, GsurfWindow *window, GsurfPromptRequest *request)
{
	(void)window;
	g_set_object(&TEST_PROMPT(p)->request, request);
	return TRUE;
}

static gboolean
prompt_echo(GsurfPromptProvider *p, GsurfWindow *window, const gchar *sequence,
            GPtrArray *continuations)
{
	(void)p;
	(void)window;
	(void)sequence;
	(void)continuations;
	return TRUE;
}

static gboolean
prompt_message(GsurfPromptProvider *p, GsurfWindow *window, const gchar *text)
{
	(void)window;
	g_ptr_array_add(TEST_PROMPT(p)->messages, g_strdup(text));
	return TRUE;
}

static void
test_prompt_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->read = prompt_read;
	iface->echo = prompt_echo;
	iface->message = prompt_message;
}

static void
test_prompt_finalize(GObject *object)
{
	TestPrompt *self = TEST_PROMPT(object);

	g_clear_object(&self->request);
	g_ptr_array_unref(self->messages);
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

/* The last message, or "". */
static const gchar *
last_message(TestPrompt *prompt)
{
	if (prompt->messages->len == 0)
		return "";
	return g_ptr_array_index(prompt->messages, prompt->messages->len - 1);
}

/* Press canonical @k ("RET", "d") in @mb. */
static void
key(GsurfMinibuffer *mb, const gchar *k)
{
	guint keyval = 0, mods = 0;

	g_assert_true(gsurf_keyseq_key_to_event(k, &keyval, &mods));
	g_assert_true(gsurf_minibuffer_handle_key(mb, keyval, mods));
}

/* The detail of the candidate whose value is @value in @req. */
static gchar *
detail_of(GsurfPromptRequest *req, const gchar *value)
{
	g_autoptr(GPtrArray) cands = gsurf_prompt_request_get_candidates(req, NULL);
	guint i;

	for (i = 0; i < cands->len; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(cands, i);

		if (g_strcmp0(c->value, value) == 0)
			return g_strdup(c->detail);
	}
	return NULL;
}

/* The path of a built module, or NULL (test skipped) when not built. */
static gchar *
module_so(const gchar *name)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);
	g_autofree gchar *file = g_strconcat(name, ".so", NULL);
	gchar *path = g_build_filename(dir, "modules", file, NULL);

	if (!g_file_test(path, G_FILE_TEST_EXISTS)) {
		g_test_skip("the module is not built");
		g_free(path);
		return NULL;
	}
	return path;
}

/* ------------------------------------------------------------------ */
/* 1. Keys and values                                                  */
/* ------------------------------------------------------------------ */

static void
test_keys(void)
{
	const gchar *const *keys = gsurf_site_settings_list_keys();
	const gchar *const expected[] = {
		"javascript", "images", "webgl", "webaudio", "media_stream", "webrtc",
		"caret_browsing", "user_agent", "zoom", "dark_mode", "autoplay", "muted", "reader",
		"reader_theme", "notifications", "geolocation", NULL
	};
	guint i;

	g_assert_cmpuint(g_strv_length((gchar **)keys), ==, g_strv_length((gchar **)expected));
	for (i = 0; expected[i] != NULL; i++) {
		g_assert_cmpstr(keys[i], ==, expected[i]);
		g_assert_true(gsurf_site_settings_key_is_valid(keys[i]));
		g_assert_nonnull(gsurf_site_settings_key_get_description(keys[i]));
	}
	g_assert_false(gsurf_site_settings_key_is_valid("plugins_please"));
	g_assert_false(gsurf_site_settings_key_is_valid(NULL));
	g_assert_null(gsurf_site_settings_key_get_description("nope"));

	/* Reload: what the page sees only when it loads again. */
	g_assert_true(gsurf_site_settings_key_needs_reload("javascript"));
	g_assert_true(gsurf_site_settings_key_needs_reload("user_agent"));
	g_assert_true(gsurf_site_settings_key_needs_reload("autoplay"));
	g_assert_false(gsurf_site_settings_key_needs_reload("zoom"));
	g_assert_false(gsurf_site_settings_key_needs_reload("dark_mode"));
	g_assert_false(gsurf_site_settings_key_needs_reload("geolocation"));

	/* Choices. */
	g_assert_cmpstr(gsurf_site_settings_key_get_choices("images")[0], ==, "true");
	g_assert_cmpstr(gsurf_site_settings_key_get_choices("autoplay")[1], ==, "no-sound");
	g_assert_cmpstr(gsurf_site_settings_key_get_choices("geolocation")[2], ==, "ask");
	g_assert_null(gsurf_site_settings_key_get_choices("zoom"));
	g_assert_null(gsurf_site_settings_key_get_choices("user_agent"));
	g_assert_true(gsurf_site_settings_key_is_boolean("dark_mode"));
	g_assert_false(gsurf_site_settings_key_is_boolean("autoplay"));
	g_assert_cmpstr(gsurf_site_setting_source_to_string(GSURF_SITE_SETTING_SOURCE_SESSION), ==,
		"session");
	g_assert_true(G_TYPE_IS_ENUM(GSURF_TYPE_SITE_SETTING_SOURCE));
}

/* Normalized "true"/"false", lowercased choices, two-decimal zoom; the
 * rest refused with a message naming the problem. */
static void
test_values(void)
{
	static const struct { const gchar *key, *in, *out; } good[] = {
		{ "javascript", "off", "false" }, { "javascript", "YES", "true" },
		{ "images", "0", "false" }, { "dark_mode", "on", "true" },
		{ "autoplay", "No-Sound", "no-sound" }, { "notifications", " ask ", "ask" },
		{ "zoom", "1.2", "1.20" }, { "zoom", "0.1", "0.10" },
		{ "user_agent", "Mozilla/5.0 (X11) test", "Mozilla/5.0 (X11) test" },
		{ "user_agent", "mobile", "mobile" },
		{ "reader_theme", "catppuccin-mocha", "catppuccin-mocha" },
	};
	static const struct { const gchar *key, *in, *says; } bad[] = {
		{ "javascript", "maybe", "not true or false" },
		{ "autoplay", "loud", "not one of allow, no-sound, deny" },
		{ "geolocation", "sometimes", "not one of allow, deny, ask" },
		{ "zoom", "11", "not a level" }, { "zoom", "abc", "not a level" },
		{ "zoom", "nan", "not a level" },
		{ "user_agent", "bad\nagent", "control characters" },
		{ "reader_theme", "dark; color: red", "not a theme name" },
		{ "unknown", "x", "not a site setting" },
		{ "javascript", "", "a value is needed" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(good); i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *v = gsurf_site_settings_normalize_value(good[i].key, good[i].in,
			&error);

		g_assert_no_error(error);
		g_assert_cmpstr(v, ==, good[i].out);
	}
	for (i = 0; i < G_N_ELEMENTS(bad); i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *v = gsurf_site_settings_normalize_value(bad[i].key, bad[i].in,
			&error);

		g_assert_null(v);
		g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
		if (strstr(error->message, bad[i].says) == NULL)
			g_error("%s=%s: '%s' does not say '%s'", bad[i].key, bad[i].in, error->message,
				bad[i].says);
	}
}

/* Patterns: hosts and "*.domain", lowercased; nothing with a scheme, a
 * path, a port or a stray wildcard. "*.example.org" covers the domain
 * itself and every subdomain, never a lookalike. */
static void
test_patterns(void)
{
	static const struct { const gchar *in, *out; } good[] = {
		{ "Example.ORG", "example.org" }, { "example.org.", "example.org" },
		{ "*.Example.org", "*.example.org" }, { "[::1]", "::1" }, { "localhost", "localhost" },
		{ "127.0.0.1", "127.0.0.1" },
	};
	static const gchar *const bad[] = {
		"", "*.", "*", "https://example.org", "example.org/path", "a b", "*.*.org",
		"exa*mple.org", "example.org:8080x/", NULL
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(good); i++) {
		g_autofree gchar *p = gsurf_site_settings_normalize_pattern(good[i].in);

		g_assert_cmpstr(p, ==, good[i].out);
	}
	for (i = 0; bad[i] != NULL; i++) {
		g_autofree gchar *p = gsurf_site_settings_normalize_pattern(bad[i]);

		if (p != NULL)
			g_error("'%s' was taken as '%s'", bad[i], p);
	}
	g_assert_null(gsurf_site_settings_normalize_pattern(NULL));

	g_assert_true(gsurf_site_settings_pattern_matches("example.org", "example.org"));
	g_assert_false(gsurf_site_settings_pattern_matches("example.org", "www.example.org"));
	g_assert_true(gsurf_site_settings_pattern_matches("*.example.org", "example.org"));
	g_assert_true(gsurf_site_settings_pattern_matches("*.example.org", "a.b.example.org"));
	g_assert_false(gsurf_site_settings_pattern_matches("*.example.org", "badexample.org"));
	g_assert_false(gsurf_site_settings_pattern_matches("*.example.org", "example.org.evil"));
	g_assert_false(gsurf_site_settings_pattern_matches("*.example.org", NULL));

	/* The site of a URI: the zoom store's rule. */
	{
		g_autofree gchar *site = gsurf_site_settings_site_for_uri("https://WWW.Example.org:8443/x");

		g_assert_cmpstr(site, ==, "www.example.org");
		g_assert_null(gsurf_site_settings_site_for_uri("about:blank"));
		g_assert_null(gsurf_site_settings_site_for_uri("file:///etc/hosts"));
	}
}

/* ------------------------------------------------------------------ */
/* 2. Layers                                                           */
/* ------------------------------------------------------------------ */

/* Runtime beats config, the session beats both; within a layer the most
 * specific pattern that sets the key wins, but a layer always beats the
 * one below (a runtime "*.example.org" over a config "www.example.org"). */
static void
test_precedence(void)
{
	g_autoptr(GsurfConfig) config = config_with(
		"sites:\n"
		"  '*.example.org':\n    javascript: false\n    images: false\n    zoom: 1.5\n"
		"  www.example.org:\n    images: true\n    webgl: off\n"
		"  '*.shop.example.org':\n    javascript: true\n");
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GError) error = NULL;
	GsurfSiteSettingSource source;
	gchar *v;
	gboolean b;

	gsurf_site_settings_set_config(store, config);

	/* 1. Config only: the most specific pattern per key. */
	v = gsurf_site_settings_lookup(store, "www.example.org", "javascript", &source);
	g_assert_cmpstr(v, ==, "false");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_CONFIG);
	g_free(v);
	v = gsurf_site_settings_lookup(store, "www.example.org", "images", NULL);
	g_assert_cmpstr(v, ==, "true");    /* the host beats *.example.org */
	g_free(v);
	v = gsurf_site_settings_lookup(store, "example.org", "images", NULL);
	g_assert_cmpstr(v, ==, "false");   /* *.example.org covers the domain */
	g_free(v);
	v = gsurf_site_settings_lookup(store, "a.shop.example.org", "javascript", NULL);
	g_assert_cmpstr(v, ==, "true");    /* the longer domain wins */
	g_free(v);
	g_assert_null(gsurf_site_settings_lookup(store, "example.com", "javascript", &source));
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_DEFAULT);
	g_assert_null(gsurf_site_settings_lookup(store, NULL, "javascript", NULL));
	g_assert_null(gsurf_site_settings_lookup(store, "example.org", "nope", NULL));

	/* 2. A runtime domain choice beats the config's host. */
	g_assert_true(gsurf_site_settings_set(store, "*.example.org", "images", "false", &error));
	g_assert_no_error(error);
	v = gsurf_site_settings_lookup(store, "www.example.org", "images", &source);
	g_assert_cmpstr(v, ==, "false");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SITE);
	g_free(v);

	/* 3. The session beats the site layer. */
	g_assert_true(gsurf_site_settings_set_full(store, "www.example.org", "images", "on", TRUE,
		&error));
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "www.example.org", "images", &b));
	g_assert_true(b);
	v = gsurf_site_settings_lookup(store, "www.example.org", "images", &source);
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SESSION);
	g_free(v);

	/* 4. NULL forgets both choices of that pattern. */
	g_assert_true(gsurf_site_settings_set(store, "www.example.org", "images", NULL, &error));
	v = gsurf_site_settings_lookup(store, "www.example.org", "images", &source);
	g_assert_cmpstr(v, ==, "false");   /* the runtime *.example.org again */
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SITE);
	g_free(v);

	/* 5. Rules in precedence order: site, then config by specificity. */
	{
		g_autoptr(GPtrArray) rules = gsurf_site_settings_list_rules(store, "images");
		GsurfSiteSettingsRule *r;

		g_assert_cmpuint(rules->len, ==, 3);
		r = g_ptr_array_index(rules, 0);
		g_assert_cmpstr(r->pattern, ==, "*.example.org");
		g_assert_cmpint(r->source, ==, GSURF_SITE_SETTING_SOURCE_SITE);
		r = g_ptr_array_index(rules, 1);
		g_assert_cmpstr(r->pattern, ==, "www.example.org");
		g_assert_cmpint(r->source, ==, GSURF_SITE_SETTING_SOURCE_CONFIG);
		r = g_ptr_array_index(rules, 2);
		g_assert_cmpstr(r->pattern, ==, "*.example.org");
		g_assert_cmpstr(r->value, ==, "false");
	}

	/* 6. Errors leave the store alone. */
	g_assert_false(gsurf_site_settings_set(store, "https://x/", "images", "false", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_site_settings_set(store, "x.org", "nope", "false", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_site_settings_set(store, "x.org", "images", "sometimes", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(gsurf_site_settings_lookup(store, "x.org", "images", NULL));
}

/* `sites:` from YAML documents merge per key; null removes; bad entries
 * are reported and skipped; gsurf_config_set_site() is the C side; a
 * reload carries the section over. */
static void
test_config_section(void)
{
	g_autoptr(GsurfConfig) config = config_with(
		"sites:\n  example.org:\n    javascript: false\n    images: false\n");
	g_autoptr(GsurfConfig) fresh = NULL;
	GHashTable *keys;

	/* 1. A second document merges per key; null removes one. */
	g_assert_true(gsurf_config_load_from_data(config,
		"sites:\n  example.org:\n    images: ~\n    zoom: 1.25\n", -1, NULL));
	keys = g_hash_table_lookup(config->sites, "example.org");
	g_assert_nonnull(keys);
	g_assert_cmpstr(g_hash_table_lookup(keys, "javascript"), ==, "false");
	g_assert_null(g_hash_table_lookup(keys, "images"));
	g_assert_cmpstr(g_hash_table_lookup(keys, "zoom"), ==, "1.25");

	/* 2. Bad input: warned, skipped. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*sites: 'https://bad/' is not a host or *.domain*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*sites.example.com: unknown setting 'plugins'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*sites.example.com: javascript: 'maybe' is not true or false*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*sites.list.org: expected a mapping of settings*");
	g_assert_true(gsurf_config_load_from_data(config,
		"sites:\n"
		"  'https://bad/':\n    javascript: false\n"
		"  example.com:\n    plugins: true\n    javascript: maybe\n    images: off\n"
		"  list.org: [1, 2]\n", -1, NULL));
	g_test_assert_expected_messages();
	keys = g_hash_table_lookup(config->sites, "example.com");
	g_assert_cmpuint(g_hash_table_size(keys), ==, 1);
	g_assert_cmpstr(g_hash_table_lookup(keys, "images"), ==, "false");

	/* 3. From C. */
	g_assert_true(gsurf_config_set_site(config, "*.Example.net", "dark_mode", "on"));
	g_assert_cmpstr(g_hash_table_lookup(g_hash_table_lookup(config->sites, "*.example.net"),
		"dark_mode"), ==, "true");
	g_assert_true(gsurf_config_set_site(config, "*.example.net", "dark_mode", NULL));
	g_assert_null(g_hash_table_lookup(config->sites, "*.example.net"));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*sites.x.org: zoom: '99'*");
	g_assert_false(gsurf_config_set_site(config, "x.org", "zoom", "99"));
	g_test_assert_expected_messages();

	/* 4. A reload carries the new section. */
	fresh = gsurf_config_new();
	gsurf_config_reload_from(fresh, config);
	g_assert_true(fresh->sites == config->sites);
}

/* ------------------------------------------------------------------ */
/* 3. The file                                                         */
/* ------------------------------------------------------------------ */

static void
test_file(void)
{
	g_autofree gchar *dir = fresh_dir("file");
	g_autofree gchar *data = g_build_filename(dir, "data", NULL);
	g_autofree gchar *path = g_build_filename(data, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GsurfSiteSettings) again = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GDir) listing = NULL;
	const gchar *name;
	guint files = 0;
	gchar *v;

	/* 1. Nothing yet: no file, loading is fine. */
	g_assert_true(gsurf_site_settings_load(store, &error));
	g_assert_no_error(error);
	g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
	g_assert_cmpstr(gsurf_site_settings_get_path(store), ==, path);

	/* 2. A change writes it: 0600 in a 0700 directory, nothing else. */
	g_assert_true(gsurf_site_settings_set(store, "example.org", "javascript", "off", &error));
	g_assert_true(gsurf_site_settings_set(store, "*.example.org", "user_agent",
		"Agent \"quoted\" \\ test", &error));
	g_assert_true(gsurf_site_settings_set(store, "example.org", "autoplay", "deny", &error));
	g_assert_no_error(error);
	g_assert_cmpuint(mode_of(path), ==, 0600);
	g_assert_cmpuint(mode_of(data), ==, 0700);
	listing = g_dir_open(data, 0, NULL);
	while ((name = g_dir_read_name(listing)) != NULL)
		files++;
	g_assert_cmpuint(files, ==, 1);
	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_nonnull(strstr(text, "version: 1\nsites:\n"));
	g_assert_nonnull(strstr(text, "  \"example.org\":\n    autoplay: deny\n"
		"    javascript: false\n"));
	g_assert_nonnull(strstr(text, "    user_agent: \"Agent \\\"quoted\\\" \\\\ test\"\n"));

	/* 3. Read back. */
	again = gsurf_site_settings_new(path);
	g_assert_true(gsurf_site_settings_load(again, &error));
	g_assert_no_error(error);
	v = gsurf_site_settings_lookup(again, "www.example.org", "user_agent", NULL);
	g_assert_cmpstr(v, ==, "Agent \"quoted\" \\ test");
	g_free(v);
	v = gsurf_site_settings_lookup(again, "example.org", "javascript", NULL);
	g_assert_cmpstr(v, ==, "false");
	g_free(v);

	/* 4. Forgetting a site rewrites the file without it. */
	g_assert_true(gsurf_site_settings_reset_site(again, "example.org", &error));
	g_clear_pointer(&text, g_free);
	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_null(strstr(text, "\"example.org\":"));
	g_assert_nonnull(strstr(text, "\"*.example.org\":"));
	{
		g_autoptr(GPtrArray) sites = gsurf_site_settings_list_sites(again);

		g_assert_cmpuint(sites->len, ==, 1);
		g_assert_cmpstr(g_ptr_array_index(sites, 0), ==, "*.example.org");
	}
}

/* Bad entries skipped with a warning; loose permissions reported; a file
 * that is not YAML (or whose sites is not a mapping) is an error, and the
 * next write keeps it as .bad. */
static void
test_file_bad(void)
{
	g_autofree gchar *dir = fresh_dir("bad");
	g_autofree gchar *path = g_build_filename(dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autofree gchar *bad = g_strconcat(path, ".bad", NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GError) error = NULL;
	gchar *v;

	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);

	/* 1. Entries: a bad pattern, key or value is skipped. */
	g_assert_true(g_file_set_contents(path,
		"version: 1\nsites:\n"
		"  'not a host':\n    javascript: false\n"
		"  example.org:\n    javascript: false\n    nope: 1\n    autoplay: loud\n"
		"    zoom: 1.5\n"
		"  list.org: 3\n", -1, NULL));
	g_assert_cmpint(g_chmod(path, 0644), ==, 0);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*with mode 0600 on the next change*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*'not a host' is not a host*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*example.org: 'nope' is not a site setting*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*example.org: autoplay: 'loud'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*example.org: zoom is kept in site-zoom.yaml*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*list.org: expected a mapping*");
	g_assert_true(gsurf_site_settings_load(store, &error));
	g_test_assert_expected_messages();
	g_assert_no_error(error);
	v = gsurf_site_settings_lookup(store, "example.org", "javascript", NULL);
	g_assert_cmpstr(v, ==, "false");
	g_free(v);
	g_assert_null(gsurf_site_settings_lookup(store, "example.org", "autoplay", NULL));

	/* 2. The next write makes it 0600. */
	g_assert_true(gsurf_site_settings_set(store, "example.org", "images", "false", &error));
	g_assert_cmpuint(mode_of(path), ==, 0600);

	/* 3. Not YAML: an error, an empty layer, kept as .bad on the next
	 *    write. */
	g_assert_true(g_file_set_contents(path, "sites: [unclosed\n", -1, NULL));
	g_assert_false(gsurf_site_settings_load(store, &error));
	g_assert_nonnull(error);
	g_clear_error(&error);
	g_assert_null(gsurf_site_settings_lookup(store, "example.org", "javascript", NULL));
	g_assert_true(gsurf_site_settings_set(store, "a.org", "images", "false", &error));
	g_assert_true(g_file_test(bad, G_FILE_TEST_EXISTS));
	g_assert_true(g_file_test(path, G_FILE_TEST_EXISTS));

	/* 4. sites not a mapping, and a root that is not one. */
	g_assert_true(g_file_set_contents(path, "sites: [a, b]\n", -1, NULL));
	g_assert_false(gsurf_site_settings_load(store, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_clear_error(&error);
	g_assert_true(g_file_set_contents(path, "- a\n", -1, NULL));
	g_assert_false(gsurf_site_settings_load(store, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_clear_error(&error);

	/* 5. Empty, or sites: null: an empty store. */
	g_assert_true(g_file_set_contents(path, "   \n", -1, NULL));
	g_assert_true(gsurf_site_settings_load(store, &error));
	g_assert_true(g_file_set_contents(path, "version: 1\nsites:\n", -1, NULL));
	g_assert_true(gsurf_site_settings_load(store, &error));
	g_assert_no_error(error);
}

/* ------------------------------------------------------------------ */
/* 4. Memory only                                                      */
/* ------------------------------------------------------------------ */

static void
test_memory_only(void)
{
	g_autofree gchar *dir = fresh_dir("memory");
	g_autofree gchar *path = g_build_filename(dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autoptr(GsurfSiteSettings) ephemeral = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	GsurfSiteSettingSource source;
	gchar *v;

	/* 1. An ephemeral session: choices work, nothing is written. */
	g_assert_null(gsurf_site_settings_get_path(ephemeral));
	g_assert_true(gsurf_site_settings_load(ephemeral, &error));
	g_assert_true(gsurf_site_settings_set(ephemeral, "example.org", "images", "false", &error));
	g_assert_no_error(error);
	v = gsurf_site_settings_lookup(ephemeral, "example.org", "images", NULL);
	g_assert_cmpstr(v, ==, "false");
	g_free(v);

	/* 2. A temporary container's choice: the session layer, never the
	 *    file. */
	g_assert_true(gsurf_site_settings_set(store, "kept.org", "images", "false", &error));
	g_assert_true(gsurf_site_settings_set_full(store, "temp.org", "images", "false", TRUE,
		&error));
	g_assert_no_error(error);
	v = gsurf_site_settings_lookup(store, "temp.org", "images", &source);
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SESSION);
	g_free(v);
	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_nonnull(strstr(text, "kept.org"));
	g_assert_null(strstr(text, "temp.org"));
	{
		g_autoptr(GPtrArray) sites = gsurf_site_settings_list_sites(store);
		g_autoptr(GHashTable) choices = gsurf_site_settings_dup_choices(store, "temp.org");

		g_assert_cmpuint(sites->len, ==, 2);
		g_assert_cmpstr(g_hash_table_lookup(choices, "images"), ==, "false");
	}
}

/* ------------------------------------------------------------------ */
/* 5. Signals and zoom                                                 */
/* ------------------------------------------------------------------ */

typedef struct {
	guint  count;
	gchar *pattern;
	gchar *key;
} Changes;

static void
on_changed(GsurfSiteSettings *store, const gchar *pattern, const gchar *key, gpointer data)
{
	Changes *c = data;

	(void)store;
	c->count++;
	g_free(c->pattern);
	g_free(c->key);
	c->pattern = g_strdup(pattern);
	c->key = g_strdup(key);
}

static void
test_changed_signal(void)
{
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	Changes c = { 0, NULL, NULL };

	g_signal_connect(store, "changed", G_CALLBACK(on_changed), &c);
	g_assert_true(gsurf_site_settings_set(store, "Example.org", "dark_mode", "on", NULL));
	g_assert_cmpuint(c.count, ==, 1);
	g_assert_cmpstr(c.pattern, ==, "example.org");
	g_assert_cmpstr(c.key, ==, "dark_mode");

	/* The same value again: nothing changed, no signal. */
	g_assert_true(gsurf_site_settings_set(store, "example.org", "dark_mode", "true", NULL));
	g_assert_cmpuint(c.count, ==, 1);
	g_assert_true(gsurf_site_settings_set(store, "other.org", "dark_mode", NULL, NULL));
	g_assert_cmpuint(c.count, ==, 1);

	/* A reset: key NULL; nothing to reset: no signal. */
	g_assert_true(gsurf_site_settings_reset_site(store, "example.org", NULL));
	g_assert_cmpuint(c.count, ==, 2);
	g_assert_null(c.key);
	g_assert_true(gsurf_site_settings_reset_site(store, "example.org", NULL));
	g_assert_cmpuint(c.count, ==, 2);
	g_free(c.pattern);
	g_free(c.key);
}

/* zoom: the zoom store is the site layer (site-zoom.yaml, unchanged API),
 * `sites:` the config layer; a level equal to the config's is nothing to
 * remember. */
static void
test_zoom(void)
{
	g_autofree gchar *dir = fresh_dir("zoom");
	g_autofree gchar *zoom_path = g_build_filename(dir, GSURF_SITE_ZOOM_FILE_NAME, NULL);
	g_autoptr(GsurfConfig) config = config_with(
		"browser:\n  default_zoom: 1.0\nsites:\n  '*.big.org':\n    zoom: 1.5\n");
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(zoom_path);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfSiteSettings) no_zoom = gsurf_site_settings_new(NULL);
	g_autoptr(GError) error = NULL;
	GsurfSiteSettingSource source;
	gdouble level = 0.0;
	gchar *v;

	gsurf_site_settings_set_config(store, config);
	gsurf_site_settings_set_zoom_store(store, zoom);
	g_assert_true(gsurf_site_settings_get_zoom_store(store) == zoom);

	/* 1. The config's level, then a remembered one over it. */
	g_assert_true(gsurf_site_settings_lookup_zoom(store, "www.big.org", &level, &source));
	g_assert_cmpfloat_with_epsilon(level, 1.5, 1e-9);
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_CONFIG);
	g_assert_true(gsurf_site_settings_set(store, "www.big.org", "zoom", "2", &error));
	g_assert_no_error(error);
	v = gsurf_site_settings_lookup(store, "www.big.org", "zoom", &source);
	g_assert_cmpstr(v, ==, "2.00");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SITE);
	g_free(v);
	g_assert_true(g_file_test(zoom_path, G_FILE_TEST_EXISTS));
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://www.big.org/", &level));
	g_assert_cmpfloat_with_epsilon(level, 2.0, 1e-9);
	{
		g_autoptr(GHashTable) choices = gsurf_site_settings_dup_choices(store, "www.big.org");
		g_autoptr(GPtrArray) sites = gsurf_site_settings_list_sites(store);

		g_assert_cmpstr(g_hash_table_lookup(choices, "zoom"), ==, "2.00");
		g_assert_cmpuint(sites->len, ==, 1);
	}

	/* 1b. An IPv6-literal site: stored and found again (#572: the store
	 *     rebuilt "http://::1/", which does not parse). */
	{
		g_autofree gchar *site6 = gsurf_site_settings_site_for_uri("http://[::1]:8080/a");

		g_assert_nonnull(site6);
		g_assert_true(gsurf_site_settings_set(store, site6, "zoom", "1.75", &error));
		g_assert_no_error(error);
		g_assert_true(gsurf_site_settings_lookup_zoom(store, site6, &level, &source));
		g_assert_cmpfloat_with_epsilon(level, 1.75, 1e-9);
		g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SITE);
		g_assert_true(gsurf_site_zoom_lookup(zoom, "http://[::1]:8080/b", &level));
		g_assert_cmpfloat_with_epsilon(level, 1.75, 1e-9);
		g_assert_true(gsurf_site_settings_reset_site(store, site6, &error));
		g_assert_false(gsurf_site_zoom_lookup(zoom, "http://[::1]:8080/b", NULL));
	}

	/* 2. The config's level again: forgotten, not kept. */
	g_assert_true(gsurf_site_settings_set(store, "www.big.org", "zoom", "1.5", &error));
	g_assert_false(gsurf_site_zoom_lookup(zoom, "https://www.big.org/", NULL));

	/* 3. Per host only; without a zoom store not settable at all. */
	g_assert_false(gsurf_site_settings_set(store, "*.big.org", "zoom", "2", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_site_settings_set(no_zoom, "big.org", "zoom", "2", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);

	/* 4. describe(): the default zoom without anything. */
	v = gsurf_site_settings_describe(store, "small.org", "zoom", &source);
	g_assert_cmpstr(v, ==, "1.00");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_DEFAULT);
	g_free(v);

	/* 5. A reset forgets the zoom too. */
	g_assert_true(gsurf_site_settings_set(store, "www.big.org", "zoom", "0.8", &error));
	g_assert_true(gsurf_site_settings_reset_site(store, "www.big.org", &error));
	g_assert_false(gsurf_site_zoom_lookup(zoom, "https://www.big.org/", NULL));
}

/* ------------------------------------------------------------------ */
/* 6. Applying                                                         */
/* ------------------------------------------------------------------ */

static gchar *
answer_dark(GsurfSiteSettings *store, const gchar *host, const gchar *key, gpointer data)
{
	(void)store;
	(void)data;
	if (g_strcmp0(key, "dark_mode") != 0)
		return NULL;
	return g_strdup(g_str_has_suffix(host, "night.org") ? "true" : "false");
}

typedef struct { GsurfWindow parent; } SiteWindow;
typedef struct { GsurfWindowClass parent; } SiteWindowClass;

GType site_window_get_type(void);
G_DEFINE_TYPE(SiteWindow, site_window, GSURF_TYPE_WINDOW)

static void site_window_class_init(SiteWindowClass *klass) { (void)klass; }
static void site_window_init(SiteWindow *self) { (void)self; }

/* A change that needs a reload leaves a discarded tab asleep: it loads
 * with the new settings when it is shown. */
static void
test_apply_live_discarded(void)
{
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfConfig) config = config_with(NULL);
	g_autoptr(GsurfApplication) app = gsurf_application_new(config);
	g_autoptr(GsurfWindow) window = g_object_new(site_window_get_type(), NULL);
	g_autoptr(GsurfView) loaded = view_at("https://live.org/a");
	g_autoptr(GsurfView) asleep = view_at("https://live.org/b");
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_window_add_view(window, loaded);
	gsurf_window_add_view(window, asleep);
	gsurf_window_set_active_view(window, loaded);
	gsurf_application_add_window(app, window);
	gsurf_module_manager_set_application(mgr, app);
	g_assert_true(gsurf_view_discard(asleep, 0, 0, &error));
	g_assert_no_error(error);

	g_assert_true(gsurf_site_settings_set(store, "live.org", "images", "off", &error));
	g_assert_cmpuint(gsurf_site_settings_apply_live(store, "live.org", "images"), ==, 1);
	g_assert_cmpuint(((SiteView *)loaded)->reloads, ==, 1);
	g_assert_cmpuint(((SiteView *)asleep)->reloads, ==, 0);
	g_assert_true(gsurf_view_get_discarded(asleep));
	gsurf_module_manager_set_application(mgr, NULL);
}

/* The store applies over the modules' settings (uri_params loses), user
 * agents resolve presets, describe() names the source. */
static void
test_apply(void)
{
	g_autofree gchar *so = module_so("uri_params");
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfSettings) settings = NULL;
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfSiteSettingSource source;
	gchar *v;

	if (so == NULL)
		return;
	config = config_with(
		"modules:\n"
		"  uri_params:\n    enabled: true\n    rules:\n"
		"      - regex: '^https://rule\\.org/'\n        settings: {images: false, webgl: false}\n"
		"  useragent:\n    presets:\n      mobile: 'Mobile Agent 1.0'\n"
		"sites:\n  rule.org:\n    webgl: true\n");
	gsurf_config_set_default(config);
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	gsurf_site_settings_set_config(store, config);

	/* 1. The module's rule, then the store over it. */
	settings = gsurf_settings_copy(config->settings);
	gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, "https://rule.org/a");
	g_assert_false(settings->images);
	g_assert_false(settings->webgl);
	gsurf_site_settings_apply_settings(store, settings, "https://rule.org/a");
	g_assert_false(settings->images);  /* nothing in the store: the rule stays */
	g_assert_true(settings->webgl);    /* the config's sites: beats the rule */

	/* 2. A runtime choice and a user agent preset. */
	g_assert_true(gsurf_site_settings_set(store, "rule.org", "images", "on", &error));
	g_assert_true(gsurf_site_settings_set(store, "rule.org", "user_agent", "mobile", &error));
	g_assert_true(gsurf_site_settings_set(store, "lit.org", "user_agent", "Literal/1", &error));
	g_assert_true(gsurf_site_settings_set(store, "rule.org", "javascript", "off", &error));
	gsurf_site_settings_apply_settings(store, settings, "https://rule.org/a");
	g_assert_true(settings->images);
	g_assert_false(settings->javascript);
	g_assert_cmpstr(settings->user_agent, ==, "Mobile Agent 1.0");
	gsurf_site_settings_apply_settings(store, settings, "https://lit.org/");
	g_assert_cmpstr(settings->user_agent, ==, "Literal/1");
	/* No host: untouched. */
	settings->javascript = TRUE;
	gsurf_site_settings_apply_settings(store, settings, "about:blank");
	g_assert_true(settings->javascript);

	/* 3. describe(): site, config, module, default. */
	v = gsurf_site_settings_describe(store, "rule.org", "images", &source);
	g_assert_cmpstr(v, ==, "true");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_SITE);
	g_free(v);
	v = gsurf_site_settings_describe(store, "rule.org", "webgl", &source);
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_CONFIG);
	g_free(v);
	g_assert_true(gsurf_site_settings_reset_site(store, "rule.org", &error));
	v = gsurf_site_settings_describe(store, "rule.org", "images", &source);
	g_assert_cmpstr(v, ==, "false");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_MODULE);
	g_free(v);
	v = gsurf_site_settings_describe(store, "free.org", "images", &source);
	g_assert_cmpstr(v, ==, "true");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_DEFAULT);
	g_free(v);
	v = gsurf_site_settings_describe(store, "free.org", "user_agent", &source);
	g_assert_cmpstr(v, ==, "");
	g_free(v);

	/* 4. query-default: a module's answer, else the built-in default. */
	v = gsurf_site_settings_describe(store, "night.org", "dark_mode", &source);
	g_assert_cmpstr(v, ==, "false");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_DEFAULT);
	g_free(v);
	g_signal_connect(store, "query-default", G_CALLBACK(answer_dark), NULL);
	v = gsurf_site_settings_describe(store, "night.org", "dark_mode", &source);
	g_assert_cmpstr(v, ==, "true");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_MODULE);
	g_free(v);
	v = gsurf_site_settings_describe(store, "night.org", "autoplay", &source);
	g_assert_cmpstr(v, ==, "allow");   /* the handler does not decide it */
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_DEFAULT);
	g_free(v);

	gsurf_module_manager_deactivate_all(mgr);
	gsurf_config_set_default(NULL);
}

/* ------------------------------------------------------------------ */
/* 7. Permissions                                                      */
/* ------------------------------------------------------------------ */

static void
test_permissions(void)
{
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(GsurfView) view = view_at("https://maps.example.org/here");
	g_autoptr(GsurfView) blank = view_at("about:blank");

	gsurf_site_settings_set_default(store);

	/* Nothing set (no module): the engine's default. */
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_PROMPT);

	g_assert_true(gsurf_site_settings_set(store, "*.example.org", "geolocation", "allow", NULL));
	g_assert_true(gsurf_site_settings_set(store, "maps.example.org", "notifications", "deny",
		NULL));
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_ALLOW);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "notification", NULL),
		==, GSURF_PERMISSION_DENY);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "other", NULL),
		==, GSURF_PERMISSION_PROMPT);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, blank, "geolocation", NULL),
		==, GSURF_PERMISSION_PROMPT);
	g_assert_true(gsurf_site_settings_set(store, "maps.example.org", "geolocation", "ask",
		NULL));
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_PROMPT);

	gsurf_site_settings_set_default(NULL);
}

/* A page on its way to another site (a redirect makes that site the
 * view's URI) is still judged as the page it is, until the commit. */
static void
test_permission_provisional(void)
{
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(GsurfView) view = view_at("https://evil.test/");
	SiteView *site = (SiteView *)view;

	gsurf_site_settings_set_default(store);
	g_assert_true(gsurf_site_settings_set(store, "maps.example.org", "geolocation", "allow",
		NULL));
	g_free(site->uri);
	site->uri = g_strdup("https://maps.example.org/");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_REDIRECTED);
	g_assert_cmpstr(gsurf_view_get_committed_uri(view), ==, "https://evil.test/");
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_PROMPT);
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_ALLOW);
	gsurf_site_settings_set_default(NULL);
}

/* The geolocation module's policy decides without a site setting and
 * answers query-default; the site setting wins over it. */
static void
test_permission_module(void)
{
	g_autofree gchar *so = module_so("geolocation");
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfView) view = view_at("https://example.org/");
	g_autoptr(GError) error = NULL;
	GsurfSiteSettingSource source;
	g_autofree gchar *v = NULL;

	if (so == NULL)
		return;
	gsurf_site_settings_set_default(store);
	config = config_with("modules:\n  geolocation:\n    enabled: true\n    default: allow\n");
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	gsurf_module_manager_activate_all(mgr);

	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_ALLOW);
	v = gsurf_site_settings_describe(store, "example.org", "geolocation", &source);
	g_assert_cmpstr(v, ==, "allow");
	g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_MODULE);
	g_assert_true(gsurf_site_settings_set(store, "example.org", "geolocation", "deny", NULL));
	g_assert_cmpint(gsurf_module_manager_dispatch_permission(mgr, view, "geolocation", NULL),
		==, GSURF_PERMISSION_DENY);

	gsurf_module_manager_deactivate_all(mgr);
	gsurf_site_settings_set_default(NULL);
}

/* ------------------------------------------------------------------ */
/* 8. dark_mode                                                        */
/* ------------------------------------------------------------------ */

/* The old dark_mode/sites.yaml moves into a persistent store once (kept
 * as .migrated); a choice the store already has is not overwritten; the
 * page state carries the store's rules; toggling writes the store. */
static void
test_dark_mode(void)
{
	g_autofree gchar *so = module_so("dark_mode");
	g_autofree gchar *old_dir = g_build_filename(g_get_user_data_dir(), "gsurf", "dark_mode",
		NULL);
	g_autofree gchar *old = g_build_filename(old_dir, "sites.yaml", NULL);
	g_autofree gchar *migrated = g_strconcat(old, ".migrated", NULL);
	g_autofree gchar *dir = fresh_dir("dark");
	g_autofree gchar *path = g_build_filename(dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfView) view = view_at("https://day.org/x");
	g_autoptr(GError) error = NULL;
	g_autofree gchar *state = NULL;
	GsurfModule *module;
	gboolean dark = FALSE;

	if (so == NULL)
		return;

	/* 1. The old file, and a choice the store already has. */
	g_assert_cmpint(g_mkdir_with_parents(old_dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(old,
		"version: 1\nsites:\n  \"night.org\": true\n  \"kept.org\": true\n", -1, NULL));
	g_assert_cmpint(g_chmod(old, 0600), ==, 0);
	g_assert_true(gsurf_site_settings_set(store, "kept.org", "dark_mode", "off", &error));
	gsurf_site_settings_set_default(store);

	/* 2. Configure: migrated. */
	config = config_with("modules:\n  dark_mode:\n    enabled: true\n    mode: off\n");
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	module = gsurf_module_manager_get_module(mgr, "dark_mode");
	g_assert_nonnull(module);
	g_assert_false(g_file_test(old, G_FILE_TEST_EXISTS));
	g_assert_true(g_file_test(migrated, G_FILE_TEST_EXISTS));
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "night.org", "dark_mode", &dark));
	g_assert_true(dark);
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "kept.org", "dark_mode", &dark));
	g_assert_false(dark);                 /* the store's own choice stays */

	/* 3. The page state carries the store's rules. */
	g_object_get(module, "state-json", &state, NULL);
	g_assert_nonnull(strstr(state, "\"site_rules\":[{\"pattern\":\"kept.org\",\"dark\":false},"
		"{\"pattern\":\"night.org\",\"dark\":true}]"));
	g_assert_nonnull(strstr(state, "\"overrides\":{}"));
	g_clear_pointer(&state, g_free);

	/* 4. The toggle writes the store; again goes back to "nothing". */
	g_assert_true(gsurf_action_handler_handle_action(GSURF_ACTION_HANDLER(module), view,
		GSURF_ACTION_DARK_MODE_TOGGLE_SITE));
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "day.org", "dark_mode", &dark));
	g_assert_true(dark);
	g_object_get(module, "state-json", &state, NULL);
	g_assert_nonnull(strstr(state, "{\"pattern\":\"day.org\",\"dark\":true}"));
	g_assert_true(gsurf_action_handler_handle_action(GSURF_ACTION_HANDLER(module), view,
		GSURF_ACTION_DARK_MODE_TOGGLE_SITE));
	g_assert_false(gsurf_site_settings_lookup_boolean(store, "day.org", "dark_mode", &dark));

	/* 5. query-default: the module's own rules. */
	{
		GsurfSiteSettingSource source;
		g_autofree gchar *v = gsurf_site_settings_describe(store, "day.org", "dark_mode",
			&source);

		g_assert_cmpstr(v, ==, "false");
		g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_MODULE);
	}

	/* 5b. A choice for a wider pattern: the host's own choice is kept as
	 * long as it differs from that, whatever the module's rules say. */
	{
		g_autoptr(GsurfView) sub = view_at("https://a.wide.org/x");
		guint i;

		g_assert_true(gsurf_site_settings_set(store, "*.wide.org", "dark_mode", "on", &error));
		g_assert_no_error(error);
		for (i = 0; i < 4; i++) {
			g_assert_true(gsurf_action_handler_handle_action(GSURF_ACTION_HANDLER(module),
				sub, GSURF_ACTION_DARK_MODE_TOGGLE_SITE));
			g_assert_true(gsurf_site_settings_lookup_boolean(store, "a.wide.org",
				"dark_mode", &dark));
			g_assert_cmpint(dark, ==, i % 2 == 1);
		}
		g_clear_pointer(&state, g_free);
		g_object_get(module, "state-json", &state, NULL);
		g_assert_null(strstr(state, "\"a.wide.org\""));
	}

	/* 6. A second configure() does not import again (the file is gone). */
	gsurf_module_configure(module, config);
	g_assert_false(g_file_test(old, G_FILE_TEST_EXISTS));

	gsurf_module_manager_deactivate_all(mgr);
	gsurf_site_settings_set_default(NULL);
	g_assert_cmpint(g_unlink(migrated), ==, 0);
}

/* Without a persistent store (an ephemeral session) the old file is not
 * migrated: it stays the module's legacy layer. */
static void
test_dark_mode_ephemeral(void)
{
	g_autofree gchar *so = module_so("dark_mode");
	g_autofree gchar *old_dir = g_build_filename(g_get_user_data_dir(), "gsurf", "dark_mode",
		NULL);
	g_autofree gchar *old = g_build_filename(old_dir, "sites.yaml", NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *state = NULL;

	if (so == NULL)
		return;
	g_assert_cmpint(g_mkdir_with_parents(old_dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(old, "version: 1\nsites:\n  \"night.org\": true\n", -1,
		NULL));
	g_assert_cmpint(g_chmod(old, 0600), ==, 0);
	gsurf_site_settings_set_default(store);
	config = config_with("modules:\n  dark_mode:\n    enabled: true\n");
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	gsurf_module_manager_activate_all(mgr);

	g_assert_true(g_file_test(old, G_FILE_TEST_EXISTS));
	g_object_get(gsurf_module_manager_get_module(mgr, "dark_mode"), "state-json", &state, NULL);
	g_assert_nonnull(strstr(state, "\"overrides\":{\"night.org\":true}"));

	gsurf_module_manager_deactivate_all(mgr);
	gsurf_site_settings_set_default(NULL);
	g_assert_cmpint(g_unlink(old), ==, 0);
}

/* ------------------------------------------------------------------ */
/* 9. The commands                                                     */
/* ------------------------------------------------------------------ */

static void
test_commands(void)
{
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfConfig) config = config_with("sites:\n  example.org:\n    images: false\n");
	g_autoptr(TestPrompt) prompt = g_object_new(TEST_TYPE_PROMPT, NULL);
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(GsurfView) view = view_at("https://example.org/page");
	g_autoptr(GsurfView) blank = view_at("about:blank");
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *detail = NULL;
	GsurfPromptRequest *req;
	gboolean on;
	guint i;
	static const gchar *const names[] = {
		"site-settings", "site-settings-reset", "site-toggle-javascript",
		"site-toggle-images", "site-settings-list", NULL
	};

	/* 0. Registered with descriptions; no store: an error. */
	for (i = 0; names[i] != NULL; i++)
		g_assert_nonnull(gsurf_module_manager_get_command_description(mgr, names[i]));
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, view, "site-settings",
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_clear_error(&error);

	gsurf_config_set_default(config);
	gsurf_site_settings_set_config(store, config);
	gsurf_site_settings_set_default(store);
	gsurf_prompt_set_provider(G_OBJECT(prompt));

	/* 1. No site: refused. */
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, blank, "site-settings",
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* 2. site-settings: a list of every key with value and source. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view, "site-settings",
		&error));
	g_assert_no_error(error);
	req = prompt->request;
	g_assert_nonnull(req);
	g_assert_true(gsurf_prompt_request_get_list_mode(req));
	g_assert_nonnull(strstr(gsurf_prompt_request_get_prompt(req), "example.org"));
	g_assert_cmpstr(gsurf_prompt_request_get_list_key_action(req, "RET"), ==, "cycle");
	g_assert_cmpstr(gsurf_prompt_request_get_list_key_action(req, "d"), ==, "reset");
	{
		g_autoptr(GPtrArray) rows = gsurf_prompt_request_get_candidates(req, NULL);

		g_assert_cmpuint(rows->len, ==, g_strv_length((gchar **)gsurf_site_settings_list_keys()));
	}
	detail = detail_of(req, "javascript");
	g_assert_true(g_str_has_prefix(detail, "on "));
	g_assert_nonnull(strstr(detail, "default"));
	g_assert_nonnull(strstr(detail, "reload"));
	g_clear_pointer(&detail, g_free);
	detail = detail_of(req, "images");
	g_assert_true(g_str_has_prefix(detail, "off "));
	g_assert_nonnull(strstr(detail, "config"));
	g_clear_pointer(&detail, g_free);

	/* 3. RET on javascript (row 0): off (the opposite of what it gets),
	 *    kept; the row follows; again: back to the default. */
	gsurf_minibuffer_read(mb, req);
	{
		/* The hint line names the list's own actions. */
		GPtrArray *hints = gsurf_minibuffer_get_hints(mb);
		gboolean cycle = FALSE, reset = FALSE, marking = FALSE;

		for (i = 0; i < hints->len; i++) {
			GsurfKeymapEntry *e = g_ptr_array_index(hints, i);

			cycle = cycle || (g_strcmp0(e->key, "RET") == 0 && g_strcmp0(e->label, "cycle") == 0);
			reset = reset || (g_strcmp0(e->key, "d") == 0 && g_strcmp0(e->label, "reset") == 0);
			/* The list marks nothing: no u (unmark) or x (kill marked). */
			marking = marking || g_strcmp0(e->key, "u") == 0 || g_strcmp0(e->key, "x") == 0;
		}
		g_assert_true(cycle);
		g_assert_true(reset);
		g_assert_false(marking);
		g_assert_false(gsurf_prompt_request_get_list_marks(req));
	}
	key(mb, "RET");
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "example.org", "javascript", &on));
	g_assert_false(on);
	g_assert_cmpstr(last_message(prompt), ==, "javascript off for example.org");
	g_assert_true(gsurf_minibuffer_get_request(mb) == req);   /* still open */
	detail = detail_of(req, "javascript");
	g_assert_true(g_str_has_prefix(detail, "off "));
	g_assert_nonnull(strstr(detail, "site"));
	g_clear_pointer(&detail, g_free);
	key(mb, "RET");
	g_assert_false(gsurf_site_settings_lookup_boolean(store, "example.org", "javascript", &on));
	g_assert_cmpstr(last_message(prompt), ==, "javascript on for example.org (default)");

	/* 4. images (row 1): the config says off, RET turns it on; d resets
	 *    to the config. */
	key(mb, "j");
	key(mb, "RET");
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "example.org", "images", &on));
	g_assert_true(on);
	key(mb, "d");
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "example.org", "images", &on));
	g_assert_false(on);
	{
		GsurfSiteSettingSource source;
		g_autofree gchar *v = gsurf_site_settings_lookup(store, "example.org", "images",
			&source);

		g_assert_cmpint(source, ==, GSURF_SITE_SETTING_SOURCE_CONFIG);
	}

	/* 5. Enumerations cycle their values then the default: autoplay
	 *    (default allow) -> no-sound -> deny -> default. */
	g_signal_emit_by_name(req, "action", "cycle", (const gchar *const[]){ "autoplay", NULL });
	{
		g_autofree gchar *v = gsurf_site_settings_lookup(store, "example.org", "autoplay", NULL);

		g_assert_cmpstr(v, ==, "no-sound");
	}
	g_signal_emit_by_name(req, "action", "cycle", (const gchar *const[]){ "autoplay", NULL });
	g_signal_emit_by_name(req, "action", "cycle", (const gchar *const[]){ "autoplay", NULL });
	g_assert_null(gsurf_site_settings_lookup(store, "example.org", "autoplay", NULL));

	/* 6. zoom without a zoom store: said, nothing changed; user_agent
	 *    without presets: nothing to choose from. */
	g_signal_emit_by_name(req, "action", "cycle", (const gchar *const[]){ "zoom", NULL });
	g_assert_nonnull(strstr(last_message(prompt), "remember_zoom is off"));
	g_signal_emit_by_name(req, "action", "cycle", (const gchar *const[]){ "user_agent", NULL });
	g_assert_nonnull(strstr(last_message(prompt), "nothing to choose from"));
	key(mb, "q");
	g_assert_null(gsurf_minibuffer_get_request(mb));

	/* 7. The quick toggles. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view,
		"site-toggle-javascript", &error));
	g_assert_cmpstr(last_message(prompt), ==, "JavaScript off for example.org");
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view,
		"site-toggle-javascript", &error));
	g_assert_cmpstr(last_message(prompt), ==, "JavaScript on for example.org");
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view, "site-toggle-images",
		&error));
	g_assert_cmpstr(last_message(prompt), ==, "Images on for example.org");
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "example.org", "images", &on));
	g_assert_true(on);
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view,
		"site-toggle-images other.org", &error));
	g_assert_cmpstr(last_message(prompt), ==, "Images off for other.org");

	/* 8. site-settings-list: every site with choices. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view, "site-settings-list",
		&error));
	req = prompt->request;
	{
		g_autoptr(GPtrArray) rows = gsurf_prompt_request_get_candidates(req, NULL);
		GsurfPromptCandidate *c;

		g_assert_cmpuint(rows->len, ==, 2);
		c = g_ptr_array_index(rows, 0);
		g_assert_cmpstr(c->label, ==, "example.org");
		g_assert_cmpstr(c->detail, ==, "javascript=on, images=on");
	}
	/* x on other.org forgets it. */
	gsurf_prompt_request_act(req, "kill", (const gchar *const[]){ "other.org", NULL });
	g_assert_cmpstr(last_message(prompt), ==, "Forgot the settings of 1 site");
	{
		g_autoptr(GPtrArray) rows = gsurf_prompt_request_get_candidates(req, NULL);

		g_assert_cmpuint(rows->len, ==, 1);
	}
	gsurf_prompt_request_cancel(req);

	/* 9. site-settings-reset asks; "no" keeps, "yes" forgets. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view, "site-settings-reset",
		&error));
	req = prompt->request;
	g_assert_true(gsurf_prompt_request_get_require_match(req));
	gsurf_prompt_request_finish(req, "no");
	g_assert_true(gsurf_site_settings_lookup_boolean(store, "example.org", "javascript", &on));
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view, "site-settings-reset",
		&error));
	gsurf_prompt_request_finish(prompt->request, "yes");
	g_assert_false(gsurf_site_settings_lookup_boolean(store, "example.org", "javascript", &on));
	g_assert_cmpstr(last_message(prompt), ==, "Forgot the settings of example.org");

	/* 10. An empty list: said. */
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view, "site-settings-list",
		&error));
	g_assert_nonnull(strstr(last_message(prompt), "No site settings yet"));

	gsurf_prompt_set_provider(NULL);
	gsurf_site_settings_set_default(NULL);
	gsurf_config_set_default(NULL);
}

/* A list key only changes its own key: the rest keep their built-in
 * meaning, and the request stays open. */
static void
test_list_keys(void)
{
	g_autoptr(GsurfMinibuffer) mb = gsurf_minibuffer_new(NULL);
	g_autoptr(GsurfPromptRequest) req = gsurf_prompt_request_new("x", GSURF_PROMPT_CATEGORY_TEXT);
	g_autofree gchar *finished = NULL;

	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("a", NULL, "a", NULL));
	gsurf_prompt_request_add_list_key(req, "SPC", "cycle", NULL);
	gsurf_prompt_request_add_list_key(req, "SPC", NULL, NULL);
	g_assert_null(gsurf_prompt_request_get_list_key_action(req, "SPC"));
	g_assert_null(gsurf_prompt_request_get_list_key_action(req, "RET"));
	gsurf_minibuffer_read(mb, req);
	key(mb, "RET");                      /* built in: chooses */
	g_assert_null(gsurf_minibuffer_get_request(mb));
}

/* ------------------------------------------------------------------ */
/* 10. The control methods                                             */
/* ------------------------------------------------------------------ */

typedef struct {
	gboolean done;
	gchar   *line;
} Reply;

static void
on_dispatched(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Reply *r = user_data;

	r->line = gsurf_control_server_dispatch_finish(GSURF_CONTROL_SERVER(source), result);
	r->done = TRUE;
}

/* The parsed response of @method(@params). */
static JsonNode *
call(GsurfControlServer *server, const gchar *method, const gchar *params)
{
	g_autofree gchar *request = g_strdup_printf(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\"%s%s}", method,
		params != NULL ? ",\"params\":" : "", params != NULL ? params : "");
	g_autoptr(JsonParser) parser = json_parser_new();
	Reply r = { FALSE, NULL };
	guint i;

	gsurf_control_server_dispatch(server, request, on_dispatched, &r);
	for (i = 0; i < 2000 && !r.done; i++)
		g_main_context_iteration(NULL, i > 10);
	g_assert_true(r.done);
	g_assert_true(json_parser_load_from_data(parser, r.line, -1, NULL));
	g_free(r.line);
	return json_node_copy(json_parser_get_root(parser));
}

static JsonObject *
result_of(JsonNode *response)
{
	JsonObject *o = json_node_get_object(response);

	if (json_object_has_member(o, "error"))
		g_error("error: %s", json_object_get_string_member(
			json_object_get_object_member(o, "error"), "message"));
	return json_object_get_object_member(o, "result");
}

static gint
error_of(JsonNode *response)
{
	JsonObject *o = json_node_get_object(response);

	if (!json_object_has_member(o, "error"))
		return 0;
	return gsurf_control_error_from_code((gint)json_object_get_int_member(
		json_object_get_object_member(o, "error"), "code"));
}

static void
test_control(void)
{
	g_autoptr(GsurfControlServer) server = gsurf_control_server_new(NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(NULL);
	g_autoptr(GsurfConfig) config = config_with(NULL);
	g_autoptr(JsonNode) r = NULL;
	JsonObject *o, *settings, *entry;

	gsurf_config_set_default(config);
	gsurf_site_settings_set_config(store, config);

	/* 0. No store: unsupported. */
	r = call(server, "site.list", NULL);
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_UNSUPPORTED);
	g_clear_pointer(&r, json_node_unref);
	gsurf_site_settings_set_default(store);

	/* 1. site.set: typed values; the reply is the site. */
	r = call(server, "site.set", "{\"host\":\"Example.org\",\"key\":\"javascript\",\"value\":false}");
	o = result_of(r);
	g_assert_cmpstr(json_object_get_string_member(o, "host"), ==, "example.org");
	g_assert_false(json_object_get_boolean_member(o, "saved"));
	g_assert_cmpint(json_object_get_int_member(o, "reloaded"), ==, 0);
	settings = json_object_get_object_member(o, "settings");
	entry = json_object_get_object_member(settings, "javascript");
	g_assert_false(json_object_get_boolean_member(entry, "value"));
	g_assert_cmpstr(json_object_get_string_member(entry, "source"), ==, "site");
	g_assert_true(json_object_get_boolean_member(entry, "reload"));
	g_clear_pointer(&r, json_node_unref);
	r = call(server, "site.set", "{\"host\":\"*.example.org\",\"key\":\"autoplay\",\"value\":\"deny\"}");
	g_assert_cmpint(error_of(r), ==, 0);
	g_clear_pointer(&r, json_node_unref);

	/* 2. site.get: effective values and sources. */
	r = call(server, "site.get", "{\"host\":\"www.example.org\"}");
	settings = json_object_get_object_member(result_of(r), "settings");
	entry = json_object_get_object_member(settings, "autoplay");
	g_assert_cmpstr(json_object_get_string_member(entry, "value"), ==, "deny");
	entry = json_object_get_object_member(settings, "javascript");
	g_assert_true(json_object_get_boolean_member(entry, "value"));
	g_assert_cmpstr(json_object_get_string_member(entry, "source"), ==, "default");
	entry = json_object_get_object_member(settings, "zoom");
	g_assert_cmpfloat_with_epsilon(json_object_get_double_member(entry, "value"), 1.0, 1e-9);
	g_clear_pointer(&r, json_node_unref);

	/* 3. site.list. */
	r = call(server, "site.list", NULL);
	{
		JsonArray *sites = json_object_get_array_member(result_of(r), "sites");

		g_assert_cmpuint(json_array_get_length(sites), ==, 2);
		o = json_array_get_object_element(sites, 0);
		g_assert_cmpstr(json_object_get_string_member(o, "host"), ==, "*.example.org");
		g_assert_cmpstr(json_object_get_string_member(json_object_get_object_member(o,
			"settings"), "autoplay"), ==, "deny");
	}
	g_clear_pointer(&r, json_node_unref);

	/* 4. null / "default" forget; reset forgets a site. */
	r = call(server, "site.set", "{\"host\":\"example.org\",\"key\":\"javascript\",\"value\":null}");
	g_assert_cmpint(error_of(r), ==, 0);
	g_clear_pointer(&r, json_node_unref);
	g_assert_null(gsurf_site_settings_lookup(store, "example.org", "javascript", NULL));
	r = call(server, "site.reset", "{\"host\":\"*.example.org\"}");
	g_assert_cmpint(error_of(r), ==, 0);
	g_clear_pointer(&r, json_node_unref);
	g_assert_null(gsurf_site_settings_lookup(store, "www.example.org", "autoplay", NULL));

	/* 5. Errors. */
	r = call(server, "site.set", "{\"host\":\"example.org\",\"key\":\"nope\",\"value\":1}");
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_INVALID_PARAMS);
	g_clear_pointer(&r, json_node_unref);
	r = call(server, "site.set", "{\"host\":\"example.org\",\"key\":\"zoom\",\"value\":42}");
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_INVALID_PARAMS);
	g_clear_pointer(&r, json_node_unref);
	r = call(server, "site.set", "{\"host\":\"example.org\",\"key\":\"zoom\",\"value\":1.5}");
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_UNSUPPORTED);   /* no zoom store */
	g_clear_pointer(&r, json_node_unref);
	r = call(server, "site.set", "{\"host\":\"example.org\",\"key\":\"images\"}");
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_INVALID_PARAMS);
	g_clear_pointer(&r, json_node_unref);
	r = call(server, "site.get", "{\"host\":\"https://x/\"}");
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_INVALID_PARAMS);
	g_clear_pointer(&r, json_node_unref);

	/* 6. Kiosk mode refuses changes, not reads. */
	config->kiosk = TRUE;
	r = call(server, "site.set", "{\"host\":\"a.org\",\"key\":\"images\",\"value\":false}");
	g_assert_cmpint(error_of(r), ==, GSURF_CONTROL_ERROR_PERMISSION_DENIED);
	g_clear_pointer(&r, json_node_unref);
	r = call(server, "site.get", "{\"host\":\"a.org\"}");
	g_assert_cmpint(error_of(r), ==, 0);
	g_clear_pointer(&r, json_node_unref);
	config->kiosk = FALSE;

	gsurf_site_settings_set_default(NULL);
	gsurf_config_set_default(NULL);
}

/* Two gsurf on one data directory (session slots): each write is laid
 * over what the file holds, so neither loses the other's choices
 * (#567: the file was written from one process's memory). */
static void
test_two_instances(void)
{
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-site-settings-XXXXXX", NULL);
	g_autofree gchar *path = g_build_filename(dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autoptr(GsurfSiteSettings) a = gsurf_site_settings_new(path);
	g_autoptr(GsurfSiteSettings) b = gsurf_site_settings_new(path);
	g_autoptr(GsurfSiteSettings) later = NULL;
	g_autoptr(GError) error = NULL;
	gchar *v;

	g_assert_true(gsurf_site_settings_load(a, &error));
	g_assert_true(gsurf_site_settings_load(b, &error));
	/* A turns JavaScript off for one site; B, which never saw that, then
	 * changes another site, and resets a third */
	g_assert_true(gsurf_site_settings_set(a, "one.example", "javascript", "off", &error));
	g_assert_true(gsurf_site_settings_set(b, "two.example", "images", "off", &error));
	g_assert_true(gsurf_site_settings_reset_site(b, "three.example", &error));
	g_assert_true(gsurf_site_settings_set(a, "three.example", "autoplay", "deny", &error));
	g_assert_true(gsurf_site_settings_reset_site(b, "two.example", &error));
	g_assert_no_error(error);

	later = gsurf_site_settings_new(path);
	g_assert_true(gsurf_site_settings_load(later, &error));
	v = gsurf_site_settings_lookup(later, "one.example", "javascript", NULL);
	g_assert_cmpstr(v, ==, "false");
	g_free(v);
	v = gsurf_site_settings_lookup(later, "three.example", "autoplay", NULL);
	g_assert_cmpstr(v, ==, "deny");
	g_free(v);
	v = gsurf_site_settings_lookup(later, "two.example", "images", NULL);
	g_assert_null(v);   /* reset by B: nothing chosen any more */
	g_free(v);
	/* B's memory follows the file it merged into */
	v = gsurf_site_settings_lookup(b, "one.example", "javascript", NULL);
	g_assert_cmpstr(v, ==, "false");
	g_free(v);
}

/* reset_site() saves the other choices even when forgetting the zoom
 * fails (#573: they were dropped in memory only, back at the next
 * start). */
static void
test_reset_zoom_write_fails(void)
{
	g_autofree gchar *dir = fresh_dir("reset-zoom-fails");
	g_autofree gchar *zoom_dir = g_build_filename(dir, "zoom", NULL);
	g_autofree gchar *zoom_path = g_build_filename(zoom_dir, GSURF_SITE_ZOOM_FILE_NAME, NULL);
	g_autofree gchar *path = g_build_filename(dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(zoom_path);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GsurfSiteSettings) later = NULL;
	g_autoptr(GError) error = NULL;
	gchar *v;

	if (getuid() == 0) {
		g_test_skip("root writes into read-only directories");
		return;
	}
	gsurf_site_settings_set_zoom_store(store, zoom);
	g_assert_cmpint(g_mkdir_with_parents(zoom_dir, 0700), ==, 0);
	g_assert_true(gsurf_site_settings_set(store, "r.example", "zoom", "2", &error));
	g_assert_true(gsurf_site_settings_set(store, "r.example", "javascript", "off", &error));
	g_assert_no_error(error);
	/* the zoom store's directory turns read-only */
	g_assert_cmpint(g_chmod(zoom_dir, 0500), ==, 0);
	gsurf_site_settings_reset_site(store, "r.example", &error);
	g_clear_error(&error);
	g_assert_cmpint(g_chmod(zoom_dir, 0700), ==, 0);

	later = gsurf_site_settings_new(path);
	g_assert_true(gsurf_site_settings_load(later, &error));
	v = gsurf_site_settings_lookup(later, "r.example", "javascript", NULL);
	g_assert_null(v);
}

/* A file that is there but cannot be read (no permission) is kept as
 * .bad before the next change writes a new one (#574: it was replaced
 * outright). */
static void
test_unreadable_kept(void)
{
	g_autofree gchar *dir = fresh_dir("unreadable");
	g_autofree gchar *path = g_build_filename(dir, GSURF_SITE_SETTINGS_FILE_NAME, NULL);
	g_autofree gchar *bad = g_strconcat(path, ".bad", NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *kept = NULL;

	if (getuid() == 0) {
		g_test_skip("root reads mode 000 files");
		return;
	}
	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(path, "version: 1\nsites:\n  \"a.example\":\n"
		"    images: false\n", -1, NULL));
	g_assert_cmpint(g_chmod(path, 0000), ==, 0);
	g_assert_false(gsurf_site_settings_load(store, &error));
	g_clear_error(&error);
	/* still unreadable when the change is written: set aside, not lost
	 * (a file readable again by then is merged instead, see
	 * save_change()) */
	g_assert_true(gsurf_site_settings_set(store, "b.example", "javascript", "off", &error));
	g_assert_no_error(error);
	g_assert_true(g_file_test(bad, G_FILE_TEST_EXISTS));
	g_assert_cmpint(g_chmod(bad, 0600), ==, 0);
	g_assert_true(g_file_get_contents(bad, &kept, NULL, NULL));
	g_assert_nonnull(strstr(kept, "a.example"));
}

int
main(int argc, char **argv)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *data_home = NULL;
	int status;

	/* A private XDG_DATA_HOME before GLib caches it (the dark_mode
	 * module's old file lives there). */
	tmp_root = g_dir_make_tmp("gsurf-site-settings-XXXXXX", &error);
	g_assert_no_error(error);
	data_home = g_build_filename(tmp_root, "xdg-data", NULL);
	g_setenv("XDG_DATA_HOME", data_home, TRUE);

	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/site-settings/keys", test_keys);
	g_test_add_func("/gsurf/site-settings/values", test_values);
	g_test_add_func("/gsurf/site-settings/patterns", test_patterns);
	g_test_add_func("/gsurf/site-settings/precedence", test_precedence);
	g_test_add_func("/gsurf/site-settings/config-section", test_config_section);
	g_test_add_func("/gsurf/site-settings/file", test_file);
	g_test_add_func("/gsurf/site-settings/file-bad", test_file_bad);
	g_test_add_func("/gsurf/site-settings/two-instances", test_two_instances);
	g_test_add_func("/gsurf/site-settings/reset-zoom-write-fails", test_reset_zoom_write_fails);
	g_test_add_func("/gsurf/site-settings/unreadable-kept", test_unreadable_kept);
	g_test_add_func("/gsurf/site-settings/memory-only", test_memory_only);
	g_test_add_func("/gsurf/site-settings/changed-signal", test_changed_signal);
	g_test_add_func("/gsurf/site-settings/zoom", test_zoom);
	g_test_add_func("/gsurf/site-settings/apply", test_apply);
	g_test_add_func("/gsurf/site-settings/apply-live-discarded", test_apply_live_discarded);
	g_test_add_func("/gsurf/site-settings/permissions", test_permissions);
	g_test_add_func("/gsurf/site-settings/permission-provisional",
		test_permission_provisional);
	g_test_add_func("/gsurf/site-settings/permission-module", test_permission_module);
	g_test_add_func("/gsurf/site-settings/dark-mode", test_dark_mode);
	g_test_add_func("/gsurf/site-settings/dark-mode-ephemeral", test_dark_mode_ephemeral);
	g_test_add_func("/gsurf/site-settings/commands", test_commands);
	g_test_add_func("/gsurf/site-settings/list-keys", test_list_keys);
	g_test_add_func("/gsurf/site-settings/control", test_control);
	status = g_test_run();

	g_assert_true(gsurf_test_rmtree(tmp_root));
	g_free(tmp_root);
	return status;
}
