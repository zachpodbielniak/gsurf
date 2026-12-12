/*
 * gsurf-site-settings.h - Per-site settings: one store, three layers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A #GsurfSiteSettings holds what the user chose for a site ("JavaScript
 * off on example.com", "always dark on news.example.org"), Firefox and
 * Chromium "site settings" style, and answers "what does this site get?"
 * for the engine, the modules and the minibuffer.
 *
 * A site is the URI's host, lowercased and without the port (the rule of
 * #GsurfSiteZoom: "www.example.com" and "example.com" are two sites). A
 * page without a host (about:blank, file://, data:) is never stored.
 *
 * Every setting is looked up in three layers, the first that sets it
 * wins:
 *
 *   1. session: choices kept in memory only (a tab in a temporary
 *      container; gsurf_site_settings_set_full() with @temporary);
 *   2. site: the user's runtime choices, written atomically to
 *      <data_dir>/site-settings.yaml (mode 0600, directory 0700), or kept
 *      in memory for a store without a file (an ephemeral session);
 *   3. config: the `sites:` section of the configuration
 *      (#GsurfConfig:sites, YAML or a C config).
 *
 * Within a layer a pattern is a host ("example.org") or a domain with
 * its subdomains ("*.example.org", which also matches "example.org"); the
 * most specific pattern that sets the key wins (a host before any
 * domain, a longer domain before a shorter one). Below the layers come
 * the older per-module rules (uri_params, useragent, media.sites,
 * dark_mode.sites, the permission modules' defaults) and then the
 * built-in defaults.
 *
 * The keys (gsurf_site_settings_list_keys()): javascript, images, webgl,
 * webaudio, media_stream, webrtc, caret_browsing (engine switches),
 * user_agent, zoom, dark_mode, autoplay, muted, reader, reader_theme,
 * notifications and geolocation. See docs/site-settings.org.
 */

#ifndef GSURF_SITE_SETTINGS_H
#define GSURF_SITE_SETTINGS_H

#include <glib-object.h>

#include "config/gsurf-settings.h"
#include "util/gsurf-site-zoom.h"

G_BEGIN_DECLS

/**
 * GSURF_SITE_SETTINGS_FILE_NAME:
 *
 * The name of the site settings file inside the data directory.
 *
 * Since: 0.11.0
 */
#define GSURF_SITE_SETTINGS_FILE_NAME "site-settings.yaml"

/**
 * GsurfSiteSettingSource:
 * @GSURF_SITE_SETTING_SOURCE_DEFAULT: nothing sets it; the built-in
 *   default (or the global configuration) applies
 * @GSURF_SITE_SETTING_SOURCE_MODULE: an older per-module rule decides
 *   (uri_params, useragent, media, dark_mode, geolocation,
 *   notifications, reader)
 * @GSURF_SITE_SETTING_SOURCE_CONFIG: the configuration's `sites:` section
 * @GSURF_SITE_SETTING_SOURCE_SITE: the user's choice, kept in
 *   site-settings.yaml (or site-zoom.yaml for zoom)
 * @GSURF_SITE_SETTING_SOURCE_SESSION: the user's choice for this session
 *   only (a temporary container)
 *
 * Where the value of a per-site setting comes from.
 *
 * Since: 0.11.0
 */
typedef enum {
	GSURF_SITE_SETTING_SOURCE_DEFAULT,
	GSURF_SITE_SETTING_SOURCE_MODULE,
	GSURF_SITE_SETTING_SOURCE_CONFIG,
	GSURF_SITE_SETTING_SOURCE_SITE,
	GSURF_SITE_SETTING_SOURCE_SESSION
} GsurfSiteSettingSource;

#define GSURF_TYPE_SITE_SETTING_SOURCE (gsurf_site_setting_source_get_type())

/**
 * gsurf_site_setting_source_get_type:
 *
 * Returns: the #GType of #GsurfSiteSettingSource
 *
 * Since: 0.11.0
 */
GType gsurf_site_setting_source_get_type(void) G_GNUC_CONST;

/**
 * gsurf_site_setting_source_to_string:
 * @source: a #GsurfSiteSettingSource
 *
 * Returns: (transfer none): the source's name: "default", "module",
 *   "config", "site" or "session"
 *
 * Since: 0.11.0
 */
const gchar *gsurf_site_setting_source_to_string(GsurfSiteSettingSource source);

/* ------------------------------------------------------------------ */
/* Rules (for modules that decide in the page)                         */
/* ------------------------------------------------------------------ */

#define GSURF_TYPE_SITE_SETTINGS_RULE (gsurf_site_settings_rule_get_type())

