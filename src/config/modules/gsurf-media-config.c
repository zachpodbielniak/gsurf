/*
 * gsurf-media-config.c - The media module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * `autoplay` is a generic string checked by the validate hook; `sites` (a
 * list of { match, autoplay, muted } mappings) is a CUSTOM field of
 * #GsurfMediaConfigSite. The loader checks shapes and the policy names;
 * the module's configure() compiles the expressions and checks what a C
 * config can get wrong too.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * Policies
 * =================================================================== */

gboolean
gsurf_media_config_autoplay_is_valid(const gchar *policy)
{
	return g_strcmp0(policy, GSURF_MEDIA_AUTOPLAY_ALLOW) == 0 ||
	       g_strcmp0(policy, GSURF_MEDIA_AUTOPLAY_NO_SOUND) == 0 ||
	       g_strcmp0(policy, GSURF_MEDIA_AUTOPLAY_DENY) == 0;
}

/* ===================================================================
 * GsurfMediaConfigSite
 * =================================================================== */

GsurfMediaConfigSite *
gsurf_media_config_site_new(const gchar *match, const gchar *autoplay, gboolean muted)
{
	GsurfMediaConfigSite *site = g_new0(GsurfMediaConfigSite, 1);

	site->match = g_strdup(match);
	site->autoplay = g_strdup(autoplay);
	site->muted = muted != FALSE;
	return site;
}

void
gsurf_media_config_site_free(GsurfMediaConfigSite *site)
{
	if (site == NULL)
		return;
	g_free(site->match);
	g_free(site->autoplay);
	g_free(site);
}

static GPtrArray *
sites_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_media_config_site_free);
}

/* ===================================================================
 * The `sites` field
 * =================================================================== */

/*
 * site_load:
 * @m: one element of `sites`
 * @where: "modules.media.sites[N]"
 *
 * Returns: (transfer full) (nullable): the site, or %NULL (reported) when
 *   it has no `match`
 */
static GsurfMediaConfigSite *
site_load(YamlMapping *m, const gchar *where)
{
	GsurfMediaConfigSite *site = gsurf_media_config_site_new(NULL, NULL, FALSE);
	guint i, n = yaml_mapping_get_size(m);

	/* 1. Two strings and a boolean; anything else is a typo. */
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(m, i);
		YamlNode *value = yaml_mapping_get_value(m, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
		gchar **member = NULL;
		gboolean is_null = FALSE;
		const gchar *text;

		if (g_strcmp0(key, "muted") == 0) {
			gboolean muted = FALSE;

			if (gsurf_config_node_bool(value, key_where, &muted))
				site->muted = muted;
			continue;
		}
		if (g_strcmp0(key, "match") == 0)
			member = &site->match;
		else if (g_strcmp0(key, "autoplay") == 0)
			member = &site->autoplay;
		if (member == NULL) {
			g_warning("gsurf: config: %s: unknown option; ignored", key_where);
			continue;
		}
		text = gsurf_config_node_scalar(value, key_where, &is_null);
		g_free(*member);
		*member = text != NULL && *text != '\0' ? g_strdup(text) : NULL;
	}

	/* 2. A site needs its pattern. */
	if (site->match == NULL) {
		g_warning("gsurf: config: %s: expected a mapping with \"match\"; skipped", where);
		gsurf_media_config_site_free(site);
		return NULL;
	}
	return site;
}

/* A list replaces the whole list; null empties it; anything else is
 * reported and the old list kept. */
static void
sites_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **sites = field;
	g_autoptr(GPtrArray) loaded = sites_new();
	YamlSequence *seq;
	guint i, n;

	if (!yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: expected a list of sites; ignored", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			YamlNode *element = yaml_sequence_get_element(seq, i);
			g_autofree gchar *element_where = g_strdup_printf("%s[%u]", where, i);
			GsurfMediaConfigSite *site;

			if (element == NULL || yaml_node_get_node_type(element) != YAML_NODE_MAPPING) {
				g_warning("gsurf: config: %s: expected a mapping with \"match\"; skipped",
					element_where);
				continue;
			}
			site = site_load(yaml_node_get_mapping(element), element_where);
			if (site != NULL)
				g_ptr_array_add(loaded, site);
		}
	}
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

	for (i = 0; from != NULL && i < from->len; i++) {
		GsurfMediaConfigSite *site = g_ptr_array_index(from, i);

		g_ptr_array_add(to, gsurf_media_config_site_new(site->match, site->autoplay,
			site->muted));
	}
	*(GPtrArray **)dest = to;
}

/* As YAML writes it: [{ match, autoplay, muted }, ...]; a site without a
 * policy of its own has autoplay null. */
static JsonNode *
sites_to_json(gconstpointer field)
{
	GPtrArray *sites = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	for (i = 0; sites != NULL && i < sites->len; i++) {
		GsurfMediaConfigSite *site = g_ptr_array_index(sites, i);
		JsonObject *object = json_object_new();

		json_object_set_member(object, "match", gsurf_config_json_string(site->match));
		json_object_set_member(object, "autoplay", gsurf_config_json_string(site->autoplay));
		json_object_set_boolean_member(object, "muted", site->muted);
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
	GSURF_CONFIG_FIELD_ROW(GsurfMediaConfig, STRING, "autoplay", autoplay),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfMediaConfig, "sites", sites,
		sites_load, sites_clear, sites_to_json, sites_copy),
	GSURF_CONFIG_FIELD_END
};

/* Today's behaviour for a missing key: off, autoplay allowed, no sites. */
static void
media_config_init(gpointer data)
{
	GsurfMediaConfig *config = data;

	config->enabled = FALSE;
	config->autoplay = g_strdup(GSURF_MEDIA_AUTOPLAY_ALLOW);
	config->sites = sites_new();
}

/*
 * media_config_validate:
 * @data: the #GsurfMediaConfig a YAML overlay just changed
 *
 * Policy names the types allow but the module never will: an unknown
 * default becomes "allow" (an empty one quietly), an unknown site policy
 * becomes the default (%NULL). Each is reported with the value.
 */
static void
media_config_validate(gpointer data)
{
	GsurfMediaConfig *config = data;
	guint i;

	/* 1. The default policy. */
	if (config->autoplay == NULL || *config->autoplay == '\0') {
		GSURF_CONFIG_SET_STRING(config->autoplay, GSURF_MEDIA_AUTOPLAY_ALLOW);
	} else if (!gsurf_media_config_autoplay_is_valid(config->autoplay)) {
		g_warning("gsurf: config: modules.media.autoplay: \"%s\" is not allow, no-sound "
			"or deny; using allow", config->autoplay);
		GSURF_CONFIG_SET_STRING(config->autoplay, GSURF_MEDIA_AUTOPLAY_ALLOW);
	}

	/* 2. Each site's policy. */
	for (i = 0; config->sites != NULL && i < config->sites->len; i++) {
		GsurfMediaConfigSite *site = g_ptr_array_index(config->sites, i);

		if (site->autoplay != NULL && !gsurf_media_config_autoplay_is_valid(site->autoplay)) {
			g_warning("gsurf: config: modules.media.sites[%u].autoplay: \"%s\" is not allow, "
				"no-sound or deny; using the default", i, site->autoplay);
			g_clear_pointer(&site->autoplay, g_free);
		}
	}
}

const GsurfModuleConfigClass gsurf_media_config_class = {
	.name = "media",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, media),
	.size = sizeof(GsurfMediaConfig),
	.fields = fields,
	.init = media_config_init,
	.validate = media_config_validate,
};
