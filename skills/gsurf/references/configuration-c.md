# C configuration (`config.c`)

Sources: `docs/c-config.org`, `data/default-config.c`, `data/sensible-config.c`, `src/config/gsurf-config.h`, `src/config/gsurf-module-configs.h`, `src/config/modules/*.h`, `src/config/gsurf-config-compiler.c`.

## How it runs

- Path: `--c-config PATH`, else `$GSURF_CONFIG_C`, else `$XDG_CONFIG_HOME/gsurf/config.c`, else `/etc/gsurf/config.c`. `--no-c-config` skips it.
- gsurf compiles it with the vendored crispy into `$XDG_CACHE_HOME/gsurf/cconfig/<sha256>.so` (keyed by gsurf version, header dir and source: recompiled when the source or the gsurf changes), opens it, and calls `gboolean gsurf_config_init(void)`.
- It runs **after** the built-in and user YAML, before modules are loaded and configured, so it overrides both.
- Failure (no gcc, a compile error, `gsurf_config_init` returning `FALSE`) logs `C config '<path>': <error>` and gsurf continues with the YAML configuration.
- `#define CRISPY_PARAMS "..."` (a real define, not in a comment) adds compiler and linker flags. gsurf adds the include paths of its *development* tree; an installed gsurf whose headers live in `/usr/include/gsurf` needs `#define CRISPY_PARAMS "-I/usr/include/gsurf"` (the headers include each other as `"config/gsurf-config.h"`).

## The API a config uses

`GsurfConfig *config = gsurf_config_get_default();` then assign fields. Free a string before replacing it.

| Field | Type | YAML equivalent |
|---|---|---|
| `homepage`, `new_view_uri` | `gchar *` | `browser.homepage`, `browser.new_view_uri` |
| `user_agent` | `gchar *` | `user_agent` (also call `gsurf_settings_set_user_agent(config->settings, ua)`) |
| `window_title`, `window_width`, `window_height` | `gchar *`, `gint` | `window.title`, `window.geometry` |
| `default_zoom`, `smooth_scroll`, `fullscreen_on_start`, `remember_zoom` | `gdouble`, `gboolean` | `browser.*` |
| `languages` | `gchar **` (NULL = the locale's) | `browser.languages` |
| `spell_check`, `spell_languages` | `gboolean`, `gchar **` (NULL = from `languages`) | `browser.spell_check`, `browser.spell_languages` (0.9.0) |
| `sandbox` | `gboolean` (TRUE; GTK4 always sandboxed; GTK3 runs without where it cannot start, 0.11.6) | `browser.sandbox` (0.10.0) |
| `sites` | `GHashTable *` pattern -> (key -> value); set with `gsurf_config_set_site(config, "*.example.org", "javascript", "false")` (NULL removes; bad input warns) | `sites` (0.11.0) |
| `editor_command`, `editor_terminal` | `gchar *` (NULL = `$VISUAL`/`$EDITOR`, `$TERMINAL -e`/a known terminal) | `editor.command`, `editor.terminal` (0.10.0, `edit-in-editor`) |
| `cookie_jar`, `data_dir`, `cache_dir`, `enable_disk_cache` | `gchar *`, `gboolean` | `storage.*` |
| `proxy_mode` (`default`/`none`/`custom`), `proxy_uri`, `do_not_track`, `tls_strict` | | `network.*`, `tls.strict` |
| `settings->javascript`, `images`, `webgl`, `webaudio`, `media`, `media_stream`, `webrtc`, `plugins`, `smooth_scrolling`, `caret_browsing`, `dns_prefetch`, `hyperlink_auditing`, `site_quirks`, `developer_extras`, `js_can_open_windows`, `js_can_access_clipboard` | `gboolean` | `webkit.*` (note the `js_` prefix for the two `javascript_can_*` keys) |
| `settings->default_font_size`, `default_monospace_font_size` | `guint` | `webkit.*` |
| charset | `gsurf_settings_set_default_charset(settings, "UTF-8")` | `webkit.default_charset` |
| `control_enabled`, `control_name` | `gboolean`, `gchar *` | `control.*` |
| `ephemeral` | `gboolean` (FALSE): private browsing, nothing kept on disk | none (C only) |
| `kiosk` | `gboolean`; the command line sets it (`--kiosk`) | none |
| `lrg_arrangement`, `lrg_environment`, `lrg_background_fps`, `lrg_history_depth`, `lrg_reading_single_tab` | `gchar *`, `gchar *`, `gdouble`, `gint`, `gboolean` | `lrg.*` (the `--lrg=3d` scene; not clamped in C) |
| `gsurf_config_set_keymap_profile(config, "doom")`, `which_key_delay` | setter, `gint` | `keymap.profile`, `keymap.which_key_delay` (0.7.0) |

Key sequences: `gsurf_keymap_manager_bind(gsurf_keymap_manager_get_default(), "doom", "leader", "o g", "open https://gitlab.com", NULL)` binds in any profile and state (`global`, `normal`, `leader`, `localleader`); it sits above the YAML ([keymap-profiles.md](keymap-profiles.md)).

Callbacks (0.8.1): `gsurf_config_bind_key_func(config, "Ctrl+y", "yank-title", "Copy the title", func, data, destroy)` registers a `GsurfCommandFunc` (`gboolean func(GsurfWindow *, GsurfView *, const gchar *args, gpointer data, GError **)`) as a command and binds the key to it; `gsurf_config_bind_mouse_func()` does it for a button. `gsurf_config_set_keybind_command(config, key, "open https://...")` / `_set_mousebind_command()` bind a command line. One binding per key: these and `gsurf_config_set_keybind()` replace each other. See `docs/c-config.org`, "Callbacks".

Bindings: `gsurf_config_set_keybind(config, "Ctrl+r", GSURF_ACTION_RELOAD)` and `gsurf_config_set_mousebind(config, "Button8", GSURF_ACTION_BACK)` normalise the key string like the YAML loader; `GSURF_ACTION_NONE` removes a binding. Do not insert into `config->keybinds` directly: unnormalised keys never match. Action enums: `GSURF_ACTION_` + the action name in upper case with `_` ([keybindings-and-modes.md](keybindings-and-modes.md)).

## Module options: typed structs (0.8.0)

Every built-in module's options are a C struct in `config->modules.<name>` (gst's design; `src/config/gsurf-module-configs.h`, one header per module in `src/config/modules/`). A field is named like its YAML key; every struct starts with `gboolean enabled`.

