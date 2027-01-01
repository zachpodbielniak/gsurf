/*
 * gsurf-config.h - YAML-backed configuration
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * GsurfConfig loads ~/.config/gsurf/config.yaml (via yaml-glib) into a
 * public struct of core browser settings plus a #GsurfSettings of web
 * engine defaults, and every built-in module's options as typed structs
 * (GsurfConfig::modules, #GsurfModuleConfigs). The raw `modules:` mapping
 * is retained for modules gsurf does not ship. Mirrors gst's GstConfig
 * (public struct with per-module structs, singleton accessor, YAML
 * loader).
 */

#ifndef GSURF_CONFIG_H
#define GSURF_CONFIG_H

#include <glib-object.h>

#include "gsurf-types.h"
#include "gsurf-enums.h"
#include "config/gsurf-settings.h"
#include "config/gsurf-module-configs.h"

G_BEGIN_DECLS

#define GSURF_TYPE_CONFIG (gsurf_config_get_type())

G_DECLARE_FINAL_TYPE(GsurfConfig, gsurf_config, GSURF, CONFIG, GObject)

/**
 * GsurfConfig:
 * @homepage: startup URI when none is given on the CLI
 * @new_view_uri: URI for newly opened views/tabs
 * @user_agent: user agent override ("" = engine default)
 * @window_title: default window title
 * @window_width: default window width
 * @window_height: default window height
 * @default_zoom: default zoom level (1.0 = 100%)
 * @smooth_scroll: enable smooth scrolling
 * @fullscreen_on_start: start fullscreen
 * @settings: web engine default settings (#GsurfSettings)
 * @kiosk: host-selected UI restrictions; set before creating windows/views
 * @control_enabled: start the control socket (`control.enabled`, default
 *   %TRUE; read by the gsurf binary, since 0.5)
 * @control_name: (nullable): the instance name the control socket
 *   registers (`control.name`, since 0.5)
 * @lrg_arrangement: (nullable): `--lrg=3d` tab arrangement (`lrg.arrangement`;
 *   %NULL: carousel; since 0.5.1)
 * @lrg_environment: (nullable): `--lrg=3d` environment (`lrg.environment`;
 *   %NULL: studio)
 * @lrg_background_fps: refresh rate of visible background tabs in 3D
 *   (`lrg.background-fps`, default 4)
 * @lrg_history_depth: history entries shown per direction in 3D history
 *   depth (`lrg.history-depth`, default 8)
 * @lrg_reading_single_tab: open a lone tab in reading mode in 3D
 *   (`lrg.reading-single-tab`, default %TRUE)
 * @languages: (array zero-terminated=1) (nullable): the languages pages
 *   see, navigator.language and Accept-Language (`browser.languages`;
 *   %NULL or empty: the locale's, en-US under the C locale; since 0.5.8)
 * @remember_zoom: remember the zoom level of each site across runs
 *   (`browser.remember_zoom`, default %TRUE; read by the gsurf binary,
 *   see #GsurfSiteZoom; since 0.6.2)
 * @keymap_profile: (nullable): the keymap profile to start in
 *   (`keymap.profile`; %NULL: "default"; since 0.7.0, docs/keymap.org)
 * @which_key_delay: ms a key prefix waits before the echo area lists
 *   what may follow (`keymap.which_key_delay`, default 0: at once; -1:
 *   never; since 0.7.0)
 * @keybinds: (element-type utf8 gint): normalized "Mods+Key" -> #GsurfAction
 * @modules: the options of every built-in module (`modules:`), one
 *   typed struct each (#GsurfModuleConfigs; since 0.8.0)
 * @spell_check: check the spelling of what is typed into page fields
 *   (`browser.spell_check`, default %TRUE; since 0.9.0; see
 *   gsurf_spell_check_set_enabled())
 * @spell_languages: (array zero-terminated=1) (nullable): the spelling
 *   dictionaries, as language tags ("en-US") or dictionary names
 *   ("en_US") (`browser.spell_languages`; %NULL or empty: derived from
 *   @languages, else the locale's; since 0.9.0)
 * @sandbox: run web processes in WebKit's bubblewrap sandbox
 *   (`browser.sandbox`, default %TRUE; since 0.10.0). WebKitGTK 4.1
 *   (GTK3) reads it when each web context is made, so a change takes
 *   effect at the next start; WebKitGTK 6 (GTK4) always sandboxes and
 *   only logs that %FALSE cannot be honoured. Where the sandbox cannot
 *   start, GTK3 runs without it (gsurf_web_process_sandbox_can_start()). See docs/architecture.org.
 * @editor_command: (nullable): the external editor of the edit-in-editor
 *   command (`editor.command`; %NULL or empty: $VISUAL, then $EDITOR;
 *   since 0.10.0, docs/edit-in-editor.org)
 * @editor_terminal: (nullable): the terminal a terminal editor runs in,
 *   the program and the flag before the command, e.g. "gst -e"
 *   (`editor.terminal`; %NULL or empty: $TERMINAL -e, else the first
 *   known terminal on PATH; since 0.10.0)
 * @sites: (element-type utf8 GLib.HashTable): the `sites:` section,
 *   per-site settings (since 0.11.0, docs/site-settings.org): a pattern
 *   (a host, or "*.domain" for the domain and its subdomains) -> a table
 *   of key -> normalized value (javascript, zoom, dark_mode, ...). Set it
 *   from C with gsurf_config_set_site(). Never %NULL.
 *
 * Public configuration struct. Fields are read directly by the rest of
 * the library and by C configs (gsurf_config_init()).
 */
