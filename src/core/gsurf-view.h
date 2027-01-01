/*
 * gsurf-view.h - Abstract web view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * GsurfView is the central, backend-agnostic abstraction over a single
 * web view. Concrete subclasses (GsurfWebkit2View for GTK3/WebKit2GTK
 * 4.1, GsurfWebkit6View for GTK4/WebKitGTK 6.0) wrap the native
 * WebKitWebView and translate its signals into the GsurfView signals
 * below. The rest of the library depends only on this interface, never
 * on GTK/WebKit directly. Mirrors the abstract-derivable pattern of
 * gst's GstRenderer.
 */

#ifndef GSURF_VIEW_H
#define GSURF_VIEW_H

#include <glib-object.h>
#include <gio/gio.h>

#include "gsurf-types.h"
#include "gsurf-enums.h"
#include "config/gsurf-settings.h"

G_BEGIN_DECLS

#define GSURF_TYPE_VIEW (gsurf_view_get_type())

/**
 * GsurfViewInput:
 * @GSURF_VIEW_INPUT_KEY: press and release one key (keyval, modifiers)
 * @GSURF_VIEW_INPUT_CLICK: press and release a pointer button at a point
 *   in the view (x, y, button, modifiers)
 * @GSURF_VIEW_INPUT_TEXT: type a string, one character at a time
 *
 * What #GsurfViewClass.send_input is asked to do (since 0.5.10).
 */
typedef enum {
	GSURF_VIEW_INPUT_KEY,
	GSURF_VIEW_INPUT_CLICK,
	GSURF_VIEW_INPUT_TEXT
} GsurfViewInput;

/**
 * GsurfViewExport:
 * @GSURF_VIEW_EXPORT_MHTML: save the page and its resources as one MHTML
 *   file
 * @GSURF_VIEW_EXPORT_PDF: print the page to a PDF file, without a dialog
 * @GSURF_VIEW_EXPORT_PRINT: print the page with the system print dialog
 *
 * What gsurf_view_export_async() does (since 0.7.0).
 */
typedef enum {
	GSURF_VIEW_EXPORT_MHTML,
	GSURF_VIEW_EXPORT_PDF,
	GSURF_VIEW_EXPORT_PRINT
} GsurfViewExport;

/**
 * GsurfUserScriptFlags:
 * @GSURF_USER_SCRIPT_NONE: run at document start, in every frame
 * @GSURF_USER_SCRIPT_AT_END: run at document end instead of document start
 * @GSURF_USER_SCRIPT_TOP_FRAME: run in the top frame only, never in iframes
 *
 * How gsurf_view_add_tagged_user_script() injects a script.
 *
 * Since: 0.11.0
 */
typedef enum {
	GSURF_USER_SCRIPT_NONE      = 0,
	GSURF_USER_SCRIPT_AT_END    = 1 << 0,
	GSURF_USER_SCRIPT_TOP_FRAME = 1 << 1
} GsurfUserScriptFlags;

G_DECLARE_DERIVABLE_TYPE(GsurfView, gsurf_view, GSURF, VIEW, GObject)

/**
 * GsurfCookie:
 * @name: the cookie name
 * @value: the cookie value
 * @domain: the host it belongs to ("example.com"), or a domain with a
 *   leading dot (".example.com") for the host and its subdomains
 * @path: the path it applies to; %NULL means "/"
 * @expires: expiry in Unix seconds; 0 or less makes a session cookie
 * @secure: send it over https only
 * @http_only: hide it from page scripts (document.cookie)
 * @same_site: 0 none, 1 lax, 2 strict
 *
 * One cookie for gsurf_view_add_cookie_async(). The strings are borrowed
 * (since 0.5.11).
 */
typedef struct {
	const gchar *name;
	const gchar *value;
	const gchar *domain;
	const gchar *path;
	gint64       expires;
	gboolean     secure;
	gboolean     http_only;
	gint         same_site;
} GsurfCookie;

/**
 * GsurfJavascriptFlags:
 * @GSURF_JAVASCRIPT_NONE: run in the page
 * @GSURF_JAVASCRIPT_IGNORE_CORS: run in a hidden, blank document with the
 *   page's address and session and the engine's web security off: its
 *   requests may read any origin's answer. The page itself is not touched
 *   and its own requests stay under CORS
 *
 * How gsurf_view_call_javascript_async() runs a function.
 *
 * Since: 0.12.0
 */
typedef enum {
	GSURF_JAVASCRIPT_NONE        = 0,
	GSURF_JAVASCRIPT_IGNORE_CORS = 1 << 0
} GsurfJavascriptFlags;

/**
 * GsurfViewClass:
 * @parent_class: the parent class
 * @load_uri: load a URI
 * @load_html: load an HTML string with a base URI
 * @reload: reload (optionally bypassing the cache)
 * @stop_loading: stop the current load
 * @go_back: navigate back in history
 * @go_forward: navigate forward in history
 * @can_go_back: whether back navigation is possible
 * @can_go_forward: whether forward navigation is possible
 * @get_uri: the current URI
 * @get_title: the current title
 * @get_estimated_load_progress: load progress 0.0-1.0
 * @set_zoom_level: set the zoom level (1.0 = 100%)
 * @get_zoom_level: get the zoom level
 * @apply_settings: translate #GsurfSettings into the native engine
 * @run_javascript_async: evaluate JavaScript asynchronously
 * @run_javascript_finish: finish gsurf_view_run_javascript_async()
 * @get_snapshot_async: capture a snapshot asynchronously
 * @get_snapshot_finish: finish a snapshot (returns PNG #GBytes)
 * @get_native_widget: the underlying native widget (as gpointer)
 * @focus: give keyboard focus to the page (see gsurf_view_focus())
 * @send_input: deliver input as the native toolkit's own events, so the
 *   page sees it as trusted (isTrusted); %NULL makes gsurf_view_send_key(),
 *   gsurf_view_send_click() and gsurf_view_send_text() dispatch DOM events
 *   from JavaScript instead (since 0.5.10)
 * @add_cookie_async: add a cookie to the view's session cookie store and
 *   complete a #GTask whose source object is the view, returning a boolean;
 *   gsurf_view_add_cookie_finish() propagates it (since 0.5.11)
 * @add_cookie_finish: optional: finish @add_cookie_async; %NULL (every
 *   built-in backend) propagates the #GTask's boolean (since 0.8.0)
 * @send_page_message: send a named message with parameters to the page's
 *   web-process extensions and complete @task (taken; its source object is
 *   the view) with the reply's parameters as a #GVariant, or with
 *   %G_IO_ERROR_NOT_SUPPORTED when no extension handles it;
 *   gsurf_view_send_page_message_finish() propagates it (since 0.6.0)
 * @export_page: save or print the page (#GsurfViewExport) and complete
 *   @task (taken; its source object is the view) with a boolean;
 *   gsurf_view_export_finish() propagates it (since 0.7.0)
 * @get_source: fetch the original bytes of the page's main resource (the
 *   response body, not the live DOM) and complete @task (taken; its source
 *   object is the view) with a #GBytes (g_task_return_pointer() with
 *   g_bytes_unref()), after setting the task data to the response's MIME
 *   type (a g_strdup()ed string, or %NULL, freed with g_free());
 *   gsurf_view_get_source_finish() propagates both. %NULL fails with
 *   %G_IO_ERROR_NOT_SUPPORTED (since 0.9.0)
 * @copy_text: put @text on the clipboard (see gsurf_view_copy_text();
 *   since 0.10.0). %NULL: nothing is copied
 * @discard: free the page (its document, scripts and memory) but keep
 *   what restoring it needs: the back/forward history and the favicon;
 *   the native view may show a blank page meanwhile. Return %FALSE with
 *   @error set when it cannot. gsurf_view_discard() keeps the URI and
 *   title and silences the view's signals while discarded (since 0.10.0)
 * @undiscard: undo @discard: restore the history and, when @load is
 *   %TRUE, load its current entry; return whether that load started
 *   (%FALSE makes gsurf_view_undiscard() load the saved URI instead)
 *   (since 0.10.0)
 * @tagged_user_script: add a user script under @tag (@source set), or
 *   remove every script added under @tag (@source %NULL); see
 *   gsurf_view_add_tagged_user_script(). %NULL: tagged scripts are added
 *   through @add_user_script_in_world and cannot be removed (since 0.11.0)
 * @call_javascript: run a body as an async function and return the task
 *   with what it resolved to, as text (strings as they are, other values
 *   as JSON); see gsurf_view_call_javascript_async() (since 0.12.0)
 * @list_cookies: return the task with the session's cookies as a JSON
 *   array, those a request for the URI would carry when one is given;
 *   see gsurf_view_list_cookies_async() (since 0.12.0)
 * @capture_network: start or stop reporting the page's requests through
 *   gsurf_view_emit_network_event() (since 0.12.0)
 * @reload_ignoring_cors: reload with the engine's web security off for
 *   the one document that load makes; %FALSE when it cannot (since 0.12.0)
 *
 * Virtual table for #GsurfView. Backend subclasses fill this in.
 */

