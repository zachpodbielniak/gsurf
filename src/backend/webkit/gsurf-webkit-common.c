/*
 * gsurf-webkit-common.c - WebKit signal handling shared by GTK3 and GTK4
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "backend/webkit/gsurf-webkit-common.h"
#include "backend/webkit/gsurf-webkit-protocol.h"
#include "boxed/gsurf-hit-test.h"
#include "boxed/gsurf-menu-item.h"
#include "module/gsurf-module-manager.h"
#include "config/gsurf-config.h"
#include "core/gsurf-site-settings.h"

#include <string.h>

/* --- focus tracking --- */

/*
 * Per frame: the deep active element (through open shadow roots, since
 * document.activeElement is only the shadow host); a frame whose deep
 * active element is an <iframe>/<frame> says nothing (that subframe
 * reports). Editable: contenteditable (inherited), <textarea>, <select>,
 * text-like <input> (text, search, email, url, tel, password, number,
 * date, ...; not buttons, checkboxes, files, ranges, colours) and
 * anything inside role=textbox/searchbox/combobox. Reports on focusin,
 * on focusout (once the focus has settled), at start (top frame always,
 * resetting the state for a new page; a subframe only when it starts
 * with a focused field), when a frame goes away while focused, and when
 * a page comes back from the back/forward cache (no new start then).
 * While a field has the focus, a MutationObserver on its document (and
 * its shadow root) notices the field being removed or replaced, which
 * moves the focus without any focusout (single-page apps re-rendering a
 * search box, a closing dialog): the report then says the focus is gone.
 */
const gchar gsurf_webkit_focus_tracker_js[] =
	"(function(){if(window.__gsurfFT)return;window.__gsurfFT=1;"
	"var id=Math.random().toString(36).slice(2)+Date.now().toString(36);"
	"var top=false;try{top=(window.top===window);}catch(x){}"
	"var NOT=/^(button|submit|reset|checkbox|radio|file|image|range|color|hidden)$/;"
	"function deep(){var a=document.activeElement;"
	"while(a&&a.shadowRoot&&a.shadowRoot.activeElement)a=a.shadowRoot.activeElement;return a;}"
	"function ed(e){if(!e||e.nodeType!==1)return false;if(e.isContentEditable)return true;"
	"var t=e.tagName;if(t==='TEXTAREA'||t==='SELECT')return true;"
	"if(t==='INPUT')return !NOT.test(String(e.type||'text').toLowerCase());"
	"try{if(e.closest('[role=textbox],[role=searchbox],[role=combobox]'))return true;}catch(x){}"
	"return false;}"
	"function post(v){try{window.webkit.messageHandlers.gsurfFocus.postMessage({f:id,t:top,e:v});}catch(x){}}"
	"var cur=null,mo=null;"
	"function watch(e){if(mo){mo.disconnect();mo=null;}cur=e;"
	"if(!e||typeof MutationObserver!=='function')return;"
	"mo=new MutationObserver(function(){if(cur&&(!cur.isConnected||deep()!==cur))snd();});"
	"var o={childList:true,subtree:true};mo.observe(document,o);"
	"var r=e.getRootNode?e.getRootNode():null;if(r&&r!==document&&r.nodeType===11)mo.observe(r,o);}"
	"function snd(){var a=deep();if(a&&(a.tagName==='IFRAME'||a.tagName==='FRAME')){watch(null);return;}"
	"var v=ed(a);watch(v?a:null);post(v);}"
	"document.addEventListener('focusin',snd,true);"
	"document.addEventListener('focusout',function(){setTimeout(snd,0);},true);"
	"window.addEventListener('pagehide',function(){if(!top)post(false);},true);"
	"window.addEventListener('pageshow',function(ev){if(ev.persisted)snd();},true);"
	"if(top)snd();else{var a0=deep();if(ed(a0)){watch(a0);post(true);}}})()";

/* "enter-fullscreen": the page asked for fullscreen. Record it and let
 * WebKit go on (FALSE), which fullscreens the toplevel window. */
static gboolean
on_enter_fullscreen(
	WebKitWebView *webview,
	gpointer       user_data
){
	(void)webview;
	gsurf_view_set_page_fullscreen(GSURF_VIEW(user_data), TRUE);
	return FALSE;
}

/* "leave-fullscreen": the page left fullscreen (its exit button,
 * document.exitFullscreen(), a navigation). Record it; WebKit restores
 * the window (FALSE). */
static gboolean
on_leave_fullscreen(
	WebKitWebView *webview,
	gpointer       user_data
){
	(void)webview;
	gsurf_view_set_page_fullscreen(GSURF_VIEW(user_data), FALSE);
	return FALSE;
}

void
gsurf_webkit_common_track_fullscreen(GsurfView *view, WebKitWebView *webview)
{
	g_return_if_fail(GSURF_IS_VIEW(view));
	g_return_if_fail(WEBKIT_IS_WEB_VIEW(webview));

	/* The view owns the web view, so @view outlives these handlers. */
	g_signal_connect(webview, "enter-fullscreen",
		G_CALLBACK(on_enter_fullscreen), view);
	g_signal_connect(webview, "leave-fullscreen",
		G_CALLBACK(on_leave_fullscreen), view);
}

/* --- audio: mute and playing-audio (since 0.9.0) --- */

/* "notify::is-muted" on the web view: the engine's mute flag changed
 * (gsurf set it, or WebKit did). Mirror it into the view; the view's
 * setter stops at an unchanged value, so gsurf's own change ends here. */
static void
on_webview_notify_muted(
	WebKitWebView *webview,
	GParamSpec    *pspec,
	gpointer       user_data
){
	(void)pspec;
	gsurf_view_set_muted(GSURF_VIEW(user_data), webkit_web_view_get_is_muted(webview));
}

/* "notify::is-playing-audio" on the web view: the page started or
 * stopped making sound. */
static void
on_webview_notify_playing_audio(
	WebKitWebView *webview,
	GParamSpec    *pspec,
	gpointer       user_data
){
	(void)pspec;
	gsurf_view_set_playing_audio(GSURF_VIEW(user_data),
		webkit_web_view_is_playing_audio(webview));
}

/* "notify::muted" on the GsurfView: someone (the tab-mute-toggle command,
 * page.mute, the media module) set the flag. Push it into the engine
 * unless it already agrees (the engine's own report lands here too). */
static void
on_view_notify_muted(
	GsurfView  *view,
	GParamSpec *pspec,
	gpointer    user_data
){
	WebKitWebView *webview = WEBKIT_WEB_VIEW(user_data);
	gboolean muted = gsurf_view_get_muted(view);

	(void)pspec;
	if (webkit_web_view_get_is_muted(webview) != muted)
		webkit_web_view_set_is_muted(webview, muted);
}