struct _GsurfConfig
{
	GObject parent_instance;

	gchar    *homepage;
	gchar    *new_view_uri;
	gchar    *user_agent;
	gchar    *window_title;
	gint      window_width;
	gint      window_height;
	gdouble   default_zoom;
	gboolean  smooth_scroll;
	gboolean  fullscreen_on_start;

	GsurfSettings *settings;

	GHashTable *keybinds;   /* gchar* -> GUINT_TO_POINTER(GsurfAction) */
	GHashTable *mousebinds; /* gchar* ("Mods+ButtonN") -> GsurfAction */

	/* Storage / network / TLS. */
	gchar    *cookie_jar;       /* persistent cookie store path, or NULL */
	gchar    *data_dir;
	gchar    *cache_dir;
	gboolean  enable_disk_cache;
	gchar    *proxy_mode;       /* "default" | "none" | "custom" */
	gchar    *proxy_uri;
	gboolean  do_not_track;     /* send DNT: 1 (enforced by the hardening module) */
	gboolean  tls_strict;
	gboolean  ephemeral;        /* private browsing (no persistent storage) */

	/*< private >*/
	gchar      *config_path;     /* path the config was loaded from */
	gpointer    modules_mapping; /* YamlMapping* (ref) or NULL */

	/*< public >*/
	/* Set by the host before creating views; kiosk is a UI restriction. */
	gboolean    kiosk;

	/* The control socket (`control:`, since 0.5): whether the gsurf binary
	 * starts it, and the instance name it registers (NULL: none). */
	gboolean    control_enabled;
	gchar      *control_name;

	/* The --lrg=3d scene (`lrg:`, since 0.5.1; docs/lrg-3d.org).  The spec
	 * tokens of --lrg=3d:ARRANGEMENT:ENVIRONMENT override the two ids. */
	gchar      *lrg_arrangement;
	gchar      *lrg_environment;
	gdouble     lrg_background_fps;
	gint        lrg_history_depth;
	gboolean    lrg_reading_single_tab;

	/* The languages pages see (`browser.languages`, since 0.5.8): BCP 47
	 * tags, most preferred first; NULL or empty = the locale's. */
	gchar     **languages;

	/* Remember each site's zoom level across runs (`browser.remember_zoom`,
	 * since 0.6.2): kept in <data_dir>/site-zoom.yaml, in memory only for
	 * an ephemeral session. */
	gboolean    remember_zoom;

	/* Keymap profiles (`keymap:`, since 0.7.0; docs/keymap.org). */
	gchar      *keymap_profile;
	gint        which_key_delay;

	/*< private >*/
	GPtrArray  *keymap_profile_nodes;   /* YamlNode* per document */
	/* Keys and buttons bound to a command line instead of an action
	 * (gsurf_config_set_keybind_command(), since 0.8.1): normalized
	 * binding -> command line. A binding is in at most one of keybinds /
	 * keybind_commands (mousebinds / mousebind_commands). */
	GHashTable *keybind_commands;
	GHashTable *mousebind_commands;

