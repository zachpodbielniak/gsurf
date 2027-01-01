# Keymap profiles and key sequences

Source: `docs/keymap.org` (since 0.7.0). Profiles bind key *sequences* (`C-x C-f`, `SPC b b`, `M-x`) to commands, on top of the single-key `keybinds:` table and the module keys, which keep working.

## Profiles

| Profile | Style |
|---|---|
| `default` | gsurf's own keys, nothing added (the profile when none is chosen) |
| `vim` | modal on; adds `:` (M-x), `o`/`O` find-file, `b`/`B` buffers, `x`/`X`, `J`/`K`, `y y`, `Z Z`; since 0.9.0 `g ?` describe-bindings, `g H` history, `g d` downloads, `g m` mute, `g r` reader, `g s` view-source; also `p` paste-url, `/` find, `[ b` / `] b`, `C-g` edit-in-editor (0.10.0), `g S` site-settings, `g U` userscripts, `g M` userscript-menu (0.11.0) |
| `doom` | modal on (evil motions); Emacs chords everywhere (`C-x C-f`, `C-x C-s`, `C-x b`, `C-x C-b`, `C-x k`, `C-x C-p` print-pdf, `C-x C-P` print, `M-x`, `C-g`); `SPC` leader and `SPC m` local leader in NORMAL, `M-SPC` / `M-SPC m` everywhere (Doom's own: `SPC b d`/`SPC b k` close the tab, `SPC h b b` describe-bindings (searchable, 0.9.0; `SPC h k` the overlay), `SPC h r r` config-reload); 0.9.0: `SPC s h` history, `SPC o d` downloads, `SPC t m` mute, `SPC t s` spell, `SPC t r` reader, `SPC m v` source, plus every emacs `C-x` chord; `SPC b z` tab-discard-others, `SPC o h` history-list, `SPC o D` downloads-open-dir, `SPC m c`/`SPC m C` containers; 0.11.0: `SPC t S` site-settings, `SPC t J`/`SPC t I` JavaScript/images for this site, `SPC o S` every site, `SPC u s/m/n/i/u/r` user scripts; wmux keeps `C-b` and `C-h/j/k/l` |
| `emacs` | no vim keys (`modal.normal_keys: false`, hints on `M-j`); the same chords plus `C-x 2/3/0/1/o`, `C-x 5 2/0/o`, `C-x r m/b`; `C-n/C-p/C-v/M-v/M-</M->/C-s/C-r/l/r/g` when not typing; 0.9.0: `C-h b` describe-bindings, `C-x t ...` tabs, `C-x x h/m/$/r/v` history, mute, spell, reader, source, `C-x d` downloads, eww's `H`/`R`/`v`; `C-x x z` tab-discard-others; 0.11.0: `C-x x S/J/L` site settings, `C-x u s/m/n/i/u/r` user scripts (both in doom too); wmux prefix `C-z`, root `C-h/j/k/l` unbound |

In doom and emacs `C-c` is a prefix (`C-c '` edit-in-editor) listed under `global.passthrough`: pressed alone it still copies in the page (0.10.0). `C-x C-w` is `container-reopen-next` while the containers module runs.

`gsurfctl keymap` lists them and the active one's sequences; `gsurfctl keymap show doom` lists another's.

## Notation

Emacs style, which is also the canonical spelling: `C-` Ctrl, `M-` Alt, `S-` Shift, `s-` Super, in that order. A letter's case is its Shift (`G`, `C-P` = Ctrl+Shift+p). Printable keys are the character typed (`:`, `<`, `+`, `]`; `M-<` is Alt+Shift+comma). Named: `SPC`, `TAB`, `RET`, `ESC`, `DEL`, GDK names (`Left`, `F5`). `Ctrl+Shift+p`, `<f5>`, `colon` are accepted too. A sequence is keys separated by spaces; quote it in YAML.

## States

- `global`: always, also in a focused field; a sequence must start with Ctrl, Alt or Super then.
- `normal`: only while not typing (modal NORMAL, or no focused field without modal).
- `leader`: under `leader.key` in normal, under `leader.alt_key` everywhere; bindings are written relative to the key (`"b b"` = `SPC b b`).
- `localleader`: the same under `localleader.key`; `sites:` adds bindings for hosts matching a regex.

While a prefix waits, the minibuffer's status line shows the keys so far and a grid every continuation with what it does (which-key; `keymap.which_key_delay`, default 0 ms, -1 never). `C-g` / `ESC` cancel (`Quit`); an unbound key ends it (`C-x C-z is undefined`). The profile sees keys before wmux and modal but only takes keys it binds.

## Config

```yaml
keymap:
  profile: doom
  which_key_delay: 0
  profiles:
    doom:
      global:
        "C-c g": "open https://github.com"
        "C-x C-p": ""
      leader:
        labels: { "o g": "+git" }
        bindings:
          "o g h": { command: "open https://github.com", label: "GitHub" }
      localleader:
        sites:
          - match: '(^|\.)github\.com$'
            bindings: { "p": "open https://github.com/pulls" }
    mine:
      inherit: doom
      description: "doom with wmux on C-a"
      modules:
        wmux: { prefix: C-a }
```

- Overrides lay over the profile binding by binding; `""` unbinds. A `{label: ...}` without `command` only names the sequence (0.11.2; before, it unbound it).
- `modules.NAME.enabled` switches any module while the profile is active; `modules.modal.{normal_keys,start_mode}` and `modules.wmux.{prefix,bindings,root_bindings,repeatable}` change those modules' keys; `modules.containers.bindings` adds sequences while containers runs.
- C config: `gsurf_config_set_keymap_profile(config, "doom")`; `gsurf_keymap_manager_bind(gsurf_keymap_manager_get_default(), "doom", "leader", "o g", "open https://gitlab.com", NULL)`.

## Commands a binding runs

An action name (`find-file`, `switch-buffer`, `list-buffers`, `kill-buffer`, `save-page`, `print-pdf`, `print`, `execute-command`, `keyboard-quit`, `next-buffer`, `previous-buffer`, `keymap-profile-next`, or any older one), or a command with arguments: `open URL`, `tab-open URL`, `layout-command CMD` (wmux), `keymap-profile NAME`, `toggle-setting NAME`, `js CODE`, `inspector`, `tab-mute-toggle` (`Ctrl+Alt+m`) and `spell-check-toggle` (0.9.0; no key in `default`), `edit-in-editor` (0.10.0: the focused text field in `$EDITOR`), and module ones (`bookmark-add`, `bookmark-open`, `play-external`). Modules add more with `gsurf_module_manager_register_command()`.

## The minibuffer

`save-page`/`print-pdf` (since 0.11.3: `RET` writes the name as typed, `C-n` or `TAB` picks a listed file; an existing file asks `overwrite it?`, `y RET` replaces it, plain `RET` does not), `find-file` (paths complete as file names, other input opens or searches, history follows), `switch-buffer` (every tab, any window, wmux windows too), `kill-buffer`, `list-buffers` (ibuffer: `d` mark, `u` unmark, `x` kill, `RET` switch, `q`), `execute-command` (M-x; asks for a command's argument), `save-page` (MHTML), `print-pdf` (no dialog), `print` (dialog). Prompt keys: type, `TAB` complete, `C-j`/`C-k` (or `C-n`/`C-p`) move, `RET` the selection, `M-RET` the input as typed, `C-g` quit, Emacs editing keys (`C-a C-e C-K C-u C-w C-y`; `C-K` = kill to end). Matching is fuzzy (fzf-style: characters in order, word starts and runs score higher, matched characters highlighted) and orderless (space-separated terms in any order); file names match after the last `/` (`~/dl` → `~/Downloads/`); `TAB` with no common prefix inserts the selection. `gsurfctl call minibuffer.get` shows its state. Source: `docs/minibuffer.org`.

## At run time

- `gsurfctl keymap emacs`; `gsurfctl keymap bind doom normal '] t' next-buffer`; `gsurfctl keymap press 'C-x b'`.
- Control: `keymap.get`, `keymap.set_profile`, `keymap.bind`, `keymap.unbind`, `keymap.press`; events topic `keymap` (`keymap.profile`, `keymap.pending`, `keymap.message`). `action.run` takes command lines.
- MCP: `get_keymap`, `set_keymap_profile`, `press_keys` (off by default in `tools:`).
- Embedders: `gsurf_keymap_manager_set_use_user_config(km, FALSE)` ignores the user's `keymap:`; `gsurf_keymap_manager_load_profiles_from_data()` adds profiles; feed keys with `gsurf_keymap_manager_feed_key()` before `gsurf_module_manager_dispatch_key_event()`.

## Reloading the config

`config-reload` (doom `SPC h r r`, `gsurfctl action config-reload`, M-x) re-reads the YAML and C config; when all load it applies the keymap (profile, profiles, keybinds), the `webkit:` settings to every open tab, homepage/new-tab/user agent/default zoom/languages, `editor:`, `sites:`, spell checking (every web context) and `modules:` options for modules that read lazily. Startup-only values (window, storage, network, TLS, control socket, module on/off) need a restart. A load error changes nothing and shows `Config not reloaded: …` in the echo area. Embedders: `gsurf_config_reload_from()` + `GsurfConfig::reloaded`.