WebKitWebsitePolicies *
gsurf_webkit_common_new_website_policies(void)
{
	GsurfConfig *config = gsurf_config_get_default();

	/* WebKit's own default (allow without sound on current WebKitGTK)
	 * stays unless the media module is configured on: then the module's
	 * page script decides, and the engine must not refuse sound first,
	 * or `autoplay: allow` could not allow anything. The policy is fixed
	 * for the web view's life (construct-only), which is why the module
	 * enforces its per-site rules in the page instead. */
	if (config == NULL || !config->modules.media.enabled)
		return NULL;
	return webkit_website_policies_new_with_policies("autoplay", WEBKIT_AUTOPLAY_ALLOW, NULL);
}

void
gsurf_webkit_common_track_audio(GsurfView *view, WebKitWebView *webview)
{
	g_return_if_fail(GSURF_IS_VIEW(view));
	g_return_if_fail(WEBKIT_IS_WEB_VIEW(webview));

	/* 1. Start from the same state: a view muted before its web view
	 *    existed (a C caller setting the property at construction) wins
	 *    over the engine's default (unmuted). */
	if (gsurf_view_get_muted(view))
		webkit_web_view_set_is_muted(webview, TRUE);
	gsurf_view_set_playing_audio(view, webkit_web_view_is_playing_audio(webview));

	/* 2. Engine -> view. The view owns the web view, so @view outlives
	 *    these handlers. */
	g_signal_connect(webview, "notify::is-muted",
		G_CALLBACK(on_webview_notify_muted), view);
	g_signal_connect(webview, "notify::is-playing-audio",
		G_CALLBACK(on_webview_notify_playing_audio), view);

	/* 3. View -> engine, dropped automatically with the web view. */
	g_signal_connect_object(view, "notify::muted",
		G_CALLBACK(on_view_notify_muted), webview, 0);
}

#define EDITING_FRAME_KEY "gsurf-editing-frame"

void
gsurf_webkit_common_focus_message(GsurfView *view, JSCValue *value)
{
	g_autoptr(JSCValue) frame_value = NULL;
	g_autoptr(JSCValue) top_value = NULL;
	g_autoptr(JSCValue) editing_value = NULL;
	g_autofree gchar *frame = NULL;
	const gchar *current;
	gboolean editing;
	gboolean top;

	g_return_if_fail(GSURF_IS_VIEW(view));

	/* A bare boolean (an older tracker): take it as is. */
	if (jsc_value_is_boolean(value)) {
		gsurf_view_set_editing(view, jsc_value_to_boolean(value));
		return;
	}
	if (!jsc_value_is_object(value))
		return;
	frame_value = jsc_value_object_get_property(value, "f");
	top_value = jsc_value_object_get_property(value, "t");
	editing_value = jsc_value_object_get_property(value, "e");
	frame = jsc_value_is_string(frame_value) ? jsc_value_to_string(frame_value) : NULL;
	editing = jsc_value_to_boolean(editing_value);
	top = jsc_value_to_boolean(top_value);
	current = g_object_get_data(G_OBJECT(view), EDITING_FRAME_KEY);

	if (editing) {
		/* Focus is in this frame's field: whatever any other frame said
		 * before is stale (only one element has focus). */
		g_object_set_data_full(G_OBJECT(view), EDITING_FRAME_KEY,
			g_steal_pointer(&frame), g_free);
		gsurf_view_set_editing(view, TRUE);
	} else if (top || (frame != NULL && g_strcmp0(frame, current) == 0)) {
		g_object_set_data(G_OBJECT(view), EDITING_FRAME_KEY, NULL);
		gsurf_view_set_editing(view, FALSE);
	}
}

/* --- context menu --- */

/* A context-menu item contributed by a module: run its shell command. */
static void
on_menu_action_activate(GSimpleAction *action, GVariant *param, gpointer user_data)
{
	const gchar *command = g_object_get_data(G_OBJECT(action), "gsurf-command");
	g_autoptr(GError) error = NULL;

	(void)param;
	(void)user_data;
	if (command != NULL && !g_spawn_command_line_async(command, &error))
		g_warning("gsurf context-menu: %s", error ? error->message : "spawn failed");
}

/* Build a GsurfHitTest from a WebKit hit-test result. */
static GsurfHitTest *
hit_test_from_webkit(WebKitHitTestResult *r)
{
	GsurfHitTest *ht = gsurf_hit_test_new();
	guint ctx = 0;

	if (webkit_hit_test_result_context_is_link(r)) {
		ctx |= GSURF_HIT_TEST_LINK;
		gsurf_hit_test_set_link_uri(ht, webkit_hit_test_result_get_link_uri(r));
		gsurf_hit_test_set_link_label(ht, webkit_hit_test_result_get_link_label(r));
	}
	if (webkit_hit_test_result_context_is_image(r)) {
		ctx |= GSURF_HIT_TEST_IMAGE;
		gsurf_hit_test_set_image_uri(ht, webkit_hit_test_result_get_image_uri(r));
	}
	if (webkit_hit_test_result_context_is_media(r)) {
		ctx |= GSURF_HIT_TEST_MEDIA;
		gsurf_hit_test_set_media_uri(ht, webkit_hit_test_result_get_media_uri(r));
	}
	if (webkit_hit_test_result_context_is_editable(r))
		ctx |= GSURF_HIT_TEST_EDITABLE;
	if (webkit_hit_test_result_context_is_scrollbar(r))
		ctx |= GSURF_HIT_TEST_SCROLLBAR;
	gsurf_hit_test_set_context(ht, ctx);
	return ht;
}

/* "Open Link in New Tab": ask the host for a background child tab of
 * the view the menu was opened in (held weakly: the tab may close while
 * the menu is up). */
static void
on_open_link_new_tab(GSimpleAction *action, GVariant *param, gpointer user_data)
{
	GWeakRef *ref = g_object_get_data(G_OBJECT(action), "gsurf-view");
	const gchar *uri = g_object_get_data(G_OBJECT(action), "gsurf-uri");
	g_autoptr(GsurfView) view = ref != NULL ? g_weak_ref_get(ref) : NULL;

	(void)param;
	(void)user_data;
	if (view != NULL && uri != NULL)
		gsurf_view_request_link_view(view, uri, TRUE);
}

static void
weak_ref_free(gpointer data)
{
	g_weak_ref_clear(data);
	g_free(data);
}

/* On a link, replace WebKit's "Open Link in New Window" with our "Open
 * Link in New Tab" at the same position. gsurf shows every view of a
 * process in one window, so WebKit's item would only open a related
 * foreground tab (a popup sharing the page's session); without a host
 * handler (an embedder that never connected new-view-requested) the
 * stock item stays. */
