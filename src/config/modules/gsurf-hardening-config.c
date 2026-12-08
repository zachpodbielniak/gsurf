/*
 * gsurf-hardening-config.c - The hardening module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* The tracking parameters stripped by default. */
static const gchar *const default_strip_params[] = {
	"utm_*", "fbclid", "gclid", "dclid", "mc_eid", "igshid", "_hsenc", "yclid", "msclkid",
	NULL
};

GsurfHardeningConfigExemption *
gsurf_hardening_config_exemption_new(const gchar *match, const gchar * const *skip)
{
	GsurfHardeningConfigExemption *exemption = g_new0(GsurfHardeningConfigExemption, 1);

	exemption->match = g_strdup(match);
	exemption->skip = g_strdupv((gchar **)skip);
	return exemption;
}

GsurfHardeningConfigExemption *
gsurf_hardening_config_exemption_copy(const GsurfHardeningConfigExemption *exemption)
{
	if (exemption == NULL)
		return NULL;
	return gsurf_hardening_config_exemption_new(exemption->match,
		(const gchar * const *)exemption->skip);
}

void
gsurf_hardening_config_exemption_free(GsurfHardeningConfigExemption *exemption)
{
	if (exemption == NULL)
		return;
	g_free(exemption->match);
	g_strfreev(exemption->skip);
	g_free(exemption);
}

/* --- strip_params: a list of names; a scalar or null is not a list --- */

static void
strip_params_load(gpointer field, YamlNode *node, const gchar *where)
{
	gchar ***params = field;
	g_autoptr(GPtrArray) names = NULL;
	YamlSequence *seq;
	guint i, n;

	/* 1. Only a list: `strip_params: fbclid` is a mistake, not a list of
	 *    one (the module's own message, kept from before typed configs). */
	if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
		g_warning("gsurf hardening: strip_params must be a list of parameter names; "
			"using the defaults (%s)", where);
		return;
	}

	/* 2. Every element a name; anything else is skipped. */
	seq = yaml_node_get_sequence(node);
	n = yaml_sequence_get_length(seq);
	names = g_ptr_array_new_full(n + 1, g_free);
	for (i = 0; i < n; i++) {
		YamlNode *element = yaml_sequence_get_element(seq, i);

		if (element == NULL || yaml_node_get_node_type(element) != YAML_NODE_SCALAR) {
			g_warning("gsurf hardening: strip_params[%u] is not a parameter name; ignored", i);
			continue;
		}
		g_ptr_array_add(names, g_strdup(yaml_node_get_scalar(element)));
	}
	g_ptr_array_add(names, NULL);
	g_ptr_array_set_free_func(names, NULL);
	g_strfreev(*params);
	*params = (gchar **)g_ptr_array_free(g_steal_pointer(&names), FALSE);
}

static void
strip_params_clear(gpointer field)
{
	g_clear_pointer((gchar ***)field, g_strfreev);
}

static JsonNode *
strip_params_to_json(gconstpointer field)
{
	return gsurf_config_json_strv((const gchar * const *)*(gchar ** const *)field);
}

static void
strip_params_copy(gpointer dest, gconstpointer src)
{
	*(gchar ***)dest = g_strdupv(*(gchar ** const *)src);
}

/* --- dnt: true, false, or null (follow network.do_not_track) --- */

static void
dnt_load(gpointer field, YamlNode *node, const gchar *where)
{
	gboolean value;

	if (yaml_node_is_null(node)) {
		*(gint *)field = -1;
		return;
	}
	if (gsurf_config_node_bool(node, where, &value))
		*(gint *)field = value ? 1 : 0;
}

static void
dnt_clear(gpointer field)
{
	(void)field;
}

static JsonNode *
dnt_to_json(gconstpointer field)
{
	gint dnt = *(const gint *)field;
	JsonNode *node;

	if (dnt < 0)
		return json_node_new(JSON_NODE_NULL);
	node = json_node_new(JSON_NODE_VALUE);
	json_node_set_boolean(node, dnt != 0);
	return node;
}

static void
dnt_copy(gpointer dest, gconstpointer src)
{
	*(gint *)dest = *(const gint *)src;
}

/* --- exempt: host rules, a bare pattern or { match, skip } --- */

static GPtrArray *
exempt_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_hardening_config_exemption_free);
}

/* One rule; NULL (reported) when it is neither a pattern nor a mapping.
 * A mapping without `match` is kept (match NULL): the module rejects the
 * whole list then, as it does for a bad pattern. */
