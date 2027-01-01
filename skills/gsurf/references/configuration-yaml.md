# YAML configuration

Sources: `docs/configuration.org`, `data/default-config.yaml` (the built-in defaults, printed by `gsurf --generate-yaml-config`), `data/sensible-config.yaml` (a curated daily-driver setup), `src/config/gsurf-config.c` (what the core reads).

## Files and order

1. Built-in defaults: the embedded `data/default-config.yaml`.
2. The user file: `-c PATH`, else `$XDG_CONFIG_HOME/gsurf/config.yaml`, else `/etc/gsurf/config.yaml` (the first one found; only one is read).
3. `$XDG_CONFIG_HOME/gsurf/config.c` (or `--c-config PATH`, `$GSURF_CONFIG_C`), compiled and run: see [configuration-c.md](configuration-c.md).

`--no-yaml-config`, or `ignore_yaml: true` at the root of a document, skips that YAML. Note that `--no-yaml-config` also skips the built-in default YAML, so every module is off unless a C config enables it.

## How files merge

Every section merges key by key over the earlier files, `modules:` included (since 0.8.0; before, a `modules:` block replaced the built-in one). A user `config.yaml` with only

```yaml
modules:
  tabs:
    sidebar: true
```

changes that one option: `tabs` stays enabled, and modal, chromebar, search_engines and the rest keep the built-in settings. Therefore:

- A short file with only the changes is enough. Leaving a module out does not turn it off: set `enabled: false`.
- A module that is off by default needs `enabled: true` in its section.
- Lists and maps (`hosts`, `engines`, `bindings`, `rules`) are replaced as a whole: repeat the entries to keep.
- An unknown option or a wrong type under a built-in module is reported on stderr and ignored. The section of a module gsurf does not ship is not merged: it comes from the last file that has a `modules:` key.

## Command line

| Option | Effect |
|---|---|
| `-c`, `--config PATH` / `--c-config PATH` | this YAML / C config instead of the user's |
| `--no-yaml-config`, `--no-c-config`, `--no-modules` | skip them |
| `--generate-yaml-config`, `--generate-c-config`, `--list-modules`, `-v`/`--version` | print and exit |
| `-f`, `--fullscreen`; `--kiosk` | start fullscreen; no chrome, URL entry or new views |
| `--container ID` | open the startup page in this container (id, name, `temporary`, `default`) |
| `--pwa URI` [`--pwa-name NAME`, `--pwa-container ID`, `--pwa-no-favicon`] | install a kiosk desktop app and exit |
| `--list-pwa`, `--uninstall-pwa ID`, `--pwa-refresh-favicons`, `--pwa-refresh-favicon ID[,ID]` | manage installed PWAs and exit |
| `--lrg[=2d\|3d[:ARRANGEMENT][:ENVIRONMENT]]` | the libregnum backend (`LRG_BACKEND=1` builds) |

## Core sections (read by libgsurf)