static void
replace_new_window_item(GsurfView *view, WebKitContextMenu *menu, WebKitHitTestResult *hit)
{
	g_autoptr(GSimpleAction) action = NULL;
	GWeakRef *ref;
	GList *items;
	GList *l;
	guint position = 0;

	if (view == NULL || !webkit_hit_test_result_context_is_link(hit) ||
	    webkit_hit_test_result_get_link_uri(hit) == NULL ||
	    !gsurf_view_has_new_view_handler(view))
		return;

	/* 1. Find (and drop) the stock item. */
	items = webkit_context_menu_get_items(menu);
	for (l = items; l != NULL; l = l->next, position++) {
		WebKitContextMenuItem *item = l->data;

		if (webkit_context_menu_item_get_stock_action(item) ==
		    WEBKIT_CONTEXT_MENU_ACTION_OPEN_LINK_IN_NEW_WINDOW) {
			webkit_context_menu_remove(menu, item);
			break;
		}
	}

	/* 2. Our item in its place (first, when WebKit offered none). */
	if (l == NULL)
		position = 0;
	action = g_simple_action_new(GSURF_WEBKIT_MENU_NEW_TAB_ACTION, NULL);
	ref = g_new0(GWeakRef, 1);
	g_weak_ref_init(ref, view);
	g_object_set_data_full(G_OBJECT(action), "gsurf-view", ref, weak_ref_free);
	g_object_set_data_full(G_OBJECT(action), "gsurf-uri",
		g_strdup(webkit_hit_test_result_get_link_uri(hit)), g_free);
	g_signal_connect(action, "activate", G_CALLBACK(on_open_link_new_tab), NULL);
	webkit_context_menu_insert(menu,
		webkit_context_menu_item_new_from_gaction(G_ACTION(action),
			"Open Link in New Tab", NULL), (gint)position);
}

void
gsurf_webkit_common_populate_menu(GsurfView *view, WebKitContextMenu *menu,
                                  WebKitHitTestResult *hit_result)
{
	GsurfHitTest *hit = hit_test_from_webkit(hit_result);
	GPtrArray *items = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_menu_item_free);
	guint i;

	replace_new_window_item(view, menu, hit_result);

	gsurf_module_manager_dispatch_populate_menu(gsurf_module_manager_get_default(),
		hit, items);

	if (items->len > 0)
		webkit_context_menu_append(menu, webkit_context_menu_item_new_separator());

	for (i = 0; i < items->len; i++) {
		GsurfMenuItem *mi = g_ptr_array_index(items, i);
		g_autofree gchar *action_name = NULL;
		GSimpleAction *act;

		if (gsurf_menu_item_get_is_separator(mi)) {
			webkit_context_menu_append(menu, webkit_context_menu_item_new_separator());
			continue;
		}
		action_name = g_strdup_printf("gsurf-menu-%u", i);
		act = g_simple_action_new(action_name, NULL);
		g_object_set_data_full(G_OBJECT(act), "gsurf-command",
			g_strdup(gsurf_menu_item_get_arg(mi)), g_free);
		g_signal_connect(act, "activate", G_CALLBACK(on_menu_action_activate), NULL);
		webkit_context_menu_append(menu,
			webkit_context_menu_item_new_from_gaction(G_ACTION(act),
				gsurf_menu_item_get_label(mi), NULL));
		g_object_unref(act);
	}

	g_ptr_array_unref(items);
	gsurf_hit_test_free(hit);
}

/* --- downloads --- */

/* The #GsurfDownload mirroring a WebKitDownload (owned by it), and the
 * flags that remember what already happened to it. */
#define MIRROR_KEY "gsurf-download"
#define ADDED_KEY  "gsurf-download-added"
#define DONE_KEY   "gsurf-download-done"

static GsurfDownload *
mirror_of(WebKitDownload *download)
{
	return g_object_get_data(G_OBJECT(download), MIRROR_KEY);
}

/* A destination as WebKit reports it, as a filesystem path: WebKitGTK
 * 6.0 speaks paths, 4.1 file:// URIs. */
static gchar *
destination_path(const gchar *destination)
{
	if (destination == NULL)
		return NULL;
	if (g_str_has_prefix(destination, "file:")) {
		gchar *path = g_filename_from_uri(destination, NULL, NULL);

		if (path != NULL)
			return path;
	}
	return g_strdup(destination);
}

/* Copy the engine's byte counts and progress onto the mirror. The
 * progress goes last so a progress-changed observer sees current bytes. */
static void
sync_progress(WebKitDownload *download, GsurfDownload *mirror)
{
	WebKitURIResponse *response = webkit_download_get_response(download);

	if (gsurf_download_get_state(mirror) != GSURF_DOWNLOAD_ACTIVE)
		return;
	if (response != NULL)
		gsurf_download_set_total_bytes(mirror,
			webkit_uri_response_get_content_length(response));
	gsurf_download_set_received_bytes(mirror,
		webkit_download_get_received_data_length(download));
	gsurf_download_set_progress(mirror, webkit_download_get_estimated_progress(download));
}

static void
on_download_received_data(WebKitDownload *download, guint64 length, gpointer user_data)
{
	GsurfDownload *mirror = mirror_of(download);

	(void)length;
	(void)user_data;
	if (mirror != NULL)
		sync_progress(download, mirror);
}

static void
on_download_created_destination(WebKitDownload *download, const gchar *destination,
                                gpointer user_data)
{
	GsurfDownload *mirror = mirror_of(download);
	g_autofree gchar *path = destination_path(destination);

	(void)user_data;
	if (mirror != NULL && path != NULL)
		gsurf_download_set_destination(mirror, path);
}

/* WebKit's failed: a cancellation we asked for (the mirror is already
 * CANCELLED), the user's cancellation, or a real error. */
static void
on_download_failed(WebKitDownload *download, GError *error, gpointer user_data)
{
	GsurfDownload *mirror = mirror_of(download);

	(void)user_data;
	g_object_set_data(G_OBJECT(download), DONE_KEY, GINT_TO_POINTER(1));
	if (mirror == NULL || gsurf_download_get_state(mirror) != GSURF_DOWNLOAD_ACTIVE)
		return;
	if (g_error_matches(error, WEBKIT_DOWNLOAD_ERROR, WEBKIT_DOWNLOAD_ERROR_CANCELLED_BY_USER)) {
		gsurf_download_set_state(mirror, GSURF_DOWNLOAD_CANCELLED);
		return;
	}
	g_warning("gsurf downloads: '%s' -> '%s' failed: %s",
		gsurf_download_get_uri(mirror) != NULL ? gsurf_download_get_uri(mirror) : "(no uri)",
		gsurf_download_get_destination(mirror) != NULL
			? gsurf_download_get_destination(mirror) : "(no destination)",
		error != NULL ? error->message : "unknown error");
	gsurf_download_set_state(mirror, GSURF_DOWNLOAD_FAILED);
}

