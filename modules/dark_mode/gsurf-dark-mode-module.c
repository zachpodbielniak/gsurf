/*
 * gsurf-dark-mode-module.c - Dark mode with per-site rules
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Dark Reader-like dark mode. Four modes: off, native (the page's own
 * dark theme through color-scheme and prefers-color-scheme), filter (a
 * CSS invert filter with brightness/contrast/sepia/grayscale, media
 * re-inverted) and dynamic (the vendored upstream Dark Reader engine).
 * Config rules choose a mode and adjustments per host; a runtime per-site
 * toggle is the `dark_mode` per-site setting (#GsurfSiteSettings,
 * site-settings.yaml, since 0.11.0) and a global toggle switches
 * everything off and on again. The old state file
 * ($XDG_DATA_HOME/gsurf/dark_mode/sites.yaml) is migrated into the site
 * settings once (and kept as sites.yaml.migrated); without a persistent
 * site settings store it is still read and written as before.
 *
 * Implements:
 *   - #GsurfScriptInjector: one document-start script per view, in the
 *     isolated world "gsurf-dark-mode", carrying the page engine
 *     (js/dark-mode.js) and the current state as JSON. inject() runs once
 *     per view without a URI, so the page decides per host itself.
 *   - #GsurfActionHandler: dark-mode-toggle and dark-mode-toggle-site.
 *   - #GsurfInputHandler / #GsurfKeybindProvider: key_toggle and
 *     key_toggle_site.
 *
 * Runtime changes reach open views twice: as an appended document-start
 * script (new documents start from the new state with no flash) and by
 * evaluating it once in the current main frame (the open page changes
 * at once). See docs/dark-mode.org.
 */

#define G_LOG_DOMAIN "gsurf-dark-mode"

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <glib/gstdio.h>
#include <yaml-glib.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include "gsurf-dark-mode-resources.h"

/* The isolated script world and the message handler the engine posts to. */
#define GSURF_DARK_MODE_WORLD              "gsurf-dark-mode"
#define GSURF_DARK_MODE_MESSAGE            "gsurf_dark_mode"
/* Keep in step with DARKREADER_VERSION in the module Makefile. */
#define GSURF_DARK_MODE_DARKREADER_VERSION "4.9.133"

#define GSURF_DARK_MODE_RES_ENGINE         "/org/gsurf/dark_mode/dark-mode.js"
#define GSURF_DARK_MODE_RES_DARKREADER     "/org/gsurf/dark_mode/darkreader.js"

/* Ctrl+Shift+d stays with the bookmarks module. */
#define GSURF_DARK_MODE_KEY_TOGGLE         "Ctrl+Alt+d"
#define GSURF_DARK_MODE_KEY_TOGGLE_SITE    "Ctrl+Alt+Shift+d"

/* Mode used when a site is toggled on but neither its rule nor the
 * global mode darkens anything (off, or legacy auto). */
#define GSURF_DARK_MODE_FALLBACK           "filter"

/**
 * DarkMode:
 * @DARK_MODE_UNSET: (rules only) keep the global mode
 * @DARK_MODE_OFF: leave the page alone
 * @DARK_MODE_NATIVE: color-scheme dark + prefers-color-scheme rewriting
 * @DARK_MODE_FILTER: CSS invert filter
 * @DARK_MODE_DYNAMIC: the vendored Dark Reader engine
 */
typedef enum {
	DARK_MODE_UNSET = -1,
	DARK_MODE_OFF = 0,
	DARK_MODE_NATIVE,
	DARK_MODE_FILTER,
	DARK_MODE_DYNAMIC
} DarkMode;

static const gchar *const mode_names[] = { "off", "native", "filter", "dynamic" };

/* The four colour adjustments, in percent, with their valid range and
 * the value that leaves the page unchanged. */
#define N_ADJUST 4
static const struct {
	const gchar *key;
	gint         min;
	gint         max;
	gint         neutral;
} adjust_keys[N_ADJUST] = {
	{ "brightness", 0, 200, 100 },
	{ "contrast",   0, 200, 100 },
	{ "sepia",      0, 100, 0 },
	{ "grayscale",  0, 100, 0 },
};

/*
 * DarkSettings:
 *
 * The global settings or one site rule. In a rule, DARK_MODE_UNSET and
 * an adjustment of -1 mean "inherit the global value".
 * follow_system marks native mode with the scheme "light dark" (legacy
 * mode: auto), which follows the system preference instead of forcing
 * dark.
 */
typedef struct {
	gint     mode;
	gboolean follow_system;
	gint     adjust[N_ADJUST];
} DarkSettings;

#define GSURF_TYPE_DARK_MODE_MODULE (gsurf_dark_mode_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfDarkModeModule, gsurf_dark_mode_module,
                     GSURF, DARK_MODE_MODULE, GsurfModule)

struct _GsurfDarkModeModule
{
	GsurfModule      parent_instance;

	/* Configuration (replaced as a whole by configure()). */
	DarkSettings     global;
	GsurfHostRules  *rules;          /* site rule patterns */
	GArray          *rule_settings;  /* DarkSettings, same index as rules */
	gchar           *key_toggle;     /* normalized, NULL = unbound */
	gchar           *key_toggle_site;

	/* Runtime state. */
	gboolean         enabled;        /* the global switch, not persisted */
	gboolean         suspended;      /* the module is switched off */
	GHashTable      *overrides;      /* host -> GINT_TO_POINTER(dark) */
	gchar           *state_file;
	gboolean         state_file_bad; /* unparsable: kept aside on save */
	guint64          version;        /* bumped on every state change */

	/* Views we injected into (weak; removed on finalization). */
	GHashTable      *views;

	/* The per-site settings store followed (a ref), or NULL. */
	GsurfSiteSettings *store;

	/* Assets, loaded from the GResource on first use. */
	gchar           *engine_js;
	gchar           *darkreader_js;
};

enum {
	PROP_0,
	PROP_ENABLED,
	PROP_STATE_JSON,
	PROP_STATE_FILE,
	PROP_PRELOAD_ENGINE,
	PROP_KEY_TOGGLE,
	PROP_KEY_TOGGLE_SITE,
	N_PROPS
};