/**
 * GsurfSiteSettingsRule:
 * @pattern: the site pattern: a host ("example.org") or "*.example.org"
 * @value: the normalized value
 * @source: the layer the rule is in
 *
 * One pattern that sets one key, as listed by
 * gsurf_site_settings_list_rules() for code that has to decide in the
 * page (the dark_mode and media page scripts).
 *
 * Since: 0.11.0
 */
typedef struct {
	gchar                  *pattern;
	gchar                  *value;
	GsurfSiteSettingSource  source;
} GsurfSiteSettingsRule;

/**
 * gsurf_site_settings_rule_get_type:
 *
 * Returns: the #GType of #GsurfSiteSettingsRule
 *
 * Since: 0.11.0
 */
GType gsurf_site_settings_rule_get_type(void) G_GNUC_CONST;

/**
 * gsurf_site_settings_rule_copy:
 * @rule: a #GsurfSiteSettingsRule
 *
 * Returns: (transfer full): a copy of @rule
 *
 * Since: 0.11.0
 */
GsurfSiteSettingsRule *gsurf_site_settings_rule_copy(const GsurfSiteSettingsRule *rule);

/**
 * gsurf_site_settings_rule_free:
 * @rule: (nullable): a #GsurfSiteSettingsRule
 *
 * Frees @rule.
 *
 * Since: 0.11.0
 */
void gsurf_site_settings_rule_free(GsurfSiteSettingsRule *rule);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfSiteSettingsRule, gsurf_site_settings_rule_free)

/* ------------------------------------------------------------------ */
/* Keys and values                                                     */
/* ------------------------------------------------------------------ */

/**
 * gsurf_site_settings_list_keys:
 *
 * Every per-site setting, in the order the minibuffer shows them.
 *
 * Returns: (transfer none) (array zero-terminated=1): the keys
 *
 * Since: 0.11.0
 */
const gchar *const *gsurf_site_settings_list_keys(void);

/**
 * gsurf_site_settings_key_is_valid:
 * @key: (nullable): a key
 *
 * Returns: whether @key is a per-site setting
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_key_is_valid(const gchar *key);

/**
 * gsurf_site_settings_key_get_description:
 * @key: a key
 *
 * Returns: (transfer none) (nullable): a short description of @key, or
 *   %NULL for an unknown key
 *
 * Since: 0.11.0
 */
const gchar *gsurf_site_settings_key_get_description(const gchar *key);

/**
 * gsurf_site_settings_key_needs_reload:
 * @key: a key
 *
 * Whether a change of @key reaches an open page only when it loads again
 * (the engine switches, user_agent, autoplay), as opposed to the keys
 * that apply at once (zoom, dark_mode, muted, reader, reader_theme) or
 * at the next request (notifications, geolocation).
 *
 * Returns: %TRUE when the page has to be reloaded
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_key_needs_reload(const gchar *key);

/**
 * gsurf_site_settings_key_is_boolean:
 * @key: a key
 *
 * Returns: whether @key takes true or false (also on/off, yes/no, 1/0)
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_key_is_boolean(const gchar *key);

/**
 * gsurf_site_settings_key_get_choices:
 * @key: a key
 *
 * The values of an enumerated key, in cycle order ("true", "false" for
 * a boolean; "allow", "no-sound", "deny" for autoplay; ...).
 *
 * Returns: (transfer none) (array zero-terminated=1) (nullable): the
 *   choices, or %NULL for a free-form key (zoom, user_agent,
 *   reader_theme) or an unknown one
 *
 * Since: 0.11.0
 */
const gchar *const *gsurf_site_settings_key_get_choices(const gchar *key);

/**
 * gsurf_site_settings_normalize_value:
 * @key: a key
 * @value: a value as typed (YAML scalar, control socket, C config)
 * @error: return location for a #GError
 *
 * Checks @value for @key and returns it in its stored form: booleans as
 * "true" or "false", enumerations lowercased, zoom as a level from
 * %GSURF_SITE_ZOOM_MIN to %GSURF_SITE_ZOOM_MAX with two decimals,
 * user_agent and reader_theme as given (no control characters; a theme
 * name of letters, digits, '-' and '_').
 *
 * Returns: (transfer full) (nullable): the normalized value, or %NULL
 *   with @error set (G_IO_ERROR_INVALID_ARGUMENT) for an unknown key or
 *   an unusable value
 *
 * Since: 0.11.0
 */
gchar *gsurf_site_settings_normalize_value(const gchar *key, const gchar *value,
                                           GError **error);