/* WebKit's finished follows failed too; only a still-active mirror
 * completed. An unknown total becomes what arrived. */
static void
on_download_finished(WebKitDownload *download, gpointer user_data)
{
	GsurfDownload *mirror = mirror_of(download);

	(void)user_data;
	g_object_set_data(G_OBJECT(download), DONE_KEY, GINT_TO_POINTER(1));
	if (mirror == NULL || gsurf_download_get_state(mirror) != GSURF_DOWNLOAD_ACTIVE)
		return;
	sync_progress(download, mirror);
	if (gsurf_download_get_total_bytes(mirror) == 0)
		gsurf_download_set_total_bytes(mirror, gsurf_download_get_received_bytes(mirror));
	if (gsurf_download_get_destination(mirror) == NULL) {
		g_autofree gchar *path = destination_path(webkit_download_get_destination(download));

		gsurf_download_set_destination(mirror, path);
	}
	gsurf_download_set_progress(mirror, 1.0);
	gsurf_download_set_state(mirror, GSURF_DOWNLOAD_FINISHED);
}

/* The mirror turned CANCELLED (gsurf_download_cancel(): the downloads
 * list, download.cancel): stop the engine's transfer, unless it is over.
 * Connected with g_signal_connect_object(), so it goes with @user_data. */
static void
on_mirror_state(GsurfDownload *mirror, GParamSpec *pspec, gpointer user_data)
{
	WebKitDownload *download = WEBKIT_DOWNLOAD(user_data);

	(void)pspec;
	if (gsurf_download_get_state(mirror) == GSURF_DOWNLOAD_CANCELLED &&
	    g_object_get_data(G_OBJECT(download), DONE_KEY) == NULL)
		webkit_download_cancel(download);
}

static gboolean
on_download_decide_destination(WebKitDownload *download, const gchar *suggested,
                               gpointer user_data)
{
	WebKitURIRequest *req = webkit_download_get_request(download);
	const gchar *uri = req ? webkit_uri_request_get_uri(req) : NULL;
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfDownload *mirror = mirror_of(download);
	g_autofree gchar *path = gsurf_module_manager_dispatch_decide_destination(mgr, uri,
		suggested);
	gboolean decided = FALSE;

	(void)user_data;

	/* 1. Hand the chosen path to WebKit, in the form its version takes. */
	if (path != NULL) {
#ifdef GSURF_BACKEND_GTK4
		/* WebKitGTK 6.0 takes a filesystem path. */
		webkit_download_set_destination(download, path);
		decided = TRUE;
#else
		/* WebKitGTK 4.1 takes a file:// URI. */
		g_autofree gchar *file_uri = g_filename_to_uri(path, NULL, NULL);

		if (file_uri != NULL)
			webkit_download_set_destination(download, file_uri);
		else
			g_warning("gsurf downloads: cannot make a file URI of '%s'", path);
		decided = file_uri != NULL;
#endif
	}

	/* 2. Announce the mirror once, now that it has a name (and a path,
	 * unless WebKit picks it; created-destination fills that in). */
	if (mirror != NULL && g_object_get_data(G_OBJECT(download), ADDED_KEY) == NULL) {
		g_object_set_data(G_OBJECT(download), ADDED_KEY, GINT_TO_POINTER(1));
		gsurf_download_set_uri(mirror, uri);
		gsurf_download_set_suggested_filename(mirror, suggested);
		if (decided)
			gsurf_download_set_destination(mirror, path);
		gsurf_module_manager_add_download(mgr, mirror);
	}
	return decided;
}

void
gsurf_webkit_common_track_download(WebKitDownload *download)
{
	WebKitURIRequest *req = webkit_download_get_request(download);
	GsurfDownload *mirror;

	/* The mirror lives as long as the engine's download (and as long as
	 * any listener, the downloads module, keeps its own reference). */
	mirror = gsurf_download_new(req != NULL ? webkit_uri_request_get_uri(req) : NULL);
	g_object_set_data_full(G_OBJECT(download), MIRROR_KEY, mirror, g_object_unref);
	g_signal_connect_object(mirror, "notify::state", G_CALLBACK(on_mirror_state),
		download, 0);

	g_signal_connect(download, "decide-destination",
		G_CALLBACK(on_download_decide_destination), NULL);
	g_signal_connect(download, "created-destination",
		G_CALLBACK(on_download_created_destination), NULL);
	g_signal_connect(download, "received-data",
		G_CALLBACK(on_download_received_data), NULL);
	g_signal_connect(download, "failed", G_CALLBACK(on_download_failed), NULL);
	g_signal_connect(download, "finished", G_CALLBACK(on_download_finished), NULL);
}

/* --- TLS, permissions, hover --- */

gboolean
gsurf_webkit_common_handle_tls_error(WebKitWebView *wv, const gchar *failing_uri,
                                     GTlsCertificate *cert, GTlsCertificateFlags errors)
{
	g_autoptr(GUri) parsed = g_uri_parse(failing_uri, G_URI_FLAGS_NONE, NULL);
	const gchar *host = parsed ? g_uri_get_host(parsed) : NULL;

	if (host == NULL)
		return FALSE;
	if (gsurf_module_manager_dispatch_verify_cert(gsurf_module_manager_get_default(),
			host, errors) != GSURF_TLS_PROCEED)
		return FALSE;

	/* The exception belongs to the session the view browses in, so a
	 * container's exception never leaks into another container. */
#ifdef GSURF_BACKEND_GTK4
	webkit_network_session_allow_tls_certificate_for_host(
		webkit_web_view_get_network_session(wv), cert, host);
#else
	webkit_web_context_allow_tls_certificate_for_host(
		webkit_web_view_get_context(wv), cert, host);
#endif
	webkit_web_view_load_uri(wv, failing_uri);
	return TRUE;
}

/* --- which page's settings are in force (see the header) --- */

/* Object data on a web view. */
#define SETTINGS_STATE_KEY "gsurf-settings-state"

typedef struct {
	gchar    *host_uri;   /* the host's load under way, or NULL */
	gboolean  unsettled;  /* the committed page's may not be in force */
} SettingsState;

static void
settings_state_free(gpointer data)
{
	SettingsState *state = data;

	g_free(state->host_uri);
	g_free(state);
}

static SettingsState *
settings_state(WebKitWebView *webview)
{
	SettingsState *state = g_object_get_data(G_OBJECT(webview), SETTINGS_STATE_KEY);

	if (state == NULL) {
		state = g_new0(SettingsState, 1);
		g_object_set_data_full(G_OBJECT(webview), SETTINGS_STATE_KEY, state,
			settings_state_free);
	}
	return state;
}

