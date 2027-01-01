# Keybindings, actions and vim modes

Source: `docs/keybindings.org`. Key *sequences* (`C-x C-f`, `SPC b b`) and the vim/doom/emacs profiles (0.7.0) are in [keymap-profiles.md](keymap-profiles.md); everything here keeps working under any profile. Key strings are used by the core `keybinds:` / `mousebinds:` tables and by every module `key_*` option. wmux has its own tmux notation ([wmux.md](wmux.md)).

## Key syntax

- `[Mods+]Key`, where `Key` is a GDK keyval name (`r`, `slash`, `Return`, `Page_Up`, `F11`, `question`) and the modifiers are `Ctrl` (`Control`), `Alt` (`Mod1`), `Shift`, `Super` (`Logo`, `Mod4`). Order and case of modifiers are normalised.
- A letter's case is Shift: `N`, `Shift+n` and `Shift+N` are one key; `o` never fires for Shift+o.
- Shifted punctuation is its shifted keysym: with `Shift`, `period`/`.` becomes `greater`, `bracketleft`/`[` becomes `braceleft`, `slash` → `question`, `semicolon` → `colon`, `apostrophe` → `quotedbl`, `bracketright` → `braceright`, `minus` → `underscore`, `equal` → `plus`, `grave` → `asciitilde`, `backslash` → `bar`, `comma` → `less`. So `Ctrl+Shift+.` = `Ctrl+Shift+period` = `Ctrl+Shift+greater`.
- `+` separates modifiers: write a literal plus as `plus` (`Ctrl+plus`; `Ctrl++` works too since 0.11.2).
- Shift+Tab (`ISO_Left_Tab`) matches `Shift+Tab`.
- Mouse: `[Mods+]ButtonN`, capital B (`Button2` middle, `Button8`/`Button9` thumb buttons, `Ctrl+Button1`). Wheel = `Button4` up, `Button5` down, `Button6`/`Button7` left/right; one press per notch, applies to the tab under the pointer, consumes the scroll. Defaults: `Ctrl+Button4` zoom-in, `Ctrl+Button5` zoom-out (GTK3, GTK4, `--lrg=2d`; 3D keeps Ctrl+wheel for the camera).
- `none` as the action removes a default binding (`"Ctrl+Button4": none`).

## Core table

```yaml
keybinds:
  "Ctrl+r": reload
  "Ctrl+Shift+r": reload-nocache
  "Escape": stop
  "Alt+Left": back
  "Alt+Right": forward
  "Ctrl+plus": zoom-in
  "Ctrl+minus": zoom-out
  "Ctrl+0": zoom-reset
  "Ctrl+f": find
  "Ctrl+g": find-next
  "Ctrl+Shift+g": find-prev
  "F11": toggle-fullscreen
  "Ctrl+q": quit
  "question": show-keybinds
  "F1": describe-bindings                # from here to media-stop: commands, not actions
  "Ctrl+h": history
  "Ctrl+Shift+y": downloads
  "Ctrl+Alt+m": tab-mute-toggle
  "Ctrl+Alt+r": reader-toggle            # needs the reader module (off by default)
  "Ctrl+u": view-source
  "XF86AudioPlay": media-play-pause      # XF86AudioPause too
  "XF86AudioNext": media-next
  "XF86AudioPrev": media-previous
  "XF86AudioStop": media-stop
  "o": open-prompt
  "Ctrl+l": open-prompt
  "Ctrl+e": scroll-down
  "Ctrl+y": scroll-up
  "Alt+Shift+a": lrg-cycle-arrangement   # the lrg-* keys act only in --lrg=3d; elsewhere they reach the page
  "Alt+Shift+e": lrg-cycle-environment
  "Alt+Shift+r": lrg-reading
  "Alt+Shift+h": lrg-history
  "Alt+Shift+f": lrg-focus
  "Alt+Shift+p": lrg-pin
  "Alt+Shift+u": lrg-unpin-all
  "Alt+Shift+c": lrg-camera-reset
  "Alt+Shift+o": lrg-overview
  "Alt+Shift+Left": lrg-orbit-left
  "Alt+Shift+Right": lrg-orbit-right
  "Alt+Shift+Up": lrg-orbit-up
  "Alt+Shift+Down": lrg-orbit-down
  "Alt+Shift+z": lrg-zoom-in
  "Alt+Shift+x": lrg-zoom-out
mousebinds:
  "Button8": back
  "Button9": forward
  "Ctrl+Button1": open-new-view-background
  "Button2": open-new-view-background
  "Ctrl+Button4": zoom-in        # Ctrl+wheel up
  "Ctrl+Button5": zoom-out       # Ctrl+wheel down
```

