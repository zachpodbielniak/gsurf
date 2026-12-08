/*
 * gsurf-dark-mode-config.c - The dark_mode module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every scalar is a generic field; `sites` (a list of rule mappings, or
 * bare pattern strings) is a CUSTOM field of #GsurfDarkModeConfigSite.
 * The loader checks shapes and types (a rule without a pattern, a key
 * it does not know, an adjustment that is not an integer); values the
 * types allow but the module does not (unknown mode names, ranges, bad
 * regexes) are the module's configure() to report, for C configs too.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * GsurfDarkModeConfigSite
 * =================================================================== */

GsurfDarkModeConfigSite *
gsurf_dark_mode_config_site_new(const gchar *match)
{
	GsurfDarkModeConfigSite *site = g_new0(GsurfDarkModeConfigSite, 1);

	/* Everything but the pattern inherits the global settings. */
	site->match = g_strdup(match);
	site->mode = NULL;
	site->force_dark_css = FALSE;
	site->brightness = -1;
	site->contrast = -1;
	site->sepia = -1;
	site->grayscale = -1;
	return site;
}

void
gsurf_dark_mode_config_site_free(GsurfDarkModeConfigSite *site)
{
	if (site == NULL)
		return;
	g_free(site->match);
	g_free(site->mode);
	g_free(site);
}

/* A deep copy, for gsurf_config_dup_module_config(). */
static GsurfDarkModeConfigSite *
site_copy(const GsurfDarkModeConfigSite *src)
{
	GsurfDarkModeConfigSite *site = gsurf_dark_mode_config_site_new(src->match);

	site->mode = g_strdup(src->mode);
	site->force_dark_css = src->force_dark_css;
	site->brightness = src->brightness;
	site->contrast = src->contrast;
	site->sepia = src->sepia;
	site->grayscale = src->grayscale;
	return site;
}

static GPtrArray *
sites_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_dark_mode_config_site_free);
}

/* ===================================================================
 * The `sites` field
 * =================================================================== */

/* The adjustment keys of a rule, with their member in the struct. */
static const struct {
	const gchar *key;
	gsize        offset;
} site_adjust[] = {
	{ "brightness", G_STRUCT_OFFSET(GsurfDarkModeConfigSite, brightness) },
	{ "contrast",   G_STRUCT_OFFSET(GsurfDarkModeConfigSite, contrast) },
	{ "sepia",      G_STRUCT_OFFSET(GsurfDarkModeConfigSite, sepia) },
	{ "grayscale",  G_STRUCT_OFFSET(GsurfDarkModeConfigSite, grayscale) },
};

#define SITE_INT(site, i) ((gint *)((guint8 *)(site) + site_adjust[(i)].offset))

/*
 * load_site_key:
 * @site: the rule being read
 * @key: one key of its mapping (not `match`)
 * @value: its value
 * @where: "modules.dark_mode.sites[N]"
 *
 * Reads one rule key; a bad value or an unknown key is reported and
 * dropped, the rest of the rule is kept.
 */
static void
load_site_key(GsurfDarkModeConfigSite *site, const gchar *key, YamlNode *value,
              const gchar *where)
{
	g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
	gint64 number = 0;
	const gchar *text;
	guint i;

	/* 1. mode: any scalar; its name is checked by the module. */
	if (g_strcmp0(key, "mode") == 0) {
		text = (value != NULL && yaml_node_get_node_type(value) == YAML_NODE_SCALAR)
			? yaml_node_get_scalar(value) : NULL;
		if (text == NULL) {
			g_warning("gsurf: config: %s: expected one of off, native, filter, dynamic; "
				"ignored", key_where);
			return;
		}
		g_free(site->mode);
		site->mode = g_strdup(text);
		return;
	}

	/* 2. force_dark_css: a boolean. */
	if (g_strcmp0(key, "force_dark_css") == 0) {
		gboolean flag;

		if (gsurf_config_node_bool(value, key_where, &flag))
			site->force_dark_css = flag;
		return;
	}

	/* 3. The adjustments: integers; the range is the module's. */
	for (i = 0; i < G_N_ELEMENTS(site_adjust); i++) {
		if (g_strcmp0(key, site_adjust[i].key) != 0)
			continue;
		text = (value != NULL && yaml_node_get_node_type(value) == YAML_NODE_SCALAR)
			? yaml_node_get_scalar(value) : NULL;
		if (text == NULL ||
		    !g_ascii_string_to_signed(text, 10, G_MININT, G_MAXINT, &number, NULL)) {
			g_warning("gsurf: config: %s: expected an integer percentage; ignored",
				key_where);
			return;
		}
		*SITE_INT(site, i) = (gint)number;
		return;
	}

	/* 4. A typo guard. */
	g_warning("gsurf: config: %s: unknown key '%s'; ignored", where, key);
}