	/*< public >*/
	/* Every built-in module's options (`modules:`, since 0.8.0). */
	GsurfModuleConfigs modules;

	/* Spell checking (`browser.spell_check`, `browser.spell_languages`,
	 * since 0.9.0; docs/configuration.org): on/off for every web
	 * context, and the dictionaries (NULL or empty: from `languages`,
	 * else the locale's; see gsurf_languages_to_dictionaries()). */
	gboolean    spell_check;
	gchar     **spell_languages;

	/* Web-process sandbox (`browser.sandbox`, since 0.10.0): GTK3 turns
	 * WebKit's bubblewrap sandbox on for every web context when TRUE;
	 * GTK4 is always sandboxed. Read when a context is made. */
	gboolean    sandbox;
	/* The external editor of edit-in-editor (`editor.command`,
	 * `editor.terminal`, since 0.10.0; docs/edit-in-editor.org). NULL:
	 * $VISUAL / $EDITOR, and $TERMINAL -e / a known terminal. */
	gchar      *editor_command;
	gchar      *editor_terminal;

	/* Per-site settings (`sites:`, since 0.11.0; docs/site-settings.org):
	 * pattern -> (key -> normalized value), the config layer of
	 * #GsurfSiteSettings. Use gsurf_config_set_site() from C. */
	GHashTable *sites;
};

/**
 * gsurf_config_new:
 *
 * Creates a configuration object populated with built-in defaults.
 *
 * Returns: (transfer full): a new #GsurfConfig
 */
GsurfConfig *gsurf_config_new(void);

/**
 * gsurf_config_load_from_file:
 * @self: a #GsurfConfig
 * @path: path to a YAML config file
 * @error: (out) (optional): location for an error
 *
 * Loads and merges a YAML config file over the current values.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_config_load_from_file(GsurfConfig *self, const gchar *path, GError **error);

/**
 * gsurf_config_load_from_data:
 * @self: a #GsurfConfig
 * @data: YAML text
 * @length: length of @data, or -1 if NUL-terminated
 * @error: (out) (optional): location for an error
 *
 * Loads and merges YAML text over the current values.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_config_load_from_data(GsurfConfig *self, const gchar *data, gssize length, GError **error);

/**
 * gsurf_config_find_default_path:
 *
 * Searches the standard locations for a config file (XDG config, then
 * the system config dir).
 *
 * Returns: (transfer full) (nullable): the path, or %NULL if none found
 */
gchar *gsurf_config_find_default_path(void);

/**
 * gsurf_config_get_keybind_action:
 * @self: a #GsurfConfig
 * @keystring: a normalized "Mods+Key" string
 *
 * Returns: the bound #GsurfAction, or %GSURF_ACTION_NONE
 */
GsurfAction gsurf_config_get_keybind_action(GsurfConfig *self, const gchar *keystring);

/**
 * gsurf_config_get_mousebind_action:
 * @self: a #GsurfConfig
 * @binding: a normalized "Mods+ButtonN" string
 *
 * Returns: the bound #GsurfAction, or %GSURF_ACTION_NONE
 */
GsurfAction gsurf_config_get_mousebind_action(GsurfConfig *self, const gchar *binding);

/**
 * gsurf_config_set_keybind:
 * @self: a #GsurfConfig
 * @keystring: a "Mods+Key" string (e.g. "Ctrl+r"); modifier order/case is
 *   normalized internally to match runtime key lookups
 * @action: the action to bind, or %GSURF_ACTION_NONE to remove the binding
 *
 * Sets (or clears) a keybinding. Intended for C configs, which cannot call
 * the internal key normalizer when poking #GsurfConfig.keybinds directly.
 */
void gsurf_config_set_keybind(GsurfConfig *self, const gchar *keystring, GsurfAction action);

/**
 * gsurf_config_set_mousebind:
 * @self: a #GsurfConfig
 * @binding: a "Mods+ButtonN" string (e.g. "Button8", "Ctrl+Button1")
 * @action: the action to bind, or %GSURF_ACTION_NONE to remove the binding
 *
 * Sets (or clears) a mouse binding (normalized like gsurf_config_set_keybind()).
 */
void gsurf_config_set_mousebind(GsurfConfig *self, const gchar *binding, GsurfAction action);