static GParamSpec *props[N_PROPS];

static void gsurf_dark_mode_injector_init(GsurfScriptInjectorInterface *iface);
static void gsurf_dark_mode_action_init(GsurfActionHandlerInterface *iface);
static void gsurf_dark_mode_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_dark_mode_keybind_init(GsurfKeybindProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfDarkModeModule, gsurf_dark_mode_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_dark_mode_injector_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_ACTION_HANDLER, gsurf_dark_mode_action_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_dark_mode_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_dark_mode_keybind_init))

/* ------------------------------------------------------------------ */
/* Settings helpers                                                    */
/* ------------------------------------------------------------------ */

/* Global defaults: legacy "mode: auto" (native, light dark), neutral
 * adjustments. A missing mode key keeps the module's historical
 * behaviour. */
static void
settings_init_global(DarkSettings *s)
{
	guint i;

	s->mode = DARK_MODE_NATIVE;
	s->follow_system = TRUE;
	for (i = 0; i < N_ADJUST; i++)
		s->adjust[i] = adjust_keys[i].neutral;
}

/* A rule inherits everything until it sets a key. */
static void
settings_init_rule(DarkSettings *s)
{
	guint i;

	s->mode = DARK_MODE_UNSET;
	s->follow_system = FALSE;
	for (i = 0; i < N_ADJUST; i++)
		s->adjust[i] = -1;
}

/* Whether @mode actually darkens a page (legacy auto only follows the
 * system preference). Mirrors is_dark() in js/dark-mode.js. */
static gboolean
mode_is_dark(gint mode, gboolean follow_system)
{
	return mode > DARK_MODE_OFF && !(mode == DARK_MODE_NATIVE && follow_system);
}

/* Lowercase host without IPv6 brackets or trailing dots, matching
 * normalize_host() in the page engine; NULL when nothing is left. */
static gchar *
normalize_host(const gchar *host)
{
	g_autofree gchar *lower = NULL;
	gsize len;

	if (host == NULL)
		return NULL;
	lower = g_ascii_strdown(host, -1);
	len = strlen(lower);
	if (len >= 2 && lower[0] == '[' && lower[len - 1] == ']') {
		memmove(lower, lower + 1, len - 2);
		lower[len - 2] = '\0';
		len -= 2;
	}
	while (len > 0 && lower[len - 1] == '.')
		lower[--len] = '\0';
	if (len == 0)
		return NULL;
	return g_steal_pointer(&lower);
}

/* Parse a YAML boolean scalar (true/false, yes/no, on/off, 1/0). */
static gboolean
parse_bool(const gchar *text, gboolean *out)
{
	static const gchar *const yes[] = { "true", "yes", "on", "1" };
	static const gchar *const no[] = { "false", "no", "off", "0" };
	guint i;

	if (text == NULL)
		return FALSE;
	for (i = 0; i < G_N_ELEMENTS(yes); i++) {
		if (g_ascii_strcasecmp(text, yes[i]) == 0) {
			*out = TRUE;
			return TRUE;
		}
		if (g_ascii_strcasecmp(text, no[i]) == 0) {
			*out = FALSE;
			return TRUE;
		}
	}
	return FALSE;
}

/* The raw text of a scalar node, or NULL for any other node shape. */
static const gchar *
scalar_text(YamlNode *node)
{
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SCALAR)
		return NULL;
	return yaml_node_get_scalar(node);
}

/*
 * parse_mode:
 * @where: "dark_mode" or "dark_mode.sites[N]" for messages
 * @text: (nullable): the mode name (config->modules.dark_mode.mode, or a
 *   rule's)
 * @force_css: legacy force_dark_css (maps "dark" to filter)
 * @out: (out): the settings to update (mode and follow_system)
 *
 * Accepts off | native | filter | dynamic and the legacy names
 * dark (native, or filter with force_dark_css), auto (native following
 * the system scheme) and light (off). Warns and leaves @out untouched
 * on anything else.
 */
static void
parse_mode(const gchar *where, const gchar *text, gboolean force_css, DarkSettings *out)
{
	guint i;

	if (text == NULL || *text == '\0') {
		g_warning("%s.mode: expected one of off, native, filter, dynamic", where);
		return;
	}
	for (i = 0; i < G_N_ELEMENTS(mode_names); i++) {
		if (g_ascii_strcasecmp(text, mode_names[i]) == 0) {
			out->mode = (gint)i;
			out->follow_system = FALSE;
			return;
		}
	}
	/* Legacy values from before per-site rules. */
	if (g_ascii_strcasecmp(text, "dark") == 0) {
		out->mode = force_css ? DARK_MODE_FILTER : DARK_MODE_NATIVE;
		out->follow_system = FALSE;
	} else if (g_ascii_strcasecmp(text, "auto") == 0) {
		out->mode = DARK_MODE_NATIVE;
		out->follow_system = TRUE;
	} else if (g_ascii_strcasecmp(text, "light") == 0) {
		out->mode = DARK_MODE_OFF;
		out->follow_system = FALSE;
	} else {
		g_warning("%s.mode: unknown mode '%s' (expected off, native, filter or dynamic)",
			where, text);
	}
}

/* Take one adjustment if it is within its range; warn otherwise. */
static void
parse_adjust(const gchar *where, guint index, gint value, DarkSettings *out)
{
	if (value < adjust_keys[index].min || value > adjust_keys[index].max) {
		g_warning("%s.%s: %d is outside %d-%d", where, adjust_keys[index].key, value,
			adjust_keys[index].min, adjust_keys[index].max);
		return;
	}
	out->adjust[index] = value;
}

/*
 * parse_global:
 * @opts: config->modules.dark_mode
 * @out: (inout): the global settings, at their defaults
 *
 * The global mode and adjustments; bad values are reported and keep
 * their default. A %NULL mode is the default (legacy auto).
 */
