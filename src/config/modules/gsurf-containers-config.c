/*
 * gsurf-containers-config.c - The containers module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `containers` is a custom field: a YAML list of mappings, kept as a
 * list of #GsurfContainersConfigEntry. Only the shape is checked here
 * (an element that is not a mapping, a member of the wrong type, an
 * unknown member); ids, host patterns and proxies are the module's to
 * check in configure(), for YAML and C configs alike.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * Entries
 * =================================================================== */

GsurfContainersConfigEntry *
gsurf_containers_config_entry_new(const gchar *name)
{
	GsurfContainersConfigEntry *entry = g_new0(GsurfContainersConfigEntry, 1);

	entry->name = g_strdup(name);
	return entry;
}

GsurfContainersConfigEntry *
gsurf_containers_config_entry_copy(const GsurfContainersConfigEntry *entry)
{
	GsurfContainersConfigEntry *copy;

	g_return_val_if_fail(entry != NULL, NULL);
	copy = gsurf_containers_config_entry_new(entry->name);
	copy->id = g_strdup(entry->id);
	copy->color = g_strdup(entry->color);
	copy->hosts = g_strdupv(entry->hosts);
	copy->proxy = g_strdup(entry->proxy);
	copy->proxy_ignore = g_strdupv(entry->proxy_ignore);
	copy->user_agent = g_strdup(entry->user_agent);
	return copy;
}

void
gsurf_containers_config_entry_free(GsurfContainersConfigEntry *entry)
{
	if (entry == NULL)
		return;
	g_free(entry->name);
	g_free(entry->id);
	g_free(entry->color);
	g_strfreev(entry->hosts);
	g_free(entry->proxy);
	g_strfreev(entry->proxy_ignore);
	g_free(entry->user_agent);
	g_free(entry);
}

static GPtrArray *
entries_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_containers_config_entry_free);
}

/* ===================================================================
 * Loading one entry
 * =================================================================== */

/* A string member: a scalar's text, NULL for null; anything else is
 * reported and leaves *out alone. */
static void
member_string(YamlNode *node, const gchar *where, gchar **out)
{
	gboolean is_null = FALSE;
	const gchar *text = gsurf_config_node_scalar(node, where, &is_null);

	if (text == NULL && !is_null)
		return;
	g_free(*out);
	*out = g_strdup(text);
}

/*
 * member_list:
 * @node: the member's value
 * @out: (out): the list
 *
 * A list member (`hosts`, `proxy_ignore`): a sequence whose scalars are
 * kept in order; an element that is null or not a scalar becomes "", so
 * the module reports it by its position. A null value is no list.
 *
 * Returns: %FALSE when @node is neither a sequence nor null
 */
static gboolean
member_list(YamlNode *node, gchar ***out)
{
	g_autoptr(GPtrArray) items = NULL;
	YamlSequence *seq;
	guint i, n;

	if (node == NULL || yaml_node_is_null(node)) {
		g_strfreev(*out);
		*out = NULL;
		return TRUE;
	}
	if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE)
		return FALSE;
	seq = yaml_node_get_sequence(node);
	n = yaml_sequence_get_length(seq);
	items = g_ptr_array_new_full(n + 1, NULL);
	for (i = 0; i < n; i++) {
		YamlNode *element = yaml_sequence_get_element(seq, i);
		const gchar *text = (element != NULL &&
			yaml_node_get_node_type(element) == YAML_NODE_SCALAR)
			? yaml_node_get_scalar(element) : NULL;

		g_ptr_array_add(items, g_strdup(text != NULL ? text : ""));
	}
	g_ptr_array_add(items, NULL);
	g_strfreev(*out);
	*out = (gchar **)g_ptr_array_free(g_steal_pointer(&items), FALSE);
	return TRUE;
}

/*
 * entry_load:
 * @mapping: one element of `containers:`
 * @where: "modules.containers.containers[i]"
 * @index: i
 *
 * Returns: (transfer full): the entry; members of the wrong type are
 *   reported and left unset
 */
