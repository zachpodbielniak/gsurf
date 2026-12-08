/*
 * gsurf-uri-params-config.h - Typed options of the uri_params module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.uri_params:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   GsurfUriParamsConfigRule *rule;
 *
 *   config->modules.uri_params.enabled = TRUE;
 *   rule = gsurf_uri_params_config_rule_new("^https://([^/]*\\.)?example\\.org/");
 *   gsurf_uri_params_config_rule_set(rule, "javascript", FALSE);
 *   gsurf_uri_params_config_rule_set(rule, "images", FALSE);
 *   g_ptr_array_add(config->modules.uri_params.rules, rule);
 *
 * See docs/modules.org, "Per-site rule modules".
 */

#ifndef GSURF_URI_PARAMS_CONFIG_H
#define GSURF_URI_PARAMS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfUriParamsConfigRule:
 * @regex: (nullable): a regular expression matched against the whole
 *   URI (`regex`); %NULL, "" or an invalid expression is reported and
 *   the rule skipped
 * @settings: (element-type utf8 gboolean): setting name ->
 *   GINT_TO_POINTER(%TRUE or %FALSE) (`settings`; never %NULL). The
 *   names: javascript, images, webgl, webaudio, media_stream, webrtc,
 *   plugins, smooth_scrolling, caret_browsing, site_quirks,
 *   developer_extras; another name is reported and ignored
 *
 * One element of `modules.uri_params.rules`. Every matching rule
 * applies, in order (a later one wins for the same setting).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUriParamsConfigRule
{
	gchar      *regex;
	GHashTable *settings;
} GsurfUriParamsConfigRule;

/**
 * gsurf_uri_params_config_rule_new: (skip)
 * @regex: (nullable): the URI regular expression
 *
 * A rule for @regex that changes nothing yet: add settings with
 * gsurf_uri_params_config_rule_set(), then add it to
 * `config->modules.uri_params.rules`, which takes ownership.
 *
 * Returns: (transfer full): a new rule, to free with
 *   gsurf_uri_params_config_rule_free()
 *
 * Since: 0.8.0
 */
GsurfUriParamsConfigRule *gsurf_uri_params_config_rule_new(const gchar *regex);

/**
 * gsurf_uri_params_config_rule_set:
 * @rule: a rule
 * @name: a setting name (javascript, images, ...)
 * @value: what the setting becomes on matching pages
 *
 * Sets one entry of @rule's settings.
 *
 * Since: 0.8.0
 */
void gsurf_uri_params_config_rule_set(GsurfUriParamsConfigRule *rule, const gchar *name,
                                      gboolean value);

/**
 * gsurf_uri_params_config_rule_free: (skip)
 * @rule: (nullable) (transfer full): a rule
 *
 * Frees @rule, its regex and its settings.
 *
 * Since: 0.8.0
 */
void gsurf_uri_params_config_rule_free(GsurfUriParamsConfigRule *rule);

/**
 * GsurfUriParamsConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @rules: (element-type GsurfUriParamsConfigRule): per-URI setting
 *   overrides (`rules`, default empty; never %NULL from the loader); the
 *   array frees its elements
 *
 * The options of the uri_params module (`modules.uri_params:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfUriParamsConfig
{
	gboolean   enabled;
	GPtrArray *rules;
} GsurfUriParamsConfig;

G_END_DECLS

#endif /* GSURF_URI_PARAMS_CONFIG_H */
