# CLAUDE.md — gsurf

Guidance for Claude Code (and humans) working in this repository.

## What gsurf is

A GLib/GObject web browser — a port of suckless **surf** following the exact
architecture of the sibling **gst** project (a GObject port of `st`). It is
**library-first**: nearly all logic lives in `libgsurf.so`; the `gsurf` binary is
a thin `main.c`. surf "patches" are implemented as runtime-loaded `.so` **modules**.

## Hard rules

- Behaviour changes come with tests and the matching `docs/*.org` update in the **same
  commit**. A change without both is not done and must not be merged.
- The `/gsurf` agent skill (`skills/gsurf/`, see `docs/skill.org`) is documentation too: a
  change to behaviour, config keys, modules, `gsurfctl` commands, build flags or packages
  updates the matching `skills/gsurf/references/*.md` (or `SKILL.md`, a template) in the
  **same commit**. `make test` checks its structure, its installer and its examples.
- Zero warnings on every target (`make clean all`, `make test`, `make test-gui`,
  `make BUILD_GIR=1 gir`) and on **both** `GTK_BACKEND=gtk3` and `GTK_BACKEND=gtk4`.
  Fix the code, never the flags.
- New public symbols carry GIR annotations; new modules get a doc in `docs/` and a
  row in `docs/modules.org`.
- Work in a worktree under `trees/`; Conventional Commits; versioning and tagging
  follow the Versioning section below.
- Fedora build packages: `make check-deps`. Never install host packages without asking.

## Build

Three-file Makefile system (mirrors gst):

- `config.mk` — version, dirs, flags, dependency detection, `install-deps`.
- `rules.mk` — pattern rules, lib/binary/GIR/install rules, embedded-config
  generation, the `build/include/gsurf -> src` dev symlink.
- `Makefile` — driver; auto-discovers `src/**/*.c` via wildcards.

Key flags: `DEBUG=1`, `ASAN=1`, `MCP=1`, `AI=1` (reserved/deferred),
`GTK_BACKEND=gtk3|gtk4`, `BUILD_GIR=1`, `BUILD_TESTS=0`, `STATIC=1`,
`LRG_BACKEND=1`.

`LRG_BACKEND=1` is **additive** to the GTK backend: it compiles
`src/backend/lrg/**` (the libregnum/raylib backend) alongside the GTK one into
a single `libgsurf`, runtime-selected by `gsurf_backend_set_default_type()`.
The standalone binary picks it with `gsurf --lrg[=2d]` (3dvr reserved), `--lrg=3d` (with `LRG_3D=1`) or `--lrg=2d`; cmacs uses it for `emacs --lrg` frames.  The page is rendered to a
GrlTexture and composited by the host (the standalone raylib window, or cmacs's
lrgterm), so under `--lrg` gsurf needs no GTK widget tree.  It links graylib +
raylib from libregnum.

**libregnum location.**  gsurf bundles its own libregnum as a git submodule at
`deps/libregnum` (clone with `--recursive`, or `git submodule update --init
--recursive`), so the LRG backend builds self-contained standalone — `make
LRG_BACKEND=1` builds the bundled **graylib** (only graylib: the LRG backend
uses nothing else from libregnum, and libregnum's full build pulls in
MMO/OpenSSL, cad-glib, ai-glib, … that can break independently) before any LRG
object compiles, because `graylib.h` includes graylib's *generated*
`grl-version.h`.  That sub-make pins graylib's `BUILDDIR` and `BUILD_GIR=0`, so
a gsurf `BUILDDIR=`/`BUILD_GIR=` on the command line doesn't leak into it, and
it runs only when an archive is missing (never against an embedder's prebuilt
copy).  `config.mk` resolves `LIBREGNUM_DIR` to: an explicit
`LIBREGNUM_DIR=<path>` override (highest priority) → else the bundled
`deps/libregnum` when it is recursively checked out → else a sibling
`../libregnum`.  `LRG_BACKEND=1` with no `graylib.h` at the resolved path is a
hard `$(error)`, not a silent GTK-only build.  An embedder links its OWN
libregnum by passing the override: **cmacs** builds the LRG gsurf lib with
`LIBREGNUM_DIR=$(cmacs)/deps/libregnum` so only ONE libregnum/graylib/raylib is
linked into the host (the static-lib dedup invariant); gsurf's bundled copy is
unused there and need not be checked out.  **Toggling `LRG_BACKEND` (or
`GTK_BACKEND`, `LIBREGNUM_DIR`, any CFLAGS) needs no `make clean`:** the
Makefile writes the configuration to `$(OBJDIR)/.build-flags` at parse time
whenever it changes, and every object, test object and the libraries depend on
it.  `tests/test-build-config.sh` (run by `make test`, alone by `make
test-build`) checks all of this against a stub libregnum without compiling.
Bumping `deps/libregnum`: check the nested pins resolve from a fresh clone
(`git submodule update --init --recursive` in a scratch clone) — a nested
commit that was never pushed fails there with `upload-pack: not our ref`.