static GsurfContainersConfigEntry *
entry_load(YamlMapping *mapping, const gchar *where, guint index)
{
	GsurfContainersConfigEntry *entry = gsurf_containers_config_entry_new(NULL);
	const gchar *bad_list[2] = { NULL, NULL };
	guint i, n = yaml_mapping_get_size(mapping);

	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		g_autofree gchar *member_where = g_strdup_printf("%s.%s", where, key);

		if (g_strcmp0(key, "name") == 0)
			member_string(value, member_where, &entry->name);
		else if (g_strcmp0(key, "id") == 0)
			member_string(value, member_where, &entry->id);
		else if (g_strcmp0(key, "color") == 0)
			member_string(value, member_where, &entry->color);
		else if (g_strcmp0(key, "proxy") == 0)
			member_string(value, member_where, &entry->proxy);
		else if (g_strcmp0(key, "user_agent") == 0)
			member_string(value, member_where, &entry->user_agent);
		else if (g_strcmp0(key, "hosts") == 0) {
			if (!member_list(value, &entry->hosts))
				bad_list[0] = "hosts";
		} else if (g_strcmp0(key, "proxy_ignore") == 0) {
			if (!member_list(value, &entry->proxy_ignore))
				bad_list[1] = "proxy_ignore";
		} else
			g_warning("gsurf: config: %s: unknown option; ignored", member_where);
	}

	/* A list that is not a list, named by the entry's name or id (known
	 * only once the whole mapping is read). */
	for (i = 0; i < G_N_ELEMENTS(bad_list); i++) {
		const gchar *label = (entry->id != NULL && *entry->id != '\0') ? entry->id : entry->name;

		if (bad_list[i] != NULL)
			g_warning("gsurf: config: %s: entry %u ('%s'): `%s` must be a list; ignored",
				where, index, label != NULL ? label : "", bad_list[i]);
	}
	return entry;
}

/* ===================================================================
 * The `containers` field
 * =================================================================== */

/* `containers:` a list of mappings, replacing the whole list. Elements
 * that are not mappings are reported and skipped; a value that is not a
 * list is reported and the list kept. */
static void
containers_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **containers = field;
	g_autoptr(GPtrArray) list = entries_new();
	YamlSequence *seq;
	guint i, n;

	if (node != NULL && !yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: `containers` must be a list; ignored", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			YamlNode *element = yaml_sequence_get_element(seq, i);
			g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);

			if (element == NULL || yaml_node_get_node_type(element) != YAML_NODE_MAPPING) {
				g_warning("gsurf: config: %s: entry %u is not a mapping; skipped",
					element_where, i);
				continue;
			}
			g_ptr_array_add(list, entry_load(yaml_node_get_mapping(element),
				element_where, i));
		}
	}
	if (*containers != NULL)
		g_ptr_array_unref(*containers);
	*containers = g_steal_pointer(&list);
}

static void
containers_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

/* A JSON list of objects with every member (null when unset). */
static JsonNode *
containers_to_json(gconstpointer field)
{
	GPtrArray *containers = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; containers != NULL && i < containers->len; i++) {
		const GsurfContainersConfigEntry *entry = g_ptr_array_index(containers, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "name", gsurf_config_json_string(entry->name));
		json_object_set_member(object, "id", gsurf_config_json_string(entry->id));
		json_object_set_member(object, "color", gsurf_config_json_string(entry->color));
		json_object_set_member(object, "hosts",
			gsurf_config_json_strv((const gchar * const *)entry->hosts));
		json_object_set_member(object, "proxy", gsurf_config_json_string(entry->proxy));
		json_object_set_member(object, "proxy_ignore",
			gsurf_config_json_strv((const gchar * const *)entry->proxy_ignore));
		json_object_set_member(object, "user_agent",
			gsurf_config_json_string(entry->user_agent));
		json_array_add_object_element(array, object);
	}
	json_node_take_array(node, array);
	return node;
}

static void
containers_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = entries_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, gsurf_containers_config_entry_copy(g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRING, "new_tab",            new_tab),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, BOOL,   "inherit_opener",     inherit_opener),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, INT,    "temp_cleanup_delay", temp_cleanup_delay),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRING, "temp_color",         temp_color),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRING, "temp_proxy",         temp_proxy),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRV,   "temp_proxy_ignore",  temp_proxy_ignore),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRING, "temp_user_agent",    temp_user_agent),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfContainersConfig, "containers", containers,
		containers_load, containers_clear, containers_to_json, containers_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRING, "key_new_temp",       key_new_temp),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRING, "key_reopen_next",    key_reopen_next),
	GSURF_CONFIG_FIELD_ROW(GsurfContainersConfig, STRMAP, "bindings",           bindings),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent (docs/containers.org). */
static void
containers_config_init(gpointer data)
{
	GsurfContainersConfig *config = data;

	config->enabled = FALSE;
	config->new_tab = g_strdup("temporary");
	config->inherit_opener = TRUE;
	config->temp_cleanup_delay = 30;
	config->temp_color = g_strdup("#89b4fa");
	config->temp_proxy = NULL;
	config->temp_proxy_ignore = NULL;
	config->temp_user_agent = NULL;
	config->containers = entries_new();
	config->key_new_temp = g_strdup("Ctrl+Alt+t");
	config->key_reopen_next = g_strdup("Ctrl+Alt+c");
	config->bindings = gsurf_config_strmap_new();
}

const GsurfModuleConfigClass gsurf_containers_config_class = {
	.name = "containers",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, containers),
	.size = sizeof(GsurfContainersConfig),
	.fields = fields,
	.init = containers_config_init,
};
