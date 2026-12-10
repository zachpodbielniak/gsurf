/*
 * gsurf-containers-config.h - Typed options of the containers module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.containers:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   GsurfContainersConfigEntry *media;
 *
 *   config->modules.containers.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.containers.new_tab, "default");
 *   media = gsurf_containers_config_entry_new("Media");
 *   media->color = g_strdup("#f9e2af");
 *   media->hosts = g_strsplit("(^|\\.)youtube\\.com$,(^|\\.)twitch\\.tv$", ",", -1);
 *   media->proxy = g_strdup("socks5://127.0.0.1:1080");
 *   g_ptr_array_add(config->modules.containers.containers, media);
 *
 * Each persistent container is a #GsurfContainersConfigEntry (its YAML
 * members as struct members) in the `containers` list, which frees them.
 * The module checks ids, host patterns and proxies in configure(), so an
 * entry made in C is checked like one from YAML.
 *
 * See docs/containers.org, "Configuration".
 */

#ifndef GSURF_CONTAINERS_CONFIG_H
#define GSURF_CONTAINERS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfContainersConfigEntry: (copy-func gsurf_containers_config_entry_copy) (free-func gsurf_containers_config_entry_free)
 * @name: (nullable): display name (`name`; required unless @id is set)
 * @id: (nullable): stable id, naming the data directory (`id`; %NULL or
 *   "": derived from @name)
 * @color: (nullable): CSS colour (`color`; %NULL or "": none)
 * @hosts: (nullable) (array zero-terminated=1): regular expressions
 *   matched against a URL's host (`hosts`; %NULL: none)
 * @proxy: (nullable): this container's proxy, e.g.
 *   "socks5://127.0.0.1:1080" or "none" (`proxy`; %NULL or "": the
 *   global `network.proxy`)
 * @proxy_ignore: (nullable) (array zero-terminated=1): hosts that bypass
 *   @proxy (`proxy_ignore`)
 * @user_agent: (nullable): user agent in place of the global one
 *   (`user_agent`; %NULL or "": the global one)
 *
 * One persistent container (an element of `modules.containers.containers`).
 * From YAML, a null member loads as %NULL.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfContainersConfigEntry
{
	gchar  *name;
	gchar  *id;
	gchar  *color;
	gchar **hosts;
	gchar  *proxy;
	gchar **proxy_ignore;
	gchar  *user_agent;
} GsurfContainersConfigEntry;

/**
 * GsurfContainersConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @new_tab: (nullable): container of a new tab no other rule places
 *   (`new_tab`: "temporary", "default" or a container id; default
 *   "temporary"; "" or an unknown id is reported and "temporary" used)
 * @inherit_opener: tabs opened from a tab stay in its container
 *   (`inherit_opener`, default %TRUE)
 * @temp_cleanup_delay: seconds a temporary container survives its last
 *   tab (`temp_cleanup_delay`, default 30; negative is reported and the
 *   default used)
 * @temp_color: (nullable): colour of temporary containers (`temp_color`,
 *   default "#89b4fa"; %NULL or "": none)
 * @temp_proxy: (nullable): proxy of every temporary container
 *   (`temp_proxy`, default %NULL: the global one)
 * @temp_proxy_ignore: (nullable) (array zero-terminated=1): hosts that
 *   bypass @temp_proxy (`temp_proxy_ignore`, default %NULL)
 * @temp_user_agent: (nullable): user agent of every temporary container
 *   (`temp_user_agent`, default %NULL: the global one)
 * @containers: (element-type GsurfContainersConfigEntry): the persistent
 *   containers in order (`containers`, default empty). Never %NULL; frees
 *   its elements; a YAML `containers:` replaces the whole list
 * @key_new_temp: (nullable): key of `container-new-temp`
 *   (`key_new_temp`, default "Ctrl+Alt+t"; %NULL or "" unbinds it)
 * @key_reopen_next: (nullable): key of `container-reopen-next`
 *   (`key_reopen_next`, default "Ctrl+Alt+c"; %NULL or "" unbinds it)
 * @bindings: (element-type utf8 utf8): keymap sequences bound while the
 *   module runs, sequence -> command ("C-x C-w" -> "container-reopen-next";
 *   `bindings`, default empty; never %NULL).  Bound in the keymap's module
 *   layer in the global state, so a profile's own binding of the same
 *   sequence wins.  A keymap profile's `modules.containers.bindings` adds
 *   to them (the doom and emacs profiles bind C-x C-w); "" unbinds one.
 *   Since 0.8.4
 *
 * The options of the containers module (`modules.containers:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfContainersConfig
{
	gboolean   enabled;
	gchar     *new_tab;
	gboolean   inherit_opener;
	gint       temp_cleanup_delay;
	gchar     *temp_color;
	gchar     *temp_proxy;
	gchar    **temp_proxy_ignore;
	gchar     *temp_user_agent;
	GPtrArray *containers;
	gchar     *key_new_temp;
	gchar     *key_reopen_next;
	GHashTable *bindings;
} GsurfContainersConfig;

/**
 * gsurf_containers_config_entry_new:
 * @name: (nullable): the container's display name
 *
 * Makes an entry for GsurfContainersConfig::containers; set its other
 * members (owned strings and string lists) directly.
 *
 * Returns: (transfer full): a new entry; free with
 *   gsurf_containers_config_entry_free()
 *
 * Since: 0.8.0
 */
GsurfContainersConfigEntry *gsurf_containers_config_entry_new  (const gchar *name);

/**
 * gsurf_containers_config_entry_copy:
 * @entry: an entry
 *
 * Returns: (transfer full): a deep copy of @entry
 *
 * Since: 0.8.0
 */
GsurfContainersConfigEntry *gsurf_containers_config_entry_copy (const GsurfContainersConfigEntry *entry);

/**
 * gsurf_containers_config_entry_free:
 * @entry: (nullable) (transfer full): an entry
 *
 * Frees an entry and every member.
 *
 * Since: 0.8.0
 */
void                        gsurf_containers_config_entry_free (GsurfContainersConfigEntry *entry);

G_END_DECLS

#endif /* GSURF_CONTAINERS_CONFIG_H */