static void
parse_global(const GsurfDarkModeConfig *opts, DarkSettings *out)
{
	const gint adjust[N_ADJUST] = {
		opts->brightness, opts->contrast, opts->sepia, opts->grayscale
	};
	guint i;

	if (opts->mode != NULL)
		parse_mode("dark_mode", opts->mode, opts->force_dark_css, out);
	for (i = 0; i < N_ADJUST; i++)
		parse_adjust("dark_mode", i, adjust[i], out);
}

/* The configured key, normalized; NULL or "" unbinds it. */
static gchar *
parse_key(const gchar *text)
{
	if (text == NULL || *text == '\0')
		return NULL;
	return gsurf_keys_normalize(text);
}

/*
 * parse_sites:
 * @self: the module
 * @sites: (nullable) (element-type GsurfDarkModeConfigSite): the rules
 *
 * Builds the rule list. A rule without a pattern or with a bad regex is
 * skipped with a warning; bad values inside a good rule (an unknown
 * mode, an adjustment out of range) are dropped individually and
 * inherit.
 */
static void
parse_sites(GsurfDarkModeModule *self, GPtrArray *sites)
{
	guint i, j;

	for (i = 0; sites != NULL && i < sites->len; i++) {
		const GsurfDarkModeConfigSite *site = g_ptr_array_index(sites, i);
		g_autofree gchar *where = g_strdup_printf("dark_mode.sites[%u]", i);
		g_autoptr(GError) error = NULL;
		const gint adjust[N_ADJUST] = {
			site->brightness, site->contrast, site->sepia, site->grayscale
		};
		DarkSettings rule;

		settings_init_rule(&rule);

		/* 1. The rule needs a pattern (a C config can leave it out). */
		if (site->match == NULL || *site->match == '\0') {
			g_warning("%s: expected a mapping with a \"match\" host pattern", where);
			continue;
		}

		/* 2. The pattern must compile (GRegex; the page uses RegExp). */
		if (!gsurf_host_rules_add(self->rules, site->match, NULL, &error)) {
			g_warning("%s: %s", where, error->message);
			continue;
		}

		/* 3. Its settings; bad values are dropped, the rule is kept.
		 *    -1 is "inherit" for an adjustment. */
		if (site->mode != NULL)
			parse_mode(where, site->mode, site->force_dark_css, &rule);
		for (j = 0; j < N_ADJUST; j++) {
			if (adjust[j] != -1)
				parse_adjust(where, j, adjust[j], &rule);
		}
		g_array_append_val(self->rule_settings, rule);
	}
}

/* ------------------------------------------------------------------ */
/* State JSON (what the page engine receives)                          */
/* ------------------------------------------------------------------ */

static void
add_mode(JsonBuilder *b, gint mode, gboolean follow_system)
{
	json_builder_set_member_name(b, "mode");
	json_builder_add_string_value(b, mode_names[mode]);
	json_builder_set_member_name(b, "scheme");
	json_builder_add_string_value(b, follow_system ? "light dark" : "dark");
}

/* Build the state object described at the top of js/dark-mode.js. */
static gchar *
build_state_json(GsurfDarkModeModule *self)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonGenerator) gen = json_generator_new();
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GList) hosts = NULL;
	GList *l;
	guint i, j;

	json_builder_begin_object(b);

	json_builder_set_member_name(b, "version");
	json_builder_add_int_value(b, (gint64)self->version);
	json_builder_set_member_name(b, "enabled");
	json_builder_add_boolean_value(b, self->enabled && !self->suspended);
	json_builder_set_member_name(b, "fallback");
	json_builder_add_string_value(b, GSURF_DARK_MODE_FALLBACK);

	/* Global settings: every key present. */
	json_builder_set_member_name(b, "global");
	json_builder_begin_object(b);
	add_mode(b, self->global.mode, self->global.follow_system);
	for (j = 0; j < N_ADJUST; j++) {
		json_builder_set_member_name(b, adjust_keys[j].key);
		json_builder_add_int_value(b, self->global.adjust[j]);
	}
	json_builder_end_object(b);

	/* Rules: only the keys each one sets. */
	json_builder_set_member_name(b, "rules");
	json_builder_begin_array(b);
	for (i = 0; i < self->rule_settings->len; i++) {
		DarkSettings *r = &g_array_index(self->rule_settings, DarkSettings, i);

		json_builder_begin_object(b);
		json_builder_set_member_name(b, "pattern");
		json_builder_add_string_value(b, gsurf_host_rules_get_pattern(self->rules, i));
		if (r->mode != DARK_MODE_UNSET)
			add_mode(b, r->mode, r->follow_system);
		for (j = 0; j < N_ADJUST; j++) {
			if (r->adjust[j] < 0)
				continue;
			json_builder_set_member_name(b, adjust_keys[j].key);
			json_builder_add_int_value(b, r->adjust[j]);
		}
		json_builder_end_object(b);
	}
	json_builder_end_array(b);

	/* Per-site overrides, sorted for stable output. */
	json_builder_set_member_name(b, "overrides");
	json_builder_begin_object(b);
	hosts = g_list_sort(g_hash_table_get_keys(self->overrides), (GCompareFunc)g_strcmp0);
	for (l = hosts; l != NULL; l = l->next) {
		json_builder_set_member_name(b, l->data);
		json_builder_add_boolean_value(b,
			GPOINTER_TO_INT(g_hash_table_lookup(self->overrides, l->data)));
	}
	json_builder_end_object(b);

	/* The per-site settings' dark_mode rules, in precedence order (the
	 * page takes the first that matches); none without a store. */
	if (self->store != NULL) {
		g_autoptr(GPtrArray) site_rules = gsurf_site_settings_list_rules(self->store,
			"dark_mode");

		json_builder_set_member_name(b, "site_rules");
		json_builder_begin_array(b);
		for (i = 0; i < site_rules->len; i++) {
			GsurfSiteSettingsRule *rule = g_ptr_array_index(site_rules, i);

			json_builder_begin_object(b);
			json_builder_set_member_name(b, "pattern");
			json_builder_add_string_value(b, rule->pattern);
			json_builder_set_member_name(b, "dark");
			json_builder_add_boolean_value(b, g_strcmp0(rule->value, "true") == 0);
			json_builder_end_object(b);
		}
		json_builder_end_array(b);
	}

	json_builder_end_object(b);

	root = json_builder_get_root(b);
	json_generator_set_root(gen, root);
	return json_generator_to_data(gen, NULL);
}