/* What a page may do, as offsets into #GsurfSettings. */
static const gsize rights[] = {
	G_STRUCT_OFFSET(GsurfSettings, javascript),
	G_STRUCT_OFFSET(GsurfSettings, images),
	G_STRUCT_OFFSET(GsurfSettings, webgl),
	G_STRUCT_OFFSET(GsurfSettings, webaudio),
	G_STRUCT_OFFSET(GsurfSettings, media_stream),
	G_STRUCT_OFFSET(GsurfSettings, webrtc),
	G_STRUCT_OFFSET(GsurfSettings, js_can_open_windows),
	G_STRUCT_OFFSET(GsurfSettings, js_can_access_clipboard),
};

#define RIGHT(settings, i) G_STRUCT_MEMBER(gboolean, (settings), rights[i])

/* Whether @uri names the page @other names (the fragment aside). */
static gboolean
same_page(const gchar *uri, const gchar *other)
{
	gsize n;

	if (uri == NULL || other == NULL)
		return FALSE;
	n = strcspn(uri, "#");
	return n == strcspn(other, "#") && strncmp(uri, other, n) == 0;
}

/* Let WebKit choose a new web process for a cross-site navigation (its
 * default), or not. WebKitGTK 4.1 never does. */
static void
set_process_swap(WebKitWebView *webview, gboolean enabled)
{
#ifdef GSURF_BACKEND_GTK4
	static WebKitFeature *feature = NULL;
	static gboolean looked = FALSE;
	WebKitSettings *settings = webkit_web_view_get_settings(webview);

	if (!looked) {
		g_autoptr(WebKitFeatureList) all = webkit_settings_get_all_features();
		gsize i;

		looked = TRUE;
		for (i = 0; i < webkit_feature_list_get_length(all); i++) {
			WebKitFeature *f = webkit_feature_list_get(all, i);

			if (g_strcmp0(webkit_feature_get_identifier(f),
					"ProcessSwapOnCrossSiteNavigation") == 0)
				feature = webkit_feature_ref(f);
		}
		if (feature == NULL)
			g_warning("gsurf: WebKit has no ProcessSwapOnCrossSiteNavigation switch: "
				"per-site settings may miss the first scripts after a followed link");
	}
	if (feature != NULL &&
	    webkit_settings_get_feature_enabled(settings, feature) != enabled)
		webkit_settings_set_feature_enabled(settings, feature, enabled);
#else
	(void)webview;
	(void)enabled;
#endif
}

/* A load the page started goes to @uri: what @uri may not do is off from
 * here on, for the old document too; nothing is added. */
static void
take_rights(GsurfView *view, SettingsState *state, const gchar *uri)
{
	g_autoptr(GsurfSettings) now = gsurf_view_compose_settings(view,
		gsurf_view_get_committed_uri(view));
	g_autoptr(GsurfSettings) next = gsurf_view_compose_settings(view, uri);
	gboolean less = FALSE;
	guint i;

	if (now == NULL || next == NULL)
		return;
	for (i = 0; i < G_N_ELEMENTS(rights); i++) {
		if (RIGHT(now, i) && !RIGHT(next, i)) {
			RIGHT(now, i) = FALSE;
			less = TRUE;
		}
	}
	if (less) {
		state->unsettled = TRUE;
		gsurf_view_apply_settings(view, now);
	}
}

#ifdef GSURF_BACKEND_GTK4
/* Whether any rule gives sites different rights: `sites:` and the user's
 * choices, uri_params, hardening's WebRTC exemptions. */
static gboolean
rights_vary_by_site(void)
{
	static const gchar *const keys[] = {
		"javascript", "images", "webgl", "webaudio", "media_stream", "webrtc"
	};
	GsurfSiteSettings *sites = gsurf_site_settings_get_default();
	GsurfConfig *cfg = gsurf_config_get_default();
	guint i;

	for (i = 0; sites != NULL && i < G_N_ELEMENTS(keys); i++) {
		g_autoptr(GPtrArray) rules = gsurf_site_settings_list_rules(sites, keys[i]);

		if (rules->len > 0)
			return TRUE;
	}
	if (cfg == NULL)
		return FALSE;
	if (cfg->modules.uri_params.enabled && cfg->modules.uri_params.rules != NULL &&
	    cfg->modules.uri_params.rules->len > 0)
		return TRUE;
	if (!cfg->modules.hardening.enabled || cfg->modules.hardening.webrtc ||
	    cfg->modules.hardening.exempt == NULL)
		return FALSE;
	for (i = 0; i < cfg->modules.hardening.exempt->len; i++) {
		const GsurfHardeningConfigExemption *rule =
			g_ptr_array_index(cfg->modules.hardening.exempt, i);

		/* Without `skip:` the site is exempt from everything. */
		if (rule != NULL && (rule->skip == NULL ||
		    g_strv_contains((const gchar * const *)rule->skip, "webrtc") ||
		    g_strv_contains((const gchar * const *)rule->skip, "all")))
			return TRUE;
	}
	return FALSE;
}

/* Whether @uri's settings differ from the page's (a rule of a module not
 * named above, a user agent). */
static gboolean
settings_differ(GsurfView *view, const gchar *uri)
{
	g_autoptr(GsurfSettings) now = gsurf_view_compose_settings(view,
		gsurf_view_get_committed_uri(view));
	g_autoptr(GsurfSettings) next = gsurf_view_compose_settings(view, uri);
	guint i;

	if (now == NULL || next == NULL)
		return FALSE;
	for (i = 0; i < G_N_ELEMENTS(rights); i++)
		if (RIGHT(now, i) != RIGHT(next, i))
			return TRUE;
	return g_strcmp0(now->user_agent, next->user_agent) != 0;
}
#endif

void
gsurf_webkit_common_host_load(GsurfView *view, WebKitWebView *webview, const gchar *uri)
{
	SettingsState *state = settings_state(webview);

	g_free(state->host_uri);
	state->host_uri = g_strdup(uri);
	state->unsettled = TRUE;
	set_process_swap(webview, TRUE);
	gsurf_view_apply_uri_settings(view, uri);
}

