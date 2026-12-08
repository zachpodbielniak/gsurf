/*
 * gsurf-dark-mode-config.h - Typed options of the dark_mode module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.dark_mode:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   GsurfDarkModeConfigSite *site;
 *
 *   config->modules.dark_mode.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.dark_mode.mode, "filter");
 *   config->modules.dark_mode.sepia = 10;
 *   site = gsurf_dark_mode_config_site_new("(^|\\.)github\\.com$");
 *   GSURF_CONFIG_SET_STRING(site->mode, "native");
 *   g_ptr_array_add(config->modules.dark_mode.sites, site);
 *
 * The mode stays a string (as in YAML, legacy names included) and is
 * checked by the module's configure(), like the ranges of the four
 * adjustments, so a value set from C is reported like one from YAML.
 * Each element of `sites` is a #GsurfDarkModeConfigSite: a rule only
 * carries the keys it sets, the rest inherit the global value (%NULL
 * mode, -1 adjustments).
 *
 * See docs/dark-mode.org.
 */

#ifndef GSURF_DARK_MODE_CONFIG_H
#define GSURF_DARK_MODE_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfDarkModeConfigSite:
 * @match: (nullable): the host regex (`match`; a bare string in YAML is
 *   a rule with only this); %NULL or "" is reported and the rule skipped
 * @mode: (nullable): `mode` (off | native | filter | dynamic, or the
 *   legacy auto | light | dark); %NULL inherits the global mode
 * @force_dark_css: legacy `force_dark_css`: turns this rule's `mode:
 *   dark` into filter (default %FALSE)
 * @brightness: `brightness`, 0-200 (%); -1 inherits (the default)
 * @contrast: `contrast`, 0-200 (%); -1 inherits (the default)
 * @sepia: `sepia`, 0-100 (%); -1 inherits (the default)
 * @grayscale: `grayscale`, 0-100 (%); -1 inherits (the default)
 *
 * One per-site rule of `modules.dark_mode.sites`. Rules are tried in
 * order; the first whose @match finds the page's host is used.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfDarkModeConfigSite
{
	gchar    *match;
	gchar    *mode;
	gboolean  force_dark_css;
	gint      brightness;
	gint      contrast;
	gint      sepia;
	gint      grayscale;
} GsurfDarkModeConfigSite;

/**
 * gsurf_dark_mode_config_site_new: (skip)
 * @match: (nullable): the host regex
 *
 * A rule for @match that inherits everything (%NULL mode, -1
 * adjustments); set the members it should change, then add it to
 * `config->modules.dark_mode.sites`, which takes ownership.
 *
 * Returns: (transfer full): a new rule, to free with
 *   gsurf_dark_mode_config_site_free()
 *
 * Since: 0.8.0
 */
GsurfDarkModeConfigSite *gsurf_dark_mode_config_site_new(const gchar *match);

/**
 * gsurf_dark_mode_config_site_free: (skip)
 * @site: (nullable) (transfer full): a rule
 *
 * Frees @site and the strings it owns.
 *
 * Since: 0.8.0
 */
void gsurf_dark_mode_config_site_free(GsurfDarkModeConfigSite *site);

/**
 * GsurfDarkModeConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @mode: (nullable): the global mode (`mode`, default "auto", the legacy
 *   mode: native following the system scheme; %NULL is the default too).
 *   off | native | filter | dynamic, case-insensitive, or the legacy
 *   auto | light | dark; anything else is reported and the default used
 * @force_dark_css: legacy: turns `mode: dark` into filter
 *   (`force_dark_css`, default %FALSE)
 * @brightness: `brightness`, 0-200 (%), default 100
 * @contrast: `contrast`, 0-200 (%), default 100
 * @sepia: `sepia`, 0-100 (%), default 0
 * @grayscale: `grayscale`, 0-100 (%), default 0
 * @key_toggle: (nullable): the global on/off key (`key_toggle`, default
 *   "Ctrl+Alt+d"; %NULL or "" unbinds it)
 * @key_toggle_site: (nullable): the per-site toggle key
 *   (`key_toggle_site`, default "Ctrl+Alt+Shift+d"; %NULL or "" unbinds it)
 * @sites: (element-type GsurfDarkModeConfigSite): the per-site rules
 *   (`sites`, default empty; never %NULL from the loader), first match
 *   wins; the array frees its elements
 *
 * The options of the dark_mode module (`modules.dark_mode:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfDarkModeConfig
{
	gboolean   enabled;
	gchar     *mode;
	gboolean   force_dark_css;
	gint       brightness;
	gint       contrast;
	gint       sepia;
	gint       grayscale;
	gchar     *key_toggle;
	gchar     *key_toggle_site;
	GPtrArray *sites;
} GsurfDarkModeConfig;

G_END_DECLS

#endif /* GSURF_DARK_MODE_CONFIG_H */
