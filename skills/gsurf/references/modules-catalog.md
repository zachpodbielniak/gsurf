# Modules catalog

All 39 modules, what they do, and every key each one reads under `modules.<name>`. "On" means the shipped default config sets `enabled: true`; a module with no `enabled: true` in the merged config stays off. `gsurf --list-modules` prints the same names. Keys are read at startup (each `configure()` call); restart after editing.

**Typed options (0.8.0).** A ported module's options are a C struct, `config->modules.<name>` in a C config (members named like the keys; e.g. `config->modules.modal.hint_font_size = 15`). For those modules (so far session, wmux, modal, minibuffer, chromebar, status_bar, find_bar, omnibar) an unknown key or a value of the wrong type is reported at load (`gsurf: config: modules.<name>.<key>: ...`), and the dead keys the default config used to list for them are gone.

**Unread keys.** `data/default-config.yaml` lists some keys that no code reads. They are marked *unread* below: setting them changes nothing. Do not suggest them as fixes.

Key strings use the syntax in [keybindings-and-modes.md](keybindings-and-modes.md). `""` unbinds a module key where noted. Host patterns are case-insensitive regexes over the bare host: `(^|\.)example\.com$`.

## Navigation and input

- **search_engines** (on). Prefix searches in the address bar; bare words go to the default engine.
  - `default` (engine name), `default_is_search` (`true`: words that are not a URI search the default), `engines`: `NAME: { prefix: "g ", url: "https://…?q=%s" }`.
  - The longest matching prefix wins; prefixes are literal and case-sensitive (keep the trailing space). A `url` without `%s` gets the query appended. `engines` replaces the previous set on each configure.
  - The top-level `search_engines:` section (outside `modules:`) is not read; use `modules.search_engines`.
  - From C: `GSURF_CONFIG_SET_STRING(config->modules.search_engines.default_engine, "ddg")` (the `default` key; a C keyword) and `g_ptr_array_add(config->modules.search_engines.engines, gsurf_search_engines_config_engine_new("ddg", "d ", "https://duckduckgo.com/?q=%s"))`. The library default has no engine; the shipped config adds ddg and google.
- **chromebar** (on). The address bar; non-URI input goes to search. Performs `open-prompt`.
  - `key_focus` (`Ctrl+l`), `mode_indicator` (`true`), `mode_hide_normal` (`false`), `mode_normal_color` (`#89b4fa`), `mode_insert_color` (`#a6e3a1`), `mode_follow_color` (`#f9e2af`).
- **modal** (on). Vim NORMAL/INSERT modes and vimium link hints; claims the highest priority. `normal_keys: false` drops its NORMAL keys (hints and modes stay); keymap profiles set it (emacs).
- **minibuffer** (on, 0.7.0). Draws the core minibuffer (find-file, switch-buffer, list-buffers, M-x, save/print prompts) as GTK widgets at the bottom in szzl's layout: matches, a `Prompt: input▏` status line, and a hint line of keys and what they do (which-key continuations while a sequence is half typed); `max_rows` (8), `label_width` (32; `columns` is ignored since 0.7.1). Without it, or under `--lrg`, the core draws the same in the page.
  - `start_mode` (`normal` | `insert`), `insert_keys` (`[i, a]`; `[]` = only the action), `scroll_step` (`40` px), `hint_key` (`f`), `hint_key_newview` (`F`), `hint_chars` (`asdfghjkl`), `hint_bg` (`#ffd700`), `hint_fg` (`#000000`), `hint_font_size` (`11`, positive integer, CSS px).
- **find_bar** (on). Find in page; performs `find`.
  - `key_open` (`slash`), `key_next` (`n`), `key_prev` (`N`), `match_case` (`false`).
- **frames** (on). A page's frames, cross-origin ones included, for the control socket (`page.frames`; `frame` on `page.text`/`eval`/`click`/`type`) and MCP (`list_frames`; `frame` on `get_page_text`/`execute_javascript`/`click`/`type_text`). Ships a web-process extension next to `frames.so`; reaches web processes started after it is on.
  - `web_process_extension` (path; default: `frames-webext/` next to `frames.so`).
