/*
 * test-module-configs.c - The typed module configs (GsurfConfig::modules)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Two halves:
 *
 *   - the field engine (gsurf-config-field.c, compiled in): every field
 *     type loads, keeps its value on a bad one (reported), copies,
 *     frees and turns into JSON, on a fake module struct;
 *   - the real registry through the public API: defaults, YAML overlay
 *     across documents, a C config assigning fields, reload, dup with
 *     overrides, and that the shipped configs (data/default-config.yaml,
 *     data/sensible-config.yaml) load without a warning and leave every
 *     ported module at its defaults where they agree;
 *   - modules.reader: the `themes` map (order, inheritance-by-NULL,
 *     replacement), shapes it refuses, the YAML -> struct -> JSON round
 *     trip and C assignment with deep copies.
 */

#include <gsurf.h>
#include <string.h>

#include "test-util.h"
#include "../src/config/gsurf-config-field.c"

/* ===================================================================
 * The engine, on a fake module
 * =================================================================== */

typedef struct {
	gchar *name;
	gint   weight;
} FakeEntry;

typedef struct {
	gboolean    enabled;
	gboolean    flag;
	gint        count;
	gdouble     ratio;
	gchar      *text;
	gchar     **list;
	GHashTable *map;
	GPtrArray  *entries;   /* FakeEntry*: a CUSTOM field */
} FakeConfig;

static void
fake_entry_free(gpointer data)
{
	FakeEntry *entry = data;

	g_free(entry->name);
	g_free(entry);
}

/* entries: a list of { name, weight } mappings. */
static void
entries_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **entries = field;
	YamlSequence *seq;
	guint i;

	if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
		g_warning("gsurf: config: %s: expected a list; ignored", where);
		return;
	}
	g_ptr_array_set_size(*entries, 0);
	seq = yaml_node_get_sequence(node);
	for (i = 0; i < yaml_sequence_get_length(seq); i++) {
		YamlMapping *m = yaml_node_get_mapping(yaml_sequence_get_element(seq, i));
		FakeEntry *entry = g_new0(FakeEntry, 1);

		entry->name = g_strdup(yaml_mapping_get_string_member(m, "name"));
		entry->weight = (gint)yaml_mapping_get_int_member(m, "weight");
		g_ptr_array_add(*entries, entry);
	}
}

static void
entries_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

static JsonNode *
entries_to_json(gconstpointer field)
{
	GPtrArray *entries = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; entries != NULL && i < entries->len; i++)
		json_array_add_string_element(array, ((FakeEntry *)g_ptr_array_index(entries, i))->name);
	json_node_take_array(node, array);
	return node;
}

static void
entries_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = g_ptr_array_new_with_free_func(fake_entry_free);
	guint i;

	for (i = 0; from != NULL && i < from->len; i++) {
		FakeEntry *entry = g_new0(FakeEntry, 1);

		entry->name = g_strdup(((FakeEntry *)g_ptr_array_index(from, i))->name);
		entry->weight = ((FakeEntry *)g_ptr_array_index(from, i))->weight;
		g_ptr_array_add(to, entry);
	}
	*(GPtrArray **)dest = to;
}

static const GsurfConfigField fake_fields[] = {
	GSURF_CONFIG_FIELD_ROW(FakeConfig, BOOL,   "flag",  flag),
	GSURF_CONFIG_FIELD_ROW(FakeConfig, INT,    "count", count),
	GSURF_CONFIG_FIELD_ROW(FakeConfig, DOUBLE, "ratio", ratio),
	GSURF_CONFIG_FIELD_ROW(FakeConfig, STRING, "text",  text),
	GSURF_CONFIG_FIELD_ROW(FakeConfig, STRV,   "list",  list),
	GSURF_CONFIG_FIELD_ROW(FakeConfig, STRMAP, "map",   map),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(FakeConfig, "entries", entries,
		entries_load, entries_clear, entries_to_json, entries_copy),
	GSURF_CONFIG_FIELD_END
};

static void
fake_init(gpointer data)
{
	FakeConfig *config = data;

	config->flag = TRUE;
	config->count = 7;
	config->ratio = 0.5;
	config->text = g_strdup("default");
	config->map = gsurf_config_strmap_new();
	config->entries = g_ptr_array_new_with_free_func(fake_entry_free);
}

static const GsurfModuleConfigClass fake_class = {
	.name = "fake",
	.offset = 0,
	.size = sizeof(FakeConfig),
	.fields = fake_fields,
	.init = fake_init,
};

static YamlMapping *
mapping_from(const gchar *yaml, YamlParser **parser_out)
{
	g_autoptr(GError) error = NULL;
	YamlParser *parser = yaml_parser_new();

	g_assert_true(yaml_parser_load_from_data(parser, yaml, -1, &error));
	g_assert_no_error(error);
	*parser_out = parser;
	return yaml_node_get_mapping(yaml_parser_get_root(parser));
}

static gchar *
json_text(JsonNode *node)
{
	g_autoptr(JsonGenerator) generator = json_generator_new();

	json_generator_set_root(generator, node);
	return json_generator_to_data(generator, NULL);
}

