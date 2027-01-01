# Building and testing gsurf

Sources: `AGENTS.md`, `docs/quickstart.org`, `config.mk` (flags, `install-deps` package lists), `Makefile`, `rules.mk`.

## Get the tree

```bash
git clone --recursive "$GSURF_REMOTE" gsurf   # ask the user for the remote; most work starts from an existing checkout
git submodule update --init --recursive    # deps/yaml-glib, deps/crispy, deps/mcp-glib (libregnum is not a submodule: LRG_BACKEND=1 below)
```

Feature and fix work happens in a worktree under `trees/`: `git worktree add trees/<name> -b <type>/<name> master`.

## Fedora packages

The user's machines run an immutable Fedora image (Immutablue / Hyacinth Macaw). **List the missing packages so the user can layer them into the image build; never run `dnf install`, `sudo make install-deps` or `bootc usr-overlay` on the host without asking.** `make check-deps` reports what pkg-config cannot find for the chosen GTK backend (not the `MCP=1` or LRG extras).

| Build | Fedora packages |
|---|---|
| tools | `gcc`, `make`, `pkgconf-pkg-config` |
| core (always) | `glib2-devel`, `libyaml-devel`, `json-glib-devel`, `libsoup3-devel`, `gdk-pixbuf2-devel` (PWA favicons) |
| `GTK_BACKEND=gtk3` (default) | `gtk3-devel`, `webkit2gtk4.1-devel` |
| `GTK_BACKEND=gtk4` | `gtk4-devel`, `webkitgtk6.0-devel` (pulls `javascriptcoregtk6.0-devel`) |
| `BUILD_GIR=1` | `gobject-introspection-devel` |
| `MCP=1` | `libsoup3-devel`, `libdex-devel`, `libpng-devel` |
| `LRG_BACKEND=1` | `mesa-libGL-devel`, `libX11-devel`, `libXrandr-devel`, `libXinerama-devel`, `libXcursor-devel`, `libXi-devel`, `fontconfig-devel`, plus `wayland-devel`, `libxkbcommon-devel` for graylib's Wayland support |
| `LRG_BACKEND=1` with `LRG_3D=1` (the default) | the above plus `json-glib-devel` (already core); building libregnum also asks pkg-config for `libyaml-devel` and `libsoup3-devel` |
| `make test-gui` | an `xvfb-run` on `PATH` (`xorg-x11-server-Xvfb` provides it), or any wrapper with that name that runs a command on a private display |
| `make appimage` | `appimagetool-x86_64.AppImage` on `PATH` (or `APPIMAGETOOL=`) |

## Targets and flags

```bash
make                        # lib + gsurf + modules (+ gsurfctl), GTK3, build/release
make test                   # headless GLib tests (+ shell tests: build config, skill, skill install)
make test-gui               # WebKit GUI tests under xvfb-run (skips if it is missing)
make BUILD_GIR=1 gir        # Gsurf-<MAJOR>.<MINOR>.gir / .typelib
make show-config            # resolved flags
make compile-commands       # compile_commands.json for clangd
make install PREFIX=/usr    # lib, headers, gsurf.pc, binaries, modules, desktop file, icon, man page
make install-skill          # this skill into ~/.agents/skills/gsurf (+ ~/.claude, ~/.grok links)
```