struct _GsurfViewClass
{
	GObjectClass parent_class;

	void         (*load_uri)                    (GsurfView *self, const gchar *uri);
	void         (*load_html)                   (GsurfView *self, const gchar *html, const gchar *base_uri);
	void         (*reload)                      (GsurfView *self, gboolean bypass_cache);
	void         (*stop_loading)                (GsurfView *self);
	void         (*go_back)                     (GsurfView *self);
	void         (*go_forward)                  (GsurfView *self);
	gboolean     (*can_go_back)                 (GsurfView *self);
	gboolean     (*can_go_forward)              (GsurfView *self);
	const gchar *(*get_uri)                     (GsurfView *self);
	const gchar *(*get_title)                   (GsurfView *self);
	gdouble      (*get_estimated_load_progress) (GsurfView *self);
	void         (*set_zoom_level)              (GsurfView *self, gdouble level);
	gdouble      (*get_zoom_level)              (GsurfView *self);
	void         (*apply_settings)              (GsurfView *self, GsurfSettings *settings);
	void         (*run_javascript_async)        (GsurfView *self, const gchar *script,
	                                             GCancellable *cancellable,
	                                             GAsyncReadyCallback callback, gpointer user_data);
	gchar       *(*run_javascript_finish)       (GsurfView *self, GAsyncResult *result, GError **error);
	void         (*get_snapshot_async)          (GsurfView *self, GCancellable *cancellable,
	                                             GAsyncReadyCallback callback, gpointer user_data);
	GBytes      *(*get_snapshot_finish)         (GsurfView *self, GAsyncResult *result, GError **error);
	gpointer     (*get_native_widget)           (GsurfView *self);

	/* Extended API (used by modules: inspector, userscripts, site-styles,
	 * dark-mode, find-bar, cookie-policy). */
	void         (*show_inspector)              (GsurfView *self);
	void         (*add_user_script)             (GsurfView *self, const gchar *source, gboolean at_end);
	void         (*add_user_style)              (GsurfView *self, const gchar *css);
	void         (*clear_user_content)          (GsurfView *self);
	void         (*find)                        (GsurfView *self, const gchar *text,
	                                             gboolean case_sensitive, gboolean forward);
	void         (*find_next)                   (GsurfView *self);
	void         (*find_previous)               (GsurfView *self);
	void         (*set_cookie_accept_policy)    (GsurfView *self, gint policy);
	void         (*set_proxy)                   (GsurfView *self, const gchar *uri);
	void         (*copy_uri)                    (GsurfView *self);
	gchar       *(*read_clipboard_text)         (GsurfView *self);
	void         (*add_user_script_full)        (GsurfView *self, const gchar *source,
	                                             gboolean at_end, const gchar *const *allow);
	void         (*add_user_style_full)         (GsurfView *self, const gchar *css,
	                                             const gchar *const *allow);
	/* @json_rules %NULL removes the filter @identifier (since 0.11.2) */
	void         (*add_content_filter)          (GsurfView *self, const gchar *identifier,
	                                             const gchar *json_rules);

	/* Keyboard focus: move toolkit focus onto the page. */
	void         (*focus)                       (GsurfView *self);

	/* Isolated script worlds and page -> host messages (form autofill,
	 * per-site dark mode). @world %NULL is the page's main world. */
	void         (*register_script_message)     (GsurfView *self, const gchar *name,
	                                             const gchar *world);
	void         (*add_user_script_in_world)    (GsurfView *self, const gchar *source,
	                                             gboolean at_end, const gchar *const *allow,
	                                             const gchar *world);
	void         (*run_javascript_in_world_async) (GsurfView *self, const gchar *script,
	                                             const gchar *world, GCancellable *cancellable,
	                                             GAsyncReadyCallback callback, gpointer user_data);
	gchar       *(*run_javascript_in_world_finish) (GsurfView *self, GAsyncResult *result,
	                                             GError **error);

	/* The page favicon as the native image type. */
	gpointer     (*get_favicon)                 (GsurfView *self);

	gboolean     (*send_input)                  (GsurfView *self, GsurfViewInput kind,
	                                             gdouble x, gdouble y, guint code,
	                                             guint modifiers, const gchar *text,
	                                             GError **error);

	/* Cookies: add one to the view's session (see gsurf_view_add_cookie_async()). */
	void         (*add_cookie_async)            (GsurfView *self, const GsurfCookie *cookie,
	                                             GCancellable *cancellable,
	                                             GAsyncReadyCallback callback, gpointer user_data);

	/* Page messages: the UI-process end of a web-process extension's
	 * user messages (see gsurf_view_send_page_message_async()). */
	void         (*send_page_message)           (GsurfView *self, const gchar *name,
	                                             GVariant *params, GTask *task);

	/* Save or print the page (since 0.7.0). */
	void         (*export_page)                 (GsurfView *self, GsurfViewExport kind,
	                                             const gchar *path, GTask *task);

	/* Finish add_cookie_async (since 0.8.0; NULL: the GTask's boolean). */
	gboolean     (*add_cookie_finish)           (GsurfView *self, GAsyncResult *result,
	                                             GError **error);

	/* --- View source (since 0.9.0) ---
	 * The main resource's original response body and MIME type, for the
	 * view_source module (see gsurf_view_get_source_async()). */
	void         (*get_source)                  (GsurfView *self, GTask *task);

	/* --- Clipboard text (since 0.10.0): edit-in-editor's fallback when
	 * the edited field is gone. */
	void         (*copy_text)                   (GsurfView *self, const gchar *text);
	/* --- Tab memory (since 0.10.0; docs/tab-memory.org) ---
	 * Free the page but keep its back/forward history (see
	 * gsurf_view_discard()), and bring it back (undiscard: restore the
	 * history and, with @load, load its current entry; returns whether
	 * it started that load). %NULL: the backend cannot discard. */
	gboolean     (*discard)                     (GsurfView *self, GError **error);
	gboolean     (*undiscard)                   (GsurfView *self, gboolean load);

	/* --- Tagged user scripts (since 0.11.0; the userscripts module) ---
	 * Scripts a module can take back again: @source %NULL removes every
	 * script added under @tag. */
	void         (*tagged_user_script)          (GsurfView *self, const gchar *tag,
	                                             const gchar *source,
	                                             GsurfUserScriptFlags flags,
	                                             const gchar *const *allow,
	                                             const gchar *const *block,
	                                             const gchar *world);

	/* --- Automation (since 0.12.0; gsurf-view-automation.h) --- */
	void         (*call_javascript)             (GsurfView *self, const gchar *body,
	                                             const gchar *world,
	                                             GsurfJavascriptFlags flags, GTask *task);
	void         (*list_cookies)                (GsurfView *self, const gchar *uri,
	                                             GTask *task);
	void         (*capture_network)             (GsurfView *self, gboolean enabled);
	gboolean     (*reload_ignoring_cors)        (GsurfView *self, gboolean bypass_cache);

	/* Room to grow: a new vfunc takes a slot (and the padding shrinks by
	 * one) so the class size stays the same.  The automation vfuncs had
	 * one slot left for four and grew the class; this restores the
	 * original 8. */
	gpointer padding[8];
};

