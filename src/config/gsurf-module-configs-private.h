/*
 * gsurf-module-configs-private.h - The registry of built-in module configs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Internal to libgsurf: GsurfConfig and the control socket use it to
 * set defaults, overlay YAML, free and describe GsurfConfig::modules.
 */

#ifndef GSURF_MODULE_CONFIGS_PRIVATE_H
#define GSURF_MODULE_CONFIGS_PRIVATE_H

#include "config/gsurf-module-configs.h"
#include "config/gsurf-config-field-private.h"

G_BEGIN_DECLS

extern const GsurfModuleConfigClass gsurf_adblock_config_class;
extern const GsurfModuleConfigClass gsurf_bookmarks_config_class;
extern const GsurfModuleConfigClass gsurf_cert_manager_config_class;
extern const GsurfModuleConfigClass gsurf_chromebar_config_class;
extern const GsurfModuleConfigClass gsurf_containers_config_class;
extern const GsurfModuleConfigClass gsurf_cookie_policy_config_class;
extern const GsurfModuleConfigClass gsurf_dark_mode_config_class;
extern const GsurfModuleConfigClass gsurf_downloads_config_class;
extern const GsurfModuleConfigClass gsurf_externalpipe_config_class;
extern const GsurfModuleConfigClass gsurf_find_bar_config_class;
extern const GsurfModuleConfigClass gsurf_form_autofill_config_class;
extern const GsurfModuleConfigClass gsurf_frames_config_class;
extern const GsurfModuleConfigClass gsurf_geolocation_config_class;
extern const GsurfModuleConfigClass gsurf_hardening_config_class;
extern const GsurfModuleConfigClass gsurf_history_config_class;
extern const GsurfModuleConfigClass gsurf_homepage_config_class;
extern const GsurfModuleConfigClass gsurf_inspector_config_class;
extern const GsurfModuleConfigClass gsurf_mcp_config_class;
extern const GsurfModuleConfigClass gsurf_media_config_class;
extern const GsurfModuleConfigClass gsurf_minibuffer_config_class;
extern const GsurfModuleConfigClass gsurf_modal_config_class;
extern const GsurfModuleConfigClass gsurf_mpris_config_class;
extern const GsurfModuleConfigClass gsurf_notifications_config_class;
extern const GsurfModuleConfigClass gsurf_omnibar_config_class;
extern const GsurfModuleConfigClass gsurf_playexternal_config_class;
extern const GsurfModuleConfigClass gsurf_proxy_switch_config_class;
extern const GsurfModuleConfigClass gsurf_reader_config_class;
extern const GsurfModuleConfigClass gsurf_search_engines_config_class;
extern const GsurfModuleConfigClass gsurf_session_config_class;
extern const GsurfModuleConfigClass gsurf_site_styles_config_class;
extern const GsurfModuleConfigClass gsurf_spacesearch_config_class;
extern const GsurfModuleConfigClass gsurf_status_bar_config_class;
extern const GsurfModuleConfigClass gsurf_tab_discard_config_class;
extern const GsurfModuleConfigClass gsurf_tabs_config_class;
extern const GsurfModuleConfigClass gsurf_toggles_config_class;
extern const GsurfModuleConfigClass gsurf_uri_params_config_class;
extern const GsurfModuleConfigClass gsurf_useragent_config_class;
extern const GsurfModuleConfigClass gsurf_userscripts_config_class;
extern const GsurfModuleConfigClass gsurf_view_source_config_class;
extern const GsurfModuleConfigClass gsurf_wmux_config_class;

/* Every module's defaults (@configs is zeroed first). */
G_GNUC_INTERNAL void      gsurf_module_configs_init   (GsurfModuleConfigs *configs);
/* Frees what every struct owns; init() makes it usable again. */
G_GNUC_INTERNAL void      gsurf_module_configs_clear  (GsurfModuleConfigs *configs);
/* Overlays a YAML `modules:` mapping: each known module's section onto
 * its struct. Sections of modules gsurf does not ship are left to
 * gsurf_config_get_module_node(); a section that is not a mapping is
 * reported. */
G_GNUC_INTERNAL void      gsurf_module_configs_load   (GsurfModuleConfigs *configs,
                                                       YamlMapping *modules);
/* Every built-in module's class, NULL-terminated. */
G_GNUC_INTERNAL const GsurfModuleConfigClass *const *
                          gsurf_module_configs_get_classes(void);
/* The class of a built-in module, or NULL. */
G_GNUC_INTERNAL const GsurfModuleConfigClass *
                          gsurf_module_configs_lookup (const gchar *name);
/* The struct of a built-in module inside @configs, or NULL. */
G_GNUC_INTERNAL gpointer  gsurf_module_configs_get    (GsurfModuleConfigs *configs,
                                                       const gchar *name);
/* A built-in module's options as a JSON object, or NULL when unknown. */
G_GNUC_INTERNAL JsonNode *gsurf_module_configs_to_json(GsurfModuleConfigs *configs,
                                                       const gchar *name);

G_END_DECLS

#endif /* GSURF_MODULE_CONFIGS_PRIVATE_H */