The YAML `keybinds:` map is merged over the defaults; `none` (or `""`) removes a default binding. **A value that is not an action's name is a command line** (0.8.1): `"Ctrl+y": "open https://example.org"`, `"Ctrl+j": "js ..."`, `"Ctrl+k": "layout-command split-window -h"`, or a command a C config registered; it runs when the key is pressed, and an unknown command (or a misspelt action) is reported on stderr then. `mousebinds:` works the same. In C: `gsurf_config_set_keybind(config, "Ctrl+q", GSURF_ACTION_NONE)` removes a binding, `gsurf_config_set_keybind_command(config, key, "open ...")` binds a command line, and `gsurf_config_bind_key_func(config, key, "name", "description", func, data, destroy)` / `gsurf_config_bind_mouse_func()` bind a key or button to the config's own C function ([configuration-c.md](configuration-c.md)).

## Actions

Action names accept `-` or `_` (`reload-nocache` = `reload_nocache`). The C enum is `GSURF_ACTION_` + upper case (`GSURF_ACTION_RELOAD_NOCACHE`).

| Group | Actions |
|---|---|
| Navigation | `back`, `forward`, `reload`, `reload-nocache`, `stop`, `home`, `open-prompt`, `open-new-view`, `open-new-view-background` |
| Scrolling | `scroll-up`, `scroll-down`, `scroll-left`, `scroll-right`, `scroll-top`, `scroll-bottom`, `page-up`, `page-down`, `half-page-up`, `half-page-down` |
| Zoom, find | `zoom-in`, `zoom-out`, `zoom-reset`, `find`, `find-next`, `find-prev` |
| Tabs (tabs module) | `tab-new`, `tab-close`, `tab-next`, `tab-prev`, `tab-reopen`, `tab-sidebar-toggle`, `tab-tree-collapse`, `tab-move-up`, `tab-move-down` |
| Modes (modal) | `enter-normal-mode`, `enter-insert-mode`, `follow-hints`, `follow-hints-new-view` |
| Modules | `container-new-temp`, `container-reopen-next` (containers), `dark-mode-toggle`, `dark-mode-toggle-site` (dark_mode), `form-autofill` (form_autofill), `pane-split-right`, `pane-split-down` (wmux; no default key) |
| Minibuffer, buffers (0.7.0) | `find-file`, `find-file-new-tab`, `switch-buffer`, `list-buffers`, `kill-buffer`, `next-buffer`, `previous-buffer`, `save-page`, `print-pdf`, `print`, `execute-command`, `keyboard-quit` |
| Misc | `toggle-fullscreen`, `copy-url`, `paste-url`, `quit`, `show-keybinds`, `keymap-profile-next`, `config-reload` |
| Commands (0.9.0, bind by name) | `describe-bindings` (F1), `history` (Ctrl+h), `downloads` (Ctrl+Shift+y), `tab-mute-toggle` (Ctrl+Alt+m), `spell-check-toggle`, `reader-toggle` (Ctrl+Alt+r), `reader-theme-next`, `view-source` (Ctrl+u); 0.10.0 (mpris module): `media-play-pause` (XF86AudioPlay, XF86AudioPause), `media-next` (XF86AudioNext), `media-previous` (XF86AudioPrev), `media-stop` (XF86AudioStop) |
| Commands (0.10.0) | `edit-in-editor` (doom/emacs `C-c '`, vim `C-g`): the focused text field in `$EDITOR` (`editor.command`), written back with input/change events; the field gone: the clipboard |
| Other commands | `site-settings`, `site-settings-list`, `site-settings-reset`, `site-toggle-javascript`, `site-toggle-images` (0.11.0), the `userscripts` family (0.11.0), `tab-discard`, `tab-discard-others` (tab_discard, 0.10.0), `history-list`, `history-new-tab`, `downloads-open-dir`, `bookmark-add`, `bookmark-open`, `play-external`; with arguments: `open URL`, `tab-open URL`, `js CODE`, `toggle-setting NAME`, `layout-command CMD`, `keymap-profile NAME` |
| 3D (`--lrg=3d`) | `lrg-cycle-arrangement`, `lrg-cycle-environment`, `lrg-reading`, `lrg-history`, `lrg-focus`, `lrg-pin`, `lrg-unpin-all`, `lrg-camera-reset`, `lrg-overview`, `lrg-orbit-left`, `lrg-orbit-right`, `lrg-orbit-up`, `lrg-orbit-down`, `lrg-zoom-in`, `lrg-zoom-out` |

