/*
 * gsurf-config-field.c - The engine behind the typed module configs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Walks a module's #GsurfConfigField table to overlay YAML onto its
 * struct, free it and describe it as JSON. See
 * gsurf-config-field-private.h.
 */

#include "config/gsurf-config-field-private.h"
#include "util/gsurf-glib-compat-private.h"

#include <string.h>

#define FIELD_PTR(config, field) ((gpointer)((guint8 *)(config) + (field)->offset))
#define FIELD_CPTR(config, field) ((gconstpointer)((const guint8 *)(config) + (field)->offset))

/* ===================================================================
 * Scalars
 * =================================================================== */

const gchar *
gsurf_config_node_scalar(YamlNode *node, const gchar *where, gboolean *is_null)
{
	if (is_null != NULL)
		*is_null = FALSE;
	if (node == NULL || yaml_node_is_null(node)) {
		if (is_null != NULL)
			*is_null = TRUE;
		return NULL;
	}
	if (yaml_node_get_node_type(node) != YAML_NODE_SCALAR) {
		g_warning("gsurf: config: %s: expected a single value, not a %s; ignored",
			where, yaml_node_get_node_type(node) == YAML_NODE_MAPPING ? "mapping" : "list");
		return NULL;
	}
	return yaml_node_get_scalar(node);
}

gboolean
gsurf_config_node_bool(YamlNode *node, const gchar *where, gboolean *out)
{
	static const gchar *const yes[] = { "true", "yes", "on", "1", NULL };
	static const gchar *const no[] = { "false", "no", "off", "0", NULL };
	const gchar *text = gsurf_config_node_scalar(node, where, NULL);
	guint i;

	if (text == NULL) {
		if (node != NULL && yaml_node_is_null(node))
			g_warning("gsurf: config: %s: expected true or false, not null; ignored", where);
		return FALSE;
	}
	for (i = 0; yes[i] != NULL; i++) {
		if (g_ascii_strcasecmp(text, yes[i]) == 0) {
			*out = TRUE;
			return TRUE;
		}
		if (g_ascii_strcasecmp(text, no[i]) == 0) {
			*out = FALSE;
			return TRUE;
		}
	}
	g_warning("gsurf: config: %s: expected true or false, not '%s'; ignored", where, text);
	return FALSE;
}

gboolean
gsurf_config_node_int(YamlNode *node, const gchar *where, gint *out)
{
	const gchar *text = gsurf_config_node_scalar(node, where, NULL);
	gint64 value;

	if (text == NULL) {
		if (node != NULL && yaml_node_is_null(node))
			g_warning("gsurf: config: %s: expected a whole number, not null; ignored", where);
		return FALSE;
	}
	if (!g_ascii_string_to_signed(text, 10, G_MININT, G_MAXINT, &value, NULL)) {
		g_warning("gsurf: config: %s: expected a whole number, not '%s'; ignored", where, text);
		return FALSE;
	}
	*out = (gint)value;
	return TRUE;
}

gboolean
gsurf_config_node_double(YamlNode *node, const gchar *where, gdouble *out)
{
	const gchar *text = gsurf_config_node_scalar(node, where, NULL);
	gchar *end = NULL;
	gdouble value;

	if (text == NULL) {
		if (node != NULL && yaml_node_is_null(node))
			g_warning("gsurf: config: %s: expected a number, not null; ignored", where);
		return FALSE;
	}
	value = g_ascii_strtod(text, &end);
	if (end == text || *end != '\0') {
		g_warning("gsurf: config: %s: expected a number, not '%s'; ignored", where, text);
		return FALSE;
	}
	*out = value;
	return TRUE;
}

