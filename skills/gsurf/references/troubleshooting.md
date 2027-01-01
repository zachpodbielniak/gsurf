# Troubleshooting

Start with evidence: gsurf logs to stderr. `G_MESSAGES_DEBUG=all gsurf … 2>&1 | tee /tmp/gsurf.log` shows debug lines too (wmux restore mismatches, module activation). For a crash: `coredumpctl list gsurf`, `coredumpctl info <pid>` (the `/lql` skill can query coredumps).

## Configuration has no effect

| Symptom | Cause | Fix |
|---|---|---|
| A module is on although the config leaves it out | since 0.8.0 `modules:` merges per key: a module the built-in defaults enable stays on unless a file says `enabled: false` (before 0.8.0 a `modules:` block replaced the built-in one) | set `modules.NAME.enabled: false` (C: `config->modules.NAME.enabled = FALSE;`) |
| A key in a module section does nothing | misspelt or not an option (since 0.8.0 reported: `gsurf: config: modules.NAME.KEY: unknown option`), a value of the wrong type (reported and ignored), or the module is off | read stderr; `gsurfctl modules`; `gsurfctl config modules.NAME` |
| A `keybinds:` entry does nothing | a module or keymap profile consumed the key first; or the value is no action and no registered command (since 0.8.1 reported on stderr when pressed: `gsurf: key 'K' -> '...': ... is not a command or an action`) | read stderr; check the name against `gsurfctl actions` / M-x; press `?` to see who owns the key |
| `config.c` changes ignored | compile failed (`C config '<path>': …` on stderr), no `gcc`, `--no-c-config`, or headers not found on an installed gsurf | fix the error; add `#define CRISPY_PARAMS "-I/usr/include/gsurf"` for installed headers |
| Root `search_engines:` / `uri_params:` / `site_styles:` / `cert_pins:` ignored | only the `modules.<name>` sections are read | move them under `modules:` |
| `storage.download_dir` ignored | not read by the core | `modules.downloads.dir` |
| Setting applied after a restart only | settings and module options are read at startup | restart, or `gsurfctl action config-reload` for the keymap, `webkit:` and spell checking; for one run, `gsurfctl module NAME on|off` toggles a module |

## Keys

- **`C-l` does not open the address bar**: wmux binds `C-h/j/k/l` in its root table. Use `o`, or set `root_bindings: {"C-l": ""}` (and move pane navigation to `M-h/j/k/l`).
- **A web editor never sees `Ctrl+h` / `Ctrl+b`**: wmux's root table or prefix takes them. `C-b C-b` sends one `C-b`; unbind the root key.
- **Two modules bind one key**: the defaults collide in a few places: `session.key_save` and `toggles.keys.javascript` are both `Ctrl+Shift+s`; `tabs.key_reopen` and a `toggles` `strict_tls` entry share `Ctrl+Shift+t` (the latter does nothing anyway). The module that runs first (lower priority number) wins. Rebind one.
- **Bare letters typed into a page trigger commands**: the field is inside a closed shadow root that the focus tracker cannot see. Press `i` first (INSERT), `Escape` to leave.
- **`Ctrl+Shift+period` binding never fires**: write it as GDK reports it, or let the normaliser do it: `Ctrl+Shift+.`, `Ctrl+Shift+period` and `Ctrl+Shift+greater` are the same binding. Without `Shift`, `Ctrl+.` is the unshifted key.
- **Kiosk mode refuses an action**: by design (`gsurf --kiosk`): URL entry, new views, popups, the inspector and the context menu are off whatever is bound. gsurfctl exits 4.
- **Remove a PWA launcher** (`gsurf --pwa` installs them): `gsurf --list-pwa` shows each one with an ID, name, scope and URL; `gsurf --uninstall-pwa ID` removes it (to the trash where possible). System-wide launchers need `sudo`; a name shared by two apps is refused, so use the ID. A PWA logged out on every launch is in a temporary container (its URL matches no `containers` host rule with `new_tab: temporary`): add a rule, or reinstall with `--pwa-container ID` to pin it.
- **PWA launcher shows the gsurf icon** instead of the site's: the favicon fetch at `--pwa` time failed (it prints a warning naming each candidate tried; an icon behind a login redirects to the login page and is skipped). Retry with `gsurf --pwa-refresh-favicon ID[,ID...]` or `gsurf --pwa-refresh-favicons`; icons live in `~/.local/share/gsurf/pwa-icons/`. `--pwa-no-favicon` installs without fetching.

## gsurfctl

| Exit / message | Meaning | Check |
|---|---|---|
| 3, no instance | no live gsurf with a control socket for this user | `gsurfctl list`; is gsurf running as this user with the same `$XDG_RUNTIME_DIR`? (`sudo`, distrobox and SSH sessions can differ) |
| 3 with gsurf running | `control.enabled: false`, an embedder that did not start `GsurfControlServer`, or an older gsurf without the control socket (before 0.5.0) | `gsurf --version`; enable `control:`; use `-S PATH` |
| 3 with `-i NAME` | no `<name>.sock` link: the instance has no `control.name` | `gsurfctl list` shows names and pids |
| 2 | usage error | `gsurfctl help CMD` |
| 5 | timed out (0.12.0) | `wait`: the condition never held, see the message; else raise `-T` |
| 4 | refused by kiosk mode | expected in `--kiosk` |
| 1 with "enable the wmux module" / "tabs module" / "modal module" | the feature's module is off | enable it in the config and restart |

