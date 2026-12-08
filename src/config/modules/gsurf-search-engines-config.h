/*
 * gsurf-search-engines-config.h - Typed options of the search_engines module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.search_engines:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.search_engines.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.search_engines.default_engine, "ddg");
 *   g_ptr_array_add(config->modules.search_engines.engines,
 *       gsurf_search_engines_config_engine_new("ddg", "d ",
 *           "https://duckduckgo.com/?q=%s"));
 *
 * `engines` is a YAML mapping of names to { prefix, url }; from C it is a
 * list of #GsurfSearchEnginesConfigEngine that carry their name, in the
 * mapping's order (a later engine with the same prefix wins).
 */

#ifndef GSURF_SEARCH_ENGINES_CONFIG_H
#define GSURF_SEARCH_ENGINES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSearchEnginesConfigEngine: (copy-func gsurf_search_engines_config_engine_copy) (free-func gsurf_search_engines_config_engine_free)
 * @name: (nullable): the engine's name, the key under `engines:` (what
 *   `default` names)
 * @prefix: (nullable): what input starts with to search this engine
 *   (`prefix`, such as "g "; %NULL or "": the engine is only usable as
 *   the default)
 * @url: (nullable): the search URL (`url`): the escaped query replaces
 *   the first `%s`, or is appended when there is none; %NULL or "" drops
 *   the engine
 *
 * One search engine (`modules.search_engines.engines.<name>:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSearchEnginesConfigEngine
{
	gchar *name;
	gchar *prefix;
	gchar *url;
} GsurfSearchEnginesConfigEngine;

/**
 * GsurfSearchEnginesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @default_engine: (nullable): the name of the engine bare words search
 *   (YAML key `default`, a C keyword; default %NULL: none)
 * @default_is_search: send input that is not an address to the default
 *   engine (`default_is_search`, default %TRUE)
 * @engines: (element-type GsurfSearchEnginesConfigEngine): the engines
 *   (`engines`; never %NULL, default empty: the shipped config adds ddg
 *   and google). A YAML `engines:` replaces the whole list.
 *
 * The options of the search_engines module (`modules.search_engines:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfSearchEnginesConfig
{
	gboolean   enabled;
	gchar     *default_engine;
	gboolean   default_is_search;
	GPtrArray *engines;
} GsurfSearchEnginesConfig;

/**
 * gsurf_search_engines_config_engine_new:
 * @name: (nullable): the engine's name
 * @prefix: (nullable): its prefix, such as "g "
 * @url: (nullable): its search URL, with `%s` for the query
 *
 * A search engine for #GsurfSearchEnginesConfig's @engines (which frees
 * it).
 *
 * Returns: (transfer full): a new #GsurfSearchEnginesConfigEngine
 *
 * Since: 0.8.0
 */
GsurfSearchEnginesConfigEngine *gsurf_search_engines_config_engine_new(const gchar *name,
                                                                       const gchar *prefix,
                                                                       const gchar *url);

/**
 * gsurf_search_engines_config_engine_copy:
 * @engine: (nullable): a #GsurfSearchEnginesConfigEngine
 *
 * A deep copy.
 *
 * Returns: (transfer full) (nullable): a new #GsurfSearchEnginesConfigEngine, or %NULL
 *
 * Since: 0.8.0
 */
GsurfSearchEnginesConfigEngine *gsurf_search_engines_config_engine_copy(const GsurfSearchEnginesConfigEngine *engine);

/**
 * gsurf_search_engines_config_engine_free:
 * @engine: (nullable) (transfer full): a #GsurfSearchEnginesConfigEngine
 *
 * Frees @engine and its strings.
 *
 * Since: 0.8.0
 */
void gsurf_search_engines_config_engine_free(GsurfSearchEnginesConfigEngine *engine);

G_END_DECLS

#endif /* GSURF_SEARCH_ENGINES_CONFIG_H */