/**
 * gsurf_site_settings_normalize_pattern:
 * @pattern: (nullable): a host or "*.domain"
 *
 * Lowercases @pattern and drops a trailing dot. A pattern is a host
 * name or IP address, or "*." followed by one: no scheme, path, port,
 * spaces or other wildcards.
 *
 * Returns: (transfer full) (nullable): the pattern, or %NULL when
 *   @pattern is not one
 *
 * Since: 0.11.0
 */
gchar *gsurf_site_settings_normalize_pattern(const gchar *pattern);

/**
 * gsurf_site_settings_pattern_matches:
 * @pattern: a normalized pattern
 * @host: (nullable): a site (lowercased host)
 *
 * "example.org" matches only example.org; "*.example.org" matches
 * example.org and every subdomain of it.
 *
 * Returns: whether @pattern applies to @host
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_pattern_matches(const gchar *pattern, const gchar *host);

/**
 * gsurf_site_settings_site_for_uri:
 * @uri: (nullable): a URI
 *
 * The site a URI's settings are kept under (gsurf_site_zoom_site_for_uri()).
 *
 * Returns: (transfer full) (nullable): the site, or %NULL when @uri has
 *   no host
 *
 * Since: 0.11.0
 */
gchar *gsurf_site_settings_site_for_uri(const gchar *uri);

/* ------------------------------------------------------------------ */
/* The store                                                           */
/* ------------------------------------------------------------------ */

#define GSURF_TYPE_SITE_SETTINGS (gsurf_site_settings_get_type())

G_DECLARE_FINAL_TYPE(GsurfSiteSettings, gsurf_site_settings, GSURF, SITE_SETTINGS, GObject)

/**
 * gsurf_site_settings_new:
 * @path: (nullable) (type filename): the YAML file the user's choices are
 *   kept in, or %NULL to keep them in memory only (an ephemeral session)
 *
 * Creates an empty store. Call gsurf_site_settings_load() to read @path,
 * gsurf_site_settings_set_config() for the `sites:` layer and
 * gsurf_site_settings_set_zoom_store() to surface the zoom levels.
 *
 * Returns: (transfer full): a new #GsurfSiteSettings
 *
 * Since: 0.11.0
 */
GsurfSiteSettings *gsurf_site_settings_new(const gchar *path);

/**
 * gsurf_site_settings_get_default:
 *
 * The store the browser uses: the one the gsurf binary creates at start
 * (or an embedder sets). Modules look it up here.
 *
 * Returns: (transfer none) (nullable): the default store, or %NULL when
 *   none was set
 *
 * Since: 0.11.0
 */
GsurfSiteSettings *gsurf_site_settings_get_default(void);

/**
 * gsurf_site_settings_set_default:
 * @store: (nullable): the store, or %NULL to unset it
 *
 * Makes @store the default (a reference is kept). Set it before the
 * modules activate: modules that follow changes connect when they
 * activate.
 *
 * Since: 0.11.0
 */
void gsurf_site_settings_set_default(GsurfSiteSettings *store);

/**
 * gsurf_site_settings_get_path:
 * @self: a #GsurfSiteSettings
 *
 * Returns: (nullable) (type filename): the store's file, or %NULL for a
 *   store in memory only
 *
 * Since: 0.11.0
 */
const gchar *gsurf_site_settings_get_path(GsurfSiteSettings *self);

/**
 * gsurf_site_settings_load:
 * @self: a #GsurfSiteSettings
 * @error: return location for a #GError
 *
 * Replaces the site layer with the file's contents. A missing file is
 * not an error, nor is a store in memory only. Loose permissions are
 * reported (the next write makes the file 0600); an unknown key, a bad
 * value or a bad pattern is skipped with a warning. A file that is not
 * YAML, or whose `sites` is not a mapping, is an error: the layer stays
 * empty and the next write keeps the old file as `<path>.bad`.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_load(GsurfSiteSettings *self, GError **error);

/**
 * gsurf_site_settings_set_config:
 * @self: a #GsurfSiteSettings
 * @config: (nullable): the configuration whose `sites:` section is the
 *   config layer, or %NULL for none
 *
 * Uses @config's #GsurfConfig:sites as the config layer. The store keeps
 * a reference and reads the section on every lookup, so a reloaded
 * configuration (gsurf_config_reload_from()) is followed. @config also
 * provides the useragent module's presets (a user_agent value naming a
 * preset becomes that user agent) and the default zoom.
 *
 * Since: 0.11.0
 */
void gsurf_site_settings_set_config(GsurfSiteSettings *self, gpointer config);

