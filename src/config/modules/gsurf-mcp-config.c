/*
 * gsurf-mcp-config.c - The mcp module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"
#include "util/gsurf-glib-compat-private.h"

/* ===================================================================
 * tools: name -> GINT_TO_POINTER(gboolean)
 * =================================================================== */

static GHashTable *
tools_new(void)
{
	return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
}

/* `tools:` replaces the whole table; a value that is not a boolean is
 * reported and that tool left out (off). null empties it. */
static void
tools_load(gpointer field, YamlNode *node, const gchar *where)
{
	GHashTable **member = field;
	g_autoptr(GHashTable) tools = tools_new();
	YamlMapping *mapping;
	guint i, n;

	if (node != NULL && !yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			g_warning("gsurf: config: %s: expected a mapping of tool names to "
				"true/false; ignored", where);
			return;
		}
		mapping = yaml_node_get_mapping(node);
		n = yaml_mapping_get_size(mapping);
		for (i = 0; i < n; i++) {
			const gchar *key = yaml_mapping_get_key(mapping, i);
			g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
			gboolean on = FALSE;

			if (gsurf_config_node_bool(yaml_mapping_get_value(mapping, i), key_where, &on))
				g_hash_table_replace(tools, g_strdup(key), GINT_TO_POINTER(on ? 1 : 0));
		}
	}
	if (*member != NULL)
		g_hash_table_unref(*member);
	*member = g_steal_pointer(&tools);
}

static void
tools_clear(gpointer field)
{
	g_clear_pointer((GHashTable **)field, g_hash_table_unref);
}

static void
tools_copy(gpointer dest, gconstpointer src)
{
	GHashTable *from = *(GHashTable * const *)src;
	GHashTable *to = tools_new();
	GHashTableIter iter;
	gpointer key, value;

	if (from != NULL) {
		g_hash_table_iter_init(&iter, from);
		while (g_hash_table_iter_next(&iter, &key, &value))
			g_hash_table_replace(to, g_strdup(key), value);
	}
	*(GHashTable **)dest = to;
}

/* g_sort_array() hands over pointers to the array's elements. */
static gint
compare_names(gconstpointer a, gconstpointer b, gpointer user_data)
{
	(void)user_data;
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/*
 * The enabled tools as { name: true }, sorted. A tool set to false is
 * left out: it is the same as a tool not listed (off), so the shipped
 * config's list of every tool `false` reads as the empty default.
 */
static JsonNode *
tools_to_json(gconstpointer field)
{
	GHashTable *tools = *(GHashTable * const *)field;
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	g_autofree gpointer *names = NULL;
	guint i, n = 0;

	if (tools != NULL) {
		names = g_hash_table_get_keys_as_array(tools, &n);
		g_sort_array(names, n, sizeof(gpointer), compare_names, NULL);
		for (i = 0; i < n; i++) {
			if (GPOINTER_TO_INT(g_hash_table_lookup(tools, names[i])) != 0)
				json_object_set_boolean_member(object, names[i], TRUE);
		}
	}
	json_node_take_object(node, object);
	return node;
}

/* ===================================================================
 * The struct
 * =================================================================== */

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfMcpConfig, STRING, "transport",   transport),
	GSURF_CONFIG_FIELD_ROW(GsurfMcpConfig, STRING, "socket_name", socket_name),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfMcpConfig, "tools", tools,
		tools_load, tools_clear, tools_to_json, tools_copy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module used when a key was absent. */
static void
mcp_config_init(gpointer data)
{
	GsurfMcpConfig *config = data;

	config->enabled = FALSE;
	config->transport = g_strdup("unix-socket");
	config->socket_name = NULL;
	config->tools = tools_new();
}

const GsurfModuleConfigClass gsurf_mcp_config_class = {
	.name = "mcp",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, mcp),
	.size = sizeof(GsurfMcpConfig),
	.fields = fields,
	.init = mcp_config_init,
};