void
gsurf_webkit_common_navigation_accepted(GsurfView *view, WebKitWebView *webview,
                                        WebKitNavigationAction *action)
{
	SettingsState *state = settings_state(webview);
	const gchar *uri = webkit_uri_request_get_uri(webkit_navigation_action_get_request(action));

	/* 1. A redirect of the main frame (only then is the view's URI the
	 *    redirect's target). The host's load: the target's settings, so
	 *    that the next request carries the right user agent. The page's
	 *    own: the target may get a new web process with a copy of the
	 *    present settings, which must not allow more than its own. */
	if (webkit_navigation_action_is_redirect(action) &&
	    g_strcmp0(uri, webkit_web_view_get_uri(webview)) == 0) {
		if (state->host_uri != NULL)
			gsurf_webkit_common_host_load(view, webview, uri);
		else
			take_rights(view, state, uri);
		return;
	}

#ifdef GSURF_BACKEND_GTK4
	/* 2. The page's own: the new document has to come to this web
	 *    process, which a change reaches at the response, when sites have
	 *    different settings. A new process starts with a copy of the
	 *    present ones, and where a redirect leads is not known yet.
	 *    Undone at the next commit; for a subframe it changes nothing. */
	if (!same_page(uri, state->host_uri) &&
	    (rights_vary_by_site() || settings_differ(view, uri)))
		set_process_swap(webview, FALSE);
#endif
}

/* A request of the page or of a load under way. The main frame's: the
 * load of a new document has started. */
static void
on_settings_resource_started(WebKitWebView *webview, WebKitWebResource *resource,
                             WebKitURIRequest *request, gpointer user_data)
{
	GsurfView *view = GSURF_VIEW(user_data);
	SettingsState *state = settings_state(webview);
	const gchar *uri = webkit_uri_request_get_uri(request);

	if (resource != webkit_web_view_get_main_resource(webview))
		return;
	if (same_page(uri, state->host_uri) ||
	    (state->host_uri != NULL && same_page(uri, webkit_web_view_get_uri(webview))))
		return;
	if (state->host_uri != NULL) {
		/* The page went elsewhere before the host's load got anywhere. */
		g_clear_pointer(&state->host_uri, g_free);
		gsurf_view_apply_uri_settings(view, gsurf_view_get_committed_uri(view));
	}
	take_rights(view, state, uri);
}

/* A new document: gsurf_view_emit_load_changed() has seen to its
 * settings, or does so next. */
static void
on_settings_load_changed(WebKitWebView *webview, WebKitLoadEvent event, gpointer user_data)
{
	SettingsState *state = settings_state(webview);

	(void)user_data;
	if (event != WEBKIT_LOAD_COMMITTED)
		return;
	g_clear_pointer(&state->host_uri, g_free);
	state->unsettled = FALSE;
	set_process_swap(webview, TRUE);
}

/* A load is over; without a commit the page gets its settings back. */
static void
on_settings_is_loading(WebKitWebView *webview, GParamSpec *pspec, gpointer user_data)
{
	GsurfView *view = GSURF_VIEW(user_data);
	SettingsState *state = settings_state(webview);

	(void)pspec;
	if (webkit_web_view_is_loading(webview) || !state->unsettled)
		return;
	g_clear_pointer(&state->host_uri, g_free);
	state->unsettled = FALSE;
	if (gsurf_view_get_committed_uri(view) != NULL)
		gsurf_view_apply_uri_settings(view, gsurf_view_get_committed_uri(view));
}

void
gsurf_webkit_common_track_settings(GsurfView *view, WebKitWebView *webview)
{
	g_signal_connect(webview, "resource-load-started",
		G_CALLBACK(on_settings_resource_started), view);
	g_signal_connect(webview, "load-changed", G_CALLBACK(on_settings_load_changed), view);
	g_signal_connect(webview, "notify::is-loading", G_CALLBACK(on_settings_is_loading), view);
}

gboolean
gsurf_webkit_common_is_closed(WebKitWebView *webview, GError **error)
{
	if (webview != NULL)
		return FALSE;
	g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_CLOSED, "the view was closed");
	return TRUE;
}

gboolean
gsurf_webkit_common_handle_permission(GsurfView *view, WebKitPermissionRequest *req)
{
	const gchar *type = "other";
	GsurfPermissionVerdict v;

	if (WEBKIT_IS_GEOLOCATION_PERMISSION_REQUEST(req))
		type = "geolocation";
	else if (WEBKIT_IS_NOTIFICATION_PERMISSION_REQUEST(req))
		type = "notification";

	v = gsurf_module_manager_dispatch_permission(gsurf_module_manager_get_default(),
		view, type, NULL);
	if (v == GSURF_PERMISSION_ALLOW) {
		webkit_permission_request_allow(req);
		return TRUE;
	}
	if (v == GSURF_PERMISSION_DENY) {
		webkit_permission_request_deny(req);
		return TRUE;
	}
	return FALSE; /* PROMPT: leave to the engine default */
}

void
gsurf_webkit_common_mouse_target(GsurfView *view, WebKitHitTestResult *hit)
{
	const gchar *uri = webkit_hit_test_result_context_is_link(hit)
		? webkit_hit_test_result_get_link_uri(hit) : NULL;

	gsurf_view_set_hovered_uri(view, uri);
}

/* --- loads and keys --- */

void
gsurf_webkit_common_load_uri(GsurfView *view, WebKitWebView *webview, const gchar *uri,
                             WebKitWebView *source)
{
	/* The site's settings before the request goes out (user agent). */
	gsurf_webkit_common_host_load(view, webview, uri);
	if (source != NULL)
		gsurf_webkit_protocol_load_link(webview, source, uri);
	else
		gsurf_webkit_protocol_load_uri(webview, uri);
}

gboolean
gsurf_webkit_common_emit_key(GsurfWindow *window, guint keyval, guint keycode, guint mods)
{
	GsurfView *view = gsurf_window_get_active_view(window);
	gpointer native = view != NULL ? gsurf_view_get_native_widget(view) : NULL;

	/* Before the handlers: following a link hint is this key's effect. */
	if (WEBKIT_IS_WEB_VIEW(native))
		gsurf_webkit_protocol_note_input(native);
	return gsurf_window_emit_key_press(window, keyval, keycode, mods);
}

/* --- popups --- */

GtkWidget *
gsurf_webkit_common_create(GsurfView *view, WebKitNavigationAction *action)
{
	WebKitURIRequest *req = webkit_navigation_action_get_request(action);
	const gchar *uri = req ? webkit_uri_request_get_uri(req) : NULL;
	GsurfView *newview = gsurf_view_emit_create_view(view, uri);

	/* The host must have built @newview as a related view of @view
	 * (gsurf_view_new_full(view, NULL, uri, TRUE)); WebKit requires a
	 * popup to share its opener's session. */
	if (newview != NULL) {
		gpointer popup = gsurf_view_get_native_widget(newview);

		gsurf_webkit_protocol_popup(gsurf_view_get_native_widget(view), popup, action);
		return GTK_WIDGET(popup);
	}
	return NULL;
}

/* --- main-frame response policy --- */