/**
 * gsurf_site_settings_set_zoom_store:
 * @self: a #GsurfSiteSettings
 * @zoom: (nullable): the per-site zoom store (`browser.remember_zoom`)
 *
 * Surfaces @zoom's levels as the site layer of the `zoom` key: a
 * remembered level is a "site" choice, and setting `zoom` writes through
 * to @zoom (site-zoom.yaml). Without a zoom store the user cannot set
 * `zoom` at run time; the `sites:` config still applies.
 *
 * Since: 0.11.0
 */
void gsurf_site_settings_set_zoom_store(GsurfSiteSettings *self, GsurfSiteZoom *zoom);

/**
 * gsurf_site_settings_get_zoom_store:
 * @self: a #GsurfSiteSettings
 *
 * Returns: (transfer none) (nullable): the zoom store, or %NULL
 *
 * Since: 0.11.0
 */
GsurfSiteZoom *gsurf_site_settings_get_zoom_store(GsurfSiteSettings *self);

/**
 * gsurf_site_settings_lookup:
 * @self: a #GsurfSiteSettings
 * @host: (nullable): a site (lowercased host, see
 *   gsurf_site_settings_site_for_uri())
 * @key: a key
 * @source: (out) (optional): the layer the value comes from
 *
 * The value of @key for @host from the store's layers (session, site,
 * config), without the module rules or the defaults below them.
 *
 * Returns: (transfer full) (nullable): the normalized value, or %NULL
 *   when no layer sets @key for @host (@source is then
 *   %GSURF_SITE_SETTING_SOURCE_DEFAULT)
 *
 * Since: 0.11.0
 */
gchar *gsurf_site_settings_lookup(GsurfSiteSettings *self, const gchar *host,
                                  const gchar *key, GsurfSiteSettingSource *source);

/**
 * gsurf_site_settings_lookup_boolean:
 * @self: a #GsurfSiteSettings
 * @host: (nullable): a site
 * @key: a boolean key
 * @value: (out): the value
 *
 * gsurf_site_settings_lookup() for a boolean key.
 *
 * Returns: %TRUE when a layer sets @key for @host
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_lookup_boolean(GsurfSiteSettings *self, const gchar *host,
                                            const gchar *key, gboolean *value);

/**
 * gsurf_site_settings_lookup_zoom:
 * @self: a #GsurfSiteSettings
 * @host: (nullable): a site
 * @level: (out): the zoom level
 * @source: (out) (optional): where it comes from
 *
 * The zoom level of @host: the remembered level (the zoom store), else
 * the `sites:` config's.
 *
 * Returns: %TRUE when either sets a level for @host
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_lookup_zoom(GsurfSiteSettings *self, const gchar *host,
                                         gdouble *level, GsurfSiteSettingSource *source);

/**
 * gsurf_site_settings_describe:
 * @self: a #GsurfSiteSettings
 * @host: (nullable): a site
 * @key: a key
 * @source: (out) (optional): where the value comes from
 *
 * The value @host gets for @key with everything below the store too:
 * for the engine switches and user_agent the global settings as the
 * setting-provider modules (uri_params, useragent) leave them for
 * "https://@host/"; for zoom the default zoom; for the other keys the
 * answer of a #GsurfSiteSettings::query-default handler (the modules),
 * else the built-in default. For the minibuffer and the control socket.
 *
 * Returns: (transfer full) (nullable): the value, or %NULL when nothing
 *   knows it (a module that would decide is not loaded)
 *
 * Since: 0.11.0
 */
gchar *gsurf_site_settings_describe(GsurfSiteSettings *self, const gchar *host,
                                    const gchar *key, GsurfSiteSettingSource *source);

