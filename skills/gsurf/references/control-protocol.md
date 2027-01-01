# The control protocol

Every gsurf since 0.5 opens a control socket: newline-delimited JSON-RPC 2.0 over a Unix socket. `gsurfctl` is its command-line client ([gsurfctl.md](gsurfctl.md)); scripts, editors and agents can speak it directly. It is built into every gsurf and does not need `MCP=1`. Source of truth: `docs/control.org`; a running instance lists its methods with `gsurfctl methods` (`methods.list`).

## Socket, discovery, config

- The socket is `$XDG_RUNTIME_DIR/gsurf/<pid>-XXXXXX/control.sock` (0600) in the process's private runtime directory (0700, removed at exit). Peers of another uid are disconnected.
- An instance is running while its directory's `lock` is held (`flock`) and it has a `control.sock`; a live directory without one (an embedder without a server, `control.enabled: false`) is not an instance.
- With `control.name: NAME` the server keeps `$XDG_RUNTIME_DIR/gsurf/NAME.sock` linked to its socket (`gsurfctl -i NAME`); a name a live instance holds is not taken (warning).

```yaml
control:
  enabled: true      # false: no socket
  name: work         # letters, digits, '-', '_', '.'
```

In a C config: `config->control_enabled`, `config->control_name`. The `gsurf` binary starts the server after modules activate and stops it before teardown.

## Framing

One JSON value per line each way (UTF-8, up to 16 MiB per line). `params` is an object or absent. A request without `id` is a notification (no answer, not even an error). Answers may come out of order (`page.eval` waits for the page): match by `id`. A batch (array) gets one array back.

```text
→ {"jsonrpc":"2.0","id":1,"method":"open","params":{"uri":"https://example.org","background":true}}
← {"jsonrpc":"2.0","id":1,"result":{"index":1,"id":4,"uri":"https://example.org/",...}}
→ {"jsonrpc":"2.0","id":2,"method":"no.such"}
← {"jsonrpc":"2.0","id":2,"error":{"code":-32601,"message":"unknown method 'no.such' (methods.list gives them)"}}
```

From a shell without gsurfctl:

```bash
sock=$(gsurfctl -j info | yq -p json '.socket')
printf '%s\n' '{"jsonrpc":"2.0","id":1,"method":"views.list"}' | socat -t 2 - "UNIX-CONNECT:${sock}"
```

## Errors

| Code | `GsurfControlError` | Meaning |
|---|---|---|
| -32700 | `PARSE` | not JSON |
| -32600 | `INVALID_REQUEST` | no string `method`; empty batch |
| -32601 | `METHOD_NOT_FOUND` | no such method |
| -32602 | `INVALID_PARAMS` | missing or mistyped parameter |
| -32000 | `FAILED` | the method failed (message says why) |
| -32001 | `NOT_FOUND` | no such view, window, pane, container, module or key |
| -32002 | `UNSUPPORTED` | needs wmux, the tabs module, modal, or a `--lrg=3d` window |
| -32003 | `PERMISSION_DENIED` | refused by kiosk mode or a secret hold (gsurfctl exit 4) |
| -32004 | `TIMEOUT` | `page.wait` ran out of time; client side: no reply in time (gsurfctl exit 5) |
| -32005 | `CLOSED` | client side: connection closed |

## Methods

Views are addressed by `view` (stable id) or, where noted, `index`; without either a method acts on the active view of the active window.