static void
test_engine_load(void)
{
	FakeConfig config = { 0 };
	g_autoptr(YamlParser) parser = NULL;
	YamlMapping *m;

	gsurf_config_fields_init(&fake_class, &config);
	g_assert_true(config.flag);
	g_assert_cmpint(config.count, ==, 7);

	/* 1. Every type, and only the keys present change. */
	m = mapping_from("enabled: yes\nflag: off\ncount: -3\nratio: 1.25\n"
		"list: [a, b]\nmap: {x: one, y: ~}\n"
		"entries:\n  - {name: first, weight: 2}\n  - {name: second, weight: 5}\n",
		&parser);
	gsurf_config_fields_load(&fake_class, &config, m);
	g_assert_true(config.enabled);
	g_assert_false(config.flag);
	g_assert_cmpint(config.count, ==, -3);
	g_assert_cmpfloat(config.ratio, ==, 1.25);
	g_assert_cmpstr(config.text, ==, "default");          /* absent: kept */
	g_assert_cmpuint(g_strv_length(config.list), ==, 2);
	g_assert_cmpstr(config.list[1], ==, "b");
	g_assert_cmpstr(g_hash_table_lookup(config.map, "x"), ==, "one");
	g_assert_true(g_hash_table_contains(config.map, "y"));   /* null: unbind */
	g_assert_null(g_hash_table_lookup(config.map, "y"));
	g_assert_cmpuint(config.entries->len, ==, 2);
	g_clear_object(&parser);

	/* 2. A scalar is a list of one; null and '' strings are "". */
	m = mapping_from("list: solo\ntext: ''\n", &parser);
	gsurf_config_fields_load(&fake_class, &config, m);
	g_assert_cmpuint(g_strv_length(config.list), ==, 1);
	g_assert_cmpstr(config.list[0], ==, "solo");
	g_assert_cmpstr(config.text, ==, "");
	g_clear_object(&parser);
	m = mapping_from("text: ~\nlist: ~\n", &parser);
	gsurf_config_fields_load(&fake_class, &config, m);
	g_assert_cmpstr(config.text, ==, "");
	g_assert_null(config.list);
	g_clear_object(&parser);

	/* 3. Bad values are reported and change nothing; so is an unknown key. */
	m = mapping_from("flag: maybe\ncount: 1.5\nratio: lots\ntext: [a]\nmap: [a]\n"
		"list: {a: b}\nbogus: 1\n", &parser);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.flag: expected true or false, not 'maybe'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.count: expected a whole number, not '1.5'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.ratio: expected a number, not 'lots'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.text: expected a single value, not a list*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.map: expected a mapping*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.list: expected a list, not a mapping*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.fake.bogus: unknown option*");
	gsurf_config_fields_load(&fake_class, &config, m);
	g_test_assert_expected_messages();
	g_assert_false(config.flag);
	g_assert_cmpint(config.count, ==, -3);
	g_assert_cmpfloat(config.ratio, ==, 1.25);
	g_assert_cmpstr(config.text, ==, "");
	g_assert_null(config.list);
	g_assert_cmpuint(g_hash_table_size(config.map), ==, 2);
	g_clear_object(&parser);

	gsurf_config_fields_clear(&fake_class, &config);
	g_assert_null(config.text);
	g_assert_null(config.map);
	g_assert_null(config.entries);
}

static void
test_engine_copy_json(void)
{
	FakeConfig config = { 0 };
	FakeConfig copy = { 0 };
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(JsonNode) a = NULL;
	g_autoptr(JsonNode) b = NULL;
	g_autofree gchar *text_a = NULL;
	g_autofree gchar *text_b = NULL;
	YamlMapping *m;

	gsurf_config_fields_init(&fake_class, &config);
	m = mapping_from("list: [p, q]\nmap: {b: 2, a: 1}\nentries:\n  - {name: e, weight: 1}\n",
		&parser);
	gsurf_config_fields_load(&fake_class, &config, m);

	/* A deep copy: equal JSON, separate memory. */
	gsurf_config_fields_copy(&fake_class, &copy, &config);
	a = gsurf_config_fields_to_json(&fake_class, &config);
	b = gsurf_config_fields_to_json(&fake_class, &copy);
	text_a = json_text(a);
	text_b = json_text(b);
	g_assert_cmpstr(text_a, ==, text_b);
	g_assert_true(copy.list != config.list && copy.map != config.map &&
	              copy.entries != config.entries && copy.text != config.text);
	/* JSON: every key, maps sorted. */
	g_assert_cmpstr(text_a, ==, "{\"enabled\":false,\"flag\":true,\"count\":7,\"ratio\":0.5,"
		"\"text\":\"default\",\"list\":[\"p\",\"q\"],\"map\":{\"a\":\"1\",\"b\":\"2\"},"
		"\"entries\":[\"e\"]}");

	gsurf_config_fields_clear(&fake_class, &config);
	gsurf_config_fields_clear(&fake_class, &copy);
}

/* ===================================================================
 * The registry, through GsurfConfig
 * =================================================================== */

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

/* Documents overlay key by key; other modules keep their defaults. */
static void
test_overlay(void)
{
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n  session:\n    enabled: true\n    autosave_interval: 5\n");

	g_assert_true(config->modules.session.enabled);
	g_assert_cmpint(config->modules.session.autosave_interval, ==, 5);
	g_assert_cmpstr(config->modules.session.key_save, ==, "Ctrl+Shift+s");
	g_assert_true(config->modules.session.slots);

	/* A second document changes only what it names. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  session:\n    key_save: Ctrl+Alt+s\n", -1, NULL));
	g_assert_true(config->modules.session.enabled);
	g_assert_cmpint(config->modules.session.autosave_interval, ==, 5);
	g_assert_cmpstr(config->modules.session.key_save, ==, "Ctrl+Alt+s");

	/* A section that is not a mapping, of a ported module, is reported. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.session: expected a mapping*");
	g_assert_true(gsurf_config_load_from_data(config, "modules:\n  session: [1]\n", -1, NULL));
	g_test_assert_expected_messages();

	/* A module gsurf does not ship stays raw YAML. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  thirdparty:\n    enabled: true\n    knob: 3\n", -1, NULL));
	g_assert_nonnull(gsurf_config_get_module_node(config, "thirdparty"));
}

/* What a C config does: assign the struct. */
static void
test_c_assignment(void)
{
	g_autoptr(GsurfConfig) config = config_from(NULL);
	static const gchar *const list[] = { "a", NULL };

	config->modules.session.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.session.key_save, "Ctrl+Alt+s");
	GSURF_CONFIG_SET_STRING(config->modules.session.key_save,
		config->modules.session.key_save);           /* self-assignment is safe */
	g_assert_cmpstr(config->modules.session.key_save, ==, "Ctrl+Alt+s");
	{
		gchar **strv = NULL;

		GSURF_CONFIG_SET_STRV(strv, list);
		g_assert_cmpstr(strv[0], ==, "a");
		GSURF_CONFIG_SET_STRV(strv, NULL);
		g_assert_null(strv);
	}
}