/* ------------------------------------------------------------------ */
/* State file: $XDG_DATA_HOME/gsurf/dark_mode/sites.yaml               */
/* ------------------------------------------------------------------ */

/*
 * load_state_file:
 *
 * Replaces the overrides with the file's "sites" mapping (host:
 * true|false). A missing file means no overrides. Loose permissions are
 * reported (the next save rewrites it 0600); an unparsable file is
 * ignored and set aside as sites.yaml.bad on the next save. Bad entries
 * are skipped individually.
 */
static void
load_state_file(GsurfDarkModeModule *self)
{
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) error = NULL;
	YamlDocument *doc;
	YamlNode *root, *sites;
	YamlMapping *map;
	guint i, n;

	g_hash_table_remove_all(self->overrides);
	self->state_file_bad = FALSE;
	if (!g_file_test(self->state_file, G_FILE_TEST_EXISTS))
		return;

	/* 1. Permissions: report, but still use the data. */
	if (!gsurf_private_file_is_private(self->state_file, &error)) {
		g_warning("%s: %s; it is rewritten with mode 0600 on the next save",
			self->state_file, error->message);
		g_clear_error(&error);
	}

	/* 2. Parse. */
	parser = yaml_parser_new();
	if (!yaml_parser_load_from_file(parser, self->state_file, &error)) {
		g_warning("%s: %s; ignoring it", self->state_file, error->message);
		self->state_file_bad = TRUE;
		return;
	}
	doc = yaml_parser_get_document(parser, 0);
	root = doc != NULL ? yaml_document_get_root(doc) : NULL;
	if (root == NULL || yaml_node_get_node_type(root) == YAML_NODE_NULL)
		return;   /* empty file */
	if (yaml_node_get_node_type(root) != YAML_NODE_MAPPING) {
		g_warning("%s: expected a mapping with a \"sites\" member; ignoring it",
			self->state_file);
		self->state_file_bad = TRUE;
		return;
	}
	map = yaml_node_get_mapping(root);
	sites = yaml_mapping_get_member(map, "sites");
	if (sites == NULL || yaml_node_get_node_type(sites) == YAML_NODE_NULL)
		return;
	if (yaml_node_get_node_type(sites) != YAML_NODE_MAPPING) {
		g_warning("%s: \"sites\" must map host names to true or false; ignoring it",
			self->state_file);
		self->state_file_bad = TRUE;
		return;
	}

	/* 3. Entries. */
	map = yaml_node_get_mapping(sites);
	n = yaml_mapping_get_size(map);
	for (i = 0; i < n; i++) {
		g_autofree gchar *host = normalize_host(yaml_mapping_get_key(map, i));
		gboolean dark = FALSE;

		if (host == NULL) {
			g_warning("%s: empty host name skipped", self->state_file);
			continue;
		}
		if (!parse_bool(scalar_text(yaml_mapping_get_value(map, i)), &dark)) {
			g_warning("%s: %s: expected true or false", self->state_file, host);
			continue;
		}
		g_hash_table_replace(self->overrides, g_steal_pointer(&host), GINT_TO_POINTER(dark));
	}
}

/* Quote @text as a YAML double-quoted scalar (hosts are plain ASCII;
 * quotes, backslashes and control characters are escaped or dropped). */
static void
append_quoted(GString *out, const gchar *text)
{
	const gchar *p;

	g_string_append_c(out, '"');
	for (p = text; *p != '\0'; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(out, '\\');
		if ((guchar)*p >= 0x20)
			g_string_append_c(out, *p);
	}
	g_string_append_c(out, '"');
}

/* Write the overrides atomically with mode 0600 (directory 0700). */
static gboolean
save_state_file(GsurfDarkModeModule *self)
{
	g_autoptr(GString) out = g_string_new(NULL);
	g_autoptr(GList) hosts = NULL;
	g_autoptr(GError) error = NULL;
	GList *l;

	/* Keep an unparsable file the user may want to recover. */
	if (self->state_file_bad) {
		g_autofree gchar *bad = g_strconcat(self->state_file, ".bad", NULL);

		if (g_rename(self->state_file, bad) == 0)
			g_message("dark_mode: kept the unreadable state file as %s", bad);
		self->state_file_bad = FALSE;
	}

	g_string_append(out,
		"# gsurf dark_mode per-site overrides, written by dark-mode-toggle-site.\n"
		"# true: always dark, false: never dark. Overrides the config's\n"
		"# dark_mode.sites rules; see docs/dark-mode.org.\n"
		"version: 1\n");
	hosts = g_list_sort(g_hash_table_get_keys(self->overrides), (GCompareFunc)g_strcmp0);
	if (hosts == NULL)
		g_string_append(out, "sites: {}\n");
	else
		g_string_append(out, "sites:\n");
	for (l = hosts; l != NULL; l = l->next) {
		g_string_append(out, "  ");
		append_quoted(out, l->data);
		g_string_append_printf(out, ": %s\n",
			GPOINTER_TO_INT(g_hash_table_lookup(self->overrides, l->data)) ? "true" : "false");
	}

	if (!gsurf_private_write(self->state_file, out->str, (gssize)out->len, &error)) {
		g_warning("%s: %s", self->state_file, error->message);
		return FALSE;
	}
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* Assets and views                                                    */
/* ------------------------------------------------------------------ */

/* Load a compiled-in asset as a NUL-terminated string. */
static gchar *
load_resource(const gchar *path)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) bytes = g_resource_lookup_data(gsurf_dark_mode_res_get_resource(),
		path, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
	gsize size = 0;
	const gchar *data;

	if (bytes == NULL) {
		g_critical("dark_mode: missing built-in asset %s: %s", path, error->message);
		return g_strdup("");
	}
	data = g_bytes_get_data(bytes, &size);
	return g_strndup(data, size);
}

static const gchar *
engine_source(GsurfDarkModeModule *self)
{
	if (self->engine_js == NULL)
		self->engine_js = load_resource(GSURF_DARK_MODE_RES_ENGINE);
	return self->engine_js;
}

