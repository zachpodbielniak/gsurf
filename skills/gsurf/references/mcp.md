# The MCP server (`mcp` module)

Source: `docs/mcp.org`. The `mcp` module exposes the browser as an MCP server for AI clients. Prefer `gsurfctl` for shell work and scripts ([gsurfctl.md](gsurfctl.md)): it is built into every gsurf, on by default, and needs no per-tool opt-in. Use MCP when an MCP client (Claude Code, cmacs) should call the browser as tools.

| | control socket (`gsurfctl`) | MCP module |
|---|---|---|
| Build | every build | `make MCP=1` (libsoup-3.0, libdex-1, libpng; vendored mcp-glib) |
| Enabled | by default (`control.enabled`) | `modules.mcp.enabled: true` |
| Access | every method | each tool off until `tools.<name>: true` |
| Socket | `$XDG_RUNTIME_DIR/gsurf/<pid>-XXXXXX/control.sock` | `$XDG_RUNTIME_DIR/gsurf-mcp-<pid>.sock` or `gsurf-mcp-NAME.sock` |

Waiting, form commands, requests in the page's session, HttpOnly cookies and network capture (0.12.0, [automation.md](automation.md)) are on the control socket only; the MCP tools do not have them.

## Enabling

```yaml
modules:
  mcp:
    enabled: true
    transport: unix-socket
    socket_name: browser            # $XDG_RUNTIME_DIR/gsurf-mcp-browser.sock
    tools:
      get_current_uri: true
      get_title: true
      navigate: true
      get_page_text: true
      list_views: true
      open_child_view: true
      get_tab_tree: true
      wmux_status: true
      list_panes: true
      split_pane: true
```

Only `transport: unix-socket` works in-process (with any other value the module warns and does not start, since 0.11.3; a stdio client can go through `socat - UNIX-CONNECT:SOCKET`). On activation the module prints the socket path. A dead socket left under the same `socket_name` is replaced (since 0.11.3); a second gsurf with a name in use gets a warning and no MCP server. Reconfiguring applies new tool flags at once and replaces the whole set (a tool no longer listed is off). Restart gsurf after editing the YAML. From a C config: `config->modules.mcp` (`GsurfMcpConfig`); `tools` is a `GHashTable` of tool name to `GINT_TO_POINTER(TRUE)`, e.g. `g_hash_table_replace(config->modules.mcp.tools, g_strdup("navigate"), GINT_TO_POINTER(TRUE))`.

## Tools

Page and mode tools take an optional `view` (stable id, from `list_views`; default: the active view); `switch_view` and `close_view` also take a position (`index`), which changes as tabs move.