gboolean
gsurf_config_node_strv(YamlNode *node, const gchar *where, gchar ***out)
{
	g_autoptr(GPtrArray) items = NULL;
	YamlSequence *seq;
	guint i, n;

	/* 1. null: no list; one scalar: a list of one. */
	if (node == NULL || yaml_node_is_null(node)) {
		*out = NULL;
		return TRUE;
	}
	if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR) {
		*out = g_new0(gchar *, 2);
		(*out)[0] = g_strdup(yaml_node_get_scalar(node));
		return TRUE;
	}
	if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
		g_warning("gsurf: config: %s: expected a list, not a mapping; ignored", where);
		return FALSE;
	}

	/* 2. A sequence: every element must be a scalar. */
	seq = yaml_node_get_sequence(node);
	n = yaml_sequence_get_length(seq);
	items = g_ptr_array_new_full(n + 1, g_free);
	for (i = 0; i < n; i++) {
		YamlNode *element = yaml_sequence_get_element(seq, i);
		g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
		const gchar *text = gsurf_config_node_scalar(element, element_where, NULL);

		if (text == NULL) {
			if (element != NULL && yaml_node_is_null(element))
				g_warning("gsurf: config: %s: null in a list; skipped", element_where);
			continue;
		}
		g_ptr_array_add(items, g_strdup(text));
	}
	g_ptr_array_add(items, NULL);
	g_ptr_array_set_free_func(items, NULL);
	*out = (gchar **)g_ptr_array_free(g_steal_pointer(&items), FALSE);
	return TRUE;
}

GHashTable *
gsurf_config_strmap_new(void)
{
	return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

/* ===================================================================
 * JSON
 * =================================================================== */

JsonNode *
gsurf_config_json_string(const gchar *value)
{
	JsonNode *node = json_node_new(value != NULL ? JSON_NODE_VALUE : JSON_NODE_NULL);

	if (value != NULL)
		json_node_set_string(node, value);
	return node;
}

JsonNode *
gsurf_config_json_strv(const gchar * const *value)
{
	JsonArray *array;
	JsonNode *node;
	guint i;

	if (value == NULL)
		return json_node_new(JSON_NODE_NULL);
	array = json_array_new();
	for (i = 0; value[i] != NULL; i++)
		json_array_add_string_element(array, value[i]);
	node = json_node_new(JSON_NODE_ARRAY);
	json_node_take_array(node, array);
	return node;
}

/* g_qsort_with_data() hands over pointers to the array's elements. */
static gint
compare_keys(gconstpointer a, gconstpointer b, gpointer user_data)
{
	(void)user_data;
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/* Keys sorted, so the output is stable. */
JsonNode *
gsurf_config_json_strmap(GHashTable *value)
{
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	g_autofree gpointer *keys = NULL;
	guint i, n = 0;

	if (value != NULL) {
		keys = g_hash_table_get_keys_as_array(value, &n);
		g_sort_array(keys, n, sizeof(gpointer), compare_keys, NULL);
		for (i = 0; i < n; i++)
			json_object_set_member(object, keys[i],
				gsurf_config_json_string(g_hash_table_lookup(value, keys[i])));
	}
	json_node_take_object(node, object);
	return node;
}

/* ===================================================================
 * One field
 * =================================================================== */

static void
field_clear(const GsurfConfigField *field, gpointer member)
{
	switch (field->type) {
	case GSURF_CONFIG_FIELD_STRING:
		g_clear_pointer((gchar **)member, g_free);
		break;
	case GSURF_CONFIG_FIELD_STRV:
		g_clear_pointer((gchar ***)member, g_strfreev);
		break;
	case GSURF_CONFIG_FIELD_STRMAP:
		g_clear_pointer((GHashTable **)member, g_hash_table_unref);
		break;
	case GSURF_CONFIG_FIELD_CUSTOM:
		if (field->clear != NULL)
			field->clear(member);
		break;
	case GSURF_CONFIG_FIELD_BOOL:
	case GSURF_CONFIG_FIELD_INT:
	case GSURF_CONFIG_FIELD_DOUBLE:
	default:
		break;
	}
}

/* A YAML mapping of scalars as a new table; NULL (reported) otherwise. */
static GHashTable *
node_strmap(YamlNode *node, const gchar *where)
{
	g_autoptr(GHashTable) table = gsurf_config_strmap_new();
	YamlMapping *mapping;
	guint i, n;

	if (node == NULL || yaml_node_is_null(node))
		return g_steal_pointer(&table);
	if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: expected a mapping; ignored", where);
		return NULL;
	}
	mapping = yaml_node_get_mapping(node);
	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		g_autofree gchar *value_where = g_strdup_printf("%s.%s", where, key);
		gboolean is_null = FALSE;
		const gchar *text = gsurf_config_node_scalar(value, value_where, &is_null);

		if (text == NULL && !is_null)
			continue;
		g_hash_table_replace(table, g_strdup(key), g_strdup(text));
	}
	return g_steal_pointer(&table);
}