static const gchar *
darkreader_source(GsurfDarkModeModule *self)
{
	if (self->darkreader_js == NULL)
		self->darkreader_js = load_resource(GSURF_DARK_MODE_RES_DARKREADER);
	return self->darkreader_js;
}

/* Dark Reader is preloaded into every frame only when the global mode
 * is dynamic: then every page needs it. Sites that reach dynamic mode
 * through a rule or an override load it on demand (main frame). */
static gboolean
preload_engine(GsurfDarkModeModule *self)
{
	return self->global.mode == DARK_MODE_DYNAMIC;
}

static void
on_view_finalized(gpointer data, GObject *where_the_view_was)
{
	GsurfDarkModeModule *self = data;

	g_hash_table_remove(self->views, where_the_view_was);
}

/* Log (at debug level) a failed live update: the page may be between
 * documents, or have no engine (about:blank before the first load). */
static void
on_eval_done(GObject *source, GAsyncResult *result, gpointer data)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *value = gsurf_view_run_javascript_in_world_finish(
		GSURF_VIEW(source), result, &error);

	(void)data;
	if (error != NULL)
		g_debug("dark_mode: live update failed: %s", error->message);
}

/* The tag of the document-start script that carries the state. */
#define DARK_STATE_TAG "gsurf-dark-mode-state"

/* Deliver the current state to every open view: for documents loaded
 * later (a tagged document-start script, replaced on every change) and
 * for the current one. */
static void
push_state(GsurfDarkModeModule *self)
{
	g_autofree gchar *json = NULL;
	g_autofree gchar *script = NULL;
	GHashTableIter iter;
	gpointer key;

	if (g_hash_table_size(self->views) == 0)
		return;
	json = build_state_json(self);
	script = g_strdup_printf(
		"globalThis.__gsurf_dark !== undefined && __gsurf_dark.set_state(%s), void 0;", json);
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &key, NULL)) {
		GsurfView *view = key;

		/* one state script per view, replaced: adding one per change
		 * piled up scripts that every new document ran in turn */
		gsurf_view_remove_tagged_user_scripts(view, DARK_STATE_TAG);
		gsurf_view_add_tagged_user_script(view, DARK_STATE_TAG, script,
			GSURF_USER_SCRIPT_NONE, NULL, NULL, GSURF_DARK_MODE_WORLD);
		gsurf_view_run_javascript_in_world_async(view, script, GSURF_DARK_MODE_WORLD,
			NULL, on_eval_done, NULL);
	}
}

/* The engine asks for Dark Reader when it decides "dynamic" but the
 * bundle was not preloaded: load it into the view's main frame and let
 * the engine re-apply. Only our isolated world can post here. */
static void
on_script_message(GsurfView *view, const gchar *name, const gchar *json, gpointer data)
{
	GsurfDarkModeModule *self = data;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *script = NULL;
	JsonNode *root;
	JsonObject *obj;

	(void)name;
	if (json == NULL || !json_parser_load_from_data(parser, json, -1, NULL))
		return;
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root))
		return;
	obj = json_node_get_object(root);
	if (g_strcmp0(json_object_get_string_member_with_default(obj, "type", ""),
	              "need-engine") != 0)
		return;

	script = g_strconcat(darkreader_source(self),
		"\n;globalThis.__gsurf_dark !== undefined && __gsurf_dark.engine_ready(), void 0;\n",
		NULL);
	gsurf_view_run_javascript_in_world_async(view, script, GSURF_DARK_MODE_WORLD,
		NULL, on_eval_done, NULL);
}

/* ------------------------------------------------------------------ */
/* Toggles                                                             */
/* ------------------------------------------------------------------ */

/* Whether config alone (rules, else global) darkens @host. */
static gboolean
configured_dark(GsurfDarkModeModule *self, const gchar *host)
{
	gint index = gsurf_host_rules_find(self->rules, host);

	if (index >= 0) {
		DarkSettings *r = &g_array_index(self->rule_settings, DarkSettings, index);

		if (r->mode != DARK_MODE_UNSET)
			return mode_is_dark(r->mode, r->follow_system);
	}
	return mode_is_dark(self->global.mode, self->global.follow_system);
}

static void
set_enabled(GsurfDarkModeModule *self, gboolean enabled)
{
	enabled = !!enabled;
	if (self->enabled == enabled)
		return;
	self->enabled = enabled;
	self->version++;
	push_state(self);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ENABLED]);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
}

/* Whether the legacy overrides or, without one, config alone darken
 * @host: what the site gets without a per-site setting. */
static gboolean
module_dark(GsurfDarkModeModule *self, const gchar *host)
{
	gpointer value = NULL;

	if (g_hash_table_lookup_extended(self->overrides, host, NULL, &value))
		return GPOINTER_TO_INT(value);
	return configured_dark(self, host);
}

/* Whether @host would be dark without a choice for exactly this host: a
 * choice for a wider pattern ("*.example.org") first, then the store's
 * config layer (`sites:`), then the module's own rules. */
static gboolean
dark_without_choice(GsurfDarkModeModule *self, const gchar *host)
{
	g_autoptr(GPtrArray) rules = gsurf_site_settings_list_rules(self->store, "dark_mode");
	guint i;

	for (i = 0; i < rules->len; i++) {
		GsurfSiteSettingsRule *rule = g_ptr_array_index(rules, i);

		if (rule->source != GSURF_SITE_SETTING_SOURCE_CONFIG &&
		    g_strcmp0(rule->pattern, host) == 0)
			continue;
		if (gsurf_site_settings_pattern_matches(rule->pattern, host))
			return g_strcmp0(rule->value, "true") == 0;
	}
	return module_dark(self, host);
}

/* Whether @view is in a temporary container (choices for the session). */
static gboolean
view_is_temporary(GsurfView *view)
{
	const gchar *id = gsurf_view_get_container_id(view);
	GsurfContainer *container = id != NULL
		? gsurf_container_registry_lookup(gsurf_container_registry_get_default(), id) : NULL;

	return container != NULL && gsurf_container_get_temporary(container);
}