/* --- Navigation --- */

/**
 * gsurf_view_normalize_uri:
 * @input: a URI or bare address as typed by the user
 *
 * Normalizes @input into a loadable URI.
 *
 * A bare host such as "duckduckgo.com", "localhost:8080" or "192.168.0.1"
 * gains an "https://" prefix. Filesystem locations become file URIs: absolute
 * paths, "~/…" and "~user/…" paths, "./" and "../" paths, relative paths that
 * contain a slash and do not look like a host, and any relative name that
 * names an existing file or directory. "file:" URIs are canonicalized to the
 * local "file:///…" form when they have no userinfo, port, or foreign host.
 * Their query and fragment are kept. Percent-encoding, dot segments, and
 * scheme case are normalized. A non-local file host is not remapped onto the
 * local disk.
 *
 * Every other scheme ("https://…", "about:blank", "data:…", "mailto:…",
 * "gopher://…", "gemini://…", "view-source:…", and so on) is returned with
 * its original spelling. Search phrases stay unchanged. Leading and trailing
 * whitespace is trimmed. %NULL stays %NULL. Applied automatically by
 * gsurf_view_load_uri(), which is how the command line, the address bar, and
 * embedders load a path.
 *
 * Returns: (transfer full) (nullable): a newly-allocated normalized URI.
 */
gchar       *gsurf_view_normalize_uri(const gchar *input);
void         gsurf_view_load_uri(GsurfView *self, const gchar *uri);

/**
 * gsurf_view_load_link:
 * @self: a #GsurfView
 * @source: the view whose page supplied @uri (may be @self)
 * @uri: the address of a link of that page, or of the load @source was
 *   making
 *
 * gsurf_view_load_uri() for an address that a page chose and not the user:
 * a link opened in another view, a load moved to another view. The engine
 * gives the load the rights it would have in @source: a web page's gopher
 * or gemini link reaches only public hosts on the standard port, while an
 * address given to gsurf_view_load_uri() reaches any.
 *
 * A host that opens a link checks it with gsurf_view_may_open_link()
 * first: this function also moves a load the user asked for, and so
 * refuses no scheme.
 *
 * Since: 0.11.3
 */
void         gsurf_view_load_link(GsurfView *self, GsurfView *source, const gchar *uri);

/**
 * gsurf_view_may_open_link:
 * @source: the view whose page supplied @uri
 * @uri: (nullable): the address of a link of that page
 *
 * Whether a link of @source's page may be opened in another view (a link
 * hint, a middle click, the context menu). Such a load comes from gsurf
 * itself, so the engine does not refuse what it refuses for a click: a web
 * page's link to a file. A page that is a file may open anything. Any
 * other page, and a view without one, may open http, https, ftp, gopher,
 * gemini, data, blob, mailto, magnet and tel addresses and about:blank.
 *
 * It says nothing about the server: gsurf_view_load_link() and
 * gsurf_view_request_link_view() limit where a gopher or gemini link
 * leads. The latter checks this itself.
 *
 * Returns: whether to open it
 *
 * Since: 0.11.3
 */
gboolean     gsurf_view_may_open_link(GsurfView *source, const gchar *uri);

/**
 * gsurf_view_get_link_source:
 * @self: a #GsurfView
 *
 * For a backend's load_uri: whose page supplied the address being loaded.
 *
 * Returns: (transfer none) (nullable): the @source of the
 *   gsurf_view_load_link() call under way, the opener while it runs
 *   gsurf_view_request_link_view(), or %NULL: the user or the host asked
 *
 * Since: 0.11.3
 */
GsurfView   *gsurf_view_get_link_source(GsurfView *self);
void         gsurf_view_load_html(GsurfView *self, const gchar *html, const gchar *base_uri);
void         gsurf_view_reload(GsurfView *self, gboolean bypass_cache);
void         gsurf_view_stop_loading(GsurfView *self);
void         gsurf_view_go_back(GsurfView *self);
void         gsurf_view_go_forward(GsurfView *self);
gboolean     gsurf_view_can_go_back(GsurfView *self);
gboolean     gsurf_view_can_go_forward(GsurfView *self);

/* --- State --- */
const gchar *gsurf_view_get_uri(GsurfView *self);

/**
 * gsurf_view_get_committed_uri:
 * @self: a #GsurfView
 *
 * The URI of the document the view shows, as it was committed. Unlike
 * gsurf_view_get_uri() it never names a page that is still loading (the
 * target of a redirect, or an address just asked for), so a decision
 * about what the current document may do uses this one. A URI change
 * without a new document (a fragment, history.pushState()) is not
 * followed; the origin is the same.
 *
 * Returns: (transfer none) (nullable): the URI, or %NULL before the first
 *   document (a popup's initial empty one included)
 *
 * Since: 0.11.3
 */
const gchar *gsurf_view_get_committed_uri(GsurfView *self);
const gchar *gsurf_view_get_title(GsurfView *self);
gdouble      gsurf_view_get_estimated_load_progress(GsurfView *self);

/* --- Zoom --- */
void         gsurf_view_set_zoom_level(GsurfView *self, gdouble level);
gdouble      gsurf_view_get_zoom_level(GsurfView *self);

/* --- Settings --- */
void         gsurf_view_apply_settings(GsurfView *self, GsurfSettings *settings);

/**
 * gsurf_view_compose_settings:
 * @self: a #GsurfView
 * @uri: (nullable): the page the settings are for
 *
 * The engine settings of a page: the default config's, then the
 * setting-provider modules' rules for @uri (uri_params, useragent,
 * hardening), then its site's own settings
 * (gsurf_site_settings_apply_settings()).
 *
 * Returns: (transfer full) (nullable): the settings, or %NULL without a
 *   default config
 *
 * Since: 0.11.3
 */
GsurfSettings *gsurf_view_compose_settings(GsurfView *self, const gchar *uri);

/**
 * gsurf_view_apply_uri_settings:
 * @self: a #GsurfView
 * @uri: (nullable): the page the settings are for
 *
 * Applies gsurf_view_compose_settings() of @uri. The backends call it
 * when a page is about to replace the current one. Without a default
 * config nothing is applied.
 *
 * Since: 0.11.3
 */
void         gsurf_view_apply_uri_settings(GsurfView *self, const gchar *uri);

/**
 * gsurf_view_reapply_settings:
 * @self: a #GsurfView
 *
 * Applies the engine settings again for the page @self shows (or is about
 * to show), after the configuration or a module's rules changed: what
 * gsurf_view_apply_uri_settings() composes, so the page keeps its
 * per-site settings, unlike gsurf_view_apply_settings() with the
 * config's.
 *
 * Since: 0.11.3
 */
void         gsurf_view_reapply_settings(GsurfView *self);

/**
 * gsurf_view_get_container_user_agent:
 * @self: a #GsurfView
 *
 * The user agent of the view's container (see
 * gsurf_container_registry_set_network()).  gsurf_view_apply_settings()
 * sends it in place of the global user agent; a per-site user agent (the
 * useragent module's rules) still wins.  Setting providers that would set
 * a general default should leave the container's alone.
 *
 * Returns: (transfer none) (nullable): the container's user agent, or
 *   %NULL (since 0.5.5)
 */
const gchar *gsurf_view_get_container_user_agent(GsurfView *self);

/* --- Scripting / capture --- */
void         gsurf_view_run_javascript_async(GsurfView *self, const gchar *script,
                                             GCancellable *cancellable,
                                             GAsyncReadyCallback callback, gpointer user_data);
gchar       *gsurf_view_run_javascript_finish(GsurfView *self, GAsyncResult *result, GError **error);
void         gsurf_view_get_snapshot_async(GsurfView *self, GCancellable *cancellable,
                                           GAsyncReadyCallback callback, gpointer user_data);
GBytes      *gsurf_view_get_snapshot_finish(GsurfView *self, GAsyncResult *result, GError **error);

/* --- Input (since 0.5.10) --- */