static void
field_load(const GsurfConfigField *field, gpointer member, YamlNode *node, const gchar *where)
{
	switch (field->type) {
	case GSURF_CONFIG_FIELD_BOOL: {
		gboolean value;

		if (gsurf_config_node_bool(node, where, &value))
			*(gboolean *)member = value;
		break;
	}
	case GSURF_CONFIG_FIELD_INT: {
		gint value;

		if (gsurf_config_node_int(node, where, &value))
			*(gint *)member = value;
		break;
	}
	case GSURF_CONFIG_FIELD_DOUBLE: {
		gdouble value;

		if (gsurf_config_node_double(node, where, &value))
			*(gdouble *)member = value;
		break;
	}
	case GSURF_CONFIG_FIELD_STRING: {
		gboolean is_null = FALSE;
		const gchar *text = gsurf_config_node_scalar(node, where, &is_null);

		/* yaml-glib parses '' as null: both load as "". */
		if (text != NULL || is_null) {
			g_free(*(gchar **)member);
			*(gchar **)member = g_strdup(text != NULL ? text : "");
		}
		break;
	}
	case GSURF_CONFIG_FIELD_STRV: {
		gchar **value = NULL;

		if (gsurf_config_node_strv(node, where, &value)) {
			g_strfreev(*(gchar ***)member);
			*(gchar ***)member = value;
		}
		break;
	}
	case GSURF_CONFIG_FIELD_STRMAP: {
		GHashTable *value = node_strmap(node, where);

		if (value != NULL) {
			if (*(GHashTable **)member != NULL)
				g_hash_table_unref(*(GHashTable **)member);
			*(GHashTable **)member = value;
		}
		break;
	}
	case GSURF_CONFIG_FIELD_CUSTOM:
		field->load(member, node, where);
		break;
	default:
		g_assert_not_reached();
	}
}

static JsonNode *
field_to_json(const GsurfConfigField *field, gconstpointer member)
{
	JsonNode *node;

	switch (field->type) {
	case GSURF_CONFIG_FIELD_BOOL:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_boolean(node, *(const gboolean *)member);
		return node;
	case GSURF_CONFIG_FIELD_INT:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_int(node, *(const gint *)member);
		return node;
	case GSURF_CONFIG_FIELD_DOUBLE:
		node = json_node_new(JSON_NODE_VALUE);
		json_node_set_double(node, *(const gdouble *)member);
		return node;
	case GSURF_CONFIG_FIELD_STRING:
		return gsurf_config_json_string(*(gchar * const *)member);
	case GSURF_CONFIG_FIELD_STRV:
		return gsurf_config_json_strv((const gchar * const *)*(gchar ** const *)member);
	case GSURF_CONFIG_FIELD_STRMAP:
		return gsurf_config_json_strmap(*(GHashTable * const *)member);
	case GSURF_CONFIG_FIELD_CUSTOM:
		return field->to_json != NULL ? field->to_json(member) : json_node_new(JSON_NODE_NULL);
	default:
		g_assert_not_reached();
	}
	return NULL;
}

/* ===================================================================
 * A module's struct
 * =================================================================== */

/* Every struct starts with `gboolean enabled`, the module manager's. */
static const GsurfConfigField enabled_field = { "enabled", GSURF_CONFIG_FIELD_BOOL, 0,
                                                NULL, NULL, NULL, NULL };

void
gsurf_config_fields_init(const GsurfModuleConfigClass *klass, gpointer config)
{
	if (klass->init != NULL)
		klass->init(config);
}