/*
 * toggle_site:
 *
 * Flips @view's top-level host between "never dark" and dark (its rule's
 * mode, else the global mode, else filter). With a site settings store
 * the choice is the site's `dark_mode` setting (for the session only in
 * a temporary container); without one it goes to the old state file. A
 * choice equal to what the site gets anyway (a choice for a wider
 * pattern, else the `sites:` config, else the module's rules) is dropped
 * instead of stored, so only real exceptions are kept.
 */
static void
toggle_site(GsurfDarkModeModule *self, GsurfView *view)
{
	g_autofree gchar *raw = gsurf_host_from_uri(gsurf_view_get_uri(view));
	g_autofree gchar *host = normalize_host(raw);
	gboolean configured, current, want;
	gpointer value = NULL;
	g_autofree gchar *unsaved = NULL;   /* why the choice was not saved */

	if (host == NULL) {
		g_message("gsurf: dark mode: this page has no host to toggle");
		return;
	}

	if (self->store != NULL) {
		g_autoptr(GError) error = NULL;
		gboolean chosen;

		/* 1. The site settings: what the site gets, and without a choice. */
		configured = dark_without_choice(self, host);
		current = gsurf_site_settings_lookup_boolean(self->store, host, "dark_mode", &chosen)
			? chosen : configured;
		want = !current;
		if (!gsurf_site_settings_set_full(self->store, host, "dark_mode",
				want == configured ? NULL : (want ? "true" : "false"),
				view_is_temporary(view), &error)) {
			g_warning("gsurf: dark mode: %s", error->message);
			unsaved = g_strdup(error->message);
		}
		/* The store's changed signal pushed the new state. */
	} else {
		/* 2. No store: the old state file. */
		configured = configured_dark(self, host);
		current = g_hash_table_lookup_extended(self->overrides, host, NULL, &value)
			? GPOINTER_TO_INT(value) : configured;
		want = !current;
		if (want == configured)
			g_hash_table_remove(self->overrides, host);
		else
			g_hash_table_replace(self->overrides, g_strdup(host), GINT_TO_POINTER(want));

		self->version++;
		if (!save_state_file(self))
			unsaved = g_strdup_printf("cannot write %s", self->state_file);
		push_state(self);
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
	}
	/* The echo area (logged when there is none). */
	{
		/* In effect now either way; say so when it will not survive a
		 * restart rather than report a plain success. */
		g_autofree gchar *text = g_strdup_printf("Dark mode %s for %s%s%s%s%s",
			want ? "on" : "off", host,
			self->enabled ? "" : " (dark mode is switched off globally)",
			unsaved != NULL ? " (not saved: " : "", unsaved != NULL ? unsaved : "",
			unsaved != NULL ? ")" : "");

		gsurf_prompt_message(NULL, text);
	}
}

/* ------------------------------------------------------------------ */
/* Site settings                                                       */
/* ------------------------------------------------------------------ */

/* A dark_mode choice changed (or a site was reset): every open view
 * gets the new state. */
static void
on_site_changed(GsurfSiteSettings *store, const gchar *pattern, const gchar *key,
                gpointer data)
{
	GsurfDarkModeModule *self = data;

	(void)store;
	(void)pattern;
	if (key != NULL && g_strcmp0(key, "dark_mode") != 0)
		return;
	self->version++;
	push_state(self);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
}

/* What the module would do for @host without a per-site setting (for
 * the site-settings list). */
static gchar *
on_query_default(GsurfSiteSettings *store, const gchar *host, const gchar *key,
                 gpointer data)
{
	GsurfDarkModeModule *self = data;

	(void)store;
	if (g_strcmp0(key, "dark_mode") != 0 || !gsurf_module_is_active(GSURF_MODULE(self)))
		return NULL;
	return g_strdup(module_dark(self, host) ? "true" : "false");
}

/* Follow the default site settings store (connect, or move over). */
static void
follow_store(GsurfDarkModeModule *self)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();

	if (store == self->store)
		return;
	if (self->store != NULL) {
		g_signal_handlers_disconnect_by_data(self->store, self);
		g_clear_object(&self->store);
	}
	if (store == NULL)
		return;
	self->store = g_object_ref(store);
	g_signal_connect(store, "changed", G_CALLBACK(on_site_changed), self);
	g_signal_connect(store, "query-default", G_CALLBACK(on_query_default), self);
}

/*
 * migrate_state_file:
 *
 * Moves the old state file's choices into a persistent site settings
 * store once: each host without a dark_mode choice of its own gets the
 * file's, then the file is kept as sites.yaml.migrated (never deleted)
 * so it is not imported again. Without a persistent store (none, or an
 * ephemeral session) the file stays the module's legacy layer.
 */
static void
migrate_state_file(GsurfDarkModeModule *self)
{
	g_autoptr(GList) hosts = NULL;
	g_autofree gchar *moved = NULL;
	GList *l;
	gboolean ok = TRUE;

	if (self->store == NULL || gsurf_site_settings_get_path(self->store) == NULL ||
	    self->state_file_bad || g_hash_table_size(self->overrides) == 0)
		return;

	hosts = g_hash_table_get_keys(self->overrides);
	for (l = hosts; l != NULL; l = l->next) {
		g_autoptr(GHashTable) choices = gsurf_site_settings_dup_choices(self->store, l->data);
		g_autoptr(GError) error = NULL;
		gboolean dark = GPOINTER_TO_INT(g_hash_table_lookup(self->overrides, l->data));

		if (g_hash_table_contains(choices, "dark_mode"))
			continue;
		if (!gsurf_site_settings_set(self->store, l->data, "dark_mode",
				dark ? "true" : "false", &error)) {
			g_warning("%s: %s: %s; the file is kept", self->state_file,
				(const gchar *)l->data, error->message);
			ok = FALSE;
		}
	}
	if (!ok)
		return;

	/* Every choice is in the store now. */
	moved = g_strconcat(self->state_file, ".migrated", NULL);
	if (g_rename(self->state_file, moved) != 0) {
		g_warning("%s: could not rename it to %s; it is read again next time",
			self->state_file, moved);
		return;
	}
	g_message("dark_mode: moved the per-site choices of %s into the site settings "
		"(the old file is kept as %s)", self->state_file, moved);
	g_hash_table_remove_all(self->overrides);
}