`STATIC=1` links `libgsurf.a` into the `gsurf` binary (no runtime
`libgsurf.so` dependency); system libs (GTK/WebKit/…) stay dynamic since
WebKit can't be statically linked. The binary is linked `--export-dynamic`
with the gsurf+yaml-glib objects `--whole-archive`d, and modules drop their
own `libgsurf` link (`LIBGSURF_LINK=`) so they resolve `gsurf_*`/`yaml_*`
from the executable — one library instance, no duplicate GType registration.
The vendored `deps/` are statically embedded in **every** build (not just
`STATIC=1`): yaml-glib is compiled into `libgsurf`, crispy is linked from
`libcrispy.a`, and mcp-glib is linked from `libmcp-glib-1.0.a` (built
`-fPIC`) into the `mcp` module — so we always ship our pinned versions and
never load an external `libmcp-glib-1.0.so`/`libcrispy.so`. `STATIC=1`
additionally folds `libgsurf` itself into the binary; only true system
libraries (GTK/WebKit/GLib, plus libyaml/libsoup/libdex/libpng) ever stay
dynamic.

```sh
make                 # build lib + binary + modules (GTK3 default)
make MCP=1           # also build the mcp module (needs libsoup-3.0 libdex-1 libpng)
make test            # GLib test suite
make compile-commands # regenerate compile_commands.json for clangd
make show-config     # dump resolved configuration
```

Vendored deps build into `libgsurf`: **yaml-glib** sources are compiled in;
**crispy** is built via its own Makefile and its static archive is merged into
`libgsurf` (used by the C-config compiler). **mcp-glib** is built separately and
its `-fPIC` static archive (`libmcp-glib-1.0.a`) is linked into the `mcp` module
(`MCP=1`). All three are statically embedded, so no built artifact depends on a
vendored `deps/` shared object at runtime — the pinned versions ship with us.

