/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * gsurf-webkit-common.h - WebKit signal handling shared by GTK3 and GTK4
 *
 * Copyright (C) 2026 Zach Podbielniak
 *
 * The parts of a WebKit view backend that are the same on WebKitGTK 4.1
 * and 6.0: module context-menu entries, download destinations, TLS
 * exceptions, permission requests, hovered links and popup creation.
 */
#ifndef GSURF_WEBKIT_COMMON_H
#define GSURF_WEBKIT_COMMON_H

#ifdef GSURF_BACKEND_GTK4
#include <webkit/webkit.h>
#else
#include <webkit2/webkit2.h>
#endif

#include "core/gsurf-view.h"
#include "window/gsurf-window.h"

G_BEGIN_DECLS

/* GSURF_WEBKIT_MENU_NEW_TAB_ACTION: the name of the GAction behind the
 * "Open Link in New Tab" item (tests find the item by it). */
#define GSURF_WEBKIT_MENU_NEW_TAB_ACTION "gsurf-open-link-new-tab"

/* Rework @menu for @view: on a link, when the host handles
 * #GsurfView::new-view-requested, WebKit's "Open Link in New Window"
 * (a popup, in gsurf a related tab) becomes "Open Link in New Tab" (a
 * background tab, @view's child); then the entries contributed by
 * context-menu-provider modules for @hit are appended. */
void gsurf_webkit_common_populate_menu(GsurfView *view, WebKitContextMenu *menu,
                                       WebKitHitTestResult *hit);

/* Follow @download: let download-handler modules choose its destination,
 * mirror it onto a #GsurfDownload (progress, bytes, destination, state)
 * announced with gsurf_module_manager_add_download(), and cancel the
 * transfer when that #GsurfDownload is cancelled. */
void gsurf_webkit_common_track_download(WebKitDownload *download);

/* Ask cert-handler modules whether to proceed past @errors for the host
 * of @failing_uri; on success the certificate is allowed and the page
 * reloaded. Returns %TRUE when handled. */
gboolean gsurf_webkit_common_handle_tls_error(WebKitWebView *webview,
                                              const gchar *failing_uri,
                                              GTlsCertificate *certificate,
                                              GTlsCertificateFlags errors);

/* Which page's engine settings are in force in a view (since 0.11.3).
 *
 * WebKit reads them in three places: the web process of the current
 * document, a new web process when WebKit makes one for the next document
 * (a snapshot of the settings of that moment; later changes reach it only
 * once it is committed), and the request (the user agent). So:
 *
 *  - a load the host asks for has its target's settings at once
 *    (gsurf_webkit_common_host_load()): its first request carries the
 *    site's user agent, and so does a redirect of it;
 *  - a load the page starts has them when the main frame's response is
 *    accepted (gsurf_webkit_common_decide_response()): WebKit commits, and
 *    runs the first script, only after that answer. Not at the navigation
 *    decision, which does not say whether it is about the main frame or a
 *    subframe, and not before the response: until then they are in force
 *    for the OLD document, which could start a load of a trusted site to
 *    get that site's rights. Where
 *    sites have different settings WebKitGTK 6 is kept from changing the
 *    web process for such a load, and a main frame's load takes away at
 *    its start what the target may not do, for the new process a
 *    Cross-Origin-Opener-Policy response gets all the same;
 *  - a commit without a response (the back/forward cache, about:blank)
 *    has them at the commit (gsurf_view_emit_load_changed());
 *  - a load that ends without a new document (a download, a 204, a
 *    failure, a stop, an ignored navigation) gives the page its own back.
 *
 * gsurf_webkit_common_track_settings() sets it up for @webview; the
 * handlers go with the backend's (by data). */
void gsurf_webkit_common_track_settings(GsurfView *view, WebKitWebView *webview);

/* The host is about to load @uri (an address, a reload, HTML with that
 * base). */
void gsurf_webkit_common_host_load(GsurfView *view, WebKitWebView *webview, const gchar *uri);

/* A navigation decision, of any frame, that will go ahead. */
void gsurf_webkit_common_navigation_accepted(GsurfView *view, WebKitWebView *webview,
                                             WebKitNavigationAction *action);

/* Whether a view's native web view is gone (the wrapper was disposed while
 * an operation of it ran), with @error set: for the _finish() functions,
 * since WebKit's would return nothing and no error. */
gboolean gsurf_webkit_common_is_closed(WebKitWebView *webview, GError **error);

/* Dispatch a permission request to permission-handler modules. Returns
 * %TRUE when a module allowed or denied it. */
gboolean gsurf_webkit_common_handle_permission(GsurfView *view,
                                               WebKitPermissionRequest *request);

/* A RESPONSE policy decision: when it is the main frame's main resource
 * and displayable, ask navigation-hook modules
 * (gsurf_module_manager_dispatch_main_response()), then put the page's
 * settings in force (gsurf_webkit_common_track_settings()). Returns %TRUE when a
 * module vetoed it and the decision was ignored; %FALSE leaves the
 * decision to the caller (and WebKit's default handler). */
gboolean gsurf_webkit_common_decide_response(GsurfView *view, WebKitWebView *webview,
                                             WebKitPolicyDecision *decision);