/* ------------------------------------------------------------------ */
/* Hooks                                                               */
/* ------------------------------------------------------------------ */

static void
gsurf_dark_mode_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(injector);
	g_autofree gchar *json = NULL;
	g_autofree gchar *script = NULL;

	(void)uri;
	if (view == NULL || g_hash_table_contains(self->views, view))
		return;

	/* Track the view for live updates until it is finalized. */
	g_hash_table_add(self->views, view);
	g_object_weak_ref(G_OBJECT(view), on_view_finalized, self);

	/* On-demand Dark Reader requests from our world. */
	gsurf_view_register_script_message(view, GSURF_DARK_MODE_MESSAGE, GSURF_DARK_MODE_WORLD);
	g_signal_connect_object(view, "script-message::" GSURF_DARK_MODE_MESSAGE,
		G_CALLBACK(on_script_message), self, 0);

	/* Dark Reader first (when every page needs it), then the engine with
	 * the current state baked in. */
	if (preload_engine(self))
		gsurf_view_add_user_script_in_world(view, darkreader_source(self), FALSE, NULL,
			GSURF_DARK_MODE_WORLD);
	json = build_state_json(self);
	script = g_strdup_printf("%s\n__gsurf_dark.init(%s);\n", engine_source(self), json);
	gsurf_view_add_user_script_in_world(view, script, FALSE, NULL, GSURF_DARK_MODE_WORLD);
}

static void
gsurf_dark_mode_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_dark_mode_inject;
}

static gboolean
gsurf_dark_mode_handle_action(GsurfActionHandler *handler, GsurfView *view,
                              GsurfAction action)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(handler);

	switch (action) {
	case GSURF_ACTION_DARK_MODE_TOGGLE:
		set_enabled(self, !self->enabled);
		g_message("gsurf: dark mode %s", self->enabled ? "on" : "off");
		return TRUE;
	case GSURF_ACTION_DARK_MODE_TOGGLE_SITE:
		if (view == NULL)
			return FALSE;
		toggle_site(self, view);
		return TRUE;
	default:
		return FALSE;
	}
}

static void
gsurf_dark_mode_action_init(GsurfActionHandlerInterface *iface)
{
	iface->handle_action = gsurf_dark_mode_handle_action;
}

static gboolean
gsurf_dark_mode_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                                 guint keyval, guint keycode, guint state,
                                 GsurfModePolicy mode)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(handler);

	(void)keycode;
	(void)mode;
	if (self->key_toggle != NULL && gsurf_keys_match(keyval, state, self->key_toggle))
		return gsurf_dark_mode_handle_action(GSURF_ACTION_HANDLER(self), view,
			GSURF_ACTION_DARK_MODE_TOGGLE);
	if (self->key_toggle_site != NULL && gsurf_keys_match(keyval, state, self->key_toggle_site))
		return gsurf_dark_mode_handle_action(GSURF_ACTION_HANDLER(self), view,
			GSURF_ACTION_DARK_MODE_TOGGLE_SITE);
	return FALSE;
}

static void
gsurf_dark_mode_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_dark_mode_handle_key_event;
}

static void
gsurf_dark_mode_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(provider);

	gsurf_keybind_help_append(entries, self->key_toggle,
		"Toggle dark mode everywhere", "dark_mode", "dark-mode-toggle");
	gsurf_keybind_help_append(entries, self->key_toggle_site,
		"Toggle dark mode for this site", "dark_mode", "dark-mode-toggle-site");
}

static void
gsurf_dark_mode_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_dark_mode_list_keybinds;
}

/* ------------------------------------------------------------------ */
/* GsurfModule                                                         */
/* ------------------------------------------------------------------ */

static const gchar *gsurf_dark_mode_get_name(GsurfModule *m) { return "dark_mode"; }
static const gchar *gsurf_dark_mode_get_description(GsurfModule *m)
{
	return "Dark mode (native, filter or Dark Reader) with per-site rules";
}

/*
 * configure:
 *
 * Takes config->modules.dark_mode (#GsurfDarkModeConfig; YAML and C
 * configs alike) and rebuilds the whole configuration from it, so a second call
 * (or a config without a dark_mode section) leaves no earlier rule or
 * key behind. The state file is re-read; the global switch keeps its
 * runtime value. Open views receive the new state.
 */
static void
gsurf_dark_mode_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfDarkModeConfig *opts = (config != NULL) ? &config->modules.dark_mode : NULL;

	/* 1. Back to defaults. */
	settings_init_global(&self->global);
	g_clear_object(&self->rules);
	self->rules = gsurf_host_rules_new();
	g_array_set_size(self->rule_settings, 0);
	g_free(self->key_toggle);
	self->key_toggle = gsurf_keys_normalize(GSURF_DARK_MODE_KEY_TOGGLE);
	g_free(self->key_toggle_site);
	self->key_toggle_site = gsurf_keys_normalize(GSURF_DARK_MODE_KEY_TOGGLE_SITE);

	/* 2. The typed options (config->modules.dark_mode, from YAML or a C
	 *    config) over them. */
	if (opts != NULL) {
		parse_global(opts, &self->global);
		g_free(self->key_toggle);
		self->key_toggle = parse_key(opts->key_toggle);
		g_free(self->key_toggle_site);
		self->key_toggle_site = parse_key(opts->key_toggle_site);
		parse_sites(self, opts->sites);
	}

	/* 3. Persisted per-site overrides win over the rules above. The
	 * path is resolved here so a changed XDG_DATA_HOME is honoured. */
	g_free(self->state_file);
	self->state_file = g_build_filename(g_get_user_data_dir(), "gsurf", "dark_mode",
		"sites.yaml", NULL);
	load_state_file(self);

	/* 4. The per-site settings: follow the store, and move the old
	 *    state file's choices into it (once). */
	follow_store(self);
	migrate_state_file(self);

	/* 5. Hand the new state to open views. */
	self->version++;
	push_state(self);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
}

