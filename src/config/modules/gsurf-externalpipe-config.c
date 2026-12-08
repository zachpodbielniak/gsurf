/*
 * gsurf-externalpipe-config.c - The externalpipe module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

GsurfExternalpipeConfigCommand *
gsurf_externalpipe_config_command_new(const gchar *key, const gchar *command, const gchar *input)
{
	GsurfExternalpipeConfigCommand *entry = g_new0(GsurfExternalpipeConfigCommand, 1);

	entry->key = g_strdup(key);
	entry->command = g_strdup(command);
	entry->input = g_strdup(input);
	return entry;
}

GsurfExternalpipeConfigCommand *
gsurf_externalpipe_config_command_copy(const GsurfExternalpipeConfigCommand *command)
{
	if (command == NULL)
		return NULL;
	return gsurf_externalpipe_config_command_new(command->key, command->command, command->input);
}

void
gsurf_externalpipe_config_command_free(GsurfExternalpipeConfigCommand *command)
{
	if (command == NULL)
		return;
	g_free(command->key);
	g_free(command->command);
	g_free(command->input);
	g_free(command);
}

static GPtrArray *
commands_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_externalpipe_config_command_free);
}

/* One { key, command, input } mapping; NULL (reported) when it is not a
 * mapping. Unknown keys are reported and skipped. */
static GsurfExternalpipeConfigCommand *
command_load(YamlNode *node, const gchar *where)
{
	GsurfExternalpipeConfigCommand *entry;
	YamlMapping *mapping;
	guint i, n;

	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: expected a mapping with key, command and input; "
			"ignored", where);
		return NULL;
	}
	entry = gsurf_externalpipe_config_command_new(NULL, NULL, NULL);
	mapping = yaml_node_get_mapping(node);
	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
		gchar **member;
		gboolean is_null = FALSE;
		const gchar *text;

		if (g_strcmp0(key, "key") == 0) {
			member = &entry->key;
		} else if (g_strcmp0(key, "command") == 0) {
			member = &entry->command;
		} else if (g_strcmp0(key, "input") == 0) {
			member = &entry->input;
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
	return entry;
}

/* commands: a list of mappings, replacing the list. */
static void
commands_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **commands = field;
	g_autoptr(GPtrArray) loaded = commands_new();
	YamlSequence *seq;
	guint i, n;

	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: expected a list of commands; ignored", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
			GsurfExternalpipeConfigCommand *entry =
				command_load(yaml_sequence_get_element(seq, i), element_where);

			if (entry != NULL)
				g_ptr_array_add(loaded, entry);
		}
	}
	if (*commands != NULL)
		g_ptr_array_unref(*commands);
	*commands = g_steal_pointer(&loaded);
}

static void
commands_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

/* [ { "key": ..., "command": ..., "input": ... }, ... ] */
static JsonNode *
commands_to_json(gconstpointer field)
{
	GPtrArray *commands = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; commands != NULL && i < commands->len; i++) {
		GsurfExternalpipeConfigCommand *entry = g_ptr_array_index(commands, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "key", gsurf_config_json_string(entry->key));
		json_object_set_member(object, "command", gsurf_config_json_string(entry->command));
		json_object_set_member(object, "input", gsurf_config_json_string(entry->input));
		json_array_add_object_element(array, object);
	}
	json_node_take_array(node, array);
	return node;
}

static void
commands_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = commands_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, gsurf_externalpipe_config_command_copy(g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfExternalpipeConfig, "commands", commands,
		commands_load, commands_clear, commands_to_json, commands_copy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: no command. */
static void
externalpipe_config_init(gpointer data)
{
	GsurfExternalpipeConfig *config = data;

	config->enabled = FALSE;
	config->commands = commands_new();
}

const GsurfModuleConfigClass gsurf_externalpipe_config_class = {
	.name = "externalpipe",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, externalpipe),
	.size = sizeof(GsurfExternalpipeConfig),
	.fields = fields,
	.init = externalpipe_config_init,
};
