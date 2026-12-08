/*
 * gsurf-site-styles-config.c - The site_styles module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `default` is a generic string; `rules` (a list of mappings) is a
 * CUSTOM field of #GsurfSiteStylesConfigRule. The loader checks shapes
 * (an element that is not a mapping with a `match`, a key it does not
 * know, a value that is not a string); the module's configure() checks
 * what a C config can get wrong too (no pattern, neither file nor CSS).
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * GsurfSiteStylesConfigRule
 * =================================================================== */

GsurfSiteStylesConfigRule *
gsurf_site_styles_config_rule_new(const gchar *match)
{
	GsurfSiteStylesConfigRule *rule = g_new0(GsurfSiteStylesConfigRule, 1);

	rule->match = g_strdup(match);
	return rule;
}

void
gsurf_site_styles_config_rule_free(GsurfSiteStylesConfigRule *rule)
{
	if (rule == NULL)
		return;
	g_free(rule->match);
	g_free(rule->file);
	g_free(rule->css);
	g_free(rule);
}

static GPtrArray *
rules_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_site_styles_config_rule_free);
}

/* ===================================================================
 * The `rules` field
 * =================================================================== */

/* The string keys of a rule and their member. */
static const struct {
	const gchar *key;
	gsize        offset;
} rule_keys[] = {
	{ "match", G_STRUCT_OFFSET(GsurfSiteStylesConfigRule, match) },
	{ "file",  G_STRUCT_OFFSET(GsurfSiteStylesConfigRule, file) },
	{ "css",   G_STRUCT_OFFSET(GsurfSiteStylesConfigRule, css) },
};

#define RULE_STR(rule, i) ((gchar **)((guint8 *)(rule) + rule_keys[(i)].offset))

/*
 * rule_load:
 * @m: one element of `rules`
 * @where: "modules.site_styles.rules[N]"
 *
 * Returns: (transfer full) (nullable): the rule, or %NULL (reported)
 *   when it has no `match` pattern
 */
static GsurfSiteStylesConfigRule *
rule_load(YamlMapping *m, const gchar *where)
{
	GsurfSiteStylesConfigRule *rule = gsurf_site_styles_config_rule_new(NULL);
	guint i, j, n = yaml_mapping_get_size(m);

	/* 1. Every key: a known string key, else a typo. */
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(m, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
		gboolean known = FALSE;

		for (j = 0; j < G_N_ELEMENTS(rule_keys); j++) {
			gboolean is_null = FALSE;
			const gchar *text;

			if (g_strcmp0(key, rule_keys[j].key) != 0)
				continue;
			known = TRUE;
			text = gsurf_config_node_scalar(yaml_mapping_get_value(m, i), key_where,
				&is_null);
			if (text != NULL || is_null) {
				g_free(*RULE_STR(rule, j));
				*RULE_STR(rule, j) = g_strdup(text != NULL ? text : "");
			}
			break;
		}
		if (!known)
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
	}

	/* 2. Without a pattern there is no rule. */
	if (rule->match == NULL || *rule->match == '\0') {
		g_warning("gsurf: config: %s: expected a mapping with a \"match\" pattern; skipped",
			where);
		gsurf_site_styles_config_rule_free(rule);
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
			GsurfSiteStylesConfigRule *rule;

			if (element == NULL || yaml_node_get_node_type(element) != YAML_NODE_MAPPING) {
				g_warning("gsurf: config: %s: expected a mapping with a \"match\" "
					"pattern; skipped", element_where);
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
	guint i, j;

	for (i = 0; from != NULL && i < from->len; i++) {
		GsurfSiteStylesConfigRule *rule = g_ptr_array_index(from, i);
		GsurfSiteStylesConfigRule *copy = gsurf_site_styles_config_rule_new(NULL);

		for (j = 0; j < G_N_ELEMENTS(rule_keys); j++)
			*RULE_STR(copy, j) = g_strdup(*RULE_STR(rule, j));
		g_ptr_array_add(to, copy);
	}
	*(GPtrArray **)dest = to;
}

/* As YAML writes it: a list of mappings, each with the keys it sets. */
static JsonNode *
rules_to_json(gconstpointer field)
{
	GPtrArray *rules = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i, j;

	for (i = 0; rules != NULL && i < rules->len; i++) {
		GsurfSiteStylesConfigRule *rule = g_ptr_array_index(rules, i);
		JsonObject *object = json_object_new();

		for (j = 0; j < G_N_ELEMENTS(rule_keys); j++) {
			if (*RULE_STR(rule, j) != NULL || j == 0)
				json_object_set_member(object, rule_keys[j].key,
					gsurf_config_json_string(*RULE_STR(rule, j)));
		}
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
	GSURF_CONFIG_FIELD_ROW(GsurfSiteStylesConfig, STRING, "default", default_file),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfSiteStylesConfig, "rules", rules,
		rules_load, rules_clear, rules_to_json, rules_copy),
	GSURF_CONFIG_FIELD_END
};

/* No stylesheet unless one is configured. */
static void
site_styles_config_init(gpointer data)
{
	GsurfSiteStylesConfig *config = data;

	config->enabled = FALSE;
	config->default_file = g_strdup("");
	config->rules = rules_new();
}

const GsurfModuleConfigClass gsurf_site_styles_config_class = {
	.name = "site_styles",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, site_styles),
	.size = sizeof(GsurfSiteStylesConfig),
	.fields = fields,
	.init = site_styles_config_init,
};