gboolean
gsurf_webkit_common_decide_response(GsurfView *view, WebKitWebView *webview,
                                    WebKitPolicyDecision *decision)
{
	WebKitResponsePolicyDecision *response = WEBKIT_RESPONSE_POLICY_DECISION(decision);
	const gchar *uri;

	/* Only top-level documents the engine will show: sub-resources,
	 * iframe documents and downloads are none of the hooks' business. */
	if (!webkit_response_policy_decision_is_main_frame_main_resource(response) ||
	    !webkit_response_policy_decision_is_mime_type_supported(response))
		return FALSE;

	uri = webkit_uri_request_get_uri(webkit_response_policy_decision_get_request(response));
	if (gsurf_module_manager_dispatch_main_response(gsurf_module_manager_get_default(),
			view, uri) != GSURF_POLICY_IGNORE) {
		/* The page is about to be committed: its settings, before the
		 * answer lets WebKit go on. */
		settings_state(webview)->unsettled = TRUE;
		gsurf_view_apply_uri_settings(view, uri);
		return FALSE;
	}

	webkit_policy_decision_ignore(decision);
	return TRUE;
}

/* --- Page messages --- */

static void
page_message_replied(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	g_autoptr(WebKitUserMessage) reply = NULL;
	GError *error = NULL;
	GVariant *params;

	reply = webkit_web_view_send_message_to_page_finish(WEBKIT_WEB_VIEW(source), result,
		&error);
	if (reply == NULL) {
		if (g_error_matches(error, WEBKIT_USER_MESSAGE_ERROR,
		                    WEBKIT_USER_MESSAGE_UNHANDLED_MESSAGE)) {
			g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
				"no web-process extension answers '%s'",
				(const gchar *)g_task_get_task_data(task));
			g_error_free(error);
			return;
		}
		g_task_return_error(task, error);
		return;
	}
	params = webkit_user_message_get_parameters(reply);
	g_task_return_pointer(task,
		params != NULL ? g_variant_ref(params) : g_variant_ref_sink(g_variant_new("()")),
		(GDestroyNotify)g_variant_unref);
}

void
gsurf_webkit_common_send_page_message(WebKitWebView *webview, const gchar *name,
                                      GVariant *params, GTask *task)
{
	g_task_set_task_data(task, g_strdup(name), g_free);
	webkit_web_view_send_message_to_page(webview, webkit_user_message_new(name, params),
		g_task_get_cancellable(task), page_message_replied, task);
}

/* --- Cookies --- */

static void
cookie_added(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(GTask) task = user_data;
	GError *error = NULL;

	if (webkit_cookie_manager_add_cookie_finish(WEBKIT_COOKIE_MANAGER(source), result, &error))
		g_task_return_boolean(task, TRUE);
	else
		g_task_return_error(task, error);
}

/* --- Saving and printing (since 0.7.0) --- */

static void
on_saved(GObject *source, GAsyncResult *result, gpointer user_data)
{
	GTask *task = user_data;
	GError *error = NULL;

	if (webkit_web_view_save_to_file_finish(WEBKIT_WEB_VIEW(source), result, &error))
		g_task_return_boolean(task, TRUE);
	else
		g_task_return_error(task, error);
	g_object_unref(task);
}

/* A print operation's end: "failed" (then "finished") or "finished". */
static void
on_print_failed(WebKitPrintOperation *op, GError *error, gpointer user_data)
{
	GTask *task = user_data;

	(void)op;
	if (g_task_get_completed(task) || g_object_get_data(G_OBJECT(task), "done") != NULL)
		return;
	g_object_set_data(G_OBJECT(task), "done", GINT_TO_POINTER(1));
	g_task_return_error(task, g_error_copy(error));
}

static void
on_print_finished(WebKitPrintOperation *op, gpointer user_data)
{
	GTask *task = user_data;

	if (g_object_get_data(G_OBJECT(task), "done") == NULL) {
		g_object_set_data(G_OBJECT(task), "done", GINT_TO_POINTER(1));
		g_task_return_boolean(task, TRUE);
	}
	g_signal_handlers_disconnect_by_data(op, task);
	g_object_unref(op);
	g_object_unref(task);
}

/* The toplevel window of @webview, for the print dialog. */
static GtkWindow *
toplevel_of(WebKitWebView *webview)
{
#ifdef GSURF_BACKEND_GTK4
	GtkRoot *root = gtk_widget_get_root(GTK_WIDGET(webview));

	return GTK_IS_WINDOW(root) ? GTK_WINDOW(root) : NULL;
#else
	GtkWidget *top = gtk_widget_get_toplevel(GTK_WIDGET(webview));

	return GTK_IS_WINDOW(top) ? GTK_WINDOW(top) : NULL;
#endif
}

void
gsurf_webkit_common_export_page(GsurfView *view, WebKitWebView *webview, GsurfViewExport kind,
                                const gchar *path, GTask *task)
{
	WebKitPrintOperation *op;

	(void)view;

	/* 1. MHTML: the engine writes the page and its resources. */
	if (kind == GSURF_VIEW_EXPORT_MHTML) {
		g_autoptr(GFile) file = g_file_new_for_path(path);

		webkit_web_view_save_to_file(webview, file, WEBKIT_SAVE_MODE_MHTML,
			g_task_get_cancellable(task), on_saved, task);
		return;
	}

	/* 2. A print operation; the task ends on "finished" (or "failed"). */
	op = webkit_print_operation_new(webview);
	g_signal_connect(op, "failed", G_CALLBACK(on_print_failed), task);
	g_signal_connect(op, "finished", G_CALLBACK(on_print_finished), task);

	if (kind == GSURF_VIEW_EXPORT_PDF) {
		g_autoptr(GtkPrintSettings) settings = gtk_print_settings_new();
		g_autofree gchar *uri = g_filename_to_uri(path, NULL, NULL);

		/* GTK's file print backend, PDF, no dialog. */
		gtk_print_settings_set_printer(settings, "Print to File");
		gtk_print_settings_set(settings, GTK_PRINT_SETTINGS_OUTPUT_FILE_FORMAT, "pdf");
		gtk_print_settings_set(settings, GTK_PRINT_SETTINGS_OUTPUT_URI, uri);
		webkit_print_operation_set_print_settings(op, settings);
		webkit_print_operation_print(op);
		return;
	}

	/* 3. The dialog; a cancel ends the task at once. */
	if (webkit_print_operation_run_dialog(op, toplevel_of(webview)) ==
	        WEBKIT_PRINT_OPERATION_RESPONSE_CANCEL) {
		g_signal_handlers_disconnect_by_data(op, task);
		g_object_unref(op);
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_CANCELLED, "printing cancelled");
		g_object_unref(task);
	}
}

/* ===================================================================
 * View source (since 0.9.0)
 * =================================================================== */

/* The main resource's data arrived: hand it to the task as a #GBytes.
 * WebKit reports an empty body as %NULL without an error, which is an
 * empty #GBytes here, not a failure. */
