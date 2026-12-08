/*
 * gsurf-adblock-config.c - The adblock module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * filter_lists entries
 * =================================================================== */

GsurfAdblockConfigFilterList *
gsurf_adblock_config_filter_list_new(const gchar *path, gboolean trusted)
{
	GsurfAdblockConfigFilterList *entry;

	entry = g_new0(GsurfAdblockConfigFilterList, 1);
	entry->path = g_strdup(path);
	entry->trusted = trusted;
	return entry;
}

GsurfAdblockConfigFilterList *
gsurf_adblock_config_filter_list_copy(const GsurfAdblockConfigFilterList *entry)
{
	g_return_val_if_fail(entry != NULL, NULL);

	return gsurf_adblock_config_filter_list_new(entry->path, entry->trusted);
}

void
gsurf_adblock_config_filter_list_free(GsurfAdblockConfigFilterList *entry)
{
	if (entry == NULL)
		return;
	g_free(entry->path);
	g_free(entry);
}

static GPtrArray *
filter_lists_new(void)
{
	return g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_adblock_config_filter_list_free);
}

/*
 * One `filter_lists:` element: a scalar path (untrusted) or a mapping
 * with `path` and `trusted`. NULL (reported) for anything else.
 */
static GsurfAdblockConfigFilterList *
filter_list_from_node(YamlNode *node, const gchar *where)
{
	GsurfAdblockConfigFilterList *entry;
	YamlMapping *mapping;
	guint i, n;

	/* 1. The shorthand: a bare path. */
	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SCALAR)
		return gsurf_adblock_config_filter_list_new(yaml_node_get_scalar(node), FALSE);
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: expected a path or a mapping with `path`; ignored",
			where);
		return NULL;
	}

	/* 2. { path: ..., trusted: ... }; other keys are reported. */
	mapping = yaml_node_get_mapping(node);
	entry = gsurf_adblock_config_filter_list_new(NULL, FALSE);
	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);

		if (g_strcmp0(key, "path") == 0) {
			const gchar *text = gsurf_config_node_scalar(value, key_where, NULL);

			g_free(entry->path);
			entry->path = g_strdup(text);
		} else if (g_strcmp0(key, "trusted") == 0) {
			(void)gsurf_config_node_bool(value, key_where, &entry->trusted);
		} else {
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
		}
	}
	return entry;
}

/* `filter_lists:` replaces the whole list; null empties it. */
static void
filter_lists_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **member = field;
	g_autoptr(GPtrArray) lists = filter_lists_new();
	YamlSequence *seq;
	guint i, n;

	if (node != NULL && !yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR) {
			/* One path: a list of one, as for string lists. */
			g_ptr_array_add(lists, filter_list_from_node(node, where));
		} else if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: expected a list, not a mapping; ignored", where);
			return;
		} else {
			seq = yaml_node_get_sequence(node);
			n = yaml_sequence_get_length(seq);
			for (i = 0; i < n; i++) {
				g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
				GsurfAdblockConfigFilterList *entry = filter_list_from_node(
					yaml_sequence_get_element(seq, i), element_where);

				if (entry != NULL)
					g_ptr_array_add(lists, entry);
			}
		}
	}
	if (*member != NULL)
		g_ptr_array_unref(*member);
	*member = g_steal_pointer(&lists);
}

static void
filter_lists_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

static void
filter_lists_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = filter_lists_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++) {
		g_ptr_array_add(to, gsurf_adblock_config_filter_list_copy(
			g_ptr_array_index(from, i)));
	}
	*(GPtrArray **)dest = to;
}

/* Every entry as { path, trusted }, the long form. */
static JsonNode *
filter_lists_to_json(gconstpointer field)
{
	GPtrArray *lists = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; lists != NULL && i < lists->len; i++) {
		const GsurfAdblockConfigFilterList *entry = g_ptr_array_index(lists, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "path", gsurf_config_json_string(entry->path));
		json_object_set_boolean_member(object, "trusted", entry->trusted);
		json_array_add_object_element(array, object);
	}
	json_node_take_array(node, array);
	return node;
}

/* ===================================================================
 * The struct
 * =================================================================== */

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfAdblockConfig, "filter_lists", filter_lists,
		filter_lists_load, filter_lists_clear, filter_lists_to_json, filter_lists_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, STRING, "filters",               filters),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, BOOL,   "cosmetic",              cosmetic),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, BOOL,   "scriptlets",            scriptlets),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, BOOL,   "redirects",             redirects),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, STRV,   "host_files",            host_files),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, STRV,   "block_lists",           block_lists),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, STRV,   "content_filters",       content_filters),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, STRV,   "whitelist",             whitelist),
	GSURF_CONFIG_FIELD_ROW(GsurfAdblockConfig, STRING, "web_process_extension", web_process_extension),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module used when a key was absent. The lists
 * are empty (not NULL), as a YAML `[]` loads them. */
static void
adblock_config_init(gpointer data)
{
	GsurfAdblockConfig *config = data;

	config->enabled = FALSE;
	config->filter_lists = filter_lists_new();
	config->filters = NULL;
	config->cosmetic = TRUE;
	config->scriptlets = TRUE;
	config->redirects = TRUE;
	config->host_files = g_new0(gchar *, 1);
	config->block_lists = g_new0(gchar *, 1);
	config->content_filters = g_new0(gchar *, 1);
	config->whitelist = g_new0(gchar *, 1);
	config->web_process_extension = NULL;
}

const GsurfModuleConfigClass gsurf_adblock_config_class = {
	.name = "adblock",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, adblock),
	.size = sizeof(GsurfAdblockConfig),
	.fields = fields,
	.init = adblock_config_init,
};