/**
 * gsurf_site_settings_set_full:
 * @self: a #GsurfSiteSettings
 * @pattern: a host or "*.domain" (normalized here)
 * @key: a key
 * @value: (nullable): the value (normalized here), or %NULL to forget the
 *   choice
 * @temporary: keep the choice in memory only (the session layer: a tab
 *   in a temporary container), never in the file
 * @error: return location for a #GError
 *
 * Records the user's choice and emits #GsurfSiteSettings::changed when
 * anything changed. A persistent choice is written to the file at once
 * (atomically, 0600); with %NULL @value both the session and the site
 * choice of @pattern are forgotten. `zoom` goes to the zoom store (an
 * exact host only).
 *
 * Returns: %TRUE on success (the choice is kept in memory even when the
 *   file could not be written; @error then says why)
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_set_full(GsurfSiteSettings *self, const gchar *pattern,
                                      const gchar *key, const gchar *value,
                                      gboolean temporary, GError **error);

/**
 * gsurf_site_settings_set:
 * @self: a #GsurfSiteSettings
 * @pattern: a host or "*.domain"
 * @key: a key
 * @value: (nullable): the value, or %NULL to forget the choice
 * @error: return location for a #GError
 *
 * gsurf_site_settings_set_full() for a persistent choice.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_set(GsurfSiteSettings *self, const gchar *pattern,
                                 const gchar *key, const gchar *value, GError **error);

/**
 * gsurf_site_settings_reset_site:
 * @self: a #GsurfSiteSettings
 * @pattern: a host or "*.domain"
 * @error: return location for a #GError
 *
 * Forgets every choice the user made for @pattern (session and site
 * layers, and its zoom level), writes the file and emits
 * #GsurfSiteSettings::changed with a %NULL key. The `sites:` config is
 * untouched.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_site_settings_reset_site(GsurfSiteSettings *self, const gchar *pattern,
                                        GError **error);

/**
 * gsurf_site_settings_list_sites:
 * @self: a #GsurfSiteSettings
 *
 * Every pattern the user made a choice for (session or site layer, and
 * the sites with a remembered zoom level), sorted.
 *
 * Returns: (transfer full) (element-type utf8): the patterns
 *
 * Since: 0.11.0
 */
GPtrArray *gsurf_site_settings_list_sites(GsurfSiteSettings *self);

/**
 * gsurf_site_settings_dup_choices:
 * @self: a #GsurfSiteSettings
 * @pattern: a pattern
 *
 * The user's choices for exactly @pattern (session over site, and its
 * zoom level), as key -> normalized value.
 *
 * Returns: (transfer full) (element-type utf8 utf8): the choices
 *
 * Since: 0.11.0
 */
GHashTable *gsurf_site_settings_dup_choices(GsurfSiteSettings *self, const gchar *pattern);

/**
 * gsurf_site_settings_list_rules:
 * @self: a #GsurfSiteSettings
 * @key: a key
 *
 * Every pattern that sets @key, in precedence order: the session layer,
 * the site layer, the config layer, and within a layer the most specific
 * pattern first. The first rule whose pattern matches a host (see
 * gsurf_site_settings_pattern_matches()) is the value the store gives
 * that host. For code that decides in the page.
 *
 * Returns: (transfer full) (element-type GsurfSiteSettingsRule): the rules
 *
 * Since: 0.11.0
 */
GPtrArray *gsurf_site_settings_list_rules(GsurfSiteSettings *self, const gchar *key);

/**
 * gsurf_site_settings_apply_settings:
 * @self: a #GsurfSiteSettings
 * @settings: the settings about to be applied to a view
 * @uri: (nullable): the URI the view is loading
 *
 * Applies the store's engine switches and user_agent for @uri's site to
 * @settings. The backends call it for every navigation after the
 * setting-provider modules, so the store wins over uri_params and
 * useragent. A user_agent naming a preset of the useragent module's
 * config becomes that preset.
 *
 * Since: 0.11.0
 */
void gsurf_site_settings_apply_settings(GsurfSiteSettings *self, GsurfSettings *settings,
                                        const gchar *uri);

/**
 * gsurf_site_settings_views_for_site:
 * @pattern: (nullable): a pattern, or %NULL for every view with a host
 *
 * Every open view of the application (gsurf_module_manager_get_application())
 * whose page's site @pattern matches.
 *
 * Returns: (transfer container) (element-type GsurfView): the views
 *
 * Since: 0.11.0
 */
GPtrArray *gsurf_site_settings_views_for_site(const gchar *pattern);

/**
 * gsurf_site_settings_apply_live:
 * @self: a #GsurfSiteSettings
 * @pattern: the pattern that changed
 * @key: (nullable): the key that changed, or %NULL for all of them
 *
 * Brings the open views of @pattern's sites up to date after a change:
 * zoom is set at once, and a view is reloaded when a key that needs it
 * (gsurf_site_settings_key_needs_reload()) changed. The keys the modules
 * own (dark_mode, muted, reader, ...) follow by themselves through
 * #GsurfSiteSettings::changed. The site-settings commands and the control
 * socket call this after every change.
 *
 * Returns: the number of views reloaded
 *
 * Since: 0.11.0
 */
guint gsurf_site_settings_apply_live(GsurfSiteSettings *self, const gchar *pattern,
                                     const gchar *key);

G_END_DECLS

#endif /* GSURF_SITE_SETTINGS_H */
