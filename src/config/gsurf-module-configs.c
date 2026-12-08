/*
 * gsurf-module-configs.c - The registry of built-in module configs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every built-in module's #GsurfModuleConfigClass, and the loops over
 * them: defaults, YAML overlay, freeing, JSON. See
 * gsurf-module-configs.h.
 */

#include "config/gsurf-module-configs-private.h"

#include <string.h>

static const GsurfModuleConfigClass *const classes[] = {
	&gsurf_adblock_config_class,
	&gsurf_bookmarks_config_class,
	&gsurf_cert_manager_config_class,
	&gsurf_chromebar_config_class,
	&gsurf_containers_config_class,
	&gsurf_cookie_policy_config_class,
	&gsurf_dark_mode_config_class,
	&gsurf_downloads_config_class,
	&gsurf_externalpipe_config_class,
	&gsurf_find_bar_config_class,
	&gsurf_form_autofill_config_class,
	&gsurf_frames_config_class,
	&gsurf_geolocation_config_class,
	&gsurf_hardening_config_class,
	&gsurf_history_config_class,
	&gsurf_homepage_config_class,
	&gsurf_inspector_config_class,
	&gsurf_mcp_config_class,
	&gsurf_minibuffer_config_class,
	&gsurf_modal_config_class,
	&gsurf_notifications_config_class,
	&gsurf_omnibar_config_class,
	&gsurf_playexternal_config_class,
	&gsurf_proxy_switch_config_class,
	&gsurf_search_engines_config_class,
	&gsurf_session_config_class,
	&gsurf_site_styles_config_class,
	&gsurf_spacesearch_config_class,
	&gsurf_status_bar_config_class,
	&gsurf_tabs_config_class,
	&gsurf_toggles_config_class,
	&gsurf_uri_params_config_class,
	&gsurf_useragent_config_class,
	&gsurf_userscripts_config_class,
	&gsurf_wmux_config_class,
	NULL
};

#define MODULE_PTR(configs, klass) ((gpointer)((guint8 *)(configs) + (klass)->offset))

void
gsurf_module_configs_init(GsurfModuleConfigs *configs)
{
	guint i;

	memset(configs, 0, sizeof(*configs));
	for (i = 0; classes[i] != NULL; i++)
		gsurf_config_fields_init(classes[i], MODULE_PTR(configs, classes[i]));
}

void
gsurf_module_configs_clear(GsurfModuleConfigs *configs)
{
	guint i;

	for (i = 0; classes[i] != NULL; i++)
		gsurf_config_fields_clear(classes[i], MODULE_PTR(configs, classes[i]));
	memset(configs, 0, sizeof(*configs));
}

const GsurfModuleConfigClass *const *
gsurf_module_configs_get_classes(void)
{
	return classes;
}

const GsurfModuleConfigClass *
gsurf_module_configs_lookup(const gchar *name)
{
	guint i;

	for (i = 0; name != NULL && classes[i] != NULL; i++) {
		if (strcmp(classes[i]->name, name) == 0)
			return classes[i];
	}
	return NULL;
}

gpointer
gsurf_module_configs_get(GsurfModuleConfigs *configs, const gchar *name)
{
	const GsurfModuleConfigClass *klass = gsurf_module_configs_lookup(name);

	return klass != NULL ? MODULE_PTR(configs, klass) : NULL;
}

void
gsurf_module_configs_load(GsurfModuleConfigs *configs, YamlMapping *modules)
{
	guint i, n = yaml_mapping_get_size(modules);

	for (i = 0; i < n; i++) {
		const gchar *name = yaml_mapping_get_key(modules, i);
		YamlNode *section = yaml_mapping_get_value(modules, i);
		const GsurfModuleConfigClass *klass = gsurf_module_configs_lookup(name);
		YamlMapping *mapping;

		if (klass == NULL)
			continue;          /* not a built-in module: its own business */
		if (section == NULL || yaml_node_is_null(section))
			continue;          /* `name:` with nothing under it */
		if (yaml_node_get_node_type(section) != YAML_NODE_MAPPING) {
			if (klass->legacy)
				continue;  /* the module reports its own section */
			g_warning("gsurf: config: modules.%s: expected a mapping; ignored", name);
			continue;
		}
		mapping = yaml_node_get_mapping(section);

		/* A module still reading its own node: only `enabled` here. */
		if (klass->legacy) {
			gboolean enabled;
			g_autofree gchar *where = g_strdup_printf("modules.%s.enabled", name);

			if (yaml_mapping_has_member(mapping, "enabled") &&
			    gsurf_config_node_bool(yaml_mapping_get_member(mapping, "enabled"),
			                           where, &enabled))
				*(gboolean *)MODULE_PTR(configs, klass) = enabled;
			continue;
		}
		gsurf_config_fields_load(klass, MODULE_PTR(configs, klass), mapping);
	}
}

JsonNode *
gsurf_module_configs_to_json(GsurfModuleConfigs *configs, const gchar *name)
{
	const GsurfModuleConfigClass *klass = gsurf_module_configs_lookup(name);

	if (klass == NULL || klass->legacy)
		return NULL;   /* a legacy module: its raw YAML is what it has */
	return gsurf_config_fields_to_json(klass, MODULE_PTR(configs, klass));
}
