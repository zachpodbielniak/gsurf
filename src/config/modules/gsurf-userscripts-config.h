/*
 * gsurf-userscripts-config.h - Typed options of the userscripts module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.userscripts:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.userscripts.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.userscripts.global,
 *       "~/.config/gsurf/script.js");
 *   GSURF_CONFIG_SET_STRING(config->modules.userscripts.inject_time, "start");
 *   g_ptr_array_add(config->modules.userscripts.rules,
 *       gsurf_userscripts_config_rule_new("https://www.example.org/" "*",
 *                                         "~/.config/gsurf/example.js"));
 *
 * In YAML `rules` is a mapping of URL pattern to file; in C it is a list
 * of #GsurfUserscriptsConfigRule, which keeps the order scripts are
 * injected in.
 *
 * See docs/modules.org, "Per-site rule modules".
 */

#ifndef GSURF_USERSCRIPTS_CONFIG_H
#define GSURF_USERSCRIPTS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfUserscriptsConfigRule:
 * @match: (nullable): the WebKit URL pattern the script is limited to
 *   (the YAML mapping key: scheme://host/path with `*`
 *   wildcards); %NULL or "" is
 *   reported and the rule skipped
 * @file: (nullable): the script file (the YAML value; `~/` and relative
 *   paths are resolved; %NULL or "": the rule does nothing)
 *
 * One entry of `modules.userscripts.rules`. An unreadable file is
 * skipped.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUserscriptsConfigRule
{
	gchar *match;
	gchar *file;
} GsurfUserscriptsConfigRule;

/**
 * gsurf_userscripts_config_rule_new: (skip)
 * @match: (nullable): the URL pattern
 * @file: (nullable): the script file
 *
 * A rule to add to `config->modules.userscripts.rules`, which takes
 * ownership.
 *
 * Returns: (transfer full): a new rule, to free with
 *   gsurf_userscripts_config_rule_free()
 *
 * Since: 0.8.0
 */
GsurfUserscriptsConfigRule *gsurf_userscripts_config_rule_new(const gchar *match,
                                                              const gchar *file);

/**
 * gsurf_userscripts_config_rule_free: (skip)
 * @rule: (nullable) (transfer full): a rule
 *
 * Frees @rule and its strings.
 *
 * Since: 0.8.0
 */
void gsurf_userscripts_config_rule_free(GsurfUserscriptsConfigRule *rule);

/**
 * GsurfUserscriptsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @global: (nullable): a script injected into every page (`global`,
 *   default "": none; %NULL is none too)
 * @dir: (nullable): a directory whose `*.js` files are injected into
 *   every page (`dir`, default "": none; %NULL is none too)
 * @inject_time: (nullable): when scripts run (`inject_time`, "start" =
 *   document start or "end" = document end, default "end"; %NULL is the
 *   default; anything else is reported and "end" used)
 * @rules: (element-type GsurfUserscriptsConfigRule): per-site scripts
 *   (`rules`, a YAML mapping of URL pattern to file, default empty;
 *   never %NULL from the loader), injected in order; the array frees its
 *   elements
 *
 * The options of the userscripts module (`modules.userscripts:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUserscriptsConfig
{
	gboolean   enabled;
	gchar     *global;
	gchar     *dir;
	gchar     *inject_time;
	GPtrArray *rules;
} GsurfUserscriptsConfig;

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_CONFIG_H */