static void
on_source_data(GObject *source, GAsyncResult *result, gpointer user_data)
{
	GTask *task = user_data;
	g_autoptr(GError) error = NULL;
	guchar *data;
	gsize length = 0;

	data = webkit_web_resource_get_data_finish(WEBKIT_WEB_RESOURCE(source), result,
		&length, &error);
	if (error != NULL) {
		g_task_return_error(task, g_steal_pointer(&error));
	} else {
		g_task_return_pointer(task,
			data != NULL ? g_bytes_new_take(data, length) : g_bytes_new(NULL, 0),
			(GDestroyNotify)g_bytes_unref);
	}
	g_object_unref(task);
}

void
gsurf_webkit_common_get_source(WebKitWebView *webview, GTask *task)
{
	WebKitWebResource *resource;
	WebKitURIResponse *response;
	const gchar *mime = NULL;

	/* 1. The main resource is the document of the main frame; a view that
	 *    never loaded anything has none. */
	resource = webview != NULL ? webkit_web_view_get_main_resource(webview) : NULL;
	if (resource == NULL) {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"the view has no page to read the source of");
		g_object_unref(task);
		return;
	}

	/* 2. The MIME type of its response (text/html for load_html pages). */
	response = webkit_web_resource_get_response(resource);
	if (response != NULL)
		mime = webkit_uri_response_get_mime_type(response);
	g_task_set_task_data(task, g_strdup(mime), g_free);

	/* 3. The bytes, from WebKit's resource cache (not the network again). */
	webkit_web_resource_get_data(resource, g_task_get_cancellable(task), on_source_data, task);
}

void
gsurf_webkit_common_add_cookie_async(GsurfView *view, WebKitCookieManager *manager,
                                     const GsurfCookie *cookie, GCancellable *cancellable,
                                     GAsyncReadyCallback callback, gpointer user_data)
{
	GTask *task = g_task_new(view, cancellable, callback, user_data);
	SoupCookie *sc;

	g_task_set_source_tag(task, gsurf_webkit_common_add_cookie_async);
	if (cookie->name == NULL || *cookie->name == '\0' ||
	    cookie->domain == NULL || *cookie->domain == '\0') {
		g_task_return_new_error(task, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"a cookie needs a name and a domain");
		g_object_unref(task);
		return;
	}
	sc = soup_cookie_new(cookie->name, cookie->value != NULL ? cookie->value : "",
		cookie->domain, cookie->path != NULL && *cookie->path != '\0' ? cookie->path : "/", -1);
	if (cookie->expires > 0) {
		g_autoptr(GDateTime) when = g_date_time_new_from_unix_utc(cookie->expires);
		soup_cookie_set_expires(sc, when);
	}
	soup_cookie_set_secure(sc, cookie->secure);
	soup_cookie_set_http_only(sc, cookie->http_only);
	soup_cookie_set_same_site_policy(sc,
		cookie->same_site == 0 ? SOUP_SAME_SITE_POLICY_NONE :
		cookie->same_site == 2 ? SOUP_SAME_SITE_POLICY_STRICT :
		                         SOUP_SAME_SITE_POLICY_LAX);
	/* WebKit copies the cookie. */
	webkit_cookie_manager_add_cookie(manager, sc, cancellable, cookie_added, task);
	soup_cookie_free(sc);
}

/* ------------------------------------------------------------------ */
/* Tagged user scripts (since 0.11.0)                                  */
/* ------------------------------------------------------------------ */

/* The object-data key of a content manager's tag table: tag ->
 * GPtrArray of the WebKitUserScript refs added under it. */
#define TAGGED_SCRIPTS_KEY "gsurf-tagged-user-scripts"

static void
tagged_scripts_free(gpointer data)
{
	g_ptr_array_unref(data);
}

void
gsurf_webkit_common_tagged_user_script(WebKitUserContentManager *ucm, const gchar *tag,
                                       const gchar *source, GsurfUserScriptFlags flags,
                                       const gchar *const *allow, const gchar *const *block,
                                       const gchar *world)
{
	GHashTable *table;
	GPtrArray *scripts;
	WebKitUserScript *script;
	guint i;

	g_return_if_fail(WEBKIT_IS_USER_CONTENT_MANAGER(ucm));
	g_return_if_fail(tag != NULL);

	table = g_object_get_data(G_OBJECT(ucm), TAGGED_SCRIPTS_KEY);

	/* 1. Removal: take every script of the tag out of the manager. */
	if (source == NULL) {
		if (table == NULL)
			return;
		scripts = g_hash_table_lookup(table, tag);
		for (i = 0; scripts != NULL && i < scripts->len; i++)
			webkit_user_content_manager_remove_script(ucm, g_ptr_array_index(scripts, i));
		g_hash_table_remove(table, tag);
		return;
	}

	/* 2. A new script: in @world (or the main one), every frame or the
	 *    top one, at the start or the end of the document. */
	if (table == NULL) {
		table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, tagged_scripts_free);
		g_object_set_data_full(G_OBJECT(ucm), TAGGED_SCRIPTS_KEY, table,
			(GDestroyNotify)g_hash_table_unref);
	}
	if (world != NULL)
		script = webkit_user_script_new_for_world(source,
			(flags & GSURF_USER_SCRIPT_TOP_FRAME) ? WEBKIT_USER_CONTENT_INJECT_TOP_FRAME
			                                      : WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
			(flags & GSURF_USER_SCRIPT_AT_END) ? WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END
			                                   : WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
			world, (const gchar * const *)allow, (const gchar * const *)block);
	else
		script = webkit_user_script_new(source,
			(flags & GSURF_USER_SCRIPT_TOP_FRAME) ? WEBKIT_USER_CONTENT_INJECT_TOP_FRAME
			                                      : WEBKIT_USER_CONTENT_INJECT_ALL_FRAMES,
			(flags & GSURF_USER_SCRIPT_AT_END) ? WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_END
			                                   : WEBKIT_USER_SCRIPT_INJECT_AT_DOCUMENT_START,
			(const gchar * const *)allow, (const gchar * const *)block);
	webkit_user_content_manager_add_script(ucm, script);

	/* 3. Remembered under its tag (the array owns the reference). */
	scripts = g_hash_table_lookup(table, tag);
	if (scripts == NULL) {
		scripts = g_ptr_array_new_with_free_func((GDestroyNotify)webkit_user_script_unref);
		g_hash_table_insert(table, g_strdup(tag), scripts);
	}
	g_ptr_array_add(scripts, script);
}

void
gsurf_webkit_common_forget_tagged_scripts(WebKitUserContentManager *ucm)
{
	g_return_if_fail(WEBKIT_IS_USER_CONTENT_MANAGER(ucm));
	g_object_set_data(G_OBJECT(ucm), TAGGED_SCRIPTS_KEY, NULL);
}