/* config-reload: the fresh config's structs move to the live one. */
static void
test_reload(void)
{
	g_autoptr(GsurfConfig) live = config_from("modules:\n  session:\n    autosave_interval: 5\n");
	g_autoptr(GsurfConfig) fresh = config_from("modules:\n  session:\n    autosave_interval: 9\n");

	gsurf_config_reload_from(live, fresh);
	g_assert_cmpint(live->modules.session.autosave_interval, ==, 9);
	/* The source is left with defaults, not dangling pointers. */
	g_assert_cmpint(fresh->modules.session.autosave_interval, ==, 30);
	g_assert_cmpstr(fresh->modules.session.key_save, ==, "Ctrl+Shift+s");
}

/* A copy with a keymap profile's overrides overlaid. */
static void
test_dup_overrides(void)
{
	g_autoptr(GsurfConfig) config = config_from("modules:\n  session:\n    autosave_interval: 5\n");
	g_autoptr(YamlParser) parser = NULL;
	YamlMapping *overrides = mapping_from("key_save: F5\n", &parser);
	GsurfSessionConfig *copy;

	copy = gsurf_config_dup_module_config(config, "session", overrides);
	g_assert_nonnull(copy);
	g_assert_cmpint(copy->autosave_interval, ==, 5);
	g_assert_cmpstr(copy->key_save, ==, "F5");
	g_assert_cmpstr(config->modules.session.key_save, ==, "Ctrl+Shift+s");
	gsurf_config_free_module_config("session", copy);
	g_assert_null(gsurf_config_dup_module_config(config, "thirdparty", NULL));
	gsurf_config_free_module_config("session", NULL);
}

/* modules.media (since 0.9.0): defaults, YAML -> struct, struct -> JSON,
 * a C config's struct -> the same JSON, deep copies, and every bad value
 * reported with a fallback. */
