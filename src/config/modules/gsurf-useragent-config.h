/*
 * gsurf-useragent-config.h - Typed options of the useragent module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.useragent:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.useragent.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.useragent.default_ua, "Mozilla/5.0 ...");
 *   g_hash_table_replace(config->modules.useragent.presets,
 *       g_strdup("firefox"), g_strdup("Mozilla/5.0 ... Firefox/128.0"));
 *   g_ptr_array_add(config->modules.useragent.rules,
 *       gsurf_useragent_config_rule_new("google\\.", "firefox"));
 *
 * The YAML key `default` is a C keyword, so its member is `default_ua`.
 *
 * See docs/modules.org, "Per-site rule modules".
 */

#ifndef GSURF_USERAGENT_CONFIG_H
#define GSURF_USERAGENT_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfUseragentConfigRule:
 * @regex: (nullable): a regular expression matched against the whole
 *   URI (`regex`); %NULL, "" or an invalid expression is reported and
 *   the rule skipped
 * @ua: (nullable): a preset name, else the literal user agent (`ua`);
 *   %NULL is reported and the rule skipped
 *
 * One element of `modules.useragent.rules`; the first rule that
 * matches decides.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUseragentConfigRule
{
	gchar *regex;
	gchar *ua;
} GsurfUseragentConfigRule;

/**
 * gsurf_useragent_config_rule_new: (skip)
 * @regex: (nullable): the URI regular expression
 * @ua: (nullable): a preset name or a user agent
 *
 * A rule to add to `config->modules.useragent.rules`, which takes
 * ownership.
 *
 * Returns: (transfer full): a new rule, to free with
 *   gsurf_useragent_config_rule_free()
 *
 * Since: 0.8.0
 */
GsurfUseragentConfigRule *gsurf_useragent_config_rule_new(const gchar *regex,
                                                          const gchar *ua);

/**
 * gsurf_useragent_config_rule_free: (skip)
 * @rule: (nullable) (transfer full): a rule
 *
 * Frees @rule and its strings.
 *
 * Since: 0.8.0
 */
void gsurf_useragent_config_rule_free(GsurfUseragentConfigRule *rule);

/**
 * GsurfUseragentConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @default_ua: (nullable): the user agent of pages no rule matches (YAML
 *   key `default`, default ""; %NULL or "": the global or container one)
 * @presets: (element-type utf8 utf8): named user agents a rule's `ua`
 *   can refer to (`presets`, default empty; never %NULL)
 * @rules: (element-type GsurfUseragentConfigRule): per-site user agents
 *   (`rules`, default empty; never %NULL from the loader), first match
 *   wins; the array frees its elements
 *
 * The options of the useragent module (`modules.useragent:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUseragentConfig
{
	gboolean    enabled;
	gchar      *default_ua;
	GHashTable *presets;
	GPtrArray  *rules;
} GsurfUseragentConfig;

G_END_DECLS

#endif /* GSURF_USERAGENT_CONFIG_H */