/* Track the hovered link for a #GsurfView. */
void gsurf_webkit_common_mouse_target(GsurfView *view, WebKitHitTestResult *hit);

/* A view's load_uri: @source is the web view whose page supplied @uri
 * (gsurf_view_get_link_source()), or %NULL when the user or the host did. */
void gsurf_webkit_common_load_uri(GsurfView *view, WebKitWebView *webview, const gchar *uri,
                                  WebKitWebView *source);

/* gsurf_window_emit_key_press() for a toolkit window: the active view is
 * told of the key first, which its widget may never see. */
gboolean gsurf_webkit_common_emit_key(GsurfWindow *window, guint keyval, guint keycode,
                                      guint mods);

/* WebKit's "create" request: let the host create a related view for the
 * popup and return its native widget (or %NULL to block it). */
GtkWidget *gsurf_webkit_common_create(GsurfView *view, WebKitNavigationAction *action);

/* Add @cookie to @manager, @view's session cookie store. The task's source
 * object is @view, so gsurf_view_add_cookie_finish() finishes it. */
/* GsurfViewClass.export_page for a WebKit view (since 0.7.0): MHTML with
 * webkit_web_view_save_to_file(), PDF with a dialog-less print operation
 * to the "Print to File" printer, and the print dialog. Takes @task. */
void     gsurf_webkit_common_export_page(GsurfView *view, WebKitWebView *webview,
                                         GsurfViewExport kind, const gchar *path,
                                         GTask *task);

/* GsurfViewClass.get_source for a WebKit view (since 0.9.0): the main
 * resource's data (webkit_web_resource_get_data()) as a #GBytes, with the
 * response's MIME type as the task data. Takes @task. */
void     gsurf_webkit_common_get_source(WebKitWebView *webview, GTask *task);

void     gsurf_webkit_common_add_cookie_async(GsurfView *view, WebKitCookieManager *manager,
                                              const GsurfCookie *cookie,
                                              GCancellable *cancellable,
                                              GAsyncReadyCallback callback,
                                              gpointer user_data);

/* Send @name with @params (may be NULL) to @webview's page, where a
 * web-process extension answers, and complete @task (taken) with the
 * reply's parameters (gsurf_view_send_page_message_finish()); a message
 * nobody handles is G_IO_ERROR_NOT_SUPPORTED. */
void     gsurf_webkit_common_send_page_message(WebKitWebView *webview, const gchar *name,
                                               GVariant *params, GTask *task);

/* The focus tracker content script (document start, every frame). Each
 * frame posts {f: frame token, t: is top frame, e: editable focused} to
 * the "gsurfFocus" message handler whenever focus moves inside it; see
 * gsurf_webkit_common_focus_message(). */
extern const gchar gsurf_webkit_focus_tracker_js[];

/* Fold one "gsurfFocus" message from any frame of @view into its
 * editing state (gsurf_view_set_editing()). Only one element is focused
 * at a time, so an editable report from any frame wins; a "not editable"
 * report clears the state only when it comes from the top frame (focus
 * is not in a subframe, else the top frame stays silent) or from the
 * frame that reported the focused field. A late report from a frame
 * focus has already left can therefore not override the current one. */
void gsurf_webkit_common_focus_message(GsurfView *view, JSCValue *value);

/* Follow @webview's "enter-fullscreen" / "leave-fullscreen" into @view's
 * #GsurfView:page-fullscreen (since 0.8.5). WebKit still performs the
 * switch itself; gsurf only needs to know, so Escape and the
 * toggle-fullscreen action can leave it (gsurf_view_exit_page_fullscreen()). */
void gsurf_webkit_common_track_fullscreen(GsurfView *view, WebKitWebView *webview);

/* Keep @view's #GsurfView:muted and #GsurfView:playing-audio in step with
 * @webview (since 0.9.0): setting the view's flag mutes the engine
 * (webkit_web_view_set_is_muted()), and WebKit's is-muted /
 * is-playing-audio reports flow back into the view. */
void gsurf_webkit_common_track_audio(GsurfView *view, WebKitWebView *webview);

/* Tagged user scripts (since 0.11.0; gsurf_view_add_tagged_user_script()):
 * with @source, add a script under @tag to @ucm; with @source NULL,
 * remove every script added under @tag. The tag table lives on @ucm.
 * gsurf_webkit_common_forget_tagged_scripts() drops the table (after
 * webkit_user_content_manager_remove_all_scripts()). */
void gsurf_webkit_common_tagged_user_script(WebKitUserContentManager *ucm, const gchar *tag,
                                            const gchar *source, GsurfUserScriptFlags flags,
                                            const gchar *const *allow,
                                            const gchar *const *block, const gchar *world);
void gsurf_webkit_common_forget_tagged_scripts(WebKitUserContentManager *ucm);

/* The website policies a new web view is constructed with (since
 * 0.9.0): autoplay ALLOW while `modules.media.enabled` is set in the
 * default config (the media module's page script enforces its policy),
 * else NULL: WebKit's default. Transfer full. */
WebKitWebsitePolicies *gsurf_webkit_common_new_website_policies(void);

G_END_DECLS

#endif
