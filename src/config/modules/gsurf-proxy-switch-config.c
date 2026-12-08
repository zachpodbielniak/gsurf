/*
 * gsurf-proxy-switch-config.c - The proxy_switch module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `presets` is a custom field: a YAML mapping NAME: URI, kept in order
 * as a list of #GsurfProxySwitchConfigPreset.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

GsurfProxySwitchConfigPreset *
gsurf_proxy_switch_config_preset_new(const gchar *name, const gchar *uri)
{
	GsurfProxySwitchConfigPreset *preset = g_new0(GsurfProxySwitchConfigPreset, 1);

	preset->name = g_strdup(name);
	preset->uri = g_strdup(uri);
	return preset;
}

GsurfProxySwitchConfigPreset *
gsurf_proxy_switch_config_preset_copy(const GsurfProxySwitchConfigPreset *preset)
{
	g_return_val_if_fail(preset != NULL, NULL);
	return gsurf_proxy_switch_config_preset_new(preset->name, preset->uri);
}

void
gsurf_proxy_switch_config_preset_free(GsurfProxySwitchConfigPreset *preset)
{
	if (preset == NULL)
		return;
	g_free(preset->name);
	g_free(preset->uri);
	g_free(preset);
}

static GPtrArray *
presets_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_proxy_switch_config_preset_free);
}

/* `presets:` a mapping NAME: URI (null or '' = no proxy), replacing the
 * whole list; anything else is reported and the list kept. */
static void
presets_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **presets = field;
	g_autoptr(GPtrArray) list = presets_new();
	YamlMapping *mapping;
	guint i, n;

	if (node != NULL && !yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			g_warning("gsurf: config: %s: expected a mapping of NAME: URI; ignored", where);
			return;
		}
		mapping = yaml_node_get_mapping(node);
		n = yaml_mapping_get_size(mapping);
		for (i = 0; i < n; i++) {
			const gchar *name = yaml_mapping_get_key(mapping, i);
			g_autofree gchar *value_where = g_strdup_printf("%s.%s", where, name);
			gboolean is_null = FALSE;
			const gchar *uri = gsurf_config_node_scalar(yaml_mapping_get_value(mapping, i),
				value_where, &is_null);

			if (uri == NULL && !is_null)
				continue;
			g_ptr_array_add(list, gsurf_proxy_switch_config_preset_new(name,
				uri != NULL ? uri : ""));
		}
	}
	if (*presets != NULL)
		g_ptr_array_unref(*presets);
	*presets = g_steal_pointer(&list);
}

static void
presets_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

/* A JSON object NAME: URI in list order (the YAML shape). */
static JsonNode *
presets_to_json(gconstpointer field)
{
	GPtrArray *presets = *(GPtrArray * const *)field;
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	guint i;

	for (i = 0; presets != NULL && i < presets->len; i++) {
		GsurfProxySwitchConfigPreset *preset = g_ptr_array_index(presets, i);

		json_object_set_member(object, preset->name != NULL ? preset->name : "",
			gsurf_config_json_string(preset->uri));
	}
	json_node_take_object(node, object);
	return node;
}

static void
presets_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = presets_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++) {
		GsurfProxySwitchConfigPreset *preset = g_ptr_array_index(from, i);

		g_ptr_array_add(to, gsurf_proxy_switch_config_preset_copy(preset));
	}
	*(GPtrArray **)dest = to;
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfProxySwitchConfig, STRING, "key_cycle", key_cycle),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfProxySwitchConfig, "presets", presets,
		presets_load, presets_clear, presets_to_json, presets_copy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent. */
static void
proxy_switch_config_init(gpointer data)
{
	GsurfProxySwitchConfig *config = data;

	config->enabled = FALSE;
	config->key_cycle = g_strdup("Ctrl+Shift+p");
	config->presets = presets_new();
}

const GsurfModuleConfigClass gsurf_proxy_switch_config_class = {
	.name = "proxy_switch",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, proxy_switch),
	.size = sizeof(GsurfProxySwitchConfig),
	.fields = fields,
	.init = proxy_switch_config_init,
};