/**
 * gsurf_config_set_keybind_command:
 * @self: a #GsurfConfig
 * @keystring: a key ("Ctrl+y"; normalized like gsurf_config_set_keybind())
 * @command: (nullable): a command line: a registered command's name and
 *   its arguments ("open https://example.org", "yank-title"), or an
 *   action's name; %NULL or "" removes the binding
 *
 * Binds @keystring to a command instead of a #GsurfAction, so the key can
 * run anything a command can: one registered with
 * gsurf_module_manager_register_command() (a C callback), or a built-in
 * one (open, tab-open, js, layout-command, ...). The command is looked up
 * when the key is pressed, so it may be registered later (a module
 * registers its commands when it activates); an unknown command is
 * reported then. Replaces an action bound to the same key, and
 * gsurf_config_set_keybind() replaces this. YAML does the same for a
 * `keybinds:` value that is not an action's name.
 *
 * Since: 0.8.1
 */
void gsurf_config_set_keybind_command(GsurfConfig *self, const gchar *keystring,
                                      const gchar *command);

/**
 * gsurf_config_set_mousebind_command:
 * @self: a #GsurfConfig
 * @binding: a button ("Button8", "Ctrl+Button2"; normalized like
 *   gsurf_config_set_mousebind())
 * @command: (nullable): a command line; %NULL or "" removes the binding
 *
 * gsurf_config_set_keybind_command() for a mouse button. The command
 * acts on the view under the pointer.
 *
 * Since: 0.8.1
 */
void gsurf_config_set_mousebind_command(GsurfConfig *self, const gchar *binding,
                                        const gchar *command);

/**
 * gsurf_config_get_keybind_command:
 * @self: a #GsurfConfig
 * @keystring: a key
 *
 * Returns: (transfer none) (nullable): the command line @keystring is
 *   bound to, or %NULL (no binding, or an action: see
 *   gsurf_config_get_keybind_action())
 *
 * Since: 0.8.1
 */
const gchar *gsurf_config_get_keybind_command(GsurfConfig *self, const gchar *keystring);

/**
 * gsurf_config_get_mousebind_command:
 * @self: a #GsurfConfig
 * @binding: a button binding
 *
 * Returns: (transfer none) (nullable): the command line @binding is bound
 *   to, or %NULL
 *
 * Since: 0.8.1
 */
const gchar *gsurf_config_get_mousebind_command(GsurfConfig *self, const gchar *binding);

/**
 * gsurf_config_list_keybind_commands:
 * @self: a #GsurfConfig
 *
 * Returns: (transfer container) (element-type utf8 utf8): normalized key
 *   -> command line, for every key bound to a command (keybind help)
 *
 * Since: 0.8.1
 */
GHashTable *gsurf_config_list_keybind_commands(GsurfConfig *self);

/**
 * gsurf_config_set_site:
 * @self: a #GsurfConfig
 * @pattern: a host ("example.org") or "*.example.org" (the domain and its
 *   subdomains)
 * @key: a per-site setting (javascript, images, zoom, dark_mode,
 *   user_agent, ...; see gsurf_site_settings_list_keys())
 * @value: (nullable): its value ("false", "1.25", "deny", ...), or %NULL
 *   to remove it
 *
 * Sets one per-site setting in the `sites:` section, the config layer of
 * #GsurfSiteSettings: what a C config uses for `sites:`. An unknown key,
 * a bad pattern or a bad value is reported with a warning and ignored.
 *
 * Returns: %TRUE when the setting was taken
 *
 * Since: 0.11.0
 */
gboolean gsurf_config_set_site(GsurfConfig *self, const gchar *pattern, const gchar *key,
                               const gchar *value);

/**
 * gsurf_config_set_keymap_profile:
 * @self: a #GsurfConfig
 * @profile: (nullable): a keymap profile name ("doom"), %NULL for default
 *
 * The keymap profile to start in (what `keymap.profile` sets). For a C
 * config; profiles can also be switched at run time with
 * gsurf_keymap_manager_set_profile().
 *
 * Since: 0.7.0
 */
void gsurf_config_set_keymap_profile(GsurfConfig *self, const gchar *profile);

/**
 * gsurf_config_get_keymap_profile_nodes: (skip)
 * @self: a #GsurfConfig
 *
 * The `keymap.profiles` sections of every YAML document loaded, in load
 * order, for gsurf_keymap_manager_load_config().
 *
 * Returns: (transfer none) (element-type gpointer): YamlNode* each
 *
 * Since: 0.7.0
 */