## Builds

- **GTK4 build: `Package webkitgtk-6.0 was not found`**: `webkitgtk6.0-devel` (and `javascriptcoregtk6.0-devel`) are not in the image. Tell the user to layer them into the image build; do not install on the host.
- **`gdk/gdkkeysyms.h` cannot be included directly** (GTK 4.24): include `<gdk/gdk.h>`.
- **`LRG_BACKEND=1 needs a libregnum checkout`**: it is not a submodule; `git clone --recursive https://gitlab.com/copyleft-games/libregnum ../libregnum`, or `LRG_DIR=<a recursively checked-out libregnum>`.
- **`upload-pack: not our ref` during submodule update**: a nested submodule commit was never pushed; tell the user.
- **A warning appears in only one backend**: build both (`GTK_BACKEND=gtk4` builds into `build/release-gtk4`); zero warnings is required on each.
- **Stale objects after switching flags**: should not happen (`.build-flags` stamp); `make clean-all` if a tree was copied by hand.

## The 3D tab space (`--lrg=3d`)

| Symptom | Cause | Fix |
|---|---|---|
| `--lrg=3d needs a build with the libregnum scene` | `LRG_3D=0` build | `make LRG_BACKEND=1` (`LRG_3D=1` is the default) |
| `--lrg requested but this build has no libregnum backend` | no `LRG_BACKEND=1` | rebuild with it (GTK3 only: the LRG engine has no GTK4 path) |
| `gsurf --lrg 3d URL` opens flat and loads `3d` | the optional value needs `=` | `--lrg=3d` |
| Opens flat with `reading` in the bottom-right status line | a lone tab starts in reading mode | open a second tab or `Alt+Shift+r`; `lrg.reading-single-tab: false` |
| `unknown 3D arrangement '...'` warning | a token that is not an environment counts as an arrangement | fix the spelling; the scene uses `carousel` |
| `Alt+Shift+...` keys type into the page | not a 3D window: the `lrg-*` actions report "not handled" there | `gsurfctl 3d` says `this window is not a 3D scene` |
| `Ctrl+click` on a link flies instead of opening a tab | `Ctrl+left` is the 3D fly gesture | middle-click links in 3D |
| `lrg.focus` / `lrg.pin` answer -32001 for a new tab | no first frame yet, so no panel | retry after the page paints |
| The camera no longer re-aims as tabs open | you moved it | `Alt+Shift+c` or pick an arrangement |
| Pins, bookmarks gone after restart | not persisted (by design for now) | save `gsurfctl -j 3d` `.pinned` and replay with `3d-pin --placement` in the same run |
| Compile errors about `lrg_3d_surface_*` | `LRG_DIR` older than libregnum 0.8.2 | update that checkout |

## Tests

- **`test-gui: xvfb-run not found; skipping`**: provide an `xvfb-run` (package `xorg-x11-server-Xvfb`) or a wrapper of that name (see [building.md](building.md)). A skip is not a pass.
- **WebKitGTK 6 GUI test aborts with "failed to receive credentials" or a bubblewrap `Not a directory`**: the test binary was run by absolute path; run it relative to the repo root as `make test-gui` does.
- **Rare GTK4 abort "Duplicate call to gdk_frame_timings_presented()" under headless mutter**: environment flake; rerun once, and report it if it repeats.
- **A test fails only under `ASAN=1`**: a real leak or use-after-free; fix it.

## Runtime

- **Logged out of every site at each start**: `modules.containers` is enabled with `new_tab: temporary` (the default when the module is on), so tabs start in throwaway containers. Use `new_tab: default` or assign the site to a persistent container.
- **A tab switched container and its id changed**: a view cannot change session; host assignment and `reopen` create a new view. Re-read ids with `gsurfctl tabs`.
- **A popup or OAuth window is in the "wrong" container**: popups always share the opener's container (WebKit requirement).
- **Blank window and GTK criticals on FreeBSD**: GVfs breaks WebKit there; gsurf sets `GIO_USE_VFS=local` unless `GSURF_GVFS=1`.
- **`1.blob` files in the launch directory**: only gsurf older than the runtime-directory change wrote them; current gsurf runs in `$XDG_RUNTIME_DIR/gsurf/<pid>-XXXXXX`. Upgrade.
- **MCP client cannot connect**: the module needs an `MCP=1` build, `modules.mcp.enabled: true`, the tool enabled under `tools:`, and the socket printed at activation (`$XDG_RUNTIME_DIR/gsurf-mcp-<pid or name>.sock`).
- **`RangeError: invalid language tag: C`** (Intl; Forgejo's `webcomponents.js`): gsurf before 0.5.8 under `LANG=C.UTF-8` let WebKit report navigator.language `C`. 0.5.8+ uses `en-US` there; `browser.languages: [en-US, de]` sets the list (navigator.language + Accept-Language).
- **Adblock lists missing**: `make adblock-lists` downloads them into `~/.config/gsurf/adblock/` (network access; ask first). Missing list files warn and are skipped.
- **Card data refused by autofill**: the profile file must be a regular 0600 file owned by the user; the warning never prints the value. Do not open the file.
- **`A web page may only open the standard port` / `may not open the local or private host`** on a `gopher://`/`gemini://` page (since 0.11.3): the address came from a web page, not from you. Open it yourself (`gsurfctl open URI`, or Enter in the address bar). `Gopher+ form answers are only sent by submitting the form`: an address with ASK data never sends it; open the form and submit it.