/**
 * gsurf_view_send_key:
 * @self: a #GsurfView
 * @keyval: an X/GDK keysym (gsurf_view_keyval_from_name() resolves names)
 * @modifiers: #GsurfKeyMod flags held while it is pressed
 * @error: (out) (optional): return location for a #GError
 *
 * Presses and releases one key in the page, as the keyboard would.  On
 * a backend with native input (GTK3) the page sees a trusted event; on
 * the others it is dispatched from JavaScript and is not trusted.
 *
 * Returns: %TRUE if the input was delivered
 */
gboolean     gsurf_view_send_key(GsurfView *self, guint keyval, guint modifiers,
                                 GError **error);

/**
 * gsurf_view_send_click:
 * @self: a #GsurfView
 * @x: horizontal position in the view, in CSS pixels from its left edge
 * @y: vertical position in the view, in CSS pixels from its top edge
 * @button: 1 left, 2 middle, 3 right
 * @modifiers: #GsurfKeyMod flags held during the click
 * @error: (out) (optional): return location for a #GError
 *
 * Moves the pointer to (@x, @y) and presses and releases @button there.
 * Trusted where the backend has native input, as for gsurf_view_send_key().
 *
 * Returns: %TRUE if the input was delivered
 */
gboolean     gsurf_view_send_click(GsurfView *self, gdouble x, gdouble y, guint button,
                                   guint modifiers, GError **error);

/**
 * gsurf_view_send_text:
 * @self: a #GsurfView
 * @text: UTF-8 text; a newline is the Return key
 * @error: (out) (optional): return location for a #GError
 *
 * Types @text into whatever has the page's focus, one key at a time.
 * Trusted where the backend has native input, as for gsurf_view_send_key().
 *
 * Returns: %TRUE if the input was delivered
 */
gboolean     gsurf_view_send_text(GsurfView *self, const gchar *text, GError **error);

/**
 * gsurf_view_keyval_from_name:
 * @name: a key name -- "Enter", "Tab", "Escape", "Backspace", "Delete",
 *   "ArrowLeft"/"Left", "Home", "PageDown", "space", ... -- or one character
 *
 * The keysym gsurf_view_send_key() takes for @name.  The DOM's names
 * (KeyboardEvent.key) and the X ones are both accepted, case-insensitively
 * for the named keys.
 *
 * Returns: the keysym, or 0 when @name is not a key
 */
guint        gsurf_view_keyval_from_name(const gchar *name);

/**
 * gsurf_view_locate_script:
 * @selector: a CSS selector
 *
 * JavaScript that finds the first element matching @selector, scrolls it
 * into view, focuses it, and evaluates to a JSON array [x, y] -- the
 * centre of its box in view coordinates, ready for
 * gsurf_view_send_click() -- or to null when nothing matches.  The one
 * spelling for every caller that clicks or types "at a selector", so they
 * agree on what "the element" is.
 *
 * Returns: (transfer full): the script
 */
gchar       *gsurf_view_locate_script(const gchar *selector);

/**
 * GsurfViewLocated:
 * @GSURF_VIEW_LOCATED_POINT: the element was found and has a position
 * @GSURF_VIEW_LOCATED_NOTHING: nothing matched (the script gave null, or
 *   something that is not a pair)
 * @GSURF_VIEW_LOCATED_NO_POSITION: an element matched, but its position
 *   is not a number (NaN or infinite: the page is not laid out)
 *
 * What gsurf_view_parse_located() made of a locate script's result.
 *
 * Since: 0.9.1
 */
typedef enum {
	GSURF_VIEW_LOCATED_POINT,
	GSURF_VIEW_LOCATED_NOTHING,
	GSURF_VIEW_LOCATED_NO_POSITION
} GsurfViewLocated;

/**
 * gsurf_view_parse_located:
 * @json: (nullable): what gsurf_view_locate_script() evaluated to, as JSON
 * @x: (out): the x of the point (only for %GSURF_VIEW_LOCATED_POINT)
 * @y: (out): the y of the point (only for %GSURF_VIEW_LOCATED_POINT)
 *
 * Reads a locate script's result. JavaScript turns a NaN or infinite
 * coordinate into null in JSON, so a matched element whose box cannot be
 * measured comes back as [null, null]; that is told apart from "nothing
 * matched" instead of being read as numbers.
 *
 * Returns: what was found
 *
 * Since: 0.9.1
 */
GsurfViewLocated gsurf_view_parse_located(const gchar *json, gdouble *x, gdouble *y);

/* --- Secret hold (since 0.5.13) --- */

/**
 * gsurf_view_set_secret_hold:
 * @self: a #GsurfView
 *
 * Marks the current document as holding a secret (a password or a
 * one-time code typed into it).  Until a main-frame navigation commits
 * a new document, gsurf_view_check_secret_hold() refuses, and the
 * control socket and the mcp module refuse screenshots and scripts on
 * @self.  There is deliberately no call that clears the hold: only
 * leaving the page does (fail closed).  Notifies #GsurfView:secret-hold.
 *
 * Since: 0.5.13
 */
void     gsurf_view_set_secret_hold(GsurfView *self);

/**
 * gsurf_view_get_secret_hold:
 * @self: a #GsurfView
 *
 * Returns: whether a secret hold is on the current document
 *
 * Since: 0.5.13
 */
gboolean gsurf_view_get_secret_hold(GsurfView *self);

/**
 * gsurf_view_check_secret_hold:
 * @self: (nullable): a #GsurfView
 * @what: (nullable): what is being refused, for the message ("page.eval")
 * @error: (out) (optional): return location for a #GError
 *
 * The one gate every page-reading path (screenshots, scripts) passes
 * through.  Fails closed: %NULL or a non-view counts as held.
 *
 * Returns: %TRUE when @self holds no secret; %FALSE with
 *   %G_IO_ERROR_PERMISSION_DENIED otherwise
 *
 * Since: 0.5.13
 */
gboolean gsurf_view_check_secret_hold(GsurfView *self, const gchar *what, GError **error);

/**
 * gsurf_view_set_secret_hold_text:
 * @self: a #GsurfView
 *
 * gsurf_view_set_secret_hold() for a secret typed into a contenteditable
 * element: it is part of the page's text, so reading the text is refused
 * as well (gsurf_view_check_secret_hold_text()) until the hold ends.
 *
 * Since: 0.11.3
 */
void     gsurf_view_set_secret_hold_text(GsurfView *self);

/**
 * gsurf_view_check_secret_hold_text:
 * @self: (nullable): a #GsurfView
 * @what: (nullable): what is being refused, for the message ("page.text")
 * @error: (out) (optional): return location for a #GError
 *
 * The gate for reading the page's rendered text. A secret in a form
 * field is not part of it, so only a hold set with
 * gsurf_view_set_secret_hold_text() refuses. %NULL counts as held.
 *
 * Returns: %TRUE when the text may be read; %FALSE with
 *   %G_IO_ERROR_PERMISSION_DENIED otherwise
 *
 * Since: 0.11.3
 */
gboolean gsurf_view_check_secret_hold_text(GsurfView *self, const gchar *what, GError **error);

/**
 * gsurf_view_check_secret_hold_run:
 * @self: (nullable): a #GsurfView
 * @name: an action name ("print-pdf") or a command line ("js document.title")
 * @error: (out) (optional): return location for a #GError
 *
 * The secret-hold gate for a door that runs actions and commands by name
 * (the control socket's =action.run=, the mcp module's =run_action=).
 * The ones that read the page back -- the =js=, =edit-in-editor=,
 * =inspector= and =userscript-menu= commands and the =print-pdf=,
 * =save-page= and =print= actions -- are refused while @self holds a
 * secret; everything else passes.
 *
 * Returns: %TRUE when @name may run on @self; %FALSE with
 *   %G_IO_ERROR_PERMISSION_DENIED otherwise
 *
 * Since: 0.11.2
 */
gboolean gsurf_view_check_secret_hold_run(GsurfView *self, const gchar *name, GError **error);

/* --- Editing state (DOM focus awareness) --- */

