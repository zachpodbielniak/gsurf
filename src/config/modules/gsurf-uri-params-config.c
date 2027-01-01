/*
 * gsurf-uri-params-config.c - The uri_params module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `rules` (a list of { regex, settings: { name: bool } } mappings) is a
 * CUSTOM field of #GsurfUriParamsConfigRule. The loader checks shapes
 * and that every setting is a boolean; the module's configure()
 * compiles the expressions and checks the setting names, for C configs
 * too.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"
#include "util/gsurf-glib-compat-private.h"


/* ===================================================================
 * GsurfUriParamsConfigRule
 * =================================================================== */

GsurfUriParamsConfigRule *
gsurf_uri_params_config_rule_new(const gchar *regex)
{
	GsurfUriParamsConfigRule *rule = g_new0(GsurfUriParamsConfigRule, 1);

	rule->regex = g_strdup(regex);
	rule->settings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	return rule;
}

void
gsurf_uri_params_config_rule_set(GsurfUriParamsConfigRule *rule, const gchar *name,
                                 gboolean value)
{
	g_return_if_fail(rule != NULL);
	g_return_if_fail(name != NULL);

	g_hash_table_replace(rule->settings, g_strdup(name), GINT_TO_POINTER(value ? TRUE : FALSE));
}

void
gsurf_uri_params_config_rule_free(GsurfUriParamsConfigRule *rule)
{
	if (rule == NULL)
		return;
	g_free(rule->regex);
	g_clear_pointer(&rule->settings, g_hash_table_unref);
	g_free(rule);
}

static GPtrArray *
rules_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_uri_params_config_rule_free);
}

/* ===================================================================
 * The `rules` field
 * =================================================================== */

/* `settings`: a mapping of booleans; a value that is not one is
 * reported and left out. FALSE (reported) when it is not a mapping. */
static gboolean
settings_load(GsurfUriParamsConfigRule *rule, YamlNode *node, const gchar *where)
{
	YamlMapping *m;
	guint i, n;

	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: expected a mapping of setting names to true or "
			"false", where);
		return FALSE;
	}
	m = yaml_node_get_mapping(node);
	n = yaml_mapping_get_size(m);
	for (i = 0; i < n; i++) {
		const gchar *name = yaml_mapping_get_key(m, i);
		g_autofree gchar *value_where = g_strdup_printf("%s.%s", where, name);
		gboolean value;

		if (gsurf_config_node_bool(yaml_mapping_get_value(m, i), value_where, &value))
			gsurf_uri_params_config_rule_set(rule, name, value);
	}
	return TRUE;
}

/*
 * rule_load:
 * @m: one element of `rules`
 * @where: "modules.uri_params.rules[N]"
 *
 * Returns: (transfer full) (nullable): the rule, or %NULL (reported)
 *   without a `regex` and a `settings` mapping
 */
static GsurfUriParamsConfigRule *
rule_load(YamlMapping *m, const gchar *where)
{
	GsurfUriParamsConfigRule *rule = gsurf_uri_params_config_rule_new(NULL);
	gboolean have_settings = FALSE;
	guint i, n = yaml_mapping_get_size(m);

	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(m, i);
		YamlNode *value = yaml_mapping_get_value(m, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);

		if (g_strcmp0(key, "regex") == 0) {
			gboolean is_null = FALSE;
			const gchar *text = gsurf_config_node_scalar(value, key_where, &is_null);

			if (text != NULL || is_null) {
				g_free(rule->regex);
				rule->regex = g_strdup(text != NULL ? text : "");
			}
		} else if (g_strcmp0(key, "settings") == 0) {
			have_settings = settings_load(rule, value, key_where);
		} else {
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
		}
	}
	if (rule->regex == NULL || !have_settings) {
		g_warning("gsurf: config: %s: expected a mapping with \"regex\" and \"settings\"; "
			"skipped", where);
		gsurf_uri_params_config_rule_free(rule);
		return NULL;
	}
	return rule;
}

/* A list replaces the whole list; null empties it; anything else is
 * reported and the old list kept. */
static void
rules_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **rules = field;
	g_autoptr(GPtrArray) loaded = rules_new();
	YamlSequence *seq;
	guint i, n;

	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: expected a list of rules; ignored", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			YamlNode *element = yaml_sequence_get_element(seq, i);
			g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
			GsurfUriParamsConfigRule *rule;

			if (element == NULL || yaml_node_get_node_type(element) != YAML_NODE_MAPPING) {
				g_warning("gsurf: config: %s: expected a mapping with \"regex\" and "
					"\"settings\"; skipped", element_where);
				continue;
			}
			rule = rule_load(yaml_node_get_mapping(element), element_where);
			if (rule != NULL)
				g_ptr_array_add(loaded, rule);
		}
	}
	if (*rules != NULL)
		g_ptr_array_unref(*rules);
	*rules = g_steal_pointer(&loaded);
}

static void
rules_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

static void
rules_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = rules_new();
	GHashTableIter iter;
	gpointer key, value;
	guint i;

	for (i = 0; from != NULL && i < from->len; i++) {
		GsurfUriParamsConfigRule *rule = g_ptr_array_index(from, i);
		GsurfUriParamsConfigRule *copy = gsurf_uri_params_config_rule_new(rule->regex);

		if (rule->settings != NULL) {
			g_hash_table_iter_init(&iter, rule->settings);
			while (g_hash_table_iter_next(&iter, &key, &value))
				gsurf_uri_params_config_rule_set(copy, key, GPOINTER_TO_INT(value));
		}
		g_ptr_array_add(to, copy);
	}
	*(GPtrArray **)dest = to;
}

/* g_sort_array() hands over pointers to the array's elements. */
static gint
compare_names(gconstpointer a, gconstpointer b, gpointer user_data)
{
	(void)user_data;
	return g_strcmp0(*(const gchar * const *)a, *(const gchar * const *)b);
}

/* As YAML writes it: [{ regex, settings: { name: bool } }], the names
 * sorted so the output is stable. */
static JsonNode *
rules_to_json(gconstpointer field)
{
	GPtrArray *rules = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i, j;

	for (i = 0; rules != NULL && i < rules->len; i++) {
		GsurfUriParamsConfigRule *rule = g_ptr_array_index(rules, i);
		JsonObject *object = json_object_new();
		JsonObject *settings = json_object_new();
		g_autofree gpointer *names = NULL;
		guint n = 0;

		if (rule->settings != NULL) {
			names = g_hash_table_get_keys_as_array(rule->settings, &n);
			g_sort_array(names, n, sizeof(gpointer), compare_names, NULL);
		}
		for (j = 0; j < n; j++)
			json_object_set_boolean_member(settings, names[j],
				GPOINTER_TO_INT(g_hash_table_lookup(rule->settings, names[j])) != 0);
		json_object_set_member(object, "regex", gsurf_config_json_string(rule->regex));
		json_object_set_object_member(object, "settings", settings);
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
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfUriParamsConfig, "rules", rules,
		rules_load, rules_clear, rules_to_json, rules_copy),
	GSURF_CONFIG_FIELD_END
};

/* No rules unless configured. */
static void
uri_params_config_init(gpointer data)
{
	GsurfUriParamsConfig *config = data;

	config->enabled = FALSE;
	config->rules = rules_new();
}

const GsurfModuleConfigClass gsurf_uri_params_config_class = {
	.name = "uri_params",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, uri_params),
	.size = sizeof(GsurfUriParamsConfig),
	.fields = fields,
	.init = uri_params_config_init,
};