- **toggles** (on). Keys that flip engine settings at runtime.
  - `notify_on_toggle` (`true`: log "gsurf: NAME on/off"), `keys`: `SETTING: "KEY"`.
  - Working setting names: `javascript`, `images`, `webgl`, `webaudio`, `media_stream`, `webrtc`, `plugins`, `smooth_scrolling`, `caret_browsing`, `site_quirks`, `developer_extras`, and `dark_mode` (forwarded to the dark_mode toggle).
  - The default config's `strict_tls` and `geolocation` entries are not settings: their keys pass through unchanged.
- **homepage** (on). `home` action. `uri` (`about:blank`), `key_home` (`Ctrl+Home`, `""` unbinds). New views open the core `browser.new_view_uri` (0.8.0 dropped the never-read `new_tab_uri`).
- **spacesearch** (off). A leading space in the bar forces a search. `url` (`https://duckduckgo.com/?q=%s`; `""` turns it off). (0.8.0 dropped the never-read `engine`.)
- **omnibar** (off). History completion popup; reads the `history` module's `file`. `key` (`Ctrl+Shift+o`).
- **bookmarks** (off). `key_add` (`Ctrl+d`), `key_open` (`Ctrl+Shift+d`), `file` (`$XDG_DATA_HOME/gsurf/bookmarks`), `dmenu_cmd` (`dmenu -l 20 -i`); `""` unbinds a key, `file: ""` turns bookmarks off.
- **history** (on). Appends visits to a text log, one `URI<TAB>TITLE<TAB>EPOCH` line each (older 1- and 2-field lines still read). Commands: `history`, `history-new-tab` (search it in the minibuffer, open here / in a new tab), `history-list` (`d` marks, `x` deletes the pages' records; atomic rewrite, mode 0600). `file` (`$XDG_DATA_HOME/gsurf/history`; `""` disables writing and the commands), `log_titles` (`true`), `max_entries` (`10000`; records the prompts read, `0`: all), `exclude` (URI regexes never logged). docs/history.org.
  - `keys` replaces all bindings on each configure; a `~` key binds nothing. From C: `g_hash_table_replace(config->modules.toggles.keys, g_strdup("javascript"), g_strdup("Ctrl+Shift+s"))` (setting -> key; the library default binds nothing).

## Tabs, panes, sessions

- **tabs** (on). Tab strip, tree sidebar, tab keys and context menu. Keys: `position`, `strip`, `show_single`, the colours `bg_color`, `active_color`, `fg_color`, `visible_color`, `sidebar`, `sidebar_position`, `sidebar_width`, `sidebar_hides_strip`, `indent`, `max_depth`, `on_close_parent`, `wmux_groups`, `background_label`, `key_new`, `key_close`, `key_next`, `key_prev`, `key_reopen`, `key_sidebar`, `key_collapse`, `key_move_up`, `key_move_down`. Defaults and rules: [tabs-and-containers.md](tabs-and-containers.md). C: `config->modules.tabs` (`GsurfTabsConfig`).
- **wmux** (off). tmux-style panes, windows and a status line. 33 keys besides `enabled` (prefix, bindings, borders, status line, mode indicator): [wmux.md](wmux.md).
- **containers** (off). Separate cookie jars per tab: `new_tab`, `inherit_opener`, `temp_cleanup_delay`, `temp_color`, `temp_proxy`, `temp_proxy_ignore`, `temp_user_agent`, `containers` (`name`, `id`, `color`, `hosts`, `proxy`, `proxy_ignore`, `user_agent`), `key_new_temp`, `key_reopen_next`, `bindings` (keymap sequences while running; doom/emacs profiles add `C-x C-w`): [tabs-and-containers.md](tabs-and-containers.md). C: `config->modules.containers` (`GsurfContainersConfig`; entries `gsurf_containers_config_entry_new()`).
- **session** (off). Saves open tabs (with containers, tree parents and the wmux layout) to YAML and restores them. `auto_restore` (`false`), `file` (`$XDG_DATA_HOME/gsurf/session.yaml`; with `slots: true`, the default, each running gsurf uses `session-N.yaml`), `autosave_interval` (`30` s, `0` off), `key_save` (`Ctrl+Shift+s`, which also is `toggles.keys.javascript`: rebind one of them). Kiosk/PWA processes skip the session. See [tabs-and-containers.md](tabs-and-containers.md).
- **status_bar** (off). Bottom bar with URI, load progress, TLS and mode. Only `enabled`; any other key warns as unknown.

## Privacy and content

- **adblock** (off). uBlock Origin / Adblock Plus lists parsed natively, plus a web-process extension.
  - `filter_lists` (paths, or `{ path: …, trusted: true }` for lists allowed `trusted-*` scriptlets), `filters` (inline rules, always trusted), `cosmetic`, `scriptlets`, `redirects` (all `true`), `host_files` and `block_lists` (hosts-format; also veto top-level navigations), `content_filters` (WebKit content-blocker JSON), `whitelist` (hosts never filtered), `web_process_extension` (path override).
  - Fetch lists with `make adblock-lists` (writes `~/.config/gsurf/adblock/`; needs network). Lists are recompiled only when their content changes.
- **hardening** (off). LibreWolf-style network privacy.
  - `https_only` (`true`), `https_only_local` (`false`), `strip_params` (globs, default `[utm_*, fbclid, gclid, dclid, mc_eid, igshid, _hsenc, yclid, msclkid]`), `referer` (`off` | `trim_cross_origin` | `strip_cross_origin`), `gpc` (`true`), `dnt` (absent or `~`: core `network.do_not_track`; C: `-1`, `0`, `1`), `no_prefetch` (`true`), `third_party_cookies` (`allow` | `block` | `block_all`), `itp` (`true`), `webrtc` (`false` forces WebRTC off), `exempt` (host rules with `skip: [feature, …]`), `web_process_extension`.
  - From C: `config->modules.hardening.dnt = 1;`, `g_ptr_array_add(config->modules.hardening.exempt, gsurf_hardening_config_exemption_new("^intranet\\.corp$", NULL))` (a `NULL` skip list is a full site exception). The library default exempts nothing; the shipped config exempts localhost and `*.lan` from `https_only`.
  - Core `network.do_not_track` only takes effect while this module is enabled.
- **cookie_policy** (on). `policy` (`always` | `never` | `no-third-party`, default `no-third-party`; anything else warns and uses the default), `key_toggle` (`Ctrl+Shift+at`, cycles the policy; `""` unbinds). C: `config->modules.cookie_policy` (`GsurfCookiePolicyConfig`).
- **cert_manager** (off). TLS exceptions: `pins` is a mapping whose **keys** are hosts allowed past certificate errors (values are ignored). The old unread `store`, `strict`, `key_show`, `allow_exceptions` are now reported as unknown options. C: `config->modules.cert_manager.pins` (a `GHashTable`, host -> pin).
- **uri_params** (off). Per-URI engine settings (surf `uriparams[]`): `rules: [{ regex: "…", settings: { javascript: false } }]`; settings names as in toggles minus `dark_mode` (an unknown name, a bad regex or a non-boolean value warns). Every matching rule applies. C: `GsurfUriParamsConfig` (`config->modules.uri_params.rules`, add `gsurf_uri_params_config_rule_new()` + `gsurf_uri_params_config_rule_set()`).
- **useragent** (off). `default` (UA string), `presets` (`NAME: "UA"`), `rules: [{ regex: "…", ua: PRESET_OR_STRING }]` (first match wins; a bad regex warns). C: `GsurfUseragentConfig` (`default_ua`, `presets` hash table, `rules` + `gsurf_useragent_config_rule_new(regex, ua)`). (`key_cycle`, never read, is gone from the default config.)
- **proxy_switch** (off; not in the default config). Cycles proxies at runtime, in the order listed: `key_cycle` (`Ctrl+Shift+p`), `presets` (`NAME: "socks5://127.0.0.1:9050"`; `""` = no proxy). Core `network.proxy` sets the startup proxy. C: `config->modules.proxy_switch` (`GsurfProxySwitchConfig`; `presets` is a `GPtrArray` of `gsurf_proxy_switch_config_preset_new(name, uri)`).
- **geolocation** (off). `default` (`deny` | `allow` | `ask`; default `deny`; another value is reported and denies; C: `default_policy`).
- **notifications** (on). `allow_web_notifications` (`allow` | `deny` | `ask`, default `ask`; another value is reported and asks).
- **form_autofill** (off). Fills forms from profiles in an isolated script world.
  - `file` (`$XDG_CONFIG_HOME/gsurf/autofill.yaml`, must be 0600; the only place card data is accepted), `suggest_on_focus` (`true`), `key_fill` (`Ctrl+Alt+f`; must include Ctrl, Alt or Super), `exclude` (a list of host regexes), `profiles` (inline: `label`, `given_name`, `family_name`, `email`, `tel`, `organization`, `street`, `city`, `region`, `postal_code`, `country`).
  - Never write card data inline or read the user's autofill file.

## Appearance and pages

- **dark_mode** (off). `mode` (`off` | `native` | `filter` | `dynamic` (Dark Reader); legacy `auto`, `light`, `dark` + `force_dark_css`), `brightness`, `contrast` (0-200), `sepia`, `grayscale` (0-100), `key_toggle` (`Ctrl+Alt+d`), `key_toggle_site` (`Ctrl+Alt+Shift+d`, saved in `$XDG_DATA_HOME/gsurf/dark_mode/sites.yaml`), `sites` (rules: `match` plus any of the keys above). Unknown keys warn. C: `GsurfDarkModeConfig` (`config->modules.dark_mode.mode`, …; `sites` + `gsurf_dark_mode_config_site_new(match)`; see docs/dark-mode.org).
- **reader** (off). Reader mode on Mozilla Readability 0.6.0 (vendored): commands `reader-toggle` (article page in place, same URL; again = reload; "No article found" otherwise) and `reader-theme-next` (session only); no default key. `theme` (`light`; built-ins `light`, `sepia`, `dark`, `catppuccin-latte`, `catppuccin-frappe`, `catppuccin-macchiato`, `catppuccin-mocha`; unknown warns and uses light), `themes` (name -> `background`, `foreground`, `muted`, `accent`, `link`, `code_background`, `selection`, optional `heading`, `quote`, `code_foreground`, `border`; unset colours inherit; a built-in's name replaces it), `font_family`, `heading_font`, `mono_font`, `font_size` (20, 10-48), `line_height` (1.6, 1.0-3.0), `max_width` (70 ch, 30-200), `text_align` (`left` | `justify`), `css`, `css_file`. C: `GsurfReaderConfig` (`themes` + `gsurf_reader_config_theme_new(name)`; see docs/reader.org).
- **site_styles** (on). Per-site CSS (surf `styles[]`): `default` (a CSS file for every page), `rules: [{ match: "URL-PATTERN", file: "path.css" }]` or `{ match: …, css: "body{…}" }` (`match` is a WebKit URL pattern such as `https://*.example.org/*`, not a regex; `file` wins over `css`). C: `GsurfSiteStylesConfig` (`default_file`, `rules` + `gsurf_site_styles_config_rule_new(match)`).
- **userscripts** (off). `global` (the default config names `~/.config/gsurf/script.js`), `dir` (every `*.js` in it; default config `~/.config/gsurf/scripts`), `inject_time` (`start` | `end`, default `end`; anything else warns), `rules` (`"URL-PATTERN": "path.js"` mapping; WebKit URL patterns, not regexes). C: `GsurfUserscriptsConfig` (`rules` + `gsurf_userscripts_config_rule_new(match, file)`).
- **inspector** (off). `key` (`Ctrl+Shift+i`, `""` unbinds) opens the web inspector (it turns developer extras on itself; kiosk mode disables it).
- **view_source** (on; since 0.9.0). The `view-source` command (no key of its own: `M-x view-source`, `gsurfctl action view-source`, or bind the command line): the page's original response bytes (not the live DOM), highlighted (HTML, CSS, JS/JSON; other types plain) with line numbers, in an active child tab titled `Source: <title>` on `about:blank#view-source` (no scripts, strict CSP). `new_tab` (`true`; `false` replaces the page, taking its history entry), `max_bytes` (`8388608`; more shows the start and a notice; below 1 warns), `wrap` (`true`), `line_numbers` (`true`), `theme` (`catppuccin-mocha` | `catppuccin-latte`; another warns). C: `GsurfViewSourceConfig`. Embedders: `gsurf_view_get_source_async()` / `_finish()` (bytes + MIME type). See docs/view-source.org.

## External programs

- **downloads** (on). `dir` (`~/Downloads`; relative paths resolve against the launch directory). Strips directory parts from suggested names. Since 0.9.0: commands `downloads` (minibuffer list, newest first: `RET` opens the file, `d` marks, `x` cancels running / forgets ended ones; progress refreshes live) and `downloads-open-dir`; echo messages (`notify`, true); ended downloads appended to `$XDG_DATA_HOME/gsurf/downloads` as `EPOCH\tSTATE\tDEST\tURI` (0600) and reloaded (`persist`, true; `max_entries`, 200); control `downloads.list` / `download.cancel`, `gsurfctl downloads` / `download-cancel ID`. No default keys: bind the commands.
- **externalpipe** (off). `commands: [{ key: "Ctrl+Shift+l", command: "sh pipeline", input: html|text|uri|selection }]` (default input `html`; an unknown input is reported and pipes HTML; an entry without `key` or `command` is reported and skipped); runs `sh -c`. `commands` replaces the list on each configure. From C: `g_ptr_array_add(config->modules.externalpipe.commands, gsurf_externalpipe_config_command_new("Ctrl+Shift+l", "linkextract | dmenu", "html"))`.
- **playexternal** (off). `command` (`mpv --`, the URI is appended), `key` (`Ctrl+m`, `""` unbinds). Links and media always get a "Play externally" context-menu entry.
- **media** (off, 0.9.0). Autoplay policy before the user interacts with a page: `autoplay` (`allow` | `no-sound` (plays muted) | `deny` (stays paused, `play()` rejects with NotAllowedError); default `allow`; another value warns and allows), `sites: [{ match: REGEX-ON-URI, autoplay?: …, muted?: true }]` (first matching site with an `autoplay` decides; `muted: true` mutes the tab while it shows such a page and unmutes on leaving unless the user changed it). Enforced by a document-start page script; while on, WebKit's own allow-without-sound default is lifted. Tabs show 🔇/🔊 (tabs module); `tab-mute-toggle` and `page.mute` work without it. C: `GsurfMediaConfig` (`autoplay`, `sites` + `gsurf_media_config_site_new(match, autoplay, muted)`). docs/media.org.
- **mpris** (on, 0.10.0). An MPRIS player `org.mpris.MediaPlayer2.gsurf.instance<PID>` on the session bus for one tab: `follow` (`last-playing` (default; the tab that most recently started playing, else the active tab) | `active`), `identity` (`gsurf`, the `Identity` clients show). A main-world document-start script reports media elements and `navigator.mediaSession` (metadata, action handlers); Play/Pause/Next/Previous/Seek/SetPosition call the page's handlers, else the element; `Volume` 0 mutes the tab, >0 unmutes; `Raise` focuses the tab; `OpenUri`/`Quit` unsupported. Commands `media-play-pause`, `media-next`, `media-previous`, `media-stop` (echo "Nothing is playing"); the shipped core keys bind `XF86AudioPlay`/`Pause`/`Next`/`Prev`/`Stop` to them. No session bus: one message, inert. `playerctl -p gsurf play-pause`. C: `GsurfMprisConfig` (`identity`, `follow`; `GSURF_MPRIS_FOLLOW_ACTIVE`). docs/mpris.org.

## Automation

- **mcp** (off; built only with `make MCP=1`). MCP server on a Unix socket: `transport` (only `unix-socket` works in-process), `socket_name` (`$XDG_RUNTIME_DIR/gsurf-mcp-NAME.sock`; default `gsurf-mcp-<pid>.sock`), `tools` (one boolean per tool, all `false`; a reconfigure replaces the set). `port` and `host` are not options (reported as unknown). See [mcp.md](mcp.md).

## Checking a module from a shell

```bash
gsurf --list-modules                                   # the registry, alphabetical
ls "${GSURF_MODULE_PATH:-/usr/local/lib64/gsurf/modules}"   # the .so files found
gsurfctl modules                                       # loaded modules: active or off (running gsurf)
```

A module that is listed but not loaded is missing its `.so` (check `GSURF_MODULE_PATH`, or the binary's `modules/` directory in a source tree). `mcp` exists only in `MCP=1` builds.