/**
 * gsurf_view_get_editing:
 * @self: a #GsurfView
 *
 * Whether an editable element (text input, textarea, contenteditable,
 * select) is currently focused in the page. The backend keeps this
 * updated from page focus events (and clears it when a load commits or
 * the web process dies); modal input handlers use it to pass keystrokes
 * through to the field instead of treating them as commands, and the
 * published input mode reads INSERT while the active view is editing.
 * Changes are notified as #GsurfView:editing.
 *
 * Returns: %TRUE if the page has an editable element focused
 */
gboolean gsurf_view_get_editing(GsurfView *self);

/**
 * gsurf_view_set_editing:
 * @self: a #GsurfView
 * @editing: whether an editable element is focused
 *
 * Sets the editing state and notifies #GsurfView:editing when it
 * changes. Called by the backend, and by code that focuses a field
 * itself and knows the result before the page's asynchronous report
 * (the modal module's `gi`); not normally used otherwise.
 */
void gsurf_view_set_editing(GsurfView *self, gboolean editing);

/**
 * gsurf_view_blur_editable:
 * @self: a #GsurfView
 *
 * Leaves the focused editable element in the page: blurs
 * `document.activeElement` and clears the editing state at once, so the
 * next key is treated as a command rather than typing (the page's own
 * focusout report arrives asynchronously and would otherwise lag one key
 * behind). Bound to Escape while a page field has focus.
 */
void gsurf_view_blur_editable(GsurfView *self);

/* --- Page fullscreen --- */

/**
 * gsurf_view_get_page_fullscreen:
 * @self: a #GsurfView
 *
 * Whether the page holds an element fullscreen (a video's fullscreen
 * button, element.requestFullscreen()). The backend keeps this updated
 * from the engine's enter/leave fullscreen reports and clears it when the
 * web process dies. Changes are notified as #GsurfView:page-fullscreen.
 *
 * Returns: %TRUE while the page is fullscreen
 *
 * Since: 0.8.5
 */
gboolean gsurf_view_get_page_fullscreen(GsurfView *self);

/**
 * gsurf_view_set_page_fullscreen:
 * @self: a #GsurfView
 * @fullscreen: whether the page is fullscreen
 *
 * Sets the page fullscreen state and notifies #GsurfView:page-fullscreen
 * when it changes. Called by the backend; not normally used otherwise.
 *
 * Since: 0.8.5
 */
void gsurf_view_set_page_fullscreen(GsurfView *self, gboolean fullscreen);

/**
 * gsurf_view_exit_page_fullscreen:
 * @self: a #GsurfView
 *
 * Asks the page to leave fullscreen (document.exitFullscreen()), the way
 * its own exit button does. Asynchronous: #GsurfView:page-fullscreen
 * turns %FALSE when the engine reports the exit. Does nothing when the
 * page is not fullscreen. Bound to Escape, and to the toggle-fullscreen
 * action, while the page is fullscreen.
 *
 * Since: 0.8.5
 */
void gsurf_view_exit_page_fullscreen(GsurfView *self);

/* --- Audio: mute and playing-audio (since 0.9.0; docs/media.org) --- */

/**
 * gsurf_view_get_muted:
 * @self: a #GsurfView
 *
 * Whether the page's audio is muted (#GsurfView:muted).
 *
 * Returns: %TRUE while the page is muted
 *
 * Since: 0.9.0
 */
gboolean gsurf_view_get_muted(GsurfView *self);

/**
 * gsurf_view_set_muted:
 * @self: a #GsurfView
 * @muted: whether to mute the page
 *
 * Mutes or unmutes every sound of the page (media elements and Web
 * Audio), as the engine's per-page mute does. The flag belongs to the
 * view: it survives navigations and a web process crash. Notifies
 * #GsurfView:muted when it changes. Backends without audio keep the flag
 * only.
 *
 * Since: 0.9.0
 */
void gsurf_view_set_muted(GsurfView *self, gboolean muted);

/**
 * gsurf_view_toggle_muted:
 * @self: a #GsurfView
 *
 * Flips #GsurfView:muted (the tab-mute-toggle command).
 *
 * Returns: the new state: %TRUE when the page is now muted
 *
 * Since: 0.9.0
 */
gboolean gsurf_view_toggle_muted(GsurfView *self);

/**
 * gsurf_view_get_playing_audio:
 * @self: a #GsurfView
 *
 * Whether the page is playing audio, as the engine reports it
 * (#GsurfView:playing-audio). A muted page that plays still counts.
 *
 * Returns: %TRUE while the page plays audio
 *
 * Since: 0.9.0
 */
gboolean gsurf_view_get_playing_audio(GsurfView *self);

/**
 * gsurf_view_set_playing_audio:
 * @self: a #GsurfView
 * @playing: whether the page plays audio
 *
 * Sets #GsurfView:playing-audio and notifies it when it changes. Called
 * by the backend from the engine's reports; not normally used otherwise.
 *
 * Since: 0.9.0
 */
void gsurf_view_set_playing_audio(GsurfView *self, gboolean playing);

/* --- Tab memory: discard and scroll restore (since 0.10.0; docs/tab-memory.org) --- */

/**
 * gsurf_view_discard:
 * @self: a #GsurfView
 * @scroll_x: the page's horizontal scroll offset, in CSS pixels, to
 *   bring back when the view is restored
 * @scroll_y: the page's vertical scroll offset, in CSS pixels
 * @error: (out) (optional): return location for a #GError
 *
 * Unloads the page of a tab the user is not looking at, to free its
 * memory, while the #GsurfView itself stays: its id, opener, container
 * and place in the window and the tab tree do not change. The URI, the
 * title, the favicon, the back/forward history and the scroll position
 * are kept; what lived only in the page (form contents, script state)
 * is lost. While discarded, gsurf_view_get_uri() and
 * gsurf_view_get_title() answer the saved values, the view emits no
 * load, URI, title, progress, favicon or web-process signals, and
 * #GsurfView:discarded is %TRUE.
 *
 * gsurf_view_undiscard() brings the page back; so do the navigation
 * calls (gsurf_view_load_uri(), gsurf_view_load_html(),
 * gsurf_view_reload(), gsurf_view_go_back(), gsurf_view_go_forward()).
 * Deciding which views to discard (never the active or a visible one,
 * one playing audio, one being edited, ...) is the caller's business:
 * see the tab_discard module.
 *
 * Discarding a view that is already discarded succeeds and changes
 * nothing.
 *
 * Returns: %TRUE when the view is discarded; %FALSE with @error set when
 *   the backend cannot discard (%G_IO_ERROR_NOT_SUPPORTED) or the view
 *   shows nothing worth keeping (no URI or about:blank,
 *   %G_IO_ERROR_INVALID_ARGUMENT)
 *
 * Since: 0.10.0
 */
gboolean gsurf_view_discard(GsurfView *self, gdouble scroll_x, gdouble scroll_y,
                            GError **error);

/**
 * gsurf_view_undiscard:
 * @self: a #GsurfView
 *
 * Brings a discarded view's page back: its back/forward history is
 * restored, its current entry loads again, and once that load finishes
 * the scroll position given to gsurf_view_discard() is restored (see
 * gsurf_view_restore_scroll()). Until the page commits,
 * gsurf_view_get_uri() and gsurf_view_get_title() still answer the
 * saved values. Does nothing for a view that is not discarded.
 *
 * Returns: %TRUE when the view was discarded and now loads again
 *
 * Since: 0.10.0
 */
gboolean gsurf_view_undiscard(GsurfView *self);

/**
 * gsurf_view_get_discarded:
 * @self: a #GsurfView
 *
 * Returns: whether the view's page is discarded (#GsurfView:discarded)
 *
 * Since: 0.10.0
 */
gboolean gsurf_view_get_discarded(GsurfView *self);

/**
 * gsurf_view_get_waking:
 * @self: a #GsurfView
 *
 * Whether a discarded view is on its way back: gsurf_view_undiscard()
 * (or activating the tab, or a reload) started loading its page and
 * nothing committed yet. A navigation asked for meanwhile
 * (gsurf_view_load_uri(), back, forward) ends it. A module that moves
 * navigations elsewhere leaves this load alone: it is the tab's own page
 * coming back, not the tab going somewhere.
 *
 * Returns: whether the view's discarded page is loading again
 *
 * Since: 0.11.3
 */