| Section | Keys |
|---|---|
| `keymap` | `profile` (`default`, `vim`, `doom`, `emacs`, user ones), `which_key_delay` (0 ms; -1 never), `profiles` (per-profile changes, new profiles): see [keymap-profiles.md](keymap-profiles.md) |
| `browser` | `homepage` (startup URI when none is given), `new_view_uri` (new tabs), `default_zoom` (1.0; every new tab starts at it and `zoom-reset` returns to it, 0.11.2), `remember_zoom` (true: each site's zoom survives restarts, kept in `<data_dir>/site-zoom.yaml`; memory only when ephemeral; since 0.6.2), `smooth_scroll` (no effect: use `webkit.smooth_scrolling`), `fullscreen_on_start`, `languages` (`[en-US, de]`: navigator.language + Accept-Language; empty = the locale's, en-US under `C`), `spell_check` (true: spell-check page fields; M-x `spell-check-toggle` flips every tab; 0.9.0), `spell_languages` (dictionaries as tags or names, `[en-GB, de_DE]`; empty = from `languages`; needs `hunspell-<lang>` installed), `sandbox` (true: web processes run in WebKit's bubblewrap sandbox, or without where it cannot start, 0.11.6; false only affects GTK3, GTK4 is always sandboxed; read at start; 0.10.0) |
| `user_agent` | root string; `""` = the engine default |
| `editor` | `command` (`""` = `$VISUAL`, then `$EDITOR`; split like a shell quotes, never run by one; must wait: `emacsclient -c`, `gvim -f`), `terminal` (`""` = `$TERMINAL -e`, else gst -e, foot, kitty, alacritty -e, wezterm, gnome-terminal --wait, xterm -e, xdg-terminal-exec): the external editor of M-x `edit-in-editor` (0.10.0; an editor failing within 2 s reruns in the terminal) |
| `webkit` | `javascript`, `images`, `webgl` (false), `webaudio`, `media`, `media_stream` (false), `webrtc` (false), `plugins`, `smooth_scrolling`, `caret_browsing`, `dns_prefetch` (false), `hyperlink_auditing` (false; not applied on GTK3), `site_quirks`, `developer_extras` (false), `default_font_size` (16), `default_monospace_font_size` (13), `default_charset` (`UTF-8`), `javascript_can_open_windows` (false), `javascript_can_access_clipboard` (false) |
| `tls` | `strict` (true: reject invalid certificates) |
| `storage` | `cache_dir`, `data_dir`, `cookie_jar` (`~/.local/share/gsurf/cookies.sqlite`), `enable_disk_cache`; `~/` is expanded |
| `network` | `proxy: { mode: default\|none\|custom, uri: "socks5://127.0.0.1:9050" }`, `do_not_track` (enforced only by the hardening module) |
| `window` | `title` (until a page sets one), `geometry` (`WIDTHxHEIGHT`, both > 0; anything else is ignored silently) |
| `control` | `enabled` (true: open the control socket `gsurfctl` uses), `name` (an instance name for `gsurfctl -i NAME`): see [control-protocol.md](control-protocol.md) |
| `lrg` | `arrangement`, `environment`, `background-fps` (4), `history-depth` (8), `reading-single-tab` (true): the `--lrg=3d` scene, see [keybindings-and-modes.md](keybindings-and-modes.md) |
| `keybinds`, `mousebinds` | `"Mods+Key": action`: see [keybindings-and-modes.md](keybindings-and-modes.md) |
| `sites` | per-site settings (0.11.0): `"*.example.org": { javascript: false, images: false, zoom: 1.25, dark_mode: on, autoplay: deny, muted: true, reader: true, reader_theme: sepia, user_agent: firefox, notifications: deny, geolocation: allow }`; a key is a host or `*.domain` (the domain and its subdomains), the most specific wins per key; documents merge per key (null removes). The user's runtime choices (`M-x site-settings`, `gsurfctl site`) live in `<data_dir>/site-settings.yaml` and beat this; this beats `uri_params`, `useragent`, `media.sites`, `dark_mode.sites` and the permission policies. They follow links and redirects too (0.11.3): a page gets its own site's settings before its first script; only the first request of a followed link still has the previous page's user agent. gsurf's `docs/site-settings.org` |
| `modules` | one mapping per module: see [modules-catalog.md](modules-catalog.md) |
| `ignore_yaml` | root boolean: skip this document |

`webkit.webrtc: true` also enables media streams (WebKit needs both). Relative paths resolve against the directory gsurf was launched from, not its runtime working directory.

**Not read by the core** although the default file lists them: `storage.download_dir` (use `modules.downloads.dir`), `window.show_in_title`, and the root sections `search_engines:`, `uri_params:`, `site_styles:`, `cert_pins:` (use `modules.search_engines`, `modules.uri_params`, `modules.site_styles`, `modules.cert_manager.pins`). Unknown core keys are ignored without a warning, so a typo silently does nothing (under `modules:` and `keymap:` they are reported). A bad *value* of a core key is reported and the default kept (since 0.11.3): booleans accept `true`/`false`, `yes`/`no`, `on`/`off`, `1`/`0`; numbers are plain (`16`, not `16px`).

## Editing workflow

1. Read the current file (`~/.config/gsurf/config.yaml`) and check for `config.c` next to it: if it exists, the C config runs last and wins; edit that instead.
2. Make the smallest change inside the existing structure. Keep comments.
3. Check that it parses and the modules do not warn:
   ```bash
   yq '.' ~/.config/gsurf/config.yaml > /dev/null
   timeout 10 gsurf --config ~/.config/gsurf/config.yaml about:blank 2>&1 | grep -iE 'warn|crit'
   ```
   The second command opens a window for a moment; skip it if the user is mid-session and say so.
4. Restart gsurf, or run `gsurfctl action config-reload` for keys, `webkit:` and spell checking ([keymap-profiles.md](keymap-profiles.md)). Most other settings are read once; `gsurfctl config KEY` on a running instance shows the value it uses.

## Common tasks

Search engines (keep `default` pointing at an engine that has a `url`):

```yaml
modules:
  search_engines:
    enabled: true
    default: ddg
    default_is_search: true
    engines:
      ddg:  { prefix: "d ", url: "https://duckduckgo.com/?q=%s" }
      wiki: { prefix: "w ", url: "https://en.wikipedia.org/w/index.php?search=%s" }
      gl:   { prefix: "gl ", url: "https://gitlab.com/search?search=%s" }
```

Privacy baseline (adblock lists from `make adblock-lists`, hardening, a stricter cookie policy):

```yaml
network:
  do_not_track: true
modules:
  adblock:
    enabled: true
    filter_lists:
      - "~/.config/gsurf/adblock/easylist.txt"
      - "~/.config/gsurf/adblock/easyprivacy.txt"
      - { path: "~/.config/gsurf/adblock/ublock-filters.txt", trusted: true }
    whitelist: []
  hardening:
    enabled: true
    https_only: true
    third_party_cookies: block
    exempt:
      - match: '^(localhost|127\.0\.0\.1)$'
        skip: [https_only]
  cookie_policy:
    enabled: true
    policy: no-third-party
```

Dark mode with per-site rules:

```yaml
modules:
  dark_mode:
    enabled: true
    mode: filter
    brightness: 95
    sites:
      - match: '(^|\.)github\.com$'
        mode: native
      - match: '(^|\.)example\.org$'
        mode: "off"
```

Reader mode themed Catppuccin Mocha (it binds no key: bind the commands `reader-toggle` and `reader-theme-next` in a keymap profile, or run them from `M-x` or `gsurfctl call action.run '{"name":"reader-toggle"}'`):

```yaml
modules:
  reader:
    enabled: true
    theme: catppuccin-mocha
```

Quote `"off"`, `"on"`, `"yes"` and `"no"` when they are string values; YAML would read them as booleans.

## Generated starting points

```bash
gsurf --generate-yaml-config > ~/.config/gsurf/config.yaml   # defaults, all comments
gsurf --generate-c-config    > ~/.config/gsurf/config.c      # C skeleton
```

`data/sensible-config.yaml` in the source tree is a privacy-leaning full config (modal, tree tabs, adblock hosts file, dark mode, history, downloads) to copy from.