| Method | Params | Result |
|---|---|---|
| `methods.list` | | `[{name, description, params, provider}]` |
| `events.subscribe` / `events.unsubscribe` | `topics?: [string]` (default all but `network`), `show_secrets?`, `bodies?`, `view?` (for `network`) | the connection receives events |
| `instance.info` | | `{pid, version, backend, name, socket, kiosk, windows, views, active_view, uri, title, focused_at, now}` |
| `open` | `uri?`, `background?`, `parent?` (view id: a tree child), `container?` (id, `temporary`, `default`) | the new view; URI handlers (search engines) rewrite input; kiosk refuses |
| `navigate` | `uri`, `view?`/`index?` | the view; kiosk refuses |
| `back`, `forward`, `stop` | `view?`/`index?` | the view |
| `reload` | `hard?`, `ignore_cors?` (0.12.0), `view?`/`index?` | the view |
| `views.list` | | view objects in window order (each with `secret_hold`, `muted` / `playing_audio` since 0.9.0, and `discarded` since 0.10.0: the page is unloaded; page commands on such a view load it again first and run once it has loaded) |
| `views.activate` | `view` or `index` | the view |
| `views.close` | `view?`/`index?` | `{closed: id}`; never the last view |
| `page.uri`, `page.title` | `view?`/`index?` | a string |
| `page.text` | `frame?`, `view?`/`index?` | a string: the main frame's text, or `frame`'s |
| `page.eval` | `script`, `await?`, `args?: {name: value}` (0.12.0), `frame?`, `view?`/`index?` | the last value as JSON (`undefined` → null); with `await` the script is an async function body (expression, or `return`) and its promise is waited for; kiosk refuses |
| `page.wait` | `selector?`, `visible?`, `gone?`, `uri?` (glob), `load?`, `js?`, `timeout?` (s, 30; 0 for ever), `frame?`, `view?`/`index?` | `{view, uri, waited_ms, value?}`; -32004 on timeout (0.12.0) |
| `page.request` | `url`, `method?`, `headers?`, `body?`/`body_base64?`, `credentials?`, `ignore_cors?`, `view?`/`index?` | `{url, status, status_text, ok, redirected, type, headers, body\|body_base64, bytes, duration_ms, cors}`; kiosk refuses (0.12.0) |
| `page.select` / `page.check` / `page.upload` | `selector`, `value` (string or array) / `checked?` / `files` (absolute paths), `frame?`, `view?`/`index?` | `{selected: [{value, label}]}` / `{checked, changed}` / `{files: [{name, bytes, type}]}`; kiosk refuses (0.12.0) |
| `cookies.list` | `uri?` or `all?`, `view?`/`index?` | `[{name, value, domain, path, expires, secure, http_only, same_site}]`; kiosk refuses (0.12.0) |
| `page.frames` | `view?`/`index?` | `[{id, uri, main, parent, x, y, width, height, visible}]`: every frame, cross-origin too, main first; the box is the view's CSS pixels; needs the `frames` module (-32002) |
| `page.screenshot` | `path`, `view?`/`index?` | `{path, bytes}`; relative to gsurf's launch directory |
| `page.fill_secret` | `selector`, `text`, `submit?`, `host?`, `view?`/`index?` | `{done, secret_hold}`: types a secret into the field as key input (old contents replaced); sets the secret hold first; with `host`, refused (-32003) unless the page is still there; never echoes `text`; replies once the page has every key (0.5.14); kiosk refuses |
| `page.secret_hold` | `hold?` (only `true`), `view?`/`index?` | `{view, secret_hold}`; only navigating away lifts a hold (`hold: false` is -32003) |
| `page.mute` | `muted?`, `view?`/`index?` | `{view, muted, playing_audio}`: sets the tab's mute, or flips it without `muted` (0.9.0) |
| `site.get` / `site.set` / `site.reset` / `site.list` | `host?` (host or `*.domain`; default the view's site), `key`, `value` (null or `"default"` forgets), `view?`/`index?` | per-site settings (0.11.0): `{host, saved, settings: {KEY: {value, source, reload}}}` (set/reset add `reloaded`); list: `{saved, path, sites: [{host, settings}]}`; set/reset refused in kiosk mode |
| `actions.list` | | `[{name, allowed}]` |
| `action.run` | `name`, `view?`/`index?` | `{action, performed}` |
| `keymap.get` / `keymap.set_profile` | `profile?` / `profile` | `{profile, active, which_key_delay, pending, profiles, bindings: [{keys, state, command, description}]}` (0.7.0; [keymap-profiles.md](keymap-profiles.md)) |
| `minibuffer.get` | | the active window's minibuffer: `{state, prompt, input, cursor, list, selected, matches, sequence, entries, message}` (0.7.0) |
| `keymap.bind` / `keymap.unbind` / `keymap.press` | `keys`, `command`, `profile?`, `state?`, `site?` / `keys`, `typing?` | change a profile until exit; type keys into the active profile (`{result: none\|pending\|done, consumed, pending}`) |
| `mode.get` / `mode.set` | `mode: normal\|insert`, `view?` | `{mode, label, passthrough, typing, modal_active}` (the mode in effect: `insert` while a field or the address bar has the keys, `typing: true`); set needs `modal` |
| `tree.get` | | `{has_tree_provider, tree, grouped, groups}` (nodes carry `children`, `collapsed`) |
| `tree.move` | `view`, one of `parent` (0: root at the end), `before`, `after`, `index` | the view; `parent` needs `tabs` |
| `tree.collapse` | `view?`, `collapsed?` (default true) | the view; needs `tabs` |
| `containers.list` | | `[{id, name, color, temporary, default, n_views, rules, rules_active}]` |
| `containers.reopen` | `container`, `view?` | the new view (new id); kiosk refuses |
| `downloads.list` | | `[{id, uri, destination, filename, state, progress, received, total, started}]`, oldest first; `state` active/finished/failed/cancelled, `total` 0 = unknown, `started` epoch s (provider: `downloads` module, 0.9.0) |
| `download.cancel` | `id` | the download, now `cancelled`; -32001 unknown id, -32000 not running, -32602 bad id; allowed in kiosk (provider: `downloads`) |
| `userscripts.list` | `view?` | `[{id, name, namespace, version, description, file, enabled, metadata, world, problem, matches, includes, grants, connects, requires, run_at, matches_page, runs}]` (provider: `userscripts`, 0.11.0) |
| `userscripts.set` | `id`, `enabled` | the script after the switch (state.yaml; next page load); -32001 unknown id (provider: `userscripts`) |
| `userscripts.install` | `url` or `path` | installs/updates with its @require/@resource downloads WITHOUT asking; the script; -32000 with the reason (provider: `userscripts`) |
| `userscripts.reload` | | reads the scripts again; their number (provider: `userscripts`) |
| `layout.describe` | | `{loaded, enabled, active, kiosk, name, prefix, status, mouse, width, height}` |
| `layout.groups` | | wmux windows with their panes |
| `layout.panes` | `window?` | one window: `index, name, current, last, zoomed, panes` (`index, id, view, uri, title, active, focused, zoomed, visible, rect, fraction`) |
| `layout.command` | `command` | the current window after running a wmux command line |
| `layout.select_group` | `window` | that window |
| `layout.rename_group` | `window?`, `name?` (none: automatic) | that window |
| `layout.show_view_at` | `view`, `pane?`, `window?`, `target?`, `zone?: center\|left\|right\|top\|bottom` | the current window (a tab dropped on a pane) |
| `config.get` | `key?` | no key: core keys as an object; a core key; `modules[.NAME[.KEY…]]` as JSON |
| `modules.list` | | `[{name, description, enabled, active, priority}]` |
| `modules.toggle` | `name`, `enabled?` (none: flip) | the module; kiosk refuses |
| `lrg.state` | | the 3D scene: `{mode, arrangement, environment, reading, history, animating, panels, background_fps, history_depth, pinned: [{view, placement}], bookmarks}` |
| `lrg.arrange` / `lrg.environment` | `arrangement?` / `environment?` (none: the next one) | the state; unknown id -32001 |
| `lrg.reading` / `lrg.history` | `enabled?` (none: toggle) | the state |
| `lrg.focus` | `view?`/`index?` | the state; makes it active and flies to it; -32001 while it has no panel yet |
| `lrg.pin` | `enabled?` (default true), `placement?: "x y z yaw w h"`, `view?`/`index?` | the state; bad placement -32602 |
| `lrg.unpin_all` | | the state |
| `lrg.camera` | `op`: `orbit` {`yaw`, `pitch`}, `zoom` {`factor` > 0}, `reset`, `overview`, `save`/`restore` {`name`} | the state; unknown bookmark -32001, bad params -32602 |
| `window.screenshot` | `path?`, `inline?` | `{path?, bytes, png_base64?}`: the whole window, chrome and minibuffer included (since 0.9.0); refused if any of its views holds a secret |
| `lrg.screenshot` | `path` | `{path, bytes}` once the next frame is written (relative to gsurf's launch directory) |

`frame` (on `page.text`, `page.eval`, `page.click`, `page.type`) is a frame id from `page.frames` or the frame's site (`"js.stripe.com"`, `host:port`, `*.stripe.com`), matched on the host of the frame's URI, never on text in it; with a `selector` only frames that have it count, and when several remain the one visible frame is taken, else -32001 with their ids. A payment form in a provider's cross-origin iframe is reached this way, never by clicking screen coordinates. `page.type` with `frame` clicks the field first (a script cannot focus inside a cross-origin frame); `page.click` with `frame` needs `selector` and answers the view's point. No such frame: -32001. The `frames` module must be on at startup (a config file that lists `modules:` without it leaves it off).

`layout.*` go through the `GsurfWindowLayout` vfuncs: without a layout they fail -32002, in kiosk mode -32003.

`lrg.*` (since 0.5.1) act on a `gsurf --lrg=3d` window; anywhere else, or in a build without the scene, they fail -32002. Every change also emits an `lrg.<what>` event. `config.get` knows `lrg.arrangement`, `lrg.environment`, `lrg.background-fps`, `lrg.history-depth`, `lrg.reading-single-tab`, and (0.10.0) `editor.command`, `editor.terminal`.

## Events

After `events.subscribe` each event is a notification line:

```text
{"jsonrpc":"2.0","method":"event","params":{"topic":"view","event":"view.added","time":123456789,"data":{"view":4,"uri":"","title":""}}}
```

| Topic | Events | `data` |
|---|---|---|
| `view` | `view.added`, `view.removed`, `view.active`, `view.moved` | `view, uri, title` (+ `from, to`) |
| `uri`, `title` | `uri`, `title` | `view, uri, title` |
| `load` | `load` | `view, uri, title, state` (`started`, `redirected`, `committed`, `finished`) |
| `mode` | `mode` | `mode, label, passthrough, typing` |
| `layout` | `layout.groups`, `layout.visible` | `what` |
| `download` | `download.started` only (no progress or completion) | `uri, suggested, destination` |
| `keymap` | `keymap.profile`, `keymap.pending` (the echo area: `sequence`, `continuations`), `keymap.message` (`Quit`, undefined, errors) | `profile`; `sequence, continuations`; `text` |
| `lrg` | `lrg.arrangement`, `lrg.environment`, `lrg.reading`, `lrg.history`, `lrg.focus`, `lrg.pin`, `lrg.camera` (from keys, the pointer, methods) | `what, arrangement, environment, reading, history` |
| `network` (0.12.0, only when named) | `network.request`, `.cookies`, `.redirect`, `.response`, `.failed`, `.body` | `view, page, request, method, uri` + `headers`, `destination` / `cookies` / `status, to, headers` / `status, mime_type, headers, duration_ms` / `error, cors, duration_ms` / `status, request_body, response_body` |


The `network` topic redacts credentials in the server unless the connection subscribed with `show_secrets: true`; `bodies: true` needs that too. What it covers: [automation.md](automation.md).

`time` is the monotonic clock. Events follow signal order: a foreground tab gives `view.added`, `view.active`, then `uri`, `load`, `title`.

## C client and embedding

Control headers are not in `<gsurf/gsurf.h>`: include `<gsurf/control/gsurf-control.h>` (they need json-glib; `pkg-config gsurf` requires `json-glib-1.0`; a crispy-compiled `config.c` cannot use them).

```c
g_autoptr(GPtrArray) list = gsurf_control_list_instances(NULL);
g_autoptr(GsurfControlClient) client = gsurf_control_client_new();
g_autoptr(JsonNode) tabs = NULL;

gsurf_control_client_connect(client,
	gsurf_control_instance_get_socket_path(g_ptr_array_index(list, 0)), &error);
tabs = gsurf_control_client_call(client, "views.list", NULL, &error);
```

`gsurf_control_find_instance(NULL, "work")` resolves a pid, name or directory id; `_call_async()` for hosts that must not block; `_subscribe()` + `_read_event()` for events. An embedder starts a server itself: `gsurf_control_server_new(app)`, `_set_name()`, `_start(server, NULL, &error)` after its modules are active; `_stop()` removes the socket; `gsurf_control_server_dispatch()` runs a request in-process.

## Methods from a module

Implement `GsurfControlProvider` (`register_methods`) and call `gsurf_control_server_add_method(server, "mymod.status", "description", "{}", handler, provider, NULL)`. The handler answers its `GsurfControlInvocation` exactly once (`gsurf_control_invocation_return_value()` / `_return_error()`), now or later. Providers are re-asked at start, after `modules.toggle` and on `gsurf_control_server_refresh_providers()`. Name methods `<module>.<verb>`; `gsurf_control_server_emit_event()` emits a module's own topics.

## Security

Anything that can connect can run JavaScript in the user's pages, read them and open URLs: the user's own shell trust. Never forward the socket over SSH without the user asking. Kiosk mode refuses opening, reopening and navigating views, `page.eval`, `page.request`, form input, `cookies.list`, the `network` topic, module toggles and the actions kiosk forbids. A secret hold (set by `page.fill_secret`) refuses `page.eval`, `page.wait` with `js`, `page.request`, `cookies.list`, `reload` with `ignore_cors`, `page.screenshot`, `window.screenshot`, `lrg.screenshot` and the mcp `execute_javascript`/`screenshot`/`save_screenshot` with -32003 until the view commits a navigation to a new document. Since 0.11.3 it also holds for whatever the program runs through the keyboard (`keymap.press`, a command it bound with `keymap.bind`, a prompt it typed into), for `javascript:` addresses, copy/cut keys, the mcp `get_page_html`, and, when the secret went into a `contenteditable` element, `page.text`/`get_page_text`/`get_links`; the user's own keys are not restricted. It cannot stop a script planted before the fill: reload the page first if you do not trust what ran in it.

Since 0.11.3 a client may close its writing side after its last request (a final newline is optional) and still gets every answer.
