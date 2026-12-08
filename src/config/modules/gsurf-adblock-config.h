/*
 * gsurf-adblock-config.h - Typed options of the adblock module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.adblock:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.adblock.enabled = TRUE;
 *   g_ptr_array_add(config->modules.adblock.filter_lists,
 *       gsurf_adblock_config_filter_list_new("~/.config/gsurf/adblock/easylist.txt", FALSE));
 *   GSURF_CONFIG_SET_STRING(config->modules.adblock.filters, "example.com##.ad\n");
 *   GSURF_CONFIG_SET_STRV(config->modules.adblock.whitelist,
 *       ((const gchar *[]){ "example.org", NULL }));
 *
 * `filter_lists:` entries are a path or a `{ path, trusted }` mapping in
 * YAML; both load as a #GsurfAdblockConfigFilterList, so C builds every
 * entry the same way. See docs/adblock.org, "Configuration".
 */

#ifndef GSURF_ADBLOCK_CONFIG_H
#define GSURF_ADBLOCK_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfAdblockConfigFilterList: (copy-func gsurf_adblock_config_filter_list_copy) (free-func gsurf_adblock_config_filter_list_free)
 * @path: (nullable): the uBO/ABP list file (`path`; `~/` is expanded;
 *   %NULL or "" skips the entry)
 * @trusted: the list may use `trusted-*` scriptlets (`trusted`, default
 *   %FALSE; a bare path is untrusted)
 *
 * One `filter_lists:` entry of the adblock module.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfAdblockConfigFilterList
{
	gchar    *path;
	gboolean  trusted;
} GsurfAdblockConfigFilterList;

/**
 * gsurf_adblock_config_filter_list_new:
 * @path: (nullable): the list file
 * @trusted: whether it may use `trusted-*` scriptlets
 *
 * Makes a `filter_lists:` entry, for
 * config->modules.adblock.filter_lists.
 *
 * Returns: (transfer full): a new entry; free with
 *   gsurf_adblock_config_filter_list_free()
 *
 * Since: 0.8.0
 */
GsurfAdblockConfigFilterList *gsurf_adblock_config_filter_list_new  (const gchar *path,
                                                                     gboolean     trusted);

/**
 * gsurf_adblock_config_filter_list_copy:
 * @entry: an entry
 *
 * Returns: (transfer full): a deep copy of @entry
 *
 * Since: 0.8.0
 */
GsurfAdblockConfigFilterList *gsurf_adblock_config_filter_list_copy (const GsurfAdblockConfigFilterList *entry);

/**
 * gsurf_adblock_config_filter_list_free:
 * @entry: (nullable) (transfer full): an entry
 *
 * Frees @entry.
 *
 * Since: 0.8.0
 */
void                          gsurf_adblock_config_filter_list_free (GsurfAdblockConfigFilterList *entry);

/**
 * GsurfAdblockConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @filter_lists: (element-type GsurfAdblockConfigFilterList): uBO/ABP
 *   filter list files, compiled natively (`filter_lists`, default empty;
 *   never %NULL from YAML; frees its entries)
 * @filters: (nullable): inline filters in the same syntax, always
 *   trusted (`filters`, default %NULL: none)
 * @cosmetic: element hiding and procedural cosmetics (`cosmetic`,
 *   default %TRUE)
 * @scriptlets: `##+js(...)` injections (`scriptlets`, default %TRUE)
 * @redirects: `$redirect` / `$removeparam` (`redirects`, default %TRUE)
 * @host_files: (nullable) (array zero-terminated=1): hosts-format lists
 *   (`host_files`, default empty)
 * @block_lists: (nullable) (array zero-terminated=1): more hosts-format
 *   lists, read like @host_files (`block_lists`, default empty)
 * @content_filters: (nullable) (array zero-terminated=1): pre-built
 *   WebKit content-blocker JSON files (`content_filters`, default empty)
 * @whitelist: (nullable) (array zero-terminated=1): sites (and their
 *   subdomains) where nothing is filtered (`whitelist`, default empty)
 * @web_process_extension: (nullable): path of gsurf-adblock-webext.so
 *   (`web_process_extension`, default %NULL: found in `adblock-webext/`
 *   next to adblock.so; `~/` is expanded)
 *
 * The options of the adblock module (`modules.adblock:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfAdblockConfig
{
	gboolean   enabled;
	GPtrArray *filter_lists;
	gchar     *filters;
	gboolean   cosmetic;
	gboolean   scriptlets;
	gboolean   redirects;
	gchar    **host_files;
	gchar    **block_lists;
	gchar    **content_filters;
	gchar    **whitelist;
	gchar     *web_process_extension;
} GsurfAdblockConfig;

G_END_DECLS

#endif /* GSURF_ADBLOCK_CONFIG_H */