```c
config->modules.modal.enabled = TRUE;
config->modules.modal.hint_font_size = 15;
config->modules.tabs.enabled = TRUE;
config->modules.tabs.strip = FALSE;
GSURF_CONFIG_SET_STRING(config->modules.session.key_save, "Ctrl+Alt+s");
g_hash_table_replace(config->modules.wmux.bindings, g_strdup("|"), g_strdup("split-window -h"));
```

Rules:

- Strings and string lists are owned by the config: `GSURF_CONFIG_SET_STRING()` / `GSURF_CONFIG_SET_STRV()` replace them (freeing the old value). Maps (`GHashTable *`) are never NULL: `g_hash_table_replace()` with `g_strdup()`ed key and value. Lists of entries (`GPtrArray *`: containers, per-site rules) take entries from the module's `_new()` function. Each module's doc section ("From C") shows its odd members.
- Enumerations are strings, as in YAML. The module validates its struct at configure time with the YAML warnings, so a bad C value is reported the same way.
- Options not assigned keep what the YAML gave them (defaults, then `config.yaml`). Modules are not turned off by omission any more: set `enabled = FALSE` to turn a default-enabled module off.
- Check what gsurf sees: `gsurfctl config modules.NAME` (or `gsurf_config_dup_module_json()`).
- Older configs that embed a `modules:` YAML string and call `gsurf_config_load_from_data()` still work: since 0.8.0 the string overlays key by key (it no longer replaces the whole block). Prefer porting them to assignments when editing.
- A module gsurf does not ship has no struct: supply its section as YAML with `gsurf_config_load_from_data()`.

## Editing a user's `config.c`

1. Read the whole file first. Find the struct assignments (and, in a pre-0.8 file, an embedded `modules:` string); follow the file's existing style (tabs, `/* */` comments, section banners).
2. Module changes are `config->modules.<name>.<key>` assignments, grouped per module; turn a module on with `.enabled = TRUE`. In a pre-0.8 file with an embedded string, either edit the string at the module's section or (better, if the user agrees) port it to assignments.
3. Do not move settings between the YAML file and `config.c` unless asked; say which file now controls what.
4. Compile it without starting the browser (the same flags gsurf uses in a source tree):
   ```bash
   gcc -std=gnu11 -fsyntax-only -Wall -Wextra \
       -I"$GSURF_SRC/build/include" -I"$GSURF_SRC/build/include/gsurf" \
       -I"$GSURF_SRC/deps/yaml-glib/src" $(pkg-config --cflags glib-2.0 gio-2.0 gmodule-2.0) \
       ~/.config/gsurf/config.c
   ```
   With an installed gsurf use `-I/usr/include/gsurf -I/usr/include` instead. Then restart gsurf and check stderr for `C config` and module warnings.
5. Never add personal data (domains, tokens, card data) that the user did not ask for.

## Worked example

[../templates/config.c.template](../templates/config.c.template) is a complete config: engine defaults, TLS strictness, key and mouse bindings, and module options as struct assignments (modal, chromebar, search_engines with its own engines, tabs with the tree sidebar, containers with a Media entry, history, find_bar, downloads, cookie_policy, toggles, homepage, site_styles, notifications). `data/sensible-config.c` is a longer one. Copy it to `~/.config/gsurf/config.c`, then trim.

## Gotchas

- `ignore_yaml: true` in `config.yaml` skips that YAML file, not the built-in defaults; the C config still runs. Use it to make `config.c` the only user config.
- The cached `.so` is keyed by gsurf version, header dir and source: editing the file or switching gsurf builds is enough; nothing to clean. (Before 0.8.2 the key was the source only, so a dev build and the installed gsurf could load each other's object and abort in `configure_modules()`.)
- gsurf runs `gsurf_config_init` before modules exist: do not call module or window functions there.
- A C config is trusted code running in the browser process. Only install one the user wrote or reviewed.
