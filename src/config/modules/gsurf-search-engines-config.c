/*
 * gsurf-search-engines-config.c - The search_engines module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

GsurfSearchEnginesConfigEngine *
gsurf_search_engines_config_engine_new(const gchar *name, const gchar *prefix, const gchar *url)
{
	GsurfSearchEnginesConfigEngine *engine = g_new0(GsurfSearchEnginesConfigEngine, 1);

	engine->name = g_strdup(name);
	engine->prefix = g_strdup(prefix);
	engine->url = g_strdup(url);
	return engine;
}

GsurfSearchEnginesConfigEngine *
gsurf_search_engines_config_engine_copy(const GsurfSearchEnginesConfigEngine *engine)
{
	if (engine == NULL)
		return NULL;
	return gsurf_search_engines_config_engine_new(engine->name, engine->prefix, engine->url);
}

void
gsurf_search_engines_config_engine_free(GsurfSearchEnginesConfigEngine *engine)
{
	if (engine == NULL)
		return;
	g_free(engine->name);
	g_free(engine->prefix);
	g_free(engine->url);
	g_free(engine);
}

static GPtrArray *
engines_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_search_engines_config_engine_free);
}

/* One engine's { prefix, url } mapping; NULL (reported) when it is not
 * a mapping. Unknown keys are reported and skipped. */
static GsurfSearchEnginesConfigEngine *
engine_load(const gchar *name, YamlNode *node, const gchar *where)
{
	GsurfSearchEnginesConfigEngine *engine;
	YamlMapping *mapping;
	guint i, n;

	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: expected a mapping with prefix and url; ignored", where);
		return NULL;
	}
	engine = gsurf_search_engines_config_engine_new(name, NULL, NULL);
	mapping = yaml_node_get_mapping(node);
	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
		gchar **member;
		gboolean is_null = FALSE;
		const gchar *text;

		if (g_strcmp0(key, "prefix") == 0) {
			member = &engine->prefix;
		} else if (g_strcmp0(key, "url") == 0) {
			member = &engine->url;
		} else {
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
			continue;
		}
		text = gsurf_config_node_scalar(yaml_mapping_get_value(mapping, i), key_where, &is_null);
		if (text != NULL || is_null) {
			g_free(*member);
			*member = g_strdup(text != NULL ? text : "");
		}
	}
	return engine;
}

/* engines: a mapping of names to { prefix, url }, replacing the list. */
static void
engines_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **engines = field;
	g_autoptr(GPtrArray) loaded = engines_new();
	YamlMapping *mapping;
	guint i, n;

	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			g_warning("gsurf: config: %s: expected a mapping of engines; ignored", where);
			return;
		}
		mapping = yaml_node_get_mapping(node);
		n = yaml_mapping_get_size(mapping);
		for (i = 0; i < n; i++) {
			const gchar *name = yaml_mapping_get_key(mapping, i);
			g_autofree gchar *engine_where = g_strdup_printf("%s.%s", where, name);
			GsurfSearchEnginesConfigEngine *engine =
				engine_load(name, yaml_mapping_get_value(mapping, i), engine_where);

			if (engine != NULL)
				g_ptr_array_add(loaded, engine);
		}
	}
	if (*engines != NULL)
		g_ptr_array_unref(*engines);
	*engines = g_steal_pointer(&loaded);
}

static void
engines_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

/* { "<name>": { "prefix": ..., "url": ... }, ... } in list order. */
static JsonNode *
engines_to_json(gconstpointer field)
{
	GPtrArray *engines = *(GPtrArray * const *)field;
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	guint i;

	for (i = 0; engines != NULL && i < engines->len; i++) {
		GsurfSearchEnginesConfigEngine *engine = g_ptr_array_index(engines, i);
		JsonObject *entry = json_object_new();

		json_object_set_member(entry, "prefix", gsurf_config_json_string(engine->prefix));
		json_object_set_member(entry, "url", gsurf_config_json_string(engine->url));
		json_object_set_object_member(object, engine->name != NULL ? engine->name : "", entry);
	}
	json_node_take_object(node, object);
	return node;
}

static void
engines_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = engines_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, gsurf_search_engines_config_engine_copy(g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfSearchEnginesConfig, STRING, "default",           default_engine),
	GSURF_CONFIG_FIELD_ROW(GsurfSearchEnginesConfig, BOOL,   "default_is_search", default_is_search),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfSearchEnginesConfig, "engines", engines,
		engines_load, engines_clear, engines_to_json, engines_copy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module uses when a key is absent (no engine;
 * data/default-config.yaml adds ddg and google). */
static void
search_engines_config_init(gpointer data)
{
	GsurfSearchEnginesConfig *config = data;

	config->enabled = FALSE;
	config->default_engine = NULL;
	config->default_is_search = TRUE;
	config->engines = engines_new();
}

const GsurfModuleConfigClass gsurf_search_engines_config_class = {
	.name = "search_engines",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, search_engines),
	.size = sizeof(GsurfSearchEnginesConfig),
	.fields = fields,
	.init = search_engines_config_init,
};
