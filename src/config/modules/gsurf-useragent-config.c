/*
 * gsurf-useragent-config.c - The useragent module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `default` and `presets` are generic; `rules` (a list of { regex, ua }
 * mappings) is a CUSTOM field of #GsurfUseragentConfigRule. The loader
 * checks shapes; the module's configure() compiles the expressions and
 * reports what a C config can get wrong too.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * GsurfUseragentConfigRule
 * =================================================================== */

GsurfUseragentConfigRule *
gsurf_useragent_config_rule_new(const gchar *regex, const gchar *ua)
{
	GsurfUseragentConfigRule *rule = g_new0(GsurfUseragentConfigRule, 1);

	rule->regex = g_strdup(regex);
	rule->ua = g_strdup(ua);
	return rule;
}

void
gsurf_useragent_config_rule_free(GsurfUseragentConfigRule *rule)
{
	if (rule == NULL)
		return;
	g_free(rule->regex);
	g_free(rule->ua);
	g_free(rule);
}

static GPtrArray *
rules_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_useragent_config_rule_free);
}

/* ===================================================================
 * The `rules` field
 * =================================================================== */

/*
 * rule_load:
 * @m: one element of `rules`
 * @where: "modules.useragent.rules[N]"
 *
 * Returns: (transfer full) (nullable): the rule, or %NULL (reported)
 *   when `regex` or `ua` is missing
 */
static GsurfUseragentConfigRule *
rule_load(YamlMapping *m, const gchar *where)
{
	GsurfUseragentConfigRule *rule = gsurf_useragent_config_rule_new(NULL, NULL);
	guint i, n = yaml_mapping_get_size(m);

	/* 1. Two string keys; anything else is a typo. */
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(m, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
		gchar **member = NULL;
		gboolean is_null = FALSE;
		const gchar *text;

		if (g_strcmp0(key, "regex") == 0)
			member = &rule->regex;
		else if (g_strcmp0(key, "ua") == 0)
			member = &rule->ua;
		if (member == NULL) {
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
			continue;
		}
		text = gsurf_config_node_scalar(yaml_mapping_get_value(m, i), key_where, &is_null);
		if (text != NULL || is_null) {
			g_free(*member);
			*member = g_strdup(text != NULL ? text : "");
		}
	}

	/* 2. Both are needed. */
	if (rule->regex == NULL || rule->ua == NULL) {
		g_warning("gsurf: config: %s: expected a mapping with \"regex\" and \"ua\"; skipped",
			where);
		gsurf_useragent_config_rule_free(rule);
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
			GsurfUseragentConfigRule *rule;

			if (element == NULL || yaml_node_get_node_type(element) != YAML_NODE_MAPPING) {
				g_warning("gsurf: config: %s: expected a mapping with \"regex\" and "
					"\"ua\"; skipped", element_where);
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
	guint i;

	for (i = 0; from != NULL && i < from->len; i++) {
		GsurfUseragentConfigRule *rule = g_ptr_array_index(from, i);

		g_ptr_array_add(to, gsurf_useragent_config_rule_new(rule->regex, rule->ua));
	}
	*(GPtrArray **)dest = to;
}

/* As YAML writes it: [{ regex, ua }, ...]. */
static JsonNode *
rules_to_json(gconstpointer field)
{
	GPtrArray *rules = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; rules != NULL && i < rules->len; i++) {
		GsurfUseragentConfigRule *rule = g_ptr_array_index(rules, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "regex", gsurf_config_json_string(rule->regex));
		json_object_set_member(object, "ua", gsurf_config_json_string(rule->ua));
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
	GSURF_CONFIG_FIELD_ROW(GsurfUseragentConfig, STRING, "default", default_ua),
	GSURF_CONFIG_FIELD_ROW(GsurfUseragentConfig, STRMAP, "presets", presets),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfUseragentConfig, "rules", rules,
		rules_load, rules_clear, rules_to_json, rules_copy),
	GSURF_CONFIG_FIELD_END
};

/* What the module did for a missing key: no default, no presets, no
 * rules. */
static void
useragent_config_init(gpointer data)
{
	GsurfUseragentConfig *config = data;

	config->enabled = FALSE;
	config->default_ua = g_strdup("");
	config->presets = gsurf_config_strmap_new();
	config->rules = rules_new();
}

const GsurfModuleConfigClass gsurf_useragent_config_class = {
	.name = "useragent",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, useragent),
	.size = sizeof(GsurfUseragentConfig),
	.fields = fields,
	.init = useragent_config_init,
};
