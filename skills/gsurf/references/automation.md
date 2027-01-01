# Driving pages from scripts

Since 0.12.0 `gsurfctl` can wait, fill in forms, run asynchronous JavaScript, call a site's API in the user's session, read cookies and watch requests. Source of truth: `docs/automation.org`; the command list is in [gsurfctl.md](gsurfctl.md), the methods in [control-protocol.md](control-protocol.md). An older gsurf has `eval` and `call page.click|page.type|page.key` only (`gsurfctl info` prints the version). Every command takes `--view VIEW` / `--index N`; those about elements also `--frame ID|SITE` for iframes, cross-origin ones included.

```bash
gsurfctl nav https://example.org/login
gsurfctl wait --load --visible '#user'
gsurfctl type '#user' zach --clear
pass show example.org | gsurfctl fill '#password' --submit
gsurfctl wait --url '*/dashboard*' --load
gsurfctl request /api/me | yq -p json '.id'
```

## JavaScript: `eval`

```bash
gsurfctl eval 'document.title'
gsurfctl eval --await 'fetch("/api/me").then(r => r.json())'
gsurfctl eval --await 'const r = await fetch("/api/me"); return r.status;'
gsurfctl eval --arg id="$field" 'document.getElementById(args.id).value'
gsurfctl eval --await --argjson n=5 -f script.js      # -f - reads standard input
```

- A promise needs `--await` (otherwise it prints `{}`). The script is then an expression, or statements with `return`; `var`s are local; a throw or rejection is exit 1.
- **Put shell values in `--arg NAME=VALUE` / `--argjson NAME=JSON` (`args.NAME`), never in the script text.**
- On a page whose CSP forbids `eval()`, plain `eval` gives text only and refuses `--arg`; `--await` has neither limit.

## Waiting: `wait`

`wait [SELECTOR] [--visible S] [--gone S] [--url GLOB] [--load] [--js EXPR]`: all must hold at once, for at most `-T` seconds (default 30, 0 for ever). **Exit 5 = timed out.** Never poll with `sleep` or a `watch load` coprocess.

- After `nav`, `open` or `reload`: `wait --load`. After a click that navigates, the old page may still count as loaded for a moment: wait for `--url` or for an element only the new page has.
- `--js` prints the value (not a plain `true`); what it throws means "not yet".

## Forms

| Command | Notes |
|---|---|
| `gsurfctl click SELECTOR` | or `--at X,Y`; `--button middle`, `--modifiers ctrl,shift` |
| `gsurfctl type [SELECTOR] TEXT` | `--clear` empties the field first; no selector: where the focus is |
| `gsurfctl key [MOD+]KEY` | `Enter`, `Tab`, `ctrl+a` |
| `gsurfctl fill SELECTOR` | a secret, from standard input; `--submit`, `--host HOST` |
| `gsurfctl select SELECTOR VALUE...` | by value, else by label |
| `gsurfctl check SELECTOR [on\|off]` | no change when already so |
| `gsurfctl upload SELECTOR FILE...` | 32 MiB together |

No match is exit 1. Clicks and keys are trusted events on GTK3 only (`isTrusted` is false on GTK4 and LRG). Passwords go through `fill`, never `type` (the command line shows in `ps`). After `fill` the page is under a secret hold until it navigates: `eval`, `wait --js`, `request`, `cookies`, screenshots and `reload --ignore-cors` exit 4, and `watch network` is silent about it.

## The site's API: `request`

```bash
gsurfctl request POST /api/items -H 'Content-Type: application/json' -d '{"name":"x"}'
gsurfctl request --include --fail /api/me             # status and headers; exit 1 on 400 and up
gsurfctl -j request /api/me | yq -p json '.status'
gsurfctl request /export.zip -o export.zip            # written 0600
```

- Sent from the page's origin with its session, HttpOnly cookies too; the URL may be relative. `-d DATA|@FILE|-`; without a Content-Type it goes as a form. `--credentials same-origin|include|omit`.
- `Cookie`, `Origin`, `Referer`, `Sec-*` cannot be set (error). `Set-Cookie` is never in the answer.
- To use a token the page keeps without showing it: `gsurfctl eval --await 'fetch("/api/me", {headers: {Authorization: "Bearer " + localStorage.token}}).then(r => r.json())'`.

## CORS

It applies by default, and a refusal comes with WebKit's reason (`CORS refused the answer: ...`). To find out whether CORS is the problem:

- `gsurfctl request URL --ignore-cors`: one request from a hidden document without web security; the page is untouched. No `Origin` and no preflight are sent, so a server that looks at `Origin` may answer differently.
- `gsurfctl reload --ignore-cors`: the page itself without CORS, for that one document and its frames; a plain `reload` ends it. Works like this and not otherwise: CORS is the reason. **Only on a page the user trusts, and only when they asked:** its scripts can then read every site the session is signed in to.

## Cookies and network

```bash
gsurfctl cookies [URL|--all] [--header|--netscape]    # values and HttpOnly ones, of the tab's container
gsurfctl watch network --view 4                       # > request, < response, ! failure
gsurfctl watch network --show-secrets --bodies        # tokens, and fetch/XHR bodies
timeout 20 gsurfctl -j watch network | yq -p json '.data.uri'
```

- `watch network` starts with the next request: start it, then `reload`. Plain `watch` does not include it.
- Credentials show as `[redacted]` (by header, parameter and cookie name, and JWT shape; a token in a path can slip through). `--show-secrets` shows all. `--bodies` needs it, and puts a wrapper around `fetch`/`XMLHttpRequest` in the page that the page can notice or feed.
- The `[cookies]` line is what the jar holds for the address; WebKit does not show `Cookie`/`Set-Cookie`. No WebSocket messages, no service worker requests.
- **Do not run `cookies` or `--show-secrets` unless the user asked for the values**, and do not repeat values in an answer.
