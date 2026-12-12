/*
 * gsurf-userscripts-config.c - The userscripts module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `rules` is a CUSTOM field: a YAML mapping of URL pattern to script
 * file, loaded in file order into a list of #GsurfUserscriptsConfigRule
 * and written back as the same mapping.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * GsurfUserscriptsConfigRule
 * =================================================================== */

GsurfUserscriptsConfigRule *
gsurf_userscripts_config_rule_new(const gchar *match, const gchar *file)
{
	GsurfUserscriptsConfigRule *rule = g_new0(GsurfUserscriptsConfigRule, 1);

	rule->match = g_strdup(match);
	rule->file = g_strdup(file);
	return rule;
}

void
gsurf_userscripts_config_rule_free(GsurfUserscriptsConfigRule *rule)
{
	if (rule == NULL)
		return;
	g_free(rule->match);
	g_free(rule->file);
	g_free(rule);
}

static GPtrArray *
rules_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_userscripts_config_rule_free);
}

/* ===================================================================
 * The `rules` field
 * =================================================================== */

/* A mapping replaces the whole list (in file order); null empties it;
 * anything else is reported and the old list kept. A value that is not
 * a single string is reported and its entry skipped. */
static void
rules_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **rules = field;
	g_autoptr(GPtrArray) loaded = rules_new();
	YamlMapping *m;
	guint i, n;

	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			g_warning("gsurf: config: %s: expected a mapping of URL pattern to "
				"script file; ignored", where);
			return;
		}
		m = yaml_node_get_mapping(node);
		n = yaml_mapping_get_size(m);
		for (i = 0; i < n; i++) {
			const gchar *pattern = yaml_mapping_get_key(m, i);
			g_autofree gchar *entry_where = g_strdup_printf("%s.%s", where, pattern);
			gboolean is_null = FALSE;
			const gchar *file = gsurf_config_node_scalar(yaml_mapping_get_value(m, i),
				entry_where, &is_null);

			if (file == NULL && !is_null)
				continue;
			g_ptr_array_add(loaded, gsurf_userscripts_config_rule_new(pattern,
				file != NULL ? file : ""));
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
		GsurfUserscriptsConfigRule *rule = g_ptr_array_index(from, i);

		g_ptr_array_add(to, gsurf_userscripts_config_rule_new(rule->match, rule->file));
	}
	*(GPtrArray **)dest = to;
}

/* As YAML writes it: { pattern: file } in order. A rule without a
 * pattern (only a C config makes one) cannot be a key and is left out. */
static JsonNode *
rules_to_json(gconstpointer field)
{
	GPtrArray *rules = *(GPtrArray * const *)field;
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	guint i;

	for (i = 0; rules != NULL && i < rules->len; i++) {
		GsurfUserscriptsConfigRule *rule = g_ptr_array_index(rules, i);

		if (rule->match != NULL)
			json_object_set_member(object, rule->match,
				gsurf_config_json_string(rule->file));
	}
	json_node_take_object(node, object);
	return node;
}

/* ===================================================================
 * The struct
 * =================================================================== */

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, STRING, "global",      global),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, STRING, "dir",         dir),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, STRING, "inject_time", inject_time),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfUserscriptsConfig, "rules", rules,
		rules_load, rules_clear, rules_to_json, rules_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, BOOL,   "gm_api",             gm_api),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, BOOL,   "install_from_links", install_from_links),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, INT,    "xhr_max_bytes",      xhr_max_bytes),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, INT,    "xhr_timeout",        xhr_timeout),
	GSURF_CONFIG_FIELD_ROW(GsurfUserscriptsConfig, INT,    "values_max_bytes",   values_max_bytes),
	GSURF_CONFIG_FIELD_END
};

/* What the module did for a missing key: no scripts, run at the end; the
 * GM API on, link installs on, 10 MiB / 30 s requests, 1 MiB values. */
static void
userscripts_config_init(gpointer data)
{
	GsurfUserscriptsConfig *config = data;

	config->enabled = FALSE;
	config->global = g_strdup("");
	config->dir = g_strdup("");
	config->inject_time = g_strdup("end");
	config->rules = rules_new();
	config->gm_api = TRUE;
	config->install_from_links = TRUE;
	config->xhr_max_bytes = 10 * 1024 * 1024;
	config->xhr_timeout = 30;
	config->values_max_bytes = 1024 * 1024;
}

const GsurfModuleConfigClass gsurf_userscripts_config_class = {
	.name = "userscripts",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, userscripts),
	.size = sizeof(GsurfUserscriptsConfig),
	.fields = fields,
	.init = userscripts_config_init,
};