Both backends are expected to build: `webkit2gtk-4.1` + `gtk+-3.0` (GTK3) and
`webkitgtk-6.0` + `gtk4` (GTK4). `GTK_BACKEND=gtk4` builds into its own trees,
`build/release-gtk4` and `build/debug-gtk4`, so the two don't clobber each
other and no `BUILDDIR=` is needed: `make GTK_BACKEND=gtk4` (same for `test`,
`test-gui`). `BUILD_VARIANT=name` gives any other side-by-side tree
(`build/release-name`); the vendored deps always build into their own `build/`. `test-gui` needs `xvfb-run` on `PATH` (any wrapper that runs the
command on a private display works). With `GTK_BACKEND=gtk4` the suites that open a window per
case run each case in its own process (`tests/run-gui-cases.sh`), and every GUI case must pass alone
(`-p PATH`) and in any order (several `-p` run in the order given): build URLs only after
the fixture's server has its port, and let gsurf touch WebKit before a plain `WebKitWebView`
(its first touch sets up the sandbox). `xvfb-run` leaves GTK without a font resolution,
which gives later WebKitGTK 6 views an infinite devicePixelRatio; `gsurf_webkit_test_init()`
sets 96 dpi on GTK4. Web processes run in
WebKit's bubblewrap sandbox on both toolkits (GTK3 since 0.10.0, `browser.sandbox`), so
web-process extensions must be readable inside it and every `test-*-webkit` suite runs
sandboxed: see "Web-process extensions and the sandbox" in docs/architecture.org. Never
compare against an unsandboxed run with WebKit's env overrides; use `browser.sandbox:
false` on GTK3.
`libnotify`/`gcr` are absent; notification/cert features use Gio `GNotification`
and `GTlsCertificate` instead.

## Architecture (mirror these patterns when extending)

- **Abstract derivable bases** with a vfunc table + `gpointer padding[N]` and
  public wrappers that `g_return_if_fail` then call the vfunc:
  `GsurfView` (`src/core/gsurf-view.h`), `GsurfWindow` (`src/window/gsurf-window.h`),
  `GsurfModule` (`src/module/gsurf-module.h`).
- **Backend abstraction**: `src/backend/gtk3/**` (or `gtk4/**`) is the GTK/WebKit
  backend; `src/backend/lrg/**` is the GTK-free libregnum backend. The factory
  `src/core/gsurf-backend.c` was changed from a build-time `#ifdef` to a
  **runtime** factory: `gsurf_view_new_for_backend(type)` /
  `gsurf_window_new_for_backend(type)` / `gsurf_backend_is_available(type)` /
  `gsurf_backend_set_default_type(type)`, with `gsurf_view_new()` etc. as thin
  wrappers over the current default. GTK (gtk3⊕gtk4, mutually exclusive) and LRG
  are *additive* in one `libgsurf`. The abstract API never leaks GTK types
  (`get_native_widget` returns `gpointer`; the LRG view returns `NULL` there and
  exposes a texture + input-injection API instead — `gsurf-lrg-view.h`).
- **LRG backend internals** (`src/backend/lrg/`): `GsurfLrgView` (the shared
  `GsurfView` subclass — renders the page to a `GrlTexture`, injects input) and
  `GsurfLrgWindow` (standalone raylib window + render loop + chrome) sit over a
  build-selected **web-engine seam** (`gsurf-lrg-engine.h`). The engine that
  ships today is **offscreen WebKitGTK** (`gsurf-lrg-engine-webkitgtk.c`): it
  reuses the *same* WebKit already linked by the GTK backend (the WebKit family
  shares `webkit_*` symbols, so only one may be linked per process) by hosting
  the WebView in a `GtkOffscreenWindow` with HW-accel off and reading the page
  back from its cairo surface. `gsurf-lrg-engine-wpe.c` (WPE WebKit, GTK-free
  build) is the reserved seam for a future no-GTK build.
- **Module system**: a module is a `GsurfModule` subclass in `modules/<name>/`
  that exports `G_MODULE_EXPORT GType gsurf_module_register(void)` and implements
  one or more hook interfaces from `src/interfaces/`. `GsurfModuleManager` loads
  `.so`s (GModule), reads each module's `enabled:` flag + config from the YAML
  `modules:` map, activates the enabled ones, and dispatches hooks in priority
  order (first `TRUE`/non-`ALLOW` wins for consumable hooks). Core keybind
  actions without a built-in implementation (`open-prompt`, `find`, `tab-*`,
  `follow-hints`) go to `GsurfActionHandler` modules via
  `gsurf_module_manager_dispatch_action()`, so a module owning the UI performs
  them. The manager never
  loads modules implicitly: a host sets directories via
  `gsurf_module_manager_add_search_path()` / `_set_search_paths()` and calls
  `_load_modules()` (first-match-by-filename across paths, like `$PATH`). The
  `gsurf` binary's `find_module_dir()` env→exe-dir→system fallback is *its* policy,
  not the library's, so embedders (cmacs) load only the modules they point at —
  see `docs/embedding.org`.
- **Config**: `GsurfConfig` (final, public struct) parses YAML via yaml-glib and
  keeps the `modules:` mapping for modules to read their own section
  (a module gsurf ships reads its typed struct in
  `config->modules` instead, `src/config/modules/`; `gsurf_config_get_module_node` is for
  the others). A root `ignore_yaml: true` key makes a
  document skip itself (use built-in defaults; same as `--no-yaml-config`).
  `GsurfConfigCompiler` compiles an optional `config.c` to a cached `.so` via
  crispy and calls its `gsurf_config_init()` (overrides YAML). C configs set
  scalar fields directly, bind keys/mouse via `gsurf_config_set_keybind()` /
  `_set_mousebind()` (which normalize), and may layer module/YAML-mapping
  config via `gsurf_config_load_from_data()`. `data/{default,sensible}-config.{yaml,c}`
  are the worked examples.
- **Enums** live in `src/gsurf-enums.{h,c}` (registered GTypes). `GsurfAction`
  nicks are the keybind action strings (`gsurf_action_from_string`).

## Adding a module

1. `mkdir modules/<name>` and copy `modules/search_engines/Makefile` (it derives
   the `.so` name from the directory).
2. Write `gsurf-<name>-module.c`: subclass `GSURF_TYPE_MODULE` with
   `G_DEFINE_FINAL_TYPE_WITH_CODE(... G_IMPLEMENT_INTERFACE(...))`, implement the
   relevant hook interface(s), add its typed options struct (`src/config/modules/`,
   registered in `gsurf-module-configs.c`), read it in `configure()`, and export `gsurf_module_register()`.
3. Add an `enabled:` block (plus options) under `modules:` in
   `data/default-config.yaml`, and a row in `builtin_modules[]` in `src/main.c`
   (`--list-modules` prints that table in alphabetical order).
4. `make` (modules are auto-discovered) and add a test under `tests/`.

**Control socket and gsurfctl.** `src/control/` is the scripting interface
(`GsurfControlServer`, core methods, `GsurfControlClient`,
`GsurfControlProvider`), started by `main.c` when `control.enabled`;
`tools/gsurfctl/gsurfctl.c` is the client binary (built by `make`, tested by
`tests/test-control*.c` and `tests/test-gsurfctl.c`). A behaviour or config
change that a user can reach through the socket updates `docs/control.org`
(and `docs/gsurfctl.org` / `data/gsurfctl.1` for new commands) in the same
commit. Keep `gsurfctl help --names` exact: it lists the commands and is
checked by tests. The control headers stay out of `gsurf.h` (json-glib).

`modules/search_engines/` is the reference implementation; `modules/mcp/` shows a
module that runs its own server lifecycle on `activate()`; `modules/adblock/`
shows a module that also ships a WebKit web-process extension (built into
`modules/adblock-webext/`, registered via `gsurf_web_process_extension_register()`)
and embeds JS assets — see `docs/adblock.org`.

## Conventions

- C: `-std=gnu11`, tabs, GLib style, AGPL-3.0 SPDX headers, `gsurf_`/`Gsurf` prefixes.
- Keep core backend-agnostic; put GTK/WebKit only under `src/backend/<backend>/`.
- clangd false-positives ("glib.h not found") clear after `make compile-commands`.
- Feature and fix work happens in a worktree (`git worktree add trees/<name> -b <branch>
  master`), not in the main checkout. Commits follow Conventional Commits (`feat(scope): ...`,
  `fix`, `docs`, `test`, `refactor`, `chore`, ...). Do not push unless asked, except that a
  version bump is always pushed with its tag (see Versioning).

## Versioning

The version lives in `config.mk` (`VERSION_MAJOR`, `VERSION_MINOR`, `VERSION_MICRO`); the
generated `src/gsurf-version.h`, the shared library file name and the man page header
(`data/gsurf.1`, update it in the same commit) follow it. Every release on master carries an
annotated tag `v<MAJOR>.<MINOR>.<MICRO>` (e.g. `v0.2.1`) on a commit whose `config.mk` sets
that version. (`latest` is CI's rolling AppImage tag; never use it for a release.)

- **Micro** (+1): every change landing on master that changes what is built: bug fixes,
  small features, new module options, polish (`fix`, `perf`, small `feat`, `refactor`).
  Changes that touch only docs, tests or tooling (`docs`, `test`, `ci`, `chore`) do not bump;
  they ride with the next release.
- **Minor** (+1, micro back to 0): a major feature (a new backend, a new subsystem, a large
  module) or anything that breaks compatibility: config keys, the C-config API, module hook
  interfaces, public/GIR API. Note `GIR_VERSION` is `MAJOR.MINOR`, so a minor bump renames
  the `Gsurf-<MAJOR>.<MINOR>.gir`/`.typelib` namespace.
- **Major**: never bumped without asking the user first (it changes the
  `libgsurf.so.<MAJOR>` SONAME).

One bump per landing, the highest kind it contains: a merge that brings in several changes
bumps once.

- **Every landing is released at once.** A landing that changes the build bumps, is tagged
  and pushed immediately; nothing that changes the build waits on master untagged.
- **Merging a branch** (the usual case): bump in the merge commit itself, so the tag marks
  the merge and the branch never carries a version:

  ```sh
  git merge --no-ff --no-commit feat/x     # resolve conflicts if any
  $EDITOR config.mk data/gsurf.1           # bump VERSION_MINOR or VERSION_MICRO
  make clean all && make test              # plus make test-gui for view/WebKit changes
  git commit                               # merge message names the new version
  git tag -a v0.3.0 -m 'v0.3.0'
  git push origin master v0.3.0
  ```

  Fast-forward merges have no commit to hold the bump; use `--no-ff`. A merge that lands only
  docs/tests may fast-forward and is not tagged.
- **Working directly on master**: bump `config.mk` in the change's own commit (or, for a run
  of commits, in the last one), then tag that commit and push it with the tag.
- **Several branches released as one version** (e.g. a minor made of many features): use an
  integration branch `release/vX.Y.Z` in `trees/release-vX.Y.Z`. Each feature worktree
  branches from it and merges back with `--no-ff` and **no** version change. Only the final
  `--no-ff` merge of the integration branch into master bumps, tags and pushes (as above).
  Delete the integration branch and its worktrees after the tag is pushed.
- Tag only a commit whose `config.mk` matches the tag, after its build and tests pass with
  zero warnings; never move or delete a pushed tag; a broken release is fixed by the next
  micro.

### Release gate

Before tagging, all of these pass with zero warnings, once with `GTK_BACKEND=gtk3` and
once with `GTK_BACKEND=gtk4`:

```sh
make clean all && make test && make test-gui && make BUILD_GIR=1 gir
```

The long opt-in run, `make DEBUG=1 ASAN=1 test test-gui`, happens after the tag is pushed; every
fix it needs lands as its own micro (`v0.3.1`, `v0.3.2`, ...), each tagged and pushed.

### Version touch points

A bump edits, in the same commit: `config.mk` (`VERSION_MAJOR`/`MINOR`/`MICRO`) and the
`data/gsurf.1` header. Everything else follows automatically: `src/gsurf-version.h`, the
`libgsurf.so.<VERSION>` file name and, on minor/major bumps, the
`Gsurf-<MAJOR>.<MINOR>` GIR namespace. Name breaking changes in the merge commit message
(`feat!:` or a `BREAKING CHANGE:` footer).

## Tests / running

```sh
make test                                   # headless GLib tests
make test-gui                               # xvfb-gated GUI smoke test (skips if no xvfb-run)
xvfb-run -a ./build/release/gsurf about:blank   # manual headless GUI smoke test
```

Tests live in `tests/test-*.c` and are auto-discovered by the Makefile.

- **Every new module** gets a headless `tests/test-<module>.c` covering config parsing,
  defaults, a second `configure()` call (reconfigure replaces state cleanly) and the
  bad-input/error paths (invalid regex, missing or unreadable file, wrong file mode,
  unknown names). Load the real `.so` the way `tests/test-manager.c` does (`mgr_with()`).
- **Anything that touches pages or the network** also gets a
  `tests/test-<module>-webkit.c` GUI test: a libsoup loopback server like
  `tests/test-adblock-webkit.c`, gated on `GSURF_TEST_GUI=1`, and added by hand to the
  `test-gui` target and recipe in the `Makefile`.
- **New core API** (`src/`) gets unit tests in the matching `tests/test-<area>.c`;
  lifetime-sensitive objects assert finalization with `g_object_add_weak_pointer`.
- Tests pass on both `GTK_BACKEND=gtk3` and `gtk4`, and must stay clean under `ASAN=1`.

Where to look: core types and config in `test-config`, `test-settings`, `test-keys`,
`test-enums`, `test-boxed`, `test-uri`; the module manager and hook dispatch in
`test-manager` and `test-modules`; per-module suites (`test-adblock`, `test-history`,
`test-modal`, `test-keybind-help`, `test-list-modules`); lifecycles in
`test-backend-lifecycle`, `test-window-lifecycle`, `test-chrome-lifecycle`; and the
WebKit GUI suites `test-*-webkit`, `test-backend-settings` (via `make test-gui`).

Packaging targets: `make appimage` builds a self-contained AppImage (bundles the
binary, `libgsurf`, all modules, desktop file + 256×256 PNG icon; needs
`appimagetool` on PATH or `APPIMAGETOOL=`). `make install` also installs
`data/gsurf.desktop`, the `data/logo-256.png` icon as `hicolor/256x256/apps/gsurf.png`
(mirroring gst; `data/logo.png` is the 1024² source), and the `data/gsurf.1` man
page. CI lives in
`.forgejo/workflows/` (`ci.yaml`: build + `test` + `test-gui`; `latest.yaml`:
AppImage release).

The `/run`, `/verify`, and `/code-review` skills are available for driving and
reviewing the app.