GPtrArray *gsurf_config_get_keymap_profile_nodes(GsurfConfig *self);

/**
 * gsurf_config_get_module_node:
 * @self: a #GsurfConfig
 * @module_name: the module name
 *
 * Returns the raw YAML mapping node for a module's config section under
 * `modules:`, for the module to parse its own options.
 *
 * Returns: (transfer none) (nullable): a YamlNode*, or %NULL
 */
gpointer gsurf_config_get_module_node(GsurfConfig *self, const gchar *module_name);

/**
 * gsurf_config_dup_module_config: (skip)
 * @self: a #GsurfConfig
 * @module_name: a built-in module's name
 * @overrides: (nullable): a YamlMapping* to overlay on the copy, such as
 *   the active keymap profile's `modules.<name>:` section
 *   (gsurf_keymap_manager_get_module_overrides())
 *
 * A deep copy of a built-in module's typed options (`self->modules.<name>`)
 * with @overrides applied by the same loader as the config files (only
 * the keys it sets change; bad values are reported). For a module whose
 * options depend on the keymap profile; others read
 * `config->modules.<name>` directly.
 *
 * Returns: (transfer full) (nullable): the module's struct (e.g. a
 *   #GsurfWmuxConfig *), to free with gsurf_config_free_module_config();
 *   %NULL when @module_name is not a built-in module
 *
 * Since: 0.8.0
 */
gpointer gsurf_config_dup_module_config(GsurfConfig *self, const gchar *module_name,
                                        gpointer overrides);

/**
 * gsurf_config_list_builtin_modules:
 *
 * The built-in modules whose options are typed structs in
 * GsurfConfig::modules, in alphabetical order.
 *
 * Returns: (transfer full) (array zero-terminated=1): their names
 *
 * Since: 0.8.0
 */
gchar **gsurf_config_list_builtin_modules(void);

/**
 * gsurf_config_dup_module_json:
 * @self: a #GsurfConfig
 * @module_name: a built-in module's name
 *
 * A built-in module's options as a JSON object (`enabled` and every
 * option, maps with sorted keys), as `gsurfctl config get
 * modules.<name>` shows them.
 *
 * Returns: (transfer full) (nullable): the JSON text, or %NULL when
 *   @module_name is not a built-in module
 *
 * Since: 0.8.0
 */
gchar *gsurf_config_dup_module_json(GsurfConfig *self, const gchar *module_name);

/**
 * gsurf_config_free_module_config: (skip)
 * @module_name: the module @module_config belongs to
 * @module_config: (nullable) (transfer full): from gsurf_config_dup_module_config()
 *
 * Frees a copy made by gsurf_config_dup_module_config().
 *
 * Since: 0.8.0
 */
void gsurf_config_free_module_config(const gchar *module_name, gpointer module_config);

/**
 * gsurf_config_reload_from:
 * @self: the live #GsurfConfig
 * @source: a #GsurfConfig freshly loaded from the same files
 *
 * Takes from @source what can change while gsurf runs, for a config
 * reload (the `config-reload` action, `SPC h r r` in doom): the homepage
 * and new-tab address, the user agent, the default zoom, smooth
 * scrolling, remembering zoom, the languages, the engine settings, the
 * flat keybinds and mousebinds, the keymap profile, its delay and
 * profiles, the module options and the config path. What only applies
 * at startup stays: the window size and title, storage, network and TLS,
 * the control socket, the --lrg scene, kiosk. Emits
 * #GsurfConfig::reloaded. Applying the values (to views, the keymap) is
 * the caller's.
 *
 * Since: 0.7.3
 */
void gsurf_config_reload_from(GsurfConfig *self, GsurfConfig *source);

/**
 * gsurf_config_get_default:
 *
 * Returns: (transfer none): the process-wide default config, or %NULL if
 *   none has been set with gsurf_config_set_default().
 */
GsurfConfig *gsurf_config_get_default(void);

/**
 * gsurf_config_set_default:
 * @config: (nullable) (transfer none): the config to make default
 *
 * Sets the process-wide default config (used by C configs and modules).
 */
void gsurf_config_set_default(GsurfConfig *config);

G_END_DECLS

#endif /* GSURF_CONFIG_H */