void
gsurf_config_fields_clear(const GsurfModuleConfigClass *klass, gpointer config)
{
	const GsurfConfigField *field;

	for (field = klass->fields; field != NULL && field->key != NULL; field++)
		field_clear(field, FIELD_PTR(config, field));
}

/**
 * gsurf_config_fields_load:
 * @klass: the module
 * @config: its struct
 * @mapping: the module's `modules.<name>:` mapping
 *
 * Overlays @mapping: every key present replaces its member (lists and
 * maps as a whole), absent keys keep their value. Unknown keys and
 * values of the wrong type are reported. Then @klass's validate hook.
 */
void
gsurf_config_fields_load(const GsurfModuleConfigClass *klass, gpointer config,
                         YamlMapping *mapping)
{
	guint i, n = yaml_mapping_get_size(mapping);

	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		g_autofree gchar *where = g_strdup_printf("modules.%s.%s", klass->name, key);
		const GsurfConfigField *field = NULL;
		const GsurfConfigField *f;

		if (g_strcmp0(key, "enabled") == 0) {
			field = &enabled_field;
		} else {
			for (f = klass->fields; f != NULL && f->key != NULL; f++) {
				if (g_strcmp0(f->key, key) == 0) {
					field = f;
					break;
				}
			}
		}
		if (field == NULL) {
			g_warning("gsurf: config: %s: unknown option; ignored", where);
			continue;
		}
		field_load(field, FIELD_PTR(config, field), value, where);
	}
	if (klass->validate != NULL)
		klass->validate(config);
}

/* A deep copy of one member into the zeroed @dest. */
static void
field_copy(const GsurfConfigField *field, gpointer dest, gconstpointer src)
{
	GHashTableIter iter;
	gpointer key, value;

	switch (field->type) {
	case GSURF_CONFIG_FIELD_BOOL:
		*(gboolean *)dest = *(const gboolean *)src;
		break;
	case GSURF_CONFIG_FIELD_INT:
		*(gint *)dest = *(const gint *)src;
		break;
	case GSURF_CONFIG_FIELD_DOUBLE:
		*(gdouble *)dest = *(const gdouble *)src;
		break;
	case GSURF_CONFIG_FIELD_STRING:
		*(gchar **)dest = g_strdup(*(gchar * const *)src);
		break;
	case GSURF_CONFIG_FIELD_STRV:
		*(gchar ***)dest = g_strdupv(*(gchar ** const *)src);
		break;
	case GSURF_CONFIG_FIELD_STRMAP:
		*(GHashTable **)dest = gsurf_config_strmap_new();
		if (*(GHashTable * const *)src != NULL) {
			g_hash_table_iter_init(&iter, *(GHashTable * const *)src);
			while (g_hash_table_iter_next(&iter, &key, &value))
				g_hash_table_replace(*(GHashTable **)dest, g_strdup(key), g_strdup(value));
		}
		break;
	case GSURF_CONFIG_FIELD_CUSTOM:
		field->copy(dest, src);
		break;
	default:
		g_assert_not_reached();
	}
}

void
gsurf_config_fields_copy(const GsurfModuleConfigClass *klass, gpointer dest, gconstpointer src)
{
	const GsurfConfigField *field;

	field_copy(&enabled_field, FIELD_PTR(dest, &enabled_field), FIELD_CPTR(src, &enabled_field));
	for (field = klass->fields; field != NULL && field->key != NULL; field++)
		field_copy(field, FIELD_PTR(dest, field), FIELD_CPTR(src, field));
}

/**
 * gsurf_config_fields_to_json:
 * @klass: the module
 * @config: its struct
 *
 * Returns: (transfer full): a JSON object: `enabled` and every table key
 */
JsonNode *
gsurf_config_fields_to_json(const GsurfModuleConfigClass *klass, gconstpointer config)
{
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	const GsurfConfigField *field;

	json_object_set_member(object, "enabled",
		field_to_json(&enabled_field, FIELD_CPTR(config, &enabled_field)));
	for (field = klass->fields; field != NULL && field->key != NULL; field++)
		json_object_set_member(object, field->key,
			field_to_json(field, FIELD_CPTR(config, field)));
	json_node_take_object(node, object);
	return node;
}