gboolean gsurf_view_get_waking(GsurfView *self);

/**
 * gsurf_view_get_discarded_scroll:
 * @self: a #GsurfView
 * @scroll_x: (out) (optional): the saved horizontal offset
 * @scroll_y: (out) (optional): the saved vertical offset
 *
 * The scroll position a discarded view restores, as given to
 * gsurf_view_discard(). Both are 0 for a view that is not discarded.
 *
 * Returns: whether the view is discarded
 *
 * Since: 0.10.0
 */
gboolean gsurf_view_get_discarded_scroll(GsurfView *self, gdouble *scroll_x,
                                         gdouble *scroll_y);

/**
 * gsurf_view_restore_scroll:
 * @self: a #GsurfView
 * @scroll_x: the horizontal offset to scroll to, in CSS pixels
 * @scroll_y: the vertical offset to scroll to, in CSS pixels
 *
 * Arms a scroll restore for the load about to start (call it just
 * before gsurf_view_load_uri(), as session restore does): when that
 * load finishes the page is scrolled to (@scroll_x, @scroll_y), and once
 * more after the page's `load` event and a short delay, for content that
 * lays out late. A page the user scrolls, clicks or types into first
 * is left where the user put it. A second navigation before the first
 * finishes cancels the restore; so does (0, 0), which is where a page
 * starts anyway. The scroll runs in an isolated script world, so page
 * scripts cannot see or intercept it.
 *
 * Since: 0.10.0
 */
void gsurf_view_restore_scroll(GsurfView *self, gdouble scroll_x, gdouble scroll_y);

/* --- Keyboard focus --- */

/**
 * gsurf_view_focus:
 * @self: a #GsurfView
 *
 * Moves keyboard focus onto the page itself, away from window chrome such
 * as the address bar or the find bar. Backends without toolkit focus (the
 * libregnum backend) treat this as a no-op.
 */
void gsurf_view_focus(GsurfView *self);

/* --- Embedding --- */
/**
 * gsurf_view_get_native_widget:
 * @self: a #GsurfView
 *
 * Returns the underlying native widget (a #GtkWidget) as an opaque
 * pointer so the abstract API does not leak the GTK type. Embedders
 * cast it in their own GTK-aware code.
 *
 * Returns: (transfer none): the native widget, or %NULL
 */
gpointer     gsurf_view_get_native_widget(GsurfView *self);

/* --- Extended API --- */

/**
 * gsurf_view_show_inspector:
 * @self: a #GsurfView
 *
 * Opens the web inspector / developer tools, if supported.
 */
void gsurf_view_show_inspector(GsurfView *self);

/**
 * gsurf_view_add_user_script:
 * @self: a #GsurfView
 * @source: the JavaScript source
 * @at_end: inject at document end (%TRUE) or start (%FALSE)
 *
 * Injects a user script into all frames of the view.
 */
void gsurf_view_add_user_script(GsurfView *self, const gchar *source, gboolean at_end);

/**
 * gsurf_view_add_user_style:
 * @self: a #GsurfView
 * @css: the CSS source
 *
 * Applies a user stylesheet to the view.
 */
void gsurf_view_add_user_style(GsurfView *self, const gchar *css);

/**
 * gsurf_view_clear_user_content:
 * @self: a #GsurfView
 *
 * Removes all injected user scripts and stylesheets.
 */
void gsurf_view_clear_user_content(GsurfView *self);

/**
 * gsurf_view_find:
 * @self: a #GsurfView
 * @text: the text to search for
 * @case_sensitive: whether the search is case-sensitive
 * @forward: search forward (%TRUE) or backward (%FALSE)
 *
 * Starts an in-page text search.
 */
void gsurf_view_find(GsurfView *self, const gchar *text, gboolean case_sensitive, gboolean forward);

/**
 * gsurf_view_find_next:
 * @self: a #GsurfView
 *
 * Moves to the next search match.
 */
void gsurf_view_find_next(GsurfView *self);

/**
 * gsurf_view_find_previous:
 * @self: a #GsurfView
 *
 * Moves to the previous search match.
 */
void gsurf_view_find_previous(GsurfView *self);

/**
 * gsurf_view_set_cookie_accept_policy:
 * @self: a #GsurfView
 * @policy: 0 = always, 1 = never, 2 = no third-party
 *
 * Sets the cookie accept policy on the view's network session.
 */
void gsurf_view_set_cookie_accept_policy(GsurfView *self, gint policy);

/**
 * gsurf_view_export_async:
 * @self: a #GsurfView
 * @kind: save as MHTML, print to PDF, or print with the dialog
 * @path: (nullable) (type filename): the file for MHTML and PDF (an
 *   absolute path; "~" is expanded); ignored for the dialog
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (closure user_data): called when the page is saved or printed
 * @user_data: data for @callback
 *
 * Saves or prints the page, as C-x C-s (save-page), C-x C-p (print-pdf)
 * and C-x C-P (print) do. A dialog the user cancels fails with
 * %G_IO_ERROR_CANCELLED; a backend that cannot fails with
 * %G_IO_ERROR_NOT_SUPPORTED.
 *
 * Since: 0.7.0
 */
void gsurf_view_export_async(GsurfView *self, GsurfViewExport kind, const gchar *path,
                             GCancellable *cancellable, GAsyncReadyCallback callback,
                             gpointer user_data);

/**
 * gsurf_view_export_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult given to the callback
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_export_async().
 *
 * Returns: %TRUE when the page was saved or printed
 *
 * Since: 0.7.0
 */
gboolean gsurf_view_export_finish(GsurfView *self, GAsyncResult *result, GError **error);

/* --- View source (since 0.9.0) --- */

/**
 * gsurf_view_get_source_async:
 * @self: a #GsurfView
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (closure user_data): called when the bytes are read
 * @user_data: data for @callback
 *
 * Reads the original bytes of the page's main resource: the response body
 * as the server sent it (after content decoding), not the live DOM. A page
 * that builds itself with JavaScript therefore shows its bootstrap
 * document, not what it later rendered. Finish with
 * gsurf_view_get_source_finish(), which also gives the response's MIME
 * type. A view with no page fails with %G_IO_ERROR_NOT_FOUND; a backend
 * that cannot read resources fails with %G_IO_ERROR_NOT_SUPPORTED.
 *
 * Since: 0.9.0
 */
void gsurf_view_get_source_async(GsurfView *self, GCancellable *cancellable,
                                 GAsyncReadyCallback callback, gpointer user_data);

/**
 * gsurf_view_get_source_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult given to the callback
 * @mime_type: (out) (optional) (nullable) (transfer full): return location
 *   for the response's MIME type ("text/html"), or %NULL when unknown
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_get_source_async().
 *
 * Returns: (transfer full) (nullable): the main resource's bytes, or
 *   %NULL with @error set
 *
 * Since: 0.9.0
 */
GBytes *gsurf_view_get_source_finish(GsurfView *self, GAsyncResult *result,
                                     gchar **mime_type, GError **error);

/**
 * gsurf_view_add_cookie_async:
 * @self: a #GsurfView
 * @cookie: the cookie to add (copied before this returns)
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (closure user_data): called when the cookie is stored
 * @user_data: data for @callback
 *
 * Adds @cookie to the cookie store of the view's network session (its
 * container's, when it has one), replacing a cookie with the same name,
 * domain and path. Pages of that session send it from the next request.
 * Fails with %G_IO_ERROR_NOT_SUPPORTED on a backend without cookies.
 *
 * Since: 0.5.11
 */
void gsurf_view_add_cookie_async(GsurfView *self, const GsurfCookie *cookie,
                                 GCancellable *cancellable,
                                 GAsyncReadyCallback callback, gpointer user_data);

/**
 * gsurf_view_add_cookie_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult given to the callback
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_add_cookie_async().
 *
 * Returns: %TRUE when the cookie was stored
 *
 * Since: 0.5.11
 */
gboolean gsurf_view_add_cookie_finish(GsurfView *self, GAsyncResult *result, GError **error);