/*
 * sites_load:
 * @field: the `sites` member (GPtrArray **)
 * @node: its YAML value
 * @where: "modules.dark_mode.sites"
 *
 * A list of rules replaces the whole list. Each element is a mapping
 * with a `match` pattern plus any rule key, or a bare pattern string; an
 * element of another shape or without a pattern is reported and
 * skipped. Anything but a list is reported and the old list kept.
 */
static void
sites_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **sites = field;
	g_autoptr(GPtrArray) loaded = sites_new();
	YamlSequence *seq;
	guint i, n;

	/* 1. null is the empty list; anything but a list is an error. */
	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: expected a list of rules; ignored", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);

		/* 2. One rule per element. */
		for (i = 0; i < n; i++) {
			YamlNode *element = yaml_sequence_get_element(seq, i);
			g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
			GsurfDarkModeConfigSite *site;
			const gchar *pattern = NULL;
			YamlMapping *m = NULL;
			guint k, size;

			if (element != NULL && yaml_node_get_node_type(element) == YAML_NODE_SCALAR) {
				pattern = yaml_node_get_scalar(element);
			} else if (element != NULL &&
			           yaml_node_get_node_type(element) == YAML_NODE_MAPPING) {
				YamlNode *match;

				m = yaml_node_get_mapping(element);
				match = yaml_mapping_get_member(m, "match");
				if (match != NULL && yaml_node_get_node_type(match) == YAML_NODE_SCALAR)
					pattern = yaml_node_get_scalar(match);
			}
			if (pattern == NULL || *pattern == '\0') {
				g_warning("gsurf: config: %s: expected a mapping with a \"match\" "
					"host pattern; skipped", element_where);
				continue;
			}

			site = gsurf_dark_mode_config_site_new(pattern);
			if (m != NULL) {
				size = yaml_mapping_get_size(m);
				for (k = 0; k < size; k++) {
					const gchar *key = yaml_mapping_get_key(m, k);

					if (g_strcmp0(key, "match") != 0)
						load_site_key(site, key, yaml_mapping_get_value(m, k),
							element_where);
				}
			}
			g_ptr_array_add(loaded, site);
		}
	}

	/* 3. Replace the list as a whole. */
	if (*sites != NULL)
		g_ptr_array_unref(*sites);
	*sites = g_steal_pointer(&loaded);
}

static void
sites_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

static void
sites_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = sites_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, site_copy(g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* The list as YAML would write it: each rule with `match` and only the
 * keys it sets (a mode, force_dark_css when on, adjustments not -1). */
static JsonNode *
sites_to_json(gconstpointer field)
{
	GPtrArray *sites = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i, j;

	for (i = 0; sites != NULL && i < sites->len; i++) {
		const GsurfDarkModeConfigSite *site = g_ptr_array_index(sites, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "match", gsurf_config_json_string(site->match));
		if (site->mode != NULL)
			json_object_set_string_member(object, "mode", site->mode);
		if (site->force_dark_css)
			json_object_set_boolean_member(object, "force_dark_css", TRUE);
		for (j = 0; j < G_N_ELEMENTS(site_adjust); j++) {
			gint value = *SITE_INT(site, j);

			if (value != -1)
				json_object_set_int_member(object, site_adjust[j].key, value);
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
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, STRING, "mode",            mode),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, BOOL,   "force_dark_css",  force_dark_css),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, INT,    "brightness",      brightness),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, INT,    "contrast",        contrast),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, INT,    "sepia",           sepia),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, INT,    "grayscale",       grayscale),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, STRING, "key_toggle",      key_toggle),
	GSURF_CONFIG_FIELD_ROW(GsurfDarkModeConfig, STRING, "key_toggle_site", key_toggle_site),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfDarkModeConfig, "sites", sites,
		sites_load, sites_clear, sites_to_json, sites_copy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used for a missing key (docs/dark-mode.org):
 * legacy auto, neutral adjustments, the Ctrl+Alt toggles, no rules. */
static void
dark_mode_config_init(gpointer data)
{
	GsurfDarkModeConfig *config = data;

	config->enabled = FALSE;
	config->mode = g_strdup("auto");
	config->force_dark_css = FALSE;
	config->brightness = 100;
	config->contrast = 100;
	config->sepia = 0;
	config->grayscale = 0;
	config->key_toggle = g_strdup("Ctrl+Alt+d");
	config->key_toggle_site = g_strdup("Ctrl+Alt+Shift+d");
	config->sites = sites_new();
}

const GsurfModuleConfigClass gsurf_dark_mode_config_class = {
	.name = "dark_mode",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, dark_mode),
	.size = sizeof(GsurfDarkModeConfig),
	.fields = fields,
	.init = dark_mode_config_init,
};