static void
test_media(void)
{
	g_autoptr(GsurfConfig) config = config_from(NULL);
	g_autoptr(GsurfConfig) from_c = config_from(NULL);
	g_autofree gchar *json = NULL;
	g_autofree gchar *json_c = NULL;
	GsurfMediaConfig *copy;
	GsurfMediaConfigSite *site;

	/* 1. Defaults: off, allow, no sites -- today's behaviour. */
	g_assert_false(config->modules.media.enabled);
	g_assert_cmpstr(config->modules.media.autoplay, ==, GSURF_MEDIA_AUTOPLAY_ALLOW);
	g_assert_nonnull(config->modules.media.sites);
	g_assert_cmpuint(config->modules.media.sites->len, ==, 0);
	g_assert_true(gsurf_media_config_autoplay_is_valid("allow"));
	g_assert_true(gsurf_media_config_autoplay_is_valid("no-sound"));
	g_assert_true(gsurf_media_config_autoplay_is_valid("deny"));
	g_assert_false(gsurf_media_config_autoplay_is_valid("block"));
	g_assert_false(gsurf_media_config_autoplay_is_valid(NULL));

	/* 2. YAML -> struct: the policy and the sites, in order. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  media:\n    enabled: true\n    autoplay: deny\n    sites:\n"
		"      - match: '^https://video\\.example/'\n        autoplay: allow\n"
		"      - {match: 'news', muted: true}\n", -1, NULL));
	g_assert_true(config->modules.media.enabled);
	g_assert_cmpstr(config->modules.media.autoplay, ==, "deny");
	g_assert_cmpuint(config->modules.media.sites->len, ==, 2);
	site = g_ptr_array_index(config->modules.media.sites, 0);
	g_assert_cmpstr(site->match, ==, "^https://video\\.example/");
	g_assert_cmpstr(site->autoplay, ==, "allow");
	g_assert_false(site->muted);
	site = g_ptr_array_index(config->modules.media.sites, 1);
	g_assert_cmpstr(site->match, ==, "news");
	g_assert_null(site->autoplay);
	g_assert_true(site->muted);

	/* 3. struct -> JSON, as YAML writes it. */
	json = gsurf_config_dup_module_json(config, "media");
	g_assert_cmpstr(json, ==, "{\"enabled\":true,\"autoplay\":\"deny\",\"sites\":["
		"{\"match\":\"^https://video\\\\.example/\",\"autoplay\":\"allow\",\"muted\":false},"
		"{\"match\":\"news\",\"autoplay\":null,\"muted\":true}]}");

	/* 4. The same from C gives the same JSON. */
	from_c->modules.media.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(from_c->modules.media.autoplay, GSURF_MEDIA_AUTOPLAY_DENY);
	g_ptr_array_add(from_c->modules.media.sites,
		gsurf_media_config_site_new("^https://video\\.example/", "allow", FALSE));
	g_ptr_array_add(from_c->modules.media.sites,
		gsurf_media_config_site_new("news", NULL, TRUE));
	json_c = gsurf_config_dup_module_json(from_c, "media");
	g_assert_cmpstr(json_c, ==, json);

	/* 5. A deep copy shares nothing. */
	copy = gsurf_config_dup_module_config(config, "media", NULL);
	g_assert_nonnull(copy);
	g_assert_true(copy->sites != config->modules.media.sites);
	g_assert_cmpuint(copy->sites->len, ==, 2);
	g_assert_true(g_ptr_array_index(copy->sites, 0) !=
		g_ptr_array_index(config->modules.media.sites, 0));
	g_assert_cmpstr(((GsurfMediaConfigSite *)g_ptr_array_index(copy->sites, 1))->match, ==,
		"news");
	gsurf_config_free_module_config("media", copy);

	/* 6. Bad values: reported, with a fallback each. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.media.sites[0]: expected a mapping with \"match\"; skipped*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.media.sites[1].muted: expected true or false*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.media.sites[1].colour: unknown option*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.media.sites[2]: expected a mapping with \"match\"; skipped*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.media.autoplay: \"block\" is not allow, no-sound or deny; using allow*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.media.sites[0].autoplay: \"loud\" is not allow, no-sound or deny; "
		"using the default*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  media:\n    autoplay: block\n    sites:\n"
		"      - just-a-string\n"
		"      - {match: 'x', autoplay: loud, muted: maybe, colour: red}\n"
		"      - {autoplay: deny}\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpstr(config->modules.media.autoplay, ==, "allow");
	g_assert_cmpuint(config->modules.media.sites->len, ==, 1);
	site = g_ptr_array_index(config->modules.media.sites, 0);
	g_assert_cmpstr(site->match, ==, "x");
	g_assert_null(site->autoplay);
	g_assert_false(site->muted);

	/* 7. An empty policy is the default, quietly; sites: null empties. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  media:\n    autoplay: ''\n    sites: ~\n", -1, NULL));
	g_assert_cmpstr(config->modules.media.autoplay, ==, "allow");
	g_assert_cmpuint(config->modules.media.sites->len, ==, 0);
}

/* modules.mpris (since 0.10.0): defaults, YAML -> struct -> JSON, the
 * same from C, a deep copy, a bad follow reported with its fallback and
 * empty values back at the defaults. */
static void
test_mpris(void)
{
	g_autoptr(GsurfConfig) config = config_from(NULL);
	g_autoptr(GsurfConfig) from_c = config_from(NULL);
	g_autofree gchar *json = NULL;
	g_autofree gchar *json_c = NULL;
	GsurfMprisConfig *copy;

	/* 1. Defaults: off in the library, "gsurf", following the last
	 *    tab that played. */
	g_assert_false(config->modules.mpris.enabled);
	g_assert_cmpstr(config->modules.mpris.identity, ==, GSURF_MPRIS_DEFAULT_IDENTITY);
	g_assert_cmpstr(config->modules.mpris.follow, ==, GSURF_MPRIS_FOLLOW_LAST_PLAYING);
	g_assert_true(gsurf_mpris_config_follow_is_valid("active"));
	g_assert_true(gsurf_mpris_config_follow_is_valid("last-playing"));
	g_assert_false(gsurf_mpris_config_follow_is_valid("newest"));
	g_assert_false(gsurf_mpris_config_follow_is_valid(NULL));

	/* 2. YAML -> struct -> JSON. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  mpris:\n    enabled: true\n    identity: 'gsurf (work)'\n"
		"    follow: active\n", -1, NULL));
	g_assert_true(config->modules.mpris.enabled);
	g_assert_cmpstr(config->modules.mpris.identity, ==, "gsurf (work)");
	g_assert_cmpstr(config->modules.mpris.follow, ==, "active");
	json = gsurf_config_dup_module_json(config, "mpris");
	g_assert_cmpstr(json, ==,
		"{\"enabled\":true,\"identity\":\"gsurf (work)\",\"follow\":\"active\"}");

	/* 3. The same from C. */
	from_c->modules.mpris.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(from_c->modules.mpris.identity, "gsurf (work)");
	GSURF_CONFIG_SET_STRING(from_c->modules.mpris.follow, GSURF_MPRIS_FOLLOW_ACTIVE);
	json_c = gsurf_config_dup_module_json(from_c, "mpris");
	g_assert_cmpstr(json_c, ==, json);

	/* 4. A deep copy. */
	copy = gsurf_config_dup_module_config(config, "mpris", NULL);
	g_assert_nonnull(copy);
	g_assert_true(copy->identity != config->modules.mpris.identity);
	g_assert_cmpstr(copy->follow, ==, "active");
	gsurf_config_free_module_config("mpris", copy);

	/* 5. A follow the module does not know: reported, the default. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.mpris.colour: unknown option*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.mpris.follow: \"newest\" is not active or last-playing; "
		"using last-playing*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  mpris:\n    follow: newest\n    colour: red\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpstr(config->modules.mpris.follow, ==, "last-playing");

	/* 6. Empty values are the defaults, quietly. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  mpris:\n    identity: ''\n    follow: ''\n", -1, NULL));
	g_assert_cmpstr(config->modules.mpris.identity, ==, "gsurf");
	g_assert_cmpstr(config->modules.mpris.follow, ==, "last-playing");
}

/* ===================================================================
 * modules.reader: the themes map and the typography fields
 * =================================================================== */

/* The theme of @config->modules.reader named @name, or NULL. */
static const GsurfReaderConfigTheme *
reader_theme(GsurfConfig *config, const gchar *name)
{
	GPtrArray *themes = config->modules.reader.themes;
	guint i;

	for (i = 0; i < themes->len; i++) {
		const GsurfReaderConfigTheme *theme = g_ptr_array_index(themes, i);

		if (g_strcmp0(theme->name, name) == 0)
			return theme;
	}
	return NULL;
}

/* Defaults: light, no user themes, 20px / 1.6 / 70ch, left, no CSS. */
static void
test_reader_defaults(void)
{
	g_autoptr(GsurfConfig) config = config_from(NULL);
	const GsurfReaderConfig *reader = &config->modules.reader;

	g_assert_false(reader->enabled);
	g_assert_cmpstr(reader->theme, ==, "light");
	g_assert_nonnull(reader->themes);
	g_assert_cmpuint(reader->themes->len, ==, 0);
	g_assert_cmpstr(reader->font_family, ==, GSURF_READER_DEFAULT_FONT_FAMILY);
	g_assert_cmpstr(reader->heading_font, ==, GSURF_READER_DEFAULT_HEADING_FONT);
	g_assert_cmpstr(reader->mono_font, ==, GSURF_READER_DEFAULT_MONO_FONT);
	g_assert_cmpint(reader->font_size, ==, 20);
	g_assert_cmpfloat_with_epsilon(reader->line_height, 1.6, 1e-9);
	g_assert_cmpint(reader->max_width, ==, 70);
	g_assert_cmpstr(reader->text_align, ==, "left");
	g_assert_null(reader->css);
	g_assert_null(reader->css_file);
}

/* The `themes` map loads in file order, colours it leaves out stay
 * unset (they inherit in the module), and a later document replaces the
 * whole map. */
static void
test_reader_themes_map(void)
{
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n"
		"  reader:\n"
		"    enabled: true\n"
		"    theme: catppuccin-mocha\n"
		"    font_size: 22\n"
		"    line_height: 1.75\n"
		"    max_width: 64\n"
		"    text_align: justify\n"
		"    themes:\n"
		"      paper:\n"
		"        background: '#fbfaf7'\n"
		"        foreground: '#222222'\n"
		"        link: '#0b62c4'\n"
		"        code_foreground: '#b5452f'\n"
		"      catppuccin-mocha:\n"
		"        link: '#74c7ec'\n"
		"      night: {background: black, foreground: 'rgb(220 220 220)'}\n");
	const GsurfReaderConfig *reader = &config->modules.reader;
	const GsurfReaderConfigTheme *paper, *mocha, *night;

	g_assert_true(reader->enabled);
	g_assert_cmpstr(reader->theme, ==, "catppuccin-mocha");
	g_assert_cmpint(reader->font_size, ==, 22);
	g_assert_cmpfloat_with_epsilon(reader->line_height, 1.75, 1e-9);
	g_assert_cmpint(reader->max_width, ==, 64);
	g_assert_cmpstr(reader->text_align, ==, "justify");

	/* 1. Three themes, in the file's order. */
	g_assert_cmpuint(reader->themes->len, ==, 3);
	g_assert_cmpstr(((GsurfReaderConfigTheme *)g_ptr_array_index(reader->themes, 0))->name,
		==, "paper");
	g_assert_cmpstr(((GsurfReaderConfigTheme *)g_ptr_array_index(reader->themes, 1))->name,
		==, "catppuccin-mocha");
	g_assert_cmpstr(((GsurfReaderConfigTheme *)g_ptr_array_index(reader->themes, 2))->name,
		==, "night");

	/* 2. Only the colours a theme sets are set. */
	paper = reader_theme(config, "paper");
	g_assert_cmpstr(paper->background, ==, "#fbfaf7");
	g_assert_cmpstr(paper->foreground, ==, "#222222");
	g_assert_cmpstr(paper->link, ==, "#0b62c4");
	g_assert_cmpstr(paper->code_foreground, ==, "#b5452f");
	g_assert_null(paper->muted);
	g_assert_null(paper->selection);
	mocha = reader_theme(config, "catppuccin-mocha");
	g_assert_cmpstr(mocha->link, ==, "#74c7ec");
	g_assert_null(mocha->background);
	night = reader_theme(config, "night");
	g_assert_cmpstr(night->background, ==, "black");
	g_assert_cmpstr(night->foreground, ==, "rgb(220 220 220)");

	/* 3. A later document replaces the map as a whole; null empties it. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  reader:\n    themes:\n      solo: {accent: red}\n", -1, NULL));
	g_assert_cmpuint(reader->themes->len, ==, 1);
	g_assert_cmpstr(reader_theme(config, "solo")->accent, ==, "red");
	g_assert_cmpstr(reader->theme, ==, "catppuccin-mocha");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  reader:\n    themes: ~\n", -1, NULL));
	g_assert_cmpuint(reader->themes->len, ==, 0);
}

/* Shapes the loader refuses: each is reported, the rest still loads. */
static void
test_reader_bad_shapes(void)
{
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n  reader:\n    themes:\n      keep: {accent: teal}\n");
	const GsurfReaderConfig *reader = &config->modules.reader;
	const GsurfReaderConfigTheme *theme;

	/* 1. `themes` that is not a mapping: reported, the old map kept. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.reader.themes: expected a mapping of theme name -> colours*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  reader:\n    themes: [a, b]\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpuint(reader->themes->len, ==, 1);
	g_assert_cmpstr(reader_theme(config, "keep")->accent, ==, "teal");

	/* 2. A theme that is not a mapping is skipped; an unknown colour and a
	 *    colour that is not a scalar are dropped, the theme is kept. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.reader.themes.flat: expected a mapping of colours; skipped*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.reader.themes.odd: unknown colour 'bogus'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.reader.themes.odd.background*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  reader:\n    themes:\n"
		"      flat: '#000'\n"
		"      odd: {bogus: red, background: [1, 2], link: blue}\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpuint(reader->themes->len, ==, 1);
	theme = reader_theme(config, "odd");
	g_assert_nonnull(theme);
	g_assert_null(theme->background);
	g_assert_cmpstr(theme->link, ==, "blue");

	/* 3. Numbers of the wrong type keep their value (the module clamps
	 *    the right type, see tests/test-reader.c). */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.reader.font_size: expected a whole number, not 'big'*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*modules.reader.line_height: expected a number, not 'tall'*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  reader:\n    font_size: big\n    line_height: tall\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpint(reader->font_size, ==, 20);
	g_assert_cmpfloat_with_epsilon(reader->line_height, 1.6, 1e-9);

	/* 4. A key the module does not have. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.reader.colour*unknown option*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  reader:\n    colour: red\n", -1, NULL));
	g_test_assert_expected_messages();
}

/* YAML -> struct -> JSON -> (JSON is YAML) struct -> the same JSON. */
static void
test_reader_round_trip(void)
{
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n"
		"  reader:\n"
		"    theme: paper\n"
		"    font_family: \"'Noto Serif', serif\"\n"
		"    font_size: 18\n"
		"    line_height: 1.5\n"
		"    css: 'h1 { color: red; }'\n"
		"    css_file: ~/.config/gsurf/reader.css\n"
		"    themes:\n"
		"      paper: {background: '#fbfaf7', selection: '#ffe9a8'}\n"
		"      zebra: {foreground: '#000', border: '#ccc'}\n");
	g_autoptr(GsurfConfig) again = NULL;
	g_autofree gchar *json = gsurf_config_dup_module_json(config, "reader");
	g_autofree gchar *json_again = NULL;
	g_autofree gchar *yaml = NULL;

	/* The JSON carries every option and the map in order. */
	g_assert_nonnull(strstr(json, "\"themes\":{\"paper\":{\"background\":\"#fbfaf7\","
		"\"selection\":\"#ffe9a8\"},\"zebra\":{\"foreground\":\"#000\",\"border\":\"#ccc\"}}"));
	g_assert_nonnull(strstr(json, "\"font_size\":18"));
	g_assert_nonnull(strstr(json, "\"css_file\":\"~/.config/gsurf/reader.css\""));

	/* Loading it back gives the same struct. */
	yaml = g_strdup_printf("modules:\n  reader: %s\n", json);
	again = config_from(yaml);
	json_again = gsurf_config_dup_module_json(again, "reader");
	g_assert_cmpstr(json_again, ==, json);
}

/* A C config: themes made with _new(), deep copies, the struct freed. */
static void
test_reader_c_assignment(void)
{
	g_autoptr(GsurfConfig) config = config_from(NULL);
	GsurfReaderConfigTheme *theme;
	GsurfReaderConfigTheme *copy;
	GsurfReaderConfig *dup;

	config->modules.reader.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(config->modules.reader.theme, "catppuccin-mocha");
	config->modules.reader.font_size = 21;
	theme = gsurf_reader_config_theme_new("paper");
	theme->background = g_strdup("#fbfaf7");
	theme->link = g_strdup("#0b62c4");
	g_ptr_array_add(config->modules.reader.themes, theme);

	/* 1. A theme copy owns its strings. */
	copy = gsurf_reader_config_theme_copy(theme);
	g_assert_cmpstr(copy->name, ==, "paper");
	g_assert_cmpstr(copy->link, ==, "#0b62c4");
	g_assert_true(copy->link != theme->link);
	g_assert_null(copy->muted);
	gsurf_reader_config_theme_free(copy);
	gsurf_reader_config_theme_free(NULL);

	/* 2. The struct copies deep, overrides apply to the copy only. */
	{
		g_autoptr(YamlParser) parser = NULL;
		YamlMapping *overrides = mapping_from("theme: sepia\n", &parser);

		dup = gsurf_config_dup_module_config(config, "reader", overrides);
	}
	g_assert_nonnull(dup);
	g_assert_cmpstr(dup->theme, ==, "sepia");
	g_assert_cmpint(dup->font_size, ==, 21);
	g_assert_cmpuint(dup->themes->len, ==, 1);
	g_assert_true(g_ptr_array_index(dup->themes, 0) != theme);
	g_assert_cmpstr(((GsurfReaderConfigTheme *)g_ptr_array_index(dup->themes, 0))->background,
		==, "#fbfaf7");
	g_assert_cmpstr(config->modules.reader.theme, ==, "catppuccin-mocha");
	gsurf_config_free_module_config("reader", dup);
}

/* Options the shipped config may set to something other than the
 * compiled default, each with its reason. Keep this short: anything
 * else is drift between data/default-config.yaml and the structs. */
static const gchar *const allowed_differences[] = {
	/* Paths: the shipped config spells out ~/.local/share/gsurf/..., the
	 * library default follows $XDG_DATA_HOME. */
	"session.file",
	/* The shipped config picks filter; a missing mode keeps the module's
	 * historical legacy auto (docs/dark-mode.org). */
	"dark_mode.mode",
	/* Paths: the shipped config names surf's script locations; the
	 * library injects nothing unless told to. */
	"userscripts.global",
	"userscripts.dir",
	/* Example presets in the shipped config; the module has none built in. */
	"useragent.presets",
	/* Paths: as session.file. */
	"bookmarks.file",
	/* The library routes no search and binds no toggle (a config
	 * without them gets none, which tests/test-modules.c relies on); the
	 * shipped config adds ddg/google and the usual toggle keys. */
	"search_engines.default",
	"search_engines.engines",
	"toggles.keys",
	/* The shipped config exempts localhost and *.lan from https_only;
	 * the library exempts nothing. */
	"hardening.exempt",
	/* The shipped config lists the files `make adblock-lists` fetches and
	 * an example filter; the library default has no list at all. */
	"adblock.filter_lists",
	"adblock.filters",
	"adblock.host_files",
	NULL
};

/* A module's options as JSON without `enabled` (the shipped config
 * turns modules on that the library leaves off) and without the
 * allowed differences. */
static gchar *
options_json(GsurfConfig *config, const gchar *name)
{
	guint i;

	g_autofree gchar *text = gsurf_config_dup_module_json(config, name);
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonNode *root;

	g_assert_nonnull(text);
	g_assert_true(json_parser_load_from_data(parser, text, -1, NULL));
	root = json_parser_get_root(parser);
	json_object_remove_member(json_node_get_object(root), "enabled");
	for (i = 0; allowed_differences[i] != NULL; i++) {
		gsize len = strlen(name);

		if (strncmp(allowed_differences[i], name, len) == 0 &&
		    allowed_differences[i][len] == '.')
			json_object_remove_member(json_node_get_object(root),
				allowed_differences[i] + len + 1);
	}
	return json_text(root);
}

/* The shipped YAML configs load without a single warning (no unknown
 * option, no bad value), and data/default-config.yaml leaves every
 * module's options (all but `enabled`, which it turns on for many)
 * exactly at the compiled defaults: the YAML and the structs agree. */
static void
test_shipped_configs(void)
{
	static const gchar *const files[] = {
		"data/default-config.yaml", "data/sensible-config.yaml", NULL
	};
	g_autoptr(GsurfConfig) defaults = config_from(NULL);
	guint i;

	for (i = 0; files[i] != NULL; i++) {
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autoptr(GError) error = NULL;

		/* Any g_warning is fatal under g_test: a warning fails here. */
		g_assert_true(gsurf_config_load_from_file(config, files[i], &error));
		g_assert_no_error(error);
		if (i == 0) {
			g_auto(GStrv) names = gsurf_config_list_builtin_modules();
			guint n;

			g_assert_cmpuint(g_strv_length(names), >=, 30);
			for (n = 0; names[n] != NULL; n++) {
				g_autofree gchar *want = options_json(defaults, names[n]);
				g_autofree gchar *got = options_json(config, names[n]);

				g_test_message("%s: %s", names[n], got);
				g_assert_cmpstr(got, ==, want);
			}
		}
	}
}

/* Collect every string anywhere in @node (module options are strings,
 * lists and maps of strings), normalized as keys, into @out. */
static void
collect_key_strings(JsonNode *node, GHashTable *out)
{
	if (JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_STRING) {
		g_autofree gchar *key = gsurf_keys_normalize(json_node_get_string(node));

		if (key != NULL)
			g_hash_table_add(out, g_steal_pointer(&key));
	} else if (JSON_NODE_HOLDS_ARRAY(node)) {
		GList *items = json_array_get_elements(json_node_get_array(node));
		GList *l;

		for (l = items; l != NULL; l = l->next)
			collect_key_strings(l->data, out);
		g_list_free(items);
	} else if (JSON_NODE_HOLDS_OBJECT(node)) {
		GList *members = json_object_get_values(json_node_get_object(node));
		GList *l;

		for (l = members; l != NULL; l = l->next)
			collect_key_strings(l->data, out);
		g_list_free(members);
	}
}

/*
 * The shipped configs' core keys that run commands (0.9.0: F1, Ctrl+h,
 * Ctrl+Shift+y, Ctrl+Alt+m, Ctrl+Alt+r, Ctrl+u) are not also a key of an
 * enabled module's options: modules see a key before the core table, so
 * such a module key would silently shadow the core one (0.9.0's first
 * cut bound mute to Ctrl+m, which is playexternal's key).
 */
static void
test_core_command_keys_unshadowed(void)
{
	static const gchar *const files[] = {
		"data/default-config.yaml", "data/sensible-config.yaml", NULL
	};
	guint f;

	for (f = 0; files[f] != NULL; f++) {
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autoptr(GError) error = NULL;
		g_autoptr(GHashTable) commands = NULL;
		g_autoptr(GHashTable) module_keys = g_hash_table_new_full(g_str_hash, g_str_equal,
			g_free, NULL);
		g_auto(GStrv) names = gsurf_config_list_builtin_modules();
		GHashTableIter iter;
		gpointer key, value;
		guint n;

		g_assert_true(gsurf_config_load_from_file(config, files[f], &error));
		g_assert_no_error(error);
		commands = gsurf_config_list_keybind_commands(config);
		g_assert_cmpuint(g_hash_table_size(commands), >=, 6);

		/* Every string option of every enabled module, as a key. */
		for (n = 0; names[n] != NULL; n++) {
			g_autofree gchar *text = gsurf_config_dup_module_json(config, names[n]);
			g_autoptr(JsonParser) parser = json_parser_new();
			JsonObject *object;

			g_assert_true(json_parser_load_from_data(parser, text, -1, NULL));
			object = json_node_get_object(json_parser_get_root(parser));
			if (!json_object_get_boolean_member_with_default(object, "enabled", FALSE))
				continue;
			collect_key_strings(json_parser_get_root(parser), module_keys);
		}

		g_hash_table_iter_init(&iter, commands);
		while (g_hash_table_iter_next(&iter, &key, &value)) {
			if (g_hash_table_contains(module_keys, key))
				g_error("%s: core key %s (%s) is also an enabled module's key",
					files[f], (const gchar *)key, (const gchar *)value);
		}
	}
}

/* modules.view_source (0.9.0): defaults, YAML, a wrong type kept out,
 * and a C config's assignments; data/default-config.yaml turns it on
 * with exactly these defaults (test_shipped_configs). */
static void
test_view_source(void)
{
	g_autoptr(GsurfConfig) defaults = config_from(NULL);
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n  view_source:\n    enabled: true\n    new_tab: false\n"
		"    max_bytes: 65536\n    wrap: false\n    line_numbers: false\n"
		"    theme: catppuccin-latte\n");
	g_autoptr(GsurfConfig) shipped = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_false(defaults->modules.view_source.enabled);
	g_assert_true(defaults->modules.view_source.new_tab);
	g_assert_cmpint(defaults->modules.view_source.max_bytes, ==, 8388608);
	g_assert_true(defaults->modules.view_source.wrap);
	g_assert_true(defaults->modules.view_source.line_numbers);
	g_assert_cmpstr(defaults->modules.view_source.theme, ==, "catppuccin-mocha");

	g_assert_true(config->modules.view_source.enabled);
	g_assert_false(config->modules.view_source.new_tab);
	g_assert_cmpint(config->modules.view_source.max_bytes, ==, 65536);
	g_assert_false(config->modules.view_source.wrap);
	g_assert_false(config->modules.view_source.line_numbers);
	g_assert_cmpstr(config->modules.view_source.theme, ==, "catppuccin-latte");

	/* A boolean that is not one is reported; the value stays. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.view_source.wrap*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  view_source:\n    wrap: sometimes\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_false(config->modules.view_source.wrap);

	/* What a C config does. */
	config->modules.view_source.max_bytes = 1024;
	GSURF_CONFIG_SET_STRING(config->modules.view_source.theme, "catppuccin-mocha");
	g_assert_cmpint(config->modules.view_source.max_bytes, ==, 1024);
	g_assert_cmpstr(config->modules.view_source.theme, ==, "catppuccin-mocha");

	/* The shipped default config enables it. */
	g_assert_true(gsurf_config_load_from_file(shipped, "data/default-config.yaml", &error));
	g_assert_no_error(error);
	g_assert_true(shipped->modules.view_source.enabled);
}

/* modules.tab_discard and session.restore_scroll (0.10.0): defaults,
 * YAML, a wrong type kept out, the JSON form, a C config's assignments;
 * the shipped configs turn the module on with exactly these defaults. */
static void
test_tab_memory(void)
{
	g_autoptr(GsurfConfig) defaults = config_from(NULL);
	g_autoptr(GsurfConfig) config = config_from(
		"modules:\n  tab_discard:\n    enabled: true\n    after_minutes: 5\n"
		"    max_loaded: 8\n    keep_playing: false\n"
		"    exclude: ['^https://mail\\.example/', 'chat']\n"
		"  session:\n    restore_scroll: false\n");
	g_autoptr(GsurfConfig) shipped = gsurf_config_new();
	g_autoptr(GsurfConfig) sensible = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;

	/* 1. The library defaults. */
	g_assert_false(defaults->modules.tab_discard.enabled);
	g_assert_cmpint(defaults->modules.tab_discard.after_minutes, ==, 30);
	g_assert_cmpint(defaults->modules.tab_discard.max_loaded, ==, 0);
	g_assert_null(defaults->modules.tab_discard.exclude);
	g_assert_true(defaults->modules.tab_discard.keep_playing);
	g_assert_true(defaults->modules.session.restore_scroll);

	/* 2. Every key from YAML, and the JSON form. */
	g_assert_true(config->modules.tab_discard.enabled);
	g_assert_cmpint(config->modules.tab_discard.after_minutes, ==, 5);
	g_assert_cmpint(config->modules.tab_discard.max_loaded, ==, 8);
	g_assert_false(config->modules.tab_discard.keep_playing);
	g_assert_cmpuint(g_strv_length(config->modules.tab_discard.exclude), ==, 2);
	g_assert_cmpstr(config->modules.tab_discard.exclude[0], ==, "^https://mail\\.example/");
	g_assert_false(config->modules.session.restore_scroll);
	json = gsurf_config_dup_module_json(config, "tab_discard");
	g_assert_nonnull(strstr(json, "\"after_minutes\":5"));
	g_assert_nonnull(strstr(json, "\"keep_playing\":false"));

	/* 3. A number that is not one is reported; the value stays. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*modules.tab_discard.after_minutes*");
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  tab_discard:\n    after_minutes: soon\n", -1, NULL));
	g_test_assert_expected_messages();
	g_assert_cmpint(config->modules.tab_discard.after_minutes, ==, 5);

	/* 4. What a C config does. */
	config->modules.tab_discard.max_loaded = 12;
	GSURF_CONFIG_SET_STRV(config->modules.tab_discard.exclude,
		((const gchar *[]){ "^about:", NULL }));
	config->modules.session.restore_scroll = TRUE;
	g_assert_cmpint(config->modules.tab_discard.max_loaded, ==, 12);
	g_assert_cmpuint(g_strv_length(config->modules.tab_discard.exclude), ==, 1);

	/* 5. The shipped configs turn it on. */
	g_assert_true(gsurf_config_load_from_file(shipped, "data/default-config.yaml", &error));
	g_assert_no_error(error);
	g_assert_true(shipped->modules.tab_discard.enabled);
	g_assert_true(shipped->modules.session.restore_scroll);
	g_assert_true(gsurf_config_load_from_file(sensible, "data/sensible-config.yaml", &error));
	g_assert_no_error(error);
	g_assert_true(sensible->modules.tab_discard.enabled);
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/module-configs/engine/load", test_engine_load);
	g_test_add_func("/gsurf/module-configs/engine/copy-json", test_engine_copy_json);
	g_test_add_func("/gsurf/module-configs/overlay", test_overlay);
	g_test_add_func("/gsurf/module-configs/c-assignment", test_c_assignment);
	g_test_add_func("/gsurf/module-configs/reload", test_reload);
	g_test_add_func("/gsurf/module-configs/dup-overrides", test_dup_overrides);
	g_test_add_func("/gsurf/module-configs/media", test_media);
	g_test_add_func("/gsurf/module-configs/mpris", test_mpris);
	g_test_add_func("/gsurf/module-configs/shipped-configs", test_shipped_configs);
	g_test_add_func("/gsurf/module-configs/core-command-keys-unshadowed",
		test_core_command_keys_unshadowed);
	g_test_add_func("/gsurf/module-configs/view-source", test_view_source);
	g_test_add_func("/gsurf/module-configs/tab-memory", test_tab_memory);
	g_test_add_func("/gsurf/module-configs/reader/defaults", test_reader_defaults);
	g_test_add_func("/gsurf/module-configs/reader/themes-map", test_reader_themes_map);
	g_test_add_func("/gsurf/module-configs/reader/bad-shapes", test_reader_bad_shapes);
	g_test_add_func("/gsurf/module-configs/reader/round-trip", test_reader_round_trip);
	g_test_add_func("/gsurf/module-configs/reader/c-assignment", test_reader_c_assignment);
	return g_test_run();
}