| Group | Tools |
|---|---|
| Page | `navigate {uri}`, `get_current_uri`, `get_title`, `go_back`, `go_forward`, `reload {bypass_cache?}`, `stop`, `get_page_text {frame?}`, `list_frames`, `get_page_html`, `get_links`, `execute_javascript {code, frame?}`, `scroll {direction?}`, `find_text {text, backward?}`, `click_link {index? \| selector?}`, `click {selector? \| x?, y?, button?, frame?}`, `type_text {text, selector?, frame?}` (a newline is Enter), `press_key {key, modifiers?}` (`Enter`, `ctrl+shift`), `screenshot`, `save_screenshot {path}`, `get_history {limit?}`, `get_cookies` (the page's `document.cookie`: no HttpOnly ones), `set_cookie {name, value, domain, path?, expires?, secure?, http_only?, same_site?}` |
| Config | `get_config`, `set_config {key, value}` (`homepage`, `new_view_uri`, `user_agent`, `default_zoom`, `tls_strict`, `do_not_track`, `ephemeral`, `enable_disk_cache`), `set_setting {key, value}` (the active view; the page's per-site settings stay in force, 0.11.3), `list_modules`, `toggle_module {name, enabled?}`, `site_settings {host?, key?, value?, reset?}` (0.11.0) |
| Views | `list_views`, `switch_view {view \| index}`, `open_view {uri?, container?}`, `close_view {view \| index}`, `open_child_view {parent?, uri?, background?, container?}` |
| Tab tree | `get_tab_tree`, `move_view {view, parent \| before \| after \| index}`, `set_collapsed {view, collapsed?}` |
| Containers | `list_containers`, `reopen_in_container {view?, container}`, `new_temporary_container_view {uri?, background?}` |
| Modes, actions | `get_mode`, `set_mode {mode}`, `follow_hints {new_view?}`, `run_action {action}` (an action name, or since 0.7.0 a command line such as `open URL`), `list_actions` |
| Keymap profiles (0.7.0) | `get_keymap {profile?}`, `set_keymap_profile {profile}`, `press_keys {keys}` (`"C-x b"`); see [keymap-profiles.md](keymap-profiles.md) |
| wmux | `wmux_status`, `list_wmux_windows`, `list_panes {window?}`, `wmux_command {command}`, `split_pane {direction?, uri?, duplicate?, ratio?, background?, PANE}`, `select_pane {direction? \| last? \| PANE}`, `kill_pane {PANE}`, `zoom_pane {zoomed?, PANE}`, `select_layout {name}`, `show_view_in_pane {view, pane \| target, window?, zone?}`, `select_window {index \| which}`, `new_window {name?, uri?}`, `rename_window {name, index?}`, `kill_window {index?}` |

`PANE` is `pane?` (index in `window?`) or `view?` (the view it shows); default: the active pane.

A view object has `index`, `id`, `uri`, `title`, `active`, `visible`, `opener_id`, `parent_id`, `container`, `container_name`, `container_color`, `container_temporary` and `pane` (`{window, index}` or `null`). Tools that change panes return the current window's panes. Numbers and booleans are read leniently (`3`, `3.0`, `"3"`; `true`, `"1"`).

`click` and `type_text` (input tools) also take `frame`. `frame` is a frame id from `list_frames` or the frame's site (`"js.stripe.com"`, `host:port`, `*.stripe.com`; the host, never text in the URI): how a form inside a cross-origin iframe (a payment provider's) is read and filled. It needs the `frames` module (on in the default config).

Errors are tool error results with a hint: `unknown view 42 (… list_views gives the ids)`, `no window layout is installed: enable the wmux module …`, `re-parenting needs a tab tree: enable the tabs module …`, `input modes need the modal module …`, `kiosk mode: opening or reopening views is not allowed`.

## Agent workflow for panes

1. `wmux_status`: if not active, the user must enable `modules.wmux`.
2. `list_views`: ids, panes, containers.
3. `split_pane {"uri": "https://docs.example.org/", "ratio": 0.4}`, then work in that pane by its `view` id: `navigate`, `get_page_text`, `select_pane {"view": 15}`.
4. Background tabs: `open_child_view {"parent": 1, "uri": …, "background": true}`, then `show_view_in_pane {"view": ID, "pane": 0, "zone": "bottom"}`.
5. `select_layout {"name": "main-vertical"}`, `wmux_command {"command": "resize-pane -L 10"}`.
6. Clean up: `kill_pane {"view": ID}` closes the tab too unless `on_pane_kill: keep_tab`.

## Security

`execute_javascript` gives full page control; `get_page_text`, `get_page_html`, `get_links`, `get_cookies` expose page data; `run_action` can do anything a key can, `quit` included; `set_config` and `toggle_module` change the browser. Enable only what the task needs and only when the user asks. The socket is user-private under `$XDG_RUNTIME_DIR`. Kiosk mode refuses tools that open, reopen or split views.

## Known issues

- A reply over 15 MiB is an error result (since 0.11.3): ask for a frame or a part of the page.

## Embedders and tests

`mcp.so` exports `gsurf_mcp_module_call_tool(module, name, arguments_json, &is_error, &error)` and `gsurf_mcp_module_list_tools(module)` for in-process calls (find them with `g_module_symbol()`). `tests/test-mcp.c` (headless, `MCP=1`) and `tests/test-mcp-webkit.c` (`make test-gui`) cover every tool.

A view with a secret hold (set by the control socket's `page.fill_secret`) refuses `execute_javascript`, `get_page_html`, `screenshot`, `save_screenshot`, copy keys, `javascript:` addresses and page-reading commands run through `run_action` or `press_keys` (and `get_page_text`/`get_links` when the secret was typed into a contenteditable element) until it navigates to a new document.
