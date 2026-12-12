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
 *   config->modules.userscripts.xhr_timeout = 20;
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
 * @gm_api: give scripts that ask for it (`@grant`) the GM API in their own
 *   isolated world (`gm_api`, default %TRUE; %FALSE: every script with a
 *   metadata block runs without GM functions, GM_info only). Since 0.11.0
 * @install_from_links: following a link to a `*.user.js` URL (a top-level
 *   navigation) offers to install the script instead of showing its
 *   text (`install_from_links`, default %TRUE). Since 0.11.0
 * @xhr_max_bytes: the largest GM_xmlhttpRequest request or response body,
 *   in bytes (`xhr_max_bytes`, default 10485760 = 10 MiB; at least 1024).
 *   Since 0.11.0
 * @xhr_timeout: the longest a GM_xmlhttpRequest may take, in seconds
 *   (`xhr_timeout`, default 30; a script's own `timeout` may only be
 *   shorter; at least 1). Since 0.11.0
 * @values_max_bytes: the size cap of one script's GM_setValue() store
 *   (`values_max_bytes`, default 1048576 = 1 MiB; at least 1024).
 *   Since 0.11.0
 *
 * The options of the userscripts module (`modules.userscripts:`). With
 * `dir` empty the scripts directory is $XDG_CONFIG_HOME/gsurf/scripts
 * (installs go there too), and only scripts with a metadata block run
 * from it; a configured `dir` runs every `*.js` in it, as before 0.11.0.
 * See docs/userscripts.org.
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
	gboolean   gm_api;
	gboolean   install_from_links;
	gint       xhr_max_bytes;
	gint       xhr_timeout;
	gint       values_max_bytes;
} GsurfUserscriptsConfig;

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_CONFIG_H */