/**
 * gsurf_view_send_page_message_async:
 * @self: a #GsurfView
 * @name: the message name a web-process extension answers
 * @params: (nullable): the message parameters; a floating reference is sunk
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (nullable) (closure user_data): completion callback
 * @user_data: data for @callback
 *
 * Sends the message @name to the web process showing @self's page, where
 * a web-process extension (gsurf_web_process_extension_register()) answers
 * it.  Finish with gsurf_view_send_page_message_finish().  No extension
 * handling @name, or a backend without web processes, completes with
 * %G_IO_ERROR_NOT_SUPPORTED.
 *
 * Since: 0.6.0
 */
void gsurf_view_send_page_message_async(GsurfView *self, const gchar *name, GVariant *params,
                                        GCancellable *cancellable,
                                        GAsyncReadyCallback callback, gpointer user_data);

/**
 * gsurf_view_send_page_message_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult passed to the callback
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_send_page_message_async().
 *
 * Returns: (transfer full) (nullable): the reply's parameters (an empty
 *   tuple when the reply has none), or %NULL with @error set
 *
 * Since: 0.6.0
 */
GVariant *gsurf_view_send_page_message_finish(GsurfView *self, GAsyncResult *result,
                                              GError **error);

/**
 * gsurf_view_set_proxy:
 * @self: a #GsurfView
 * @uri: (nullable): a proxy URI (e.g. "socks5://127.0.0.1:9050"), "" or
 *   %NULL to use the system default
 *
 * Sets the network proxy for the view's web context.
 */
void gsurf_view_set_proxy(GsurfView *self, const gchar *uri);

/**
 * gsurf_view_copy_uri:
 * @self: a #GsurfView
 *
 * Copies the current URI to the clipboard.
 */
void gsurf_view_copy_uri(GsurfView *self);

/**
 * gsurf_view_read_clipboard_text:
 * @self: a #GsurfView
 *
 * Returns: (transfer full) (nullable): the clipboard text
 */
gchar *gsurf_view_read_clipboard_text(GsurfView *self);

/**
 * gsurf_view_copy_text:
 * @self: a #GsurfView
 * @text: the text
 *
 * Puts @text on the clipboard (the CLIPBOARD selection of the view's
 * display). A backend without a clipboard copies nothing; see
 * gsurf_view_can_copy_text().
 *
 * Since: 0.10.0
 */
void gsurf_view_copy_text(GsurfView *self, const gchar *text);

/**
 * gsurf_view_can_copy_text:
 * @self: a #GsurfView
 *
 * Returns: whether gsurf_view_copy_text() reaches a clipboard
 *
 * Since: 0.10.0
 */
gboolean gsurf_view_can_copy_text(GsurfView *self);

/**
 * gsurf_view_add_user_script_for:
 * @self: a #GsurfView
 * @source: the JavaScript source
 * @at_end: inject at document end (%TRUE) or start (%FALSE)
 * @allow: (nullable) (array zero-terminated=1): URL allow-patterns, %NULL = all
 *
 * Injects a user script, optionally scoped to URLs matching @allow.
 */
void gsurf_view_add_user_script_for(GsurfView *self, const gchar *source,
                                    gboolean at_end, const gchar *const *allow);

/**
 * gsurf_view_add_user_style_for:
 * @self: a #GsurfView
 * @css: the CSS source
 * @allow: (nullable) (array zero-terminated=1): URL allow-patterns, %NULL = all
 *
 * Applies a user stylesheet, optionally scoped to URLs matching @allow.
 */
void gsurf_view_add_user_style_for(GsurfView *self, const gchar *css, const gchar *const *allow);

/**
 * gsurf_view_add_content_filter:
 * @self: a #GsurfView
 * @identifier: a stable id for the compiled filter
 * @json_rules: a WebKit content-blocker JSON ruleset
 *
 * Compiles and applies a content-blocker ruleset (sub-resource blocking).
 */
void gsurf_view_add_content_filter(GsurfView *self, const gchar *identifier, const gchar *json_rules);

/**
 * gsurf_view_remove_content_filter:
 * @self: a #GsurfView
 * @identifier: the id given to gsurf_view_add_content_filter()
 *
 * Takes a content-blocker ruleset off @self again (a module switched
 * off at run time). The backend's add_content_filter vfunc is called
 * with %NULL rules, which means "remove".
 *
 * Since: 0.11.2
 */
void gsurf_view_remove_content_filter(GsurfView *self, const gchar *identifier);

/**
 * gsurf_view_get_hovered_uri:
 * @self: a #GsurfView
 *
 * Returns: (transfer none) (nullable): the link URI under the pointer
 */
const gchar *gsurf_view_get_hovered_uri(GsurfView *self);

/**
 * gsurf_view_set_hovered_uri:
 * @self: a #GsurfView
 * @uri: (nullable): the hovered link URI
 *
 * Backend setter; emits #GsurfView::hovered-uri-changed.
 */
void gsurf_view_set_hovered_uri(GsurfView *self, const gchar *uri);

/* --- Identity, opener and container --- */

/**
 * gsurf_view_get_id:
 * @self: a #GsurfView
 *
 * Returns: a process-unique, never reused id (starting at 1), assigned
 *   at construction. Stable across tab moves, so the tab tree, sessions
 *   and the MCP interface can refer to views by it.
 */
guint64 gsurf_view_get_id(GsurfView *self);

/**
 * gsurf_view_lookup:
 * @id: a view id
 *
 * Returns: (transfer none) (nullable): the live view with @id, or %NULL
 */
GsurfView *gsurf_view_lookup(guint64 id);

/**
 * gsurf_view_get_opener:
 * @self: a #GsurfView
 *
 * The view this one was opened from (link in new tab, popup, hint), set
 * at construction. Held weakly: %NULL once the opener is finalized.
 *
 * Returns: (transfer none) (nullable): the opener
 */
GsurfView *gsurf_view_get_opener(GsurfView *self);

/**
 * gsurf_view_get_opener_id:
 * @self: a #GsurfView
 *
 * Returns: the opener's id, kept after the opener closes, or 0 for a
 *   view opened by the user (new tab, startup)
 */
guint64 gsurf_view_get_opener_id(GsurfView *self);

/**
 * gsurf_view_get_container_id:
 * @self: a #GsurfView
 *
 * Returns: (transfer none) (nullable): the id of the container (see
 *   #GsurfContainerRegistry) this view browses in, or %NULL for the
 *   default container. Fixed for the life of the view.
 */
const gchar *gsurf_view_get_container_id(GsurfView *self);

/**
 * gsurf_view_get_related:
 * @self: a #GsurfView
 *
 * Returns: whether this view is a popup created as a related view of its
 *   opener (sharing its web process and session)
 */
gboolean gsurf_view_get_related(GsurfView *self);

/**
 * gsurf_view_get_session:
 * @self: a #GsurfView
 *
 * For backends: the native session of the view's container, acquired
 * during construction (a WebKitWebContext on WebKitGTK 4.1, a
 * WebKitNetworkSession on 6.0).
 *
 * Returns: (transfer none) (nullable): the native session, or %NULL for
 *   the engine default
 */
gpointer gsurf_view_get_session(GsurfView *self);

/**
 * gsurf_view_get_initial_uri:
 * @self: a #GsurfView
 *
 * Returns: (transfer none) (nullable): the URI given at construction as a
 *   hint for container placement (it is not loaded automatically)
 */
const gchar *gsurf_view_get_initial_uri(GsurfView *self);

/**
 * gsurf_view_get_favicon:
 * @self: a #GsurfView
 *
 * Returns the page favicon in the backend's native image type: a
 * cairo_surface_t on GTK3/WebKitGTK 4.1, a GdkTexture on GTK4/6.0.
 * Toolkit-aware callers (the tabs module) cast it.
 *
 * Returns: (transfer none) (nullable): the favicon, or %NULL
 */
gpointer gsurf_view_get_favicon(GsurfView *self);

/* --- Script worlds and messages --- */