| Flag | Effect |
|---|---|
| `DEBUG=1` | `-g -O0`, output in `build/debug` |
| `ASAN=1` | AddressSanitizer + UBSan (only with `DEBUG=1`; no effect without it) |
| `GTK_BACKEND=gtk4` | WebKitGTK 6.0 / GTK4 instead of WebKit2GTK 4.1 / GTK3 (the two are mutually exclusive in one build) |
| `BUILD_VARIANT=name` | side-by-side tree `build/<type>-name`; `GTK_BACKEND=gtk4` already uses `build/release-gtk4` / `build/debug-gtk4`, so GTK3 and GTK4 builds never clobber each other |
| `LRG_BACKEND=1` | adds the libregnum/raylib backend (`gsurf --lrg`; GTK3 builds only); needs a recursive libregnum checkout at `../libregnum` or `LRG_DIR=<path>` (older name `LIBREGNUM_DIR`); none there is a hard error. Immutablue's gsurf is built without it |
| `LRG_BUILD=0` | never build anything in `LRG_DIR` (default 1: missing or stale archives are built there with libregnum's own options); for embedders |
| `LRG_3D=1` (default) / `LRG_3D=0` | with `LRG_BACKEND=1`: the `--lrg=3d` tab space, linking `liblibregnum.a` (it carries graylib + raylib; libregnum >= 0.8.2), built in `LRG_DIR` when missing or stale / graylib only, `--lrg=3d` refused |
| `LRG_LIBREGNUM_LIB=<archive>` | the `liblibregnum.a` a 3D build links (default `$(LRG_DIR)/build/release/lib/liblibregnum.a`); embedders point it at their own build |
| `MCP=1` | builds `modules/mcp` (vendored mcp-glib, statically linked into the module) |
| `STATIC=1` | links `libgsurf` into the binary; modules resolve symbols from it |
| `BUILD_GIR=1` | also generate GIR in `all` |
| `BUILD_TESTS=0`, `BUILD_MODULES=0` | skip them |

Changing a flag needs no `make clean`: the configuration is recorded in `build/<mode>/obj/.build-flags` and a change rebuilds once. `make clean all -j` cleans first, then builds.

## The release gate (zero warnings, both toolkits)

```bash
make clean all && make test && make test-gui && make BUILD_GIR=1 gir
make GTK_BACKEND=gtk4 clean all
make GTK_BACKEND=gtk4 test test-gui
make BUILD_GIR=1 GTK_BACKEND=gtk4 gir
```

Plus `make MCP=1 all test` and `make LRG_BACKEND=1 all test` (and `make LRG_BACKEND=1 LRG_3D=0 all test` for the graylib-only build) when those parts changed; `test-backend-lrg`'s live 3D scene needs a display (`make test-gui`), and `make DEBUG=1 ASAN=1 test test-gui` after a release. Any compiler warning is a bug: fix the code, never lower the warning flags. `grep -ci warning` over the build log should print 0.

## Tests

- `tests/test-*.c` are auto-discovered GLib test programs; `make test` runs them all plus `tests/test-build-config.sh`, `tests/test-skill.sh` and `tests/test-install-skill.sh`.
- GUI tests (`test-*-webkit`, `test-backend-settings`, `test-chrome-lifecycle`, `test-session`, …) need `GSURF_TEST_GUI=1` and a display; `make test-gui` sets both and forces `GDK_BACKEND=x11` under `xvfb-run`. Each new GUI test is added by hand to the `test-gui` target and recipe.
- Run one test: `LD_LIBRARY_PATH=build/release build/release/test-config -p /gsurf/config/...`.
- WebKitGTK 6 GUI tests must be started by a *relative* path from the repo root (an absolute argv[0] breaks the bubblewrap sandbox); `make test-gui` does this. On GTK4 it runs the larger suites one case per process with `tests/run-gui-cases.sh` (`GSURF_TEST_GUI=1 tests/run-gui-cases.sh build/release-gtk4/test-control-webkit`).
- Every behaviour change: a test and the `docs/*.org` update in the same commit (`AGENTS.md`). New public API: GIR annotations and a test asserting finalization (`g_object_add_weak_pointer`) for lifetime-sensitive objects.

## Headless GUI testing without Xvfb

Any `xvfb-run` on `PATH` that runs a command on a private display works, a headless Wayland compositor included; use the one the user already has. Do not improvise one with `dbus-run-session` around the real `$XDG_RUNTIME_DIR`: a document portal activated on that private bus can unmount the session's `/run/user/<uid>/doc` and break every flatpak. A Wayland wrapper exports `WAYLAND_DISPLAY` as the absolute socket path: several GUI tests point `XDG_RUNTIME_DIR` at a private directory, and a relative name is then not found. GTK4 runs can print harmless xdg-desktop-portal screencast errors and, rarely, a flaky "Duplicate call to gdk_frame_timings_presented()" abort that passes on a rerun.

## Running from the tree

```bash
build/release/gsurf https://example.org          # finds build/release/modules by itself
build/release/gsurf --c-config ~/.config/gsurf/config.c about:blank
GSURF_MODULE_PATH=$PWD/build/release/modules build/release/gsurf --no-c-config about:blank
build/release/gsurfctl list
```

## Versioning

The version lives in `config.mk` (`VERSION_MAJOR/MINOR/MICRO`) and the `data/gsurf.1` header; every landing on master that changes the build bumps (micro for fixes and small features, minor for a new subsystem or a breaking change), is tagged `vX.Y.Z` and pushed. Feature branches never bump; only the merge to master does. Never push or tag unless the user asks.