/* Hand the open views the state of a module that is @suspended or not. */
static void
set_suspended(GsurfDarkModeModule *self, gboolean suspended)
{
	if (self->suspended == suspended)
		return;
	self->suspended = suspended;
	self->version++;
	push_state(self);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
}

static gboolean
gsurf_dark_mode_activate(GsurfModule *m)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(m);

	follow_store(self);
	set_suspended(self, FALSE);
	return TRUE;
}

/* Switched off at run time: the open pages go back to their own colours,
 * and so do the later documents of the views that carry the engine. The
 * global switch keeps its value for when the module comes back. */
static void
gsurf_dark_mode_deactivate(GsurfModule *m)
{
	set_suspended(GSURF_DARK_MODE_MODULE(m), TRUE);
}

static void
gsurf_dark_mode_module_get_property(GObject *object, guint prop_id, GValue *value,
                                    GParamSpec *pspec)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(object);

	switch (prop_id) {
	case PROP_ENABLED:
		g_value_set_boolean(value, self->enabled);
		break;
	case PROP_STATE_JSON:
		g_value_take_string(value, build_state_json(self));
		break;
	case PROP_STATE_FILE:
		g_value_set_string(value, self->state_file);
		break;
	case PROP_PRELOAD_ENGINE:
		g_value_set_boolean(value, preload_engine(self));
		break;
	case PROP_KEY_TOGGLE:
		g_value_set_string(value, self->key_toggle);
		break;
	case PROP_KEY_TOGGLE_SITE:
		g_value_set_string(value, self->key_toggle_site);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
gsurf_dark_mode_module_set_property(GObject *object, guint prop_id, const GValue *value,
                                    GParamSpec *pspec)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(object);

	switch (prop_id) {
	case PROP_ENABLED:
		set_enabled(self, g_value_get_boolean(value));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
gsurf_dark_mode_module_finalize(GObject *object)
{
	GsurfDarkModeModule *self = GSURF_DARK_MODE_MODULE(object);
	GHashTableIter iter;
	gpointer key;

	/* Stop watching views that outlive the module. */
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_object_weak_unref(G_OBJECT(key), on_view_finalized, self);
	g_clear_pointer(&self->views, g_hash_table_unref);

	if (self->store != NULL)
		g_signal_handlers_disconnect_by_data(self->store, self);
	g_clear_object(&self->store);
	g_clear_object(&self->rules);
	g_clear_pointer(&self->rule_settings, g_array_unref);
	g_clear_pointer(&self->overrides, g_hash_table_unref);
	g_clear_pointer(&self->key_toggle, g_free);
	g_clear_pointer(&self->key_toggle_site, g_free);
	g_clear_pointer(&self->state_file, g_free);
	g_clear_pointer(&self->engine_js, g_free);
	g_clear_pointer(&self->darkreader_js, g_free);
	G_OBJECT_CLASS(gsurf_dark_mode_module_parent_class)->finalize(object);
}

static void
gsurf_dark_mode_module_class_init(GsurfDarkModeModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->get_property = gsurf_dark_mode_module_get_property;
	object_class->set_property = gsurf_dark_mode_module_set_property;
	object_class->finalize = gsurf_dark_mode_module_finalize;
	module_class->activate = gsurf_dark_mode_activate;
	module_class->deactivate = gsurf_dark_mode_deactivate;
	module_class->get_name = gsurf_dark_mode_get_name;
	module_class->get_description = gsurf_dark_mode_get_description;
	module_class->configure = gsurf_dark_mode_configure;

	/* The compiled-in assets (once per process; the module stays loaded
	 * for as long as its type is registered). */
	gsurf_dark_mode_res_register_resource();

	/**
	 * GsurfDarkModeModule:global-on:
	 *
	 * The global switch (dark-mode-toggle). %FALSE turns every page off
	 * regardless of rules and overrides. Runtime only; starts %TRUE.
	 */
	props[PROP_ENABLED] = g_param_spec_boolean("global-on", NULL, NULL, TRUE,
		G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfDarkModeModule:state-json:
	 *
	 * The state handed to the page engine, as JSON (for tests and
	 * debugging; see docs/dark-mode.org).
	 */
	props[PROP_STATE_JSON] = g_param_spec_string("state-json", NULL, NULL, NULL,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfDarkModeModule:state-file:
	 *
	 * Path of the per-site override file.
	 */
	props[PROP_STATE_FILE] = g_param_spec_string("state-file", NULL, NULL, NULL,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfDarkModeModule:preload-engine:
	 *
	 * Whether new views get Dark Reader in every frame at document start
	 * (global mode dynamic).
	 */
	props[PROP_PRELOAD_ENGINE] = g_param_spec_boolean("preload-engine", NULL, NULL, FALSE,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfDarkModeModule:key-toggle:
	 *
	 * The normalized global toggle key, or %NULL when unbound.
	 */
	props[PROP_KEY_TOGGLE] = g_param_spec_string("key-toggle", NULL, NULL, NULL,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfDarkModeModule:key-toggle-site:
	 *
	 * The normalized per-site toggle key, or %NULL when unbound.
	 */
	props[PROP_KEY_TOGGLE_SITE] = g_param_spec_string("key-toggle-site", NULL, NULL, NULL,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
}

static void
gsurf_dark_mode_module_init(GsurfDarkModeModule *self)
{
	settings_init_global(&self->global);
	self->rules = gsurf_host_rules_new();
	self->rule_settings = g_array_new(FALSE, TRUE, sizeof(DarkSettings));
	self->key_toggle = gsurf_keys_normalize(GSURF_DARK_MODE_KEY_TOGGLE);
	self->key_toggle_site = gsurf_keys_normalize(GSURF_DARK_MODE_KEY_TOGGLE_SITE);
	self->enabled = TRUE;
	self->overrides = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->state_file = g_build_filename(g_get_user_data_dir(), "gsurf", "dark_mode",
		"sites.yaml", NULL);
	self->views = g_hash_table_new(g_direct_hash, g_direct_equal);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_DARK_MODE_MODULE;
}