Actions with no built-in implementation (`open-prompt`, `find`, `tab-*`, `follow-hints`, the module rows) go to the module that owns the UI through `GsurfActionHandler`. With that module disabled the key does nothing and reaches the page. `gsurfctl actions` lists every name; `gsurfctl action NAME` runs one on the active view.

## Module keys that are on by default

`tabs` (above, plus the tree keys), `find_bar` (`/`, `n`, `N` while a search is up), `toggles` (`Ctrl+Shift+s` JavaScript, `Ctrl+Shift+m` images, `Ctrl+i` caret browsing, `Ctrl+Shift+w` WebGL), `cookie_policy` (`Ctrl+Shift+at`), `homepage` (`Ctrl+Home`), `chromebar` (`Ctrl+l`), `modal` (below). Off-by-default modules add `Ctrl+d` / `Ctrl+Shift+d` (bookmarks), `Ctrl+Alt+d` / `Ctrl+Alt+Shift+d` (dark_mode), `Ctrl+Alt+t` / `Ctrl+Alt+c` (containers), `Ctrl+Alt+f` (form_autofill), `Ctrl+Shift+i` (inspector), `Ctrl+m` (playexternal), `Ctrl+Shift+o` (omnibar), `Ctrl+Shift+p` (proxy_switch), `Ctrl+Shift+s` (session: clashes with toggles' JavaScript key). When two modules bind one key, the one with the lower priority number sees it first.

`?` opens a live overlay of every active binding (core table plus each active module's `GsurfKeybindProvider` list); `j`/`k` move, `q`/`?`/`Escape` close. Use it to check what a key does now.

## The modal module: NORMAL and INSERT

| Mode | Enter with | Keys |
|---|---|---|
| NORMAL (start) | `Escape`, `start_mode: normal` | bare letters are commands, except while a text field or the address bar has focus |
| INSERT | `i` / `a` (`insert_keys`), `enter-insert-mode` | every bare key goes to the page (web apps' own shortcuts) until `Escape` |

NORMAL keys: `h j k l` scroll, `d` / `u` half page, `g g` / `G` top / bottom, `H` / `L` back / forward, `r` reload, `g t` / `g T` next / previous tab, `g f` read the tab full-frame in `--lrg=3d` (toggle; elsewhere link hints), `f` link hints, `F` hint into a new tab, `g i` focus input. Since 0.8.1 the `g` sequences are keymap bindings (module layer), so a user's `g h` (keymap profile or `gsurf_keymap_manager_bind(km, "doom", "normal", "g h", "home", NULL)`) shares the `g` prefix with them; `g` + an unbound key is "undefined". `Escape` in INSERT returns to NORMAL and blurs the field. Focus is tracked in every frame and open shadow roots, so typing into a field never needs `i` first. Closed shadow roots are opaque: use `i`.

`gi` focuses the first text field: its keys are typing until it loses the focus (no sticky INSERT since 0.5.9).

Link hints: labels from `hint_chars` grow to 2-4 characters as targets increase; typing narrows, a unique match is clicked (`F` opens web links in a new view and clicks any other link, 0.11.3), `Escape` cancels; a click, a wheel notch, another tab or pane, a navigation or a crash also end them. Mode indicators (`-- INSERT --`) show in the chromebar and the wmux status line; tune them with `mode_indicator`, `mode_hide_normal` and the three `mode_*_color` keys in each module. Since 0.5.9 they show the mode in effect: `-- INSERT --` whenever a page field (clicked, autofocused, `gi`) or a chrome entry (address bar, find box) has the keys, `-- NORMAL --` as soon as it loses them, `-- FOLLOW --` while hints are up. `gsurfctl mode` reports the same, plus `typing`.

The mode is published on the module manager (`GsurfModuleManager:mode`, `mode-changed`); read it with `gsurfctl mode`, set it with `gsurfctl mode insert`, follow it with `gsurfctl watch mode`.

## The 3D tab space (`--lrg=3d`)

Source: `docs/lrg-3d.org`. `gsurf --lrg=3d[:ARRANGEMENT][:ENVIRONMENT] URL` (a `LRG_BACKEND=1` build; `=` is required) puts every tab of the window on a live panel in a libregnum 3D scene. Spec tokens are order-free, `:` or `,` separated; an environment id is the environment, anything else the arrangement.

- **Arrangements**: `carousel` (default; a ring, active tab in front, spins on tab switch), `grid` (a wall, one row band per named container), `free` (a loose row to drag panels about), `single-panel` (the first tab full-frame, not the active one), `stack` (a deck; history depth uses it). `per-window` is accepted but piles every tab on one plane. The cycle key steps carousel, grid, stack, free.
- **Environments**: `studio` (default), `sky`, `workshop`, `cockpit`, `void`. No post effects (libregnum's post processor is a stub).
- **Reading mode** (`Alt+Shift+r`): flies head-on to the active tab, then draws it with the flat, pixel-exact 2D path. A window that opens with one tab starts in it, and leaves it when a second tab opens.
- **History depth** (`Alt+Shift+h`): the active tab with its back list receding left and forward list right, as thumbnails (taken from the active page every 2 s; title cards until seen); click one to go there.
- **Refresh**: active tab every frame, visible background tabs at `lrg.background-fps` (half that when under 120 px tall), hidden tabs every 3 s.
- **Camera**: re-aims itself after an arrangement switch and when tabs come or go, until you move it; `Alt+Shift+c` resets, `Alt+Shift+o` shows every tab.

| Pointer | Effect |
|---|---|
| move, left/right click, wheel | go to the tab under the pointer at the page pixel hit; a left click on a background tab only makes it active |
| middle drag | orbit the room |
| middle click (no drag) | `Button2` mousebind (open link in background tab), else the page |
| `Ctrl+left` drag | look around in place |
| double click on a panel / `gf` | read that tab: re-snap head-on, full-frame, then pixel-exact (`gf` again backs out) |
| `Ctrl+click` / `Ctrl+double-click` | fly to that tab / read it |
| `Ctrl+middle` (or `Super+middle`) drag on a panel | move it; the drop pins it |
| `Ctrl+wheel` | dolly the camera |

`Ctrl+left` is a 3D gesture, so the default `Ctrl+Button1` mousebind does not fire in 3D (it does while reading flat). Pins and camera bookmarks last for the run only; nothing is saved in the session.

Config (a core section, merged key by key; shown in a text fence because it only matters under `--lrg=3d`):

```text
lrg:
  arrangement: carousel      # overridden by --lrg=3d:ID
  environment: studio        # overridden by --lrg=3d:ID
  background-fps: 4          # 0.2-60
  history-depth: 8           # entries per direction, 1-32
  reading-single-tab: true
```

C config: `config->lrg_arrangement`, `lrg_environment` (g_free before replacing), `lrg_background_fps`, `lrg_history_depth`, `lrg_reading_single_tab`. Scripting: `gsurfctl 3d*` ([gsurfctl.md](gsurfctl.md)), `lrg.*` methods and the `lrg` event topic ([control-protocol.md](control-protocol.md)).

## Kiosk mode

`gsurf --kiosk URL` refuses URL entry, URL paste, `home`, new views and popups, container and pane actions that open one, `find-file`, `save-page`, `print-pdf`, `execute-command` (M-x), `keymap-profile-next`, `config-reload`, the context menu and the inspector, whatever is bound. Through gsurfctl a refusal exits with status 4.

## Examples

Rebind the address bar and free `Ctrl+q`, YAML:

```yaml
keybinds:
  "Ctrl+Shift+l": open-prompt
  "Ctrl+q": stop
mousebinds:
  "Button2": open-new-view
```

The same in a C config:

```c
gsurf_config_set_keybind(config, "Ctrl+Shift+l", GSURF_ACTION_OPEN_PROMPT);
gsurf_config_set_keybind(config, "Ctrl+q", GSURF_ACTION_NONE);
gsurf_config_set_mousebind(config, "Button2", GSURF_ACTION_OPEN_NEW_VIEW);
```