static GsurfHardeningConfigExemption *
exemption_load(YamlNode *node, const gchar *where)
{
	GsurfHardeningConfigExemption *exemption;
	YamlMapping *mapping;
	guint i, n;

	if (node != NULL && yaml_node_get_node_type(node) == YAML_NODE_SCALAR)
		return gsurf_hardening_config_exemption_new(yaml_node_get_scalar(node), NULL);
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: expected a host pattern or a mapping with match "
			"and skip; ignored", where);
		return NULL;
	}
	exemption = gsurf_hardening_config_exemption_new(NULL, NULL);
	mapping = yaml_node_get_mapping(node);
	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);

		if (g_strcmp0(key, "match") == 0) {
			const gchar *text = gsurf_config_node_scalar(value, key_where, NULL);

			g_free(exemption->match);
			exemption->match = g_strdup(text);
		} else if (g_strcmp0(key, "skip") == 0) {
			gchar **skip = NULL;

			/* `skip:` (null) skips nothing: an empty list, not "all". */
			if (yaml_node_is_null(value)) {
				g_strfreev(exemption->skip);
				exemption->skip = g_new0(gchar *, 1);
			} else if (gsurf_config_node_strv(value, key_where, &skip)) {
				g_strfreev(exemption->skip);
				exemption->skip = skip;
			}
		} else {
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
		}
	}
	return exemption;
}

/* exempt: a list of rules, replacing the list. */
static void
exempt_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **exempt = field;
	g_autoptr(GPtrArray) loaded = exempt_new();
	YamlSequence *seq;
	guint i, n;

	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: expected a list of host rules; ignored", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
			GsurfHardeningConfigExemption *exemption =
				exemption_load(yaml_sequence_get_element(seq, i), element_where);

			if (exemption != NULL)
				g_ptr_array_add(loaded, exemption);
		}
	}
	if (*exempt != NULL)
		g_ptr_array_unref(*exempt);
	*exempt = g_steal_pointer(&loaded);
}

static void
exempt_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

/* [ { "match": ..., "skip": [...] or null }, ... ] */
static JsonNode *
exempt_to_json(gconstpointer field)
{
	GPtrArray *exempt = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; exempt != NULL && i < exempt->len; i++) {
		GsurfHardeningConfigExemption *exemption = g_ptr_array_index(exempt, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "match", gsurf_config_json_string(exemption->match));
		json_object_set_member(object, "skip",
			gsurf_config_json_strv((const gchar * const *)exemption->skip));
		json_array_add_object_element(array, object);
	}
	json_node_take_array(node, array);
	return node;
}

static void
exempt_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = exempt_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, gsurf_hardening_config_exemption_copy(g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, BOOL,   "https_only",            https_only),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, BOOL,   "https_only_local",      https_only_local),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfHardeningConfig, "strip_params", strip_params,
		strip_params_load, strip_params_clear, strip_params_to_json, strip_params_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, STRING, "referer",               referer),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, BOOL,   "gpc",                   gpc),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfHardeningConfig, "dnt", dnt,
		dnt_load, dnt_clear, dnt_to_json, dnt_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, BOOL,   "no_prefetch",           no_prefetch),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, STRING, "third_party_cookies",   third_party_cookies),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, BOOL,   "itp",                   itp),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, BOOL,   "webrtc",                webrtc),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfHardeningConfig, "exempt", exempt,
		exempt_load, exempt_clear, exempt_to_json, exempt_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfHardeningConfig, STRING, "web_process_extension", web_process_extension),
	GSURF_CONFIG_FIELD_END
};

/* The defaults (LibreWolf-like), as docs/hardening.org lists them. */
static void
hardening_config_init(gpointer data)
{
	GsurfHardeningConfig *config = data;

	config->enabled = FALSE;
	config->https_only = TRUE;
	config->https_only_local = FALSE;
	config->strip_params = g_strdupv((gchar **)default_strip_params);
	config->referer = g_strdup("trim_cross_origin");
	config->gpc = TRUE;
	config->dnt = -1;
	config->no_prefetch = TRUE;
	config->third_party_cookies = g_strdup("block");
	config->itp = TRUE;
	config->webrtc = FALSE;
	config->exempt = exempt_new();
	config->web_process_extension = NULL;
}

const GsurfModuleConfigClass gsurf_hardening_config_class = {
	.name = "hardening",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, hardening),
	.size = sizeof(GsurfHardeningConfig),
	.fields = fields,
	.init = hardening_config_init,
};