/**
 * gsurf_view_register_script_message:
 * @self: a #GsurfView
 * @name: the handler name scripts post to
 * @world: (nullable): script world name, %NULL for the page's main world
 *
 * Lets scripts in @world call
 * `window.webkit.messageHandlers.<name>.postMessage(value)`. Each message
 * is delivered as #GsurfView::script-message with detail @name and the
 * value serialized as JSON. Registering the same name twice is a no-op.
 * Backends without script messaging ignore it.
 */
void gsurf_view_register_script_message(GsurfView *self, const gchar *name,
                                        const gchar *world);

/**
 * gsurf_view_add_user_script_in_world:
 * @self: a #GsurfView
 * @source: the JavaScript source
 * @at_end: inject at document end (%TRUE) or start (%FALSE)
 * @allow: (nullable) (array zero-terminated=1): URL allow-patterns
 * @world: (nullable): script world name, %NULL for the main world
 *
 * Injects a user script into every frame, in an isolated world when
 * @world is set: such scripts share the DOM with the page but not its
 * JavaScript globals, so the page cannot read or tamper with them.
 */
void gsurf_view_add_user_script_in_world(GsurfView *self, const gchar *source,
                                         gboolean at_end, const gchar *const *allow,
                                         const gchar *world);

/**
 * gsurf_view_add_tagged_user_script:
 * @self: a #GsurfView
 * @tag: a name for the script's group (a module's own prefix, e.g.
 *   "userscripts:3fa2b1c4"), for gsurf_view_remove_tagged_user_scripts()
 * @source: the JavaScript source
 * @flags: when and in which frames it runs (#GsurfUserScriptFlags)
 * @allow: (nullable) (array zero-terminated=1): WebKit URL patterns the
 *   script is limited to, %NULL for every page
 * @block: (nullable) (array zero-terminated=1): WebKit URL patterns the
 *   script never runs on, %NULL for none
 * @world: (nullable): script world name, %NULL for the page's main world
 *
 * Injects a user script that can be taken back with
 * gsurf_view_remove_tagged_user_scripts(), unlike the other user-script
 * calls (whose scripts only gsurf_view_clear_user_content() removes, along
 * with every other module's). Like them it applies from the next
 * document on: a page already shown keeps what ran in it. Any number of
 * scripts may share a tag. A backend without tagged scripts adds it
 * through gsurf_view_add_user_script_in_world() (@block and
 * %GSURF_USER_SCRIPT_TOP_FRAME ignored), and it cannot be removed.
 *
 * Since: 0.11.0
 */
void gsurf_view_add_tagged_user_script(GsurfView *self, const gchar *tag, const gchar *source,
                                       GsurfUserScriptFlags flags, const gchar *const *allow,
                                       const gchar *const *block, const gchar *world);

/**
 * gsurf_view_remove_tagged_user_scripts:
 * @self: a #GsurfView
 * @tag: the tag given to gsurf_view_add_tagged_user_script()
 *
 * Removes every user script added under @tag, from the next document on.
 * An unknown tag is ignored.
 *
 * Since: 0.11.0
 */
void gsurf_view_remove_tagged_user_scripts(GsurfView *self, const gchar *tag);

/**
 * gsurf_view_run_javascript_in_world_async:
 * @self: a #GsurfView
 * @script: JavaScript to evaluate in the main frame
 * @world: (nullable): script world name, %NULL for the main world
 * @cancellable: (nullable): a #GCancellable
 * @callback: (scope async) (nullable) (closure user_data): completion callback
 * @user_data: data for @callback
 *
 * Like gsurf_view_run_javascript_async() but in script world @world, and
 * the #GAsyncResult's source object is @self (not the native web view).
 * Finish with gsurf_view_run_javascript_in_world_finish(). A backend
 * without script worlds completes with %G_IO_ERROR_NOT_SUPPORTED.
 */
void gsurf_view_run_javascript_in_world_async(GsurfView *self, const gchar *script,
                                              const gchar *world, GCancellable *cancellable,
                                              GAsyncReadyCallback callback, gpointer user_data);

/**
 * GSURF_VIEW_CHROME_WORLD:
 *
 * The script world gsurf's own in-page chrome runs in (the fallback
 * minibuffer, the keybind-help overlay): the page's scripts cannot see
 * the state it keeps on its elements there.
 *
 * Since: 0.11.2
 */
#define GSURF_VIEW_CHROME_WORLD "gsurf-chrome"

/**
 * gsurf_view_run_chrome_javascript:
 * @self: a #GsurfView
 * @script: JavaScript drawing gsurf's own in-page UI
 *
 * Fire and forget @script in %GSURF_VIEW_CHROME_WORLD, so properties it
 * sets on page elements stay out of the page's reach. A backend without
 * script worlds (--lrg) runs it in the main world instead.
 *
 * Since: 0.11.2
 */
void gsurf_view_run_chrome_javascript(GsurfView *self, const gchar *script);

/**
 * gsurf_view_run_javascript_in_world_finish:
 * @self: a #GsurfView
 * @result: the #GAsyncResult passed to the callback
 * @error: return location for a #GError
 *
 * Finishes gsurf_view_run_javascript_in_world_async().
 *
 * Returns: (transfer full) (nullable): the value as a string (strings
 *   as-is, anything else as JSON), or %NULL on error
 */
gchar *gsurf_view_run_javascript_in_world_finish(GsurfView *self, GAsyncResult *result,
                                                 GError **error);

/**
 * gsurf_view_emit_script_message:
 * @self: a #GsurfView
 * @name: the handler name
 * @json: (nullable): the posted value as JSON
 *
 * Backend helper: emits #GsurfView::script-message.
 */
void gsurf_view_emit_script_message(GsurfView *self, const gchar *name, const gchar *json);

/* --- Signal emission helpers (for backend subclasses) --- */
void gsurf_view_emit_load_changed(GsurfView *self, GsurfLoadEvent event);
void gsurf_view_emit_uri_changed(GsurfView *self, const gchar *uri);
void gsurf_view_emit_title_changed(GsurfView *self, const gchar *title);
void gsurf_view_emit_progress_changed(GsurfView *self, gdouble progress);
void gsurf_view_emit_favicon_changed(GsurfView *self);
/**
 * gsurf_view_emit_create_view:
 * @self: a #GsurfView
 * @uri: (nullable): requested popup URI
 *
 * Returns: (transfer none) (nullable): the host-owned popup view, or %NULL to block
 */
GsurfView *gsurf_view_emit_create_view(GsurfView *self, const gchar *uri);

/**
 * gsurf_view_request_new_view:
 * @self: a #GsurfView
 * @uri: the address to open
 * @background: keep @self active (%TRUE) or activate the new view
 *
 * Asks the host to open @uri in a new tab whose opener is @self (emits
 * #GsurfView::new-view-requested). Kiosk mode refuses.
 *
 * Returns: %TRUE when the host opened it
 *
 * Since: 0.4.2
 */
gboolean   gsurf_view_request_new_view(GsurfView *self, const gchar *uri, gboolean background);

/**
 * gsurf_view_request_link_view:
 * @self: a #GsurfView
 * @uri: the address of a link of @self's page
 * @background: keep @self active (%TRUE) or activate the new view
 *
 * gsurf_view_request_new_view() for a link of the page: a view the host
 * creates and loads meanwhile, with @self as its opener, gets
 * gsurf_view_load_link()'s rights instead of the user's. A link that
 * gsurf_view_may_open_link() refuses is not requested; the echo area says
 * so.
 *
 * Returns: %TRUE when the host opened it
 *
 * Since: 0.11.3
 */
gboolean   gsurf_view_request_link_view(GsurfView *self, const gchar *uri, gboolean background);

/**
 * gsurf_view_has_new_view_handler:
 * @self: a #GsurfView
 *
 * Returns: whether a host handles #GsurfView::new-view-requested for
 *   @self (the context menu offers "Open Link in New Tab" only then)
 *
 * Since: 0.4.2
 */
gboolean   gsurf_view_has_new_view_handler(GsurfView *self);
void gsurf_view_emit_web_process_terminated(GsurfView *self);

G_END_DECLS

#endif /* GSURF_VIEW_H */
