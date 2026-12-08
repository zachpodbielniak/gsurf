/*
 * gsurf-site-styles-config.h - Typed options of the site_styles module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.site_styles:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   GsurfSiteStylesConfigRule *rule;
 *
 *   config->modules.site_styles.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.site_styles.default_file,
 *       "~/.config/gsurf/default.css");
 *   rule = gsurf_site_styles_config_rule_new("https://www.example.org/" "*");
 *   GSURF_CONFIG_SET_STRING(rule->css, "body { font-size: 120%; }");
 *   g_ptr_array_add(config->modules.site_styles.rules, rule);
 *
 * The YAML key `default` is a C keyword, so its member is `default_file`.
 *
 * See docs/modules.org, "Per-site rule modules".
 */

#ifndef GSURF_SITE_STYLES_CONFIG_H
#define GSURF_SITE_STYLES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSiteStylesConfigRule:
 * @match: (nullable): the WebKit URL pattern the stylesheet is limited
 *   to (`match`: scheme://host/path with `*` wildcards); %NULL or "" is reported
 *   and the rule skipped
 * @file: (nullable): a CSS file (`file`; `~/` and relative paths are
 *   resolved); wins over @css when both are set
 * @css: (nullable): the stylesheet itself (`css`)
 *
 * One element of `modules.site_styles.rules`. A rule with neither a
 * file nor CSS is reported and skipped; an unreadable file is skipped.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSiteStylesConfigRule
{
	gchar *match;
	gchar *file;
	gchar *css;
} GsurfSiteStylesConfigRule;

/**
 * gsurf_site_styles_config_rule_new: (skip)
 * @match: (nullable): the URL pattern
 *
 * A rule for @match with neither file nor CSS yet; set one, then add it
 * to `config->modules.site_styles.rules`, which takes ownership.
 *
 * Returns: (transfer full): a new rule, to free with
 *   gsurf_site_styles_config_rule_free()
 *
 * Since: 0.8.0
 */
GsurfSiteStylesConfigRule *gsurf_site_styles_config_rule_new(const gchar *match);

/**
 * gsurf_site_styles_config_rule_free: (skip)
 * @rule: (nullable) (transfer full): a rule
 *
 * Frees @rule and its strings.
 *
 * Since: 0.8.0
 */
void gsurf_site_styles_config_rule_free(GsurfSiteStylesConfigRule *rule);

/**
 * GsurfSiteStylesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @default_file: (nullable): a CSS file applied to every page (YAML key
 *   `default`, default ""; %NULL or "": none)
 * @rules: (element-type GsurfSiteStylesConfigRule): per-site stylesheets
 *   (`rules`, default empty; never %NULL from the loader); the array
 *   frees its elements
 *
 * The options of the site_styles module (`modules.site_styles:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSiteStylesConfig
{
	gboolean   enabled;
	gchar     *default_file;
	GPtrArray *rules;
} GsurfSiteStylesConfig;

G_END_DECLS

#endif /* GSURF_SITE_STYLES_CONFIG_H */
