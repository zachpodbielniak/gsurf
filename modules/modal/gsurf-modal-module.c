/*
 * gsurf-modal-module.c - Vim-style modal navigation + link hinting
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfInputHandler at high priority and tracks its own mode.
 * NORMAL mode: bare keys are navigation commands (hjkl, gg, G, d/u, H/L,
 * r, and gt/gT to switch tabs); the insert keys (`i` and `a` by default,
 * modal.insert_keys) enter INSERT (keys pass to the page) until Escape;
 * `gi` focuses the first text field of the page, whose keys are then the
 * field's for as long as it keeps focus; Escape returns to NORMAL and
 * leaves (blurs) a focused field, so the next key is a command again, as
 * in vim. A focused page field takes its keys in NORMAL, and the
 * published mode (the indicators) reads INSERT while it does: the module
 * manager derives that from the page focus, this module owns the rest.
 * `f` enters FOLLOW mode: vimium-style link hints are overlaid on every
 * clickable element with short chord labels; typing a chord narrows the
 * set and a unique match is clicked. `F` opens the match in a new view.
 * A mouse click, another active view, or the page navigating or crashing
 * ends FOLLOW (and removes the labels), so it never outlives its hints.
 *
 * Two-key sequences (g g, g t, g T, g i, g f) are not parsed here: they
 * are bound in the keymap manager's module layer
 * (gsurf_keymap_manager_bind_module(), since 0.8.1) while the NORMAL keys
 * are on, so they share the `g` prefix with any profile or config
 * binding (a user's "g h"), get the which-key echo, and show in the help.
 * The two that are no plain action are commands this module registers:
 * focus-first-field (g i) and read-or-hints (g f).
 *
 * Ports surf's modal patch and adds vim navigation + hinting.
 */

#include <gsurf/gsurf.h>
#include "modules/include/gsurf-sync-wait.h"
#include <gdk/gdk.h>
#include <gmodule.h>
#include <yaml-glib.h>
#include <stdlib.h>
#include <string.h>

/* The options' defaults (docs/keybindings.org, "Modal / vim navigation"). */
#define DEFAULT_SCROLL_STEP      (40)
#define DEFAULT_HINT_KEY         "f"
#define DEFAULT_HINT_KEY_NEWVIEW "F"
#define DEFAULT_HINT_CHARS       "asdfghjkl"
#define DEFAULT_HINT_BG          "#ffd700"
#define DEFAULT_HINT_FG          "#000000"
#define DEFAULT_HINT_FONT_SIZE   (11)

#define GSURF_TYPE_MODAL_MODULE (gsurf_modal_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfModalModule, gsurf_modal_module, GSURF, MODAL_MODULE, GsurfModule)

struct _GsurfModalModule
{
	GsurfModule parent_instance;
	GsurfModePolicy mode;
	gboolean hint_newview;    /* current FOLLOW session opens in a new view */
	gint scroll_step;
	GStrv insert_keys;        /* keys that enter INSERT, default {i, a} */
	gchar *hint_key;          /* default "f" */
	gchar *hint_key_newview;  /* default "F" */
	gchar *hint_chars;        /* alphabet, e.g. "asdfghjkl" */
	gchar *hint_bg;
	gchar *hint_fg;
	gint hint_font_size;     /* CSS pixels, independent of page font settings */
	GsurfView *hint_view;     /* weak; the page showing FOLLOW's labels */
	GsurfWindow *hint_window; /* weak; whose active view FOLLOW watches */
	gboolean normal_keys_config; /* modules.modal.normal_keys (default TRUE) */
	gboolean normal_keys;     /* in effect: the keymap profile may override */
	gulong profile_handler;   /* GsurfKeymapManager::profile-changed */
};

static void gsurf_modal_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_modal_keybind_init(GsurfKeybindProviderInterface *iface);
static void gsurf_modal_action_init(GsurfActionHandlerInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfModalModule, gsurf_modal_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_modal_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_modal_keybind_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_ACTION_HANDLER, gsurf_modal_action_init))

static void
scroll(GsurfView *view, const gchar *js)
{
	gsurf_view_run_javascript_async(view, js, NULL, NULL, NULL);
}

static const gchar CLEAR_HINTS_JS[] = "window.__gsurf_clear&&window.__gsurf_clear()";

/* Stop watching the FOLLOW session's page and window (see watch_hints()). */
static void unwatch_hints(GsurfModalModule *self);

/* Change mode and publish INSERT passthrough so the host suppresses
 * bare-key dispatch to every module (not just this one) while typing,
 * and the mode itself (gsurf_module_manager_set_mode()). Leaving FOLLOW
 * also stops watching its page. */
static void
publish_mode(GsurfModalModule *self)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_module_manager_set_input_passthrough(mgr, self->mode == GSURF_MODE_INSERT);
	/* Publish it for mode indicators (chromebar, the wmux status line). */
	gsurf_module_manager_set_mode(mgr, self->mode);
}

static void
set_mode(GsurfModalModule *self, GsurfModePolicy mode)
{
	if (mode != GSURF_MODE_FOLLOW)
		unwatch_hints(self);
	self->mode = mode;
	/* A disabled module owns no modes: configure() of one
	 * (modal: {enabled: false, start_mode: insert}) must not switch the
	 * whole browser to INSERT passthrough. activate() publishes the mode
	 * recorded until then. */
	if (gsurf_module_is_active(GSURF_MODULE(self)) ||
	    gsurf_module_get_enabled(GSURF_MODULE(self)))
		publish_mode(self);
}

/* End a FOLLOW session that the user left some other way than a hint
 * key (a click, another view, a navigation): drop the labels from the
 * page that shows them, if it is still there, and return to NORMAL. */
static void
cancel_follow(GsurfModalModule *self, gboolean clear_labels)
{
	if (self->mode != GSURF_MODE_FOLLOW)
		return;
	if (clear_labels && self->hint_view != NULL)
		gsurf_view_run_javascript_async(self->hint_view, CLEAR_HINTS_JS, NULL, NULL, NULL);
	set_mode(self, GSURF_MODE_NORMAL);
}

/* The hint page navigated: once the new document commits, the labels
 * are gone, and so is the session. */
static void
on_hint_view_load(GsurfView *view, GsurfLoadEvent event, gpointer user_data)
{
	(void)view;
	if (event == GSURF_LOAD_COMMITTED)
		cancel_follow(GSURF_MODAL_MODULE(user_data), FALSE);
}

/* The hint page's web process died, taking the labels with it. */
static void
on_hint_view_crashed(GsurfView *view, gpointer user_data)
{
	(void)view;
	cancel_follow(GSURF_MODAL_MODULE(user_data), FALSE);
}

/* Another view became active (a tab switch, a pane click, the hint tab
 * closing): the labels belong to the old page, so the session ends and
 * they are removed, or they would greet the user on returning there. */
static void
on_hint_active_view_changed(GsurfWindow *window, GsurfView *view, gpointer user_data)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(user_data);

	(void)window;
	if (view != self->hint_view)
		cancel_follow(self, TRUE);
}

/* Follow a FOLLOW session's page (@view) and its window, so the session
 * ends with its labels rather than lingering in the indicator and
 * swallowing the next keys. */
static void
watch_hints(GsurfModalModule *self, GsurfView *view)
{
	GsurfWindow *window = gsurf_module_manager_get_active_window(
		gsurf_module_manager_get_default());

	unwatch_hints(self);
	self->hint_view = view;
	g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&self->hint_view);
	g_signal_connect_object(view, "load-changed", G_CALLBACK(on_hint_view_load), self, 0);
	g_signal_connect_object(view, "web-process-terminated",
		G_CALLBACK(on_hint_view_crashed), self, 0);
	if (window != NULL) {
		self->hint_window = window;
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&self->hint_window);
		g_signal_connect_object(window, "active-view-changed",
			G_CALLBACK(on_hint_active_view_changed), self, 0);
	}
}

static void
unwatch_hints(GsurfModalModule *self)
{
	if (self->hint_view != NULL) {
		g_signal_handlers_disconnect_by_func(self->hint_view, on_hint_view_load, self);
		g_signal_handlers_disconnect_by_func(self->hint_view, on_hint_view_crashed, self);
		g_object_remove_weak_pointer(G_OBJECT(self->hint_view),
			(gpointer *)&self->hint_view);
		self->hint_view = NULL;
	}
	if (self->hint_window != NULL) {
		g_signal_handlers_disconnect_by_func(self->hint_window,
			on_hint_active_view_changed, self);
		g_object_remove_weak_pointer(G_OBJECT(self->hint_window),
			(gpointer *)&self->hint_window);
		self->hint_window = NULL;
	}
}

/* Leave INSERT (or FOLLOW) for NORMAL from a key or action: also leave
 * the focused page field, so the next key is a command (vim's Escape),
 * and give the page the keyboard back from a chrome entry (address bar,
 * find box) that has it, or the window would still be typing there. The
 * blur and the focus are harmless when there is nothing to leave. */
static void
leave_to_normal(GsurfModalModule *self, GsurfView *view)
{
	set_mode(self, GSURF_MODE_NORMAL);
	if (view != NULL) {
		gsurf_view_blur_editable(view);
		gsurf_view_focus(view);
	}
}

/* Whether @name is one of the configured insert keys. */
static gboolean
is_insert_key(GsurfModalModule *self, const gchar *name)
{
	return self->insert_keys != NULL &&
	       g_strv_contains((const gchar * const *)self->insert_keys, name);
}

/* vimium's `gi`: focus the first visible text field of the page (open
 * shadow roots included) and put the caret at its end. Returns "ok" once
 * the field really has the focus (the deepest active element, through
 * shadow roots), or "none". */
static const gchar FOCUS_FIRST_INPUT_JS[] =
	"(function(){var NOT=/^(button|submit|reset|checkbox|radio|file|image|range|color|hidden)$/;"
	"function ed(e){if(e.isContentEditable)return true;var t=e.tagName;"
	"if(t==='TEXTAREA')return true;"
	"if(t==='INPUT')return !NOT.test(String(e.type||'text').toLowerCase());"
	"var r=e.getAttribute&&e.getAttribute('role');return r==='textbox'||r==='searchbox';}"
	"function vis(e){var r=e.getBoundingClientRect();var s=getComputedStyle(e);"
	"return r.width>0&&r.height>0&&s.visibility!=='hidden'&&s.display!=='none'"
	"&&!e.disabled&&!e.readOnly;}"
	"function find(root){var all=root.querySelectorAll('*');"
	"for(var i=0;i<all.length;i++){var e=all[i];if(ed(e)&&vis(e))return e;"
	"if(e.shadowRoot){var f=find(e.shadowRoot);if(f)return f;}}return null;}"
	"var e=find(document);if(!e)return 'none';e.focus();"
	"var a=document.activeElement;"
	"while(a&&a.shadowRoot&&a.shadowRoot.activeElement)a=a.shadowRoot.activeElement;"
	"if(a!==e)return 'none';"
	"try{if(typeof e.value==='string'&&e.setSelectionRange){var n=e.value.length;e.setSelectionRange(n,n);}}catch(x){}"
	"return 'ok';})()";

/* --- synchronous JS (nested main loop) for the hint round-trips --- */
typedef struct { GsurfSyncWait w; gchar *result; } JsCtx;

static void
js_done(GObject *src, GAsyncResult *res, gpointer data)
{
	JsCtx *c = data;
	c->result = gsurf_view_run_javascript_finish(c->w.view, res, NULL);
	gsurf_sync_wait_quit(&c->w);
}

static gchar *
run_js_sync(GsurfView *view, const gchar *script)
{
	JsCtx c = { 0 };

	/* the view kept alive, the wait bounded (gsurf-sync-wait.h) */
	gsurf_sync_wait_begin(&c.w, view);
	gsurf_view_run_javascript_async(c.w.view, script, c.w.cancellable, js_done, &c);
	gsurf_sync_wait_run(&c.w, GSURF_SYNC_WAIT_SECONDS);
	gsurf_sync_wait_end(&c.w);
	return c.result;
}

/* @text as a JavaScript string literal. */
static gchar *
js_string(const gchar *text)
{
	GString *out = g_string_new("\"");
	const gchar *p;

	for (p = text; *p != '\0'; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_printf(out, "\\%c", *p);
		else if ((guchar)*p < 0x20)
			g_string_append_printf(out, "\\x%02x", (guint)(guchar)*p);
		else
			g_string_append_c(out, *p);
	}
	g_string_append_c(out, '"');
	return g_string_free(out, FALSE);
}

/* Build the JS that renders hints and installs window.__gsurf_press /
 * __gsurf_clear. Returns the number of hints rendered. Fixed-length chord
 * labels (length grows with the link count) keep them prefix-free.
 * In a new-view session only a link the browser may open for this page
 * (may_open()) is handed back as "open:<uri>"; any other one is clicked,
 * so the page's own rights decide about it. */
static gchar *
build_show_js(GsurfModalModule *self, gboolean newview)
{
	g_autofree gchar *chars_q = js_string(self->hint_chars);
	g_autofree gchar *bg_q = js_string(self->hint_bg);
	g_autofree gchar *fg_q = js_string(self->hint_fg);

	return g_strdup_printf(
		"(function(){"
		"var A=%s.split('');var BG=%s;var FG=%s;window.__gsurfNV=%s;"
		"function clr(){if(window.__gh){window.__gh.forEach(function(o){"
		"if(o.t&&o.t.parentNode)o.t.parentNode.removeChild(o.t);});}window.__gh=null;window.__gb='';}"
		"function vis(e){var r=e.getBoundingClientRect();return r.width>0&&r.height>0"
		"&&r.bottom>0&&r.right>0&&r.top<innerHeight&&r.left<innerWidth&&e.offsetParent!==null;}"
		"function gen(n){var L=1,c=A.length;while(c<n){L++;c*=A.length;}var o=[];"
		"for(var i=0;i<n;i++){var s='',x=i,j;for(j=0;j<L;j++){s=A[x%%A.length]+s;x=Math.floor(x/A.length);}o.push(s);}return o;}"
		"window.__gsurf_clear=clr;"
		"window.__gsurf_press=function(ch){var a=window.__gh;if(!a)return 'none';"
		"var b=(ch==='BackSpace')?window.__gb.slice(0,-1):(window.__gb+ch.toLowerCase());window.__gb=b;"
		"var m=a.filter(function(o){return o.l.indexOf(b)===0;});"
		"a.forEach(function(o){o.t.style.opacity=(o.l.indexOf(b)===0)?'1':'0.15';});"
		"if(m.length===0){clr();return 'none';}"
		"if(m.length===1){var e=m[0].e;var h=(e.tagName==='A'&&e.href)?e.href:null;clr();"
		"if(window.__gsurfNV&&h&&(/^(https?|gopher|gemini):/i.test(h)"
		"||(/^file:/i.test(h)&&location.protocol==='file:')))return 'open:'+h;try{e.focus();}catch(x){}e.click();return 'click';}"
		"return 'more';};"
		"clr();"
		"var sel='a[href],button,input:not([type=hidden]),textarea,select,[onclick],[role=button],[tabindex]';"
		"var els=[].slice.call(document.querySelectorAll(sel)).filter(vis);"
		"var L=gen(els.length);var ar=[];"
		"for(var i=0;i<els.length;i++){var e=els[i],r=e.getBoundingClientRect();"
		"var t=document.createElement('div');t.textContent=L[i];t.setAttribute('data-gsurf-ui','hint');"
		"t.style.cssText='position:fixed;z-index:2147483647;left:'+Math.max(0,r.left)+'px;top:'+Math.max(0,r.top)+'px;"
		"background:'+BG+';color:'+FG+';font:bold %dpx monospace;padding:0 3px;border-radius:3px;box-shadow:0 1px 2px rgba(0,0,0,.5);';"
		"document.documentElement.appendChild(t);ar.push({l:L[i],e:e,t:t});}"
		"window.__gh=ar;window.__gb='';return ar.length;})()",
		chars_q, bg_q, fg_q, newview ? "true" : "false", self->hint_font_size);
}

/* Open @uri in a new active view whose tab-tree parent is @opener. */
static void
open_in_new_view(GsurfView *opener, const gchar *uri)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfWindow *window = gsurf_module_manager_get_active_window(mgr);
	GsurfConfig *config = gsurf_config_get_default();
	GsurfView *view;

	if (window == NULL)
		return;
	if (!gsurf_view_may_open_link(opener, uri)) {
		gsurf_prompt_message(window, "A page may not open this kind of link");
		return;
	}
	view = gsurf_view_new_full(opener, NULL, uri, FALSE);
	if (view == NULL)
		return;
	if (config != NULL && config->settings != NULL)
		gsurf_view_apply_settings(view, config->settings);
	gsurf_window_add_view(window, view);
	gsurf_window_set_active_view(window, view);
	gsurf_view_load_link(view, opener, uri);
	g_object_unref(view);
}

/* Start a hint session; returns TRUE if hints were rendered. */
static gboolean
start_hints(GsurfModalModule *self, GsurfView *view, gboolean newview)
{
	g_autofree gchar *js = build_show_js(self, newview);
	g_autofree gchar *res = run_js_sync(view, js);

	if (res != NULL && atoi(res) > 0) {
		set_mode(self, GSURF_MODE_FOLLOW);
		self->hint_newview = newview;
		watch_hints(self, view);
		return TRUE;
	}
	return FALSE;
}

/*
 * may_open:
 * @view: the page the hints are on
 * @uri: the address its script answered with
 *
 * The page's scripts share a world with the hint matcher, so @uri is the
 * page's word, and a load asked for by the browser passes WebKit's checks
 * on where a page may link to. Only what a click in the page could open
 * is accepted: web addresses, and local files from a local page.
 *
 * Returns: whether to open @uri
 */
static gboolean
may_open(GsurfView *view, const gchar *uri)
{
	static const gchar *const web[] = { "http", "https", "gopher", "gemini", NULL };
	g_autofree gchar *scheme = g_uri_parse_scheme(uri);
	g_autofree gchar *from = NULL;
	const gchar *page = gsurf_view_get_uri(view);

	if (scheme == NULL)
		return FALSE;
	if (g_strv_contains(web, scheme))
		return TRUE;
	from = page != NULL ? g_uri_parse_scheme(page) : NULL;
	return g_strcmp0(scheme, "file") == 0 && g_strcmp0(from, "file") == 0;
}

/* The hint label character a key types, as the labels have it (lower
 * case), or 0 when hint_chars has no such character. */
static gunichar
hint_char_for_key(GsurfModalModule *self, guint keyval)
{
	gunichar ch = g_unichar_tolower(gdk_keyval_to_unicode(keyval));

	return (ch != 0 && g_utf8_strchr(self->hint_chars, -1, ch) != NULL) ? ch : 0;
}

/* Forward a keystroke (a character or "BackSpace") to the page-side hint
 * matcher and act on the result. */
static void
follow_press(GsurfModalModule *self, GsurfView *view, const gchar *name)
{
	g_autofree gchar *name_q = js_string(name);
	g_autofree gchar *press = g_strdup_printf("window.__gsurf_press(%s)", name_q);
	g_autofree gchar *res = run_js_sync(view, press);

	if (res == NULL) {
		set_mode(self, GSURF_MODE_NORMAL);
		return;
	}
	if (g_str_has_prefix(res, "open:")) {
		if (may_open(view, res + 5)) {
			open_in_new_view(view, res + 5);
		} else {
			g_warning("modal: refused to open a link that %s may not open",
				gsurf_view_get_uri(view));
			gsurf_keymap_manager_show_message(gsurf_keymap_manager_get_default(),
				gsurf_module_manager_get_active_window(
					gsurf_module_manager_get_default()),
				"This page may not open that link");
		}
		set_mode(self, GSURF_MODE_NORMAL);
	} else if (g_strcmp0(res, "more") != 0) {
		/* "click" or "none": session is over. */
		set_mode(self, GSURF_MODE_NORMAL);
	}
}

/* A bare modifier keypress (Shift/Ctrl/Alt/Super/...) arrives as its own
 * key event. It is never a modal command and must not disturb a pending
 * chord — e.g. typing `gT` is g, then Shift-down, then t, and the Shift
 * event would otherwise clear the pending `g`. */
static gboolean
is_modifier_name(const gchar *name)
{
	return g_str_has_prefix(name, "Shift") ||
	       g_str_has_prefix(name, "Control") ||
	       g_str_has_prefix(name, "Alt") ||
	       g_str_has_prefix(name, "Meta") ||
	       g_str_has_prefix(name, "Super") ||
	       g_str_has_prefix(name, "Hyper") ||
	       g_strcmp0(name, "Caps_Lock") == 0 ||
	       g_strcmp0(name, "ISO_Level3_Shift") == 0;
}

static gboolean
gsurf_modal_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                             guint keyval, guint keycode, guint state,
                             GsurfModePolicy mode_hint)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(handler);
	/* Bare name with Shift folded into a letter's case: Shift+g is "G",
	 * while a Caps Lock "G" stays "g" (no accidental back/forward). */
	g_autofree gchar *name = gsurf_keys_to_name(keyval, state);
	gboolean has_mod = (state & (GSURF_MOD_CTRL | GSURF_MOD_ALT | GSURF_MOD_SUPER)) != 0;
	g_autofree gchar *js = NULL;

	if (name == NULL || view == NULL)
		return FALSE;

	/* Stay transparent to bare modifier presses so they neither act as
	 * commands nor reset a pending chord (keeps `gT`, `gg`, etc. intact). */
	if (is_modifier_name(name))
		return FALSE;

	/* FOLLOW (link-hint) mode owns all keys until a match or cancel. */
	if (self->mode == GSURF_MODE_FOLLOW) {
		gunichar ch;

		if (g_strcmp0(name, "Escape") == 0) {
			g_free(run_js_sync(view, CLEAR_HINTS_JS));
			set_mode(self, GSURF_MODE_NORMAL);
			return TRUE;
		}
		/* A label character (any hint_chars has: digits, punctuation),
		 * or a letter no label has, which ends the session. */
		ch = hint_char_for_key(self, keyval);
		if (ch != 0) {
			gchar text[7] = { 0 };

			g_unichar_to_utf8(ch, text);
			follow_press(self, view, text);
		} else if (g_strcmp0(name, "BackSpace") == 0 ||
		           (strlen(name) == 1 && g_ascii_isalpha(name[0]))) {
			follow_press(self, view, name);
		}
		return TRUE; /* consume everything while hinting */
	}

	/* INSERT mode: only Escape is ours; everything else goes to the page.
	 * (With passthrough published, the host already suppresses bare-key
	 * dispatch to all modules; this handles Escape and is a safety net.) */
	if (self->mode == GSURF_MODE_INSERT) {
		if (g_strcmp0(name, "Escape") == 0 && !has_mod) {
			leave_to_normal(self, view);
			return TRUE;
		}
		return FALSE;
	}

	/* NORMAL mode: let modified chords (Ctrl+...) fall through to core. */
	if (has_mod)
		return FALSE;

	/* Focus-aware passthrough: when the page has an editable element
	 * focused (text input, textarea, contenteditable, select), let keys
	 * reach it so the user can type without entering INSERT mode. Escape
	 * blurs the field and returns to command context. This mirrors the
	 * way vimium/qutebrowser behave. */
	if (gsurf_view_get_editing(view)) {
		if (g_strcmp0(name, "Escape") == 0) {
			gsurf_view_blur_editable(view);
			return TRUE;
		}
		return FALSE;
	}

	/* The `g` sequences are keymap bindings (sync_sequences()). */
	/* A keymap profile with its own NORMAL keys (emacs) turns modal's off;
	 * hints still work through their actions, and FOLLOW above. */
	if (!self->normal_keys)
		return FALSE;


	/* Link hinting. */
	if (self->hint_key != NULL && g_strcmp0(name, self->hint_key) == 0) {
		start_hints(self, view, FALSE);
		return TRUE;
	}
	if (self->hint_key_newview != NULL && g_strcmp0(name, self->hint_key_newview) == 0) {
		start_hints(self, view, TRUE);
		return TRUE;
	}

	if (is_insert_key(self, name)) { set_mode(self, GSURF_MODE_INSERT); return TRUE; }
	/* Escape falls through to the core keymap (Escape: stop); after `g`
	 * the keymap manager has already taken it (Quit). */
	if (g_strcmp0(name, "G") == 0) { scroll(view, "window.scrollTo(0,document.body.scrollHeight)"); return TRUE; }
	if (g_strcmp0(name, "H") == 0) { gsurf_view_go_back(view); return TRUE; }
	if (g_strcmp0(name, "L") == 0) { gsurf_view_go_forward(view); return TRUE; }
	if (g_strcmp0(name, "r") == 0) { gsurf_view_reload(view, FALSE); return TRUE; }

	if (g_strcmp0(name, "j") == 0) js = g_strdup_printf("window.scrollBy(0,%d)", self->scroll_step);
	else if (g_strcmp0(name, "k") == 0) js = g_strdup_printf("window.scrollBy(0,-%d)", self->scroll_step);
	else if (g_strcmp0(name, "h") == 0) js = g_strdup_printf("window.scrollBy(-%d,0)", self->scroll_step);
	else if (g_strcmp0(name, "l") == 0) js = g_strdup_printf("window.scrollBy(%d,0)", self->scroll_step);
	else if (g_strcmp0(name, "d") == 0) js = g_strdup("window.scrollBy(0,window.innerHeight/2)");
	else if (g_strcmp0(name, "u") == 0) js = g_strdup("window.scrollBy(0,-window.innerHeight/2)");

	if (js != NULL) {
		scroll(view, js);
		return TRUE;
	}

	return FALSE;
}

/* A mouse button (or wheel notch) ends a FOLLOW session: the user chose
 * to click or scroll instead, and the labels would no longer match the
 * page. The press itself goes on to the page. */
static gboolean
gsurf_modal_handle_mouse_event(GsurfInputHandler *handler, GsurfView *view,
                               guint button, guint state)
{
	(void)view;
	(void)button;
	(void)state;
	cancel_follow(GSURF_MODAL_MODULE(handler), TRUE);
	return FALSE;
}

static void
gsurf_modal_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_modal_handle_key_event;
	iface->handle_mouse_event = gsurf_modal_handle_mouse_event;
}

/* Core keybind actions this module owns: hinting and mode switches. */
static gboolean
gsurf_modal_handle_action(GsurfActionHandler *handler, GsurfView *view,
                          GsurfAction action)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(handler);

	if (view == NULL)
		return FALSE;

	switch (action) {
	case GSURF_ACTION_FOLLOW_HINTS:
		start_hints(self, view, FALSE);
		return TRUE;
	case GSURF_ACTION_FOLLOW_HINTS_NEW_VIEW:
		start_hints(self, view, TRUE);
		return TRUE;
	case GSURF_ACTION_ENTER_INSERT_MODE:
		set_mode(self, GSURF_MODE_INSERT);
		return TRUE;
	case GSURF_ACTION_ENTER_NORMAL_MODE:
		if (self->mode == GSURF_MODE_FOLLOW) {
			g_free(run_js_sync(view, CLEAR_HINTS_JS));
			set_mode(self, GSURF_MODE_NORMAL);
		} else {
			leave_to_normal(self, view);
		}
		return TRUE;
	default:
		return FALSE;
	}
}

static void
gsurf_modal_action_init(GsurfActionHandlerInterface *iface)
{
	iface->handle_action = gsurf_modal_handle_action;
}

static void
gsurf_modal_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(provider);

	/* With its NORMAL keys off (keymap profile), modal binds no key. */
	if (!self->normal_keys)
		return;
	gsurf_keybind_help_append(entries, self->hint_key,
		"Follow link hints", "modal", "follow-hints");
	gsurf_keybind_help_append(entries, self->hint_key_newview,
		"Follow a hint in a new view", "modal", "follow-hints-new-view");
	if (self->insert_keys != NULL) {
		gchar **k;

		for (k = self->insert_keys; *k != NULL; k++)
			gsurf_keybind_help_append(entries, *k,
				"Enter insert mode", "modal", "enter-insert-mode");
	}
	gsurf_keybind_help_append(entries, "Escape",
		"Return to normal mode and leave the field", "modal", "enter-normal-mode");
	gsurf_keybind_help_append(entries, "h", "Scroll left", "modal", "scroll-left");
	gsurf_keybind_help_append(entries, "j", "Scroll down", "modal", "scroll-down");
	gsurf_keybind_help_append(entries, "k", "Scroll up", "modal", "scroll-up");
	gsurf_keybind_help_append(entries, "l", "Scroll right", "modal", "scroll-right");
	gsurf_keybind_help_append(entries, "d", "Half-page down", "modal", "half-page-down");
	gsurf_keybind_help_append(entries, "u", "Half-page up", "modal", "half-page-up");
	gsurf_keybind_help_append(entries, "G", "Scroll to the bottom", "modal", "scroll-bottom");
	gsurf_keybind_help_append(entries, "H", "Go back", "modal", "back");
	gsurf_keybind_help_append(entries, "L", "Go forward", "modal", "forward");
	gsurf_keybind_help_append(entries, "r", "Reload the page", "modal", "reload");
	/* g g, g t, g T, g i, g f: listed by the keymap (module layer). */
}

static void
gsurf_modal_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_modal_list_keybinds;
}

static const gchar *gsurf_modal_get_name(GsurfModule *m) { return "modal"; }
static const gchar *gsurf_modal_get_description(GsurfModule *m)
{
	return "Vim-style modal navigation with link hinting";
}

/* The active keymap profile's modules.modal options over the config's:
 * normal_keys always; start_mode only when @switching profiles (the
 * config's start_mode applied at configure time). The profile's section
 * is read by the config loader, laid over a copy of the typed options
 * (gsurf_config_dup_module_config()); only the keys it sets count. */
static void
apply_profile(GsurfModalModule *self, gboolean switching)
{
	YamlMapping *ov = gsurf_keymap_manager_get_module_overrides(
		gsurf_keymap_manager_get_default(), "modal");
	GsurfConfig *base = gsurf_module_manager_get_config(gsurf_module_manager_get_default());
	g_autoptr(GsurfConfig) scratch = NULL;
	GsurfModalConfig *opts;

	self->normal_keys = self->normal_keys_config;
	if (ov == NULL)
		return;
	if (base == NULL)
		base = scratch = gsurf_config_new();
	opts = gsurf_config_dup_module_config(base, "modal", ov);
	if (yaml_mapping_has_member(ov, "normal_keys"))
		self->normal_keys = opts->normal_keys;
	if (switching && yaml_mapping_has_member(ov, "start_mode"))
		set_mode(self, g_strcmp0(opts->start_mode, "insert") == 0
			? GSURF_MODE_INSERT : GSURF_MODE_NORMAL);
	gsurf_config_free_module_config("modal", opts);
}

/* The `g` sequences, as keymap bindings in the module layer: bound while
 * the module runs with its NORMAL keys on, removed otherwise (the emacs
 * profile's normal_keys: false, deactivation). */
static const struct {
	const gchar *sequence;
	const gchar *command;
} g_sequences[] = {
	{ "g g", "scroll-top" },
	{ "g t", "next-buffer" },
	{ "g T", "previous-buffer" },
	{ "g i", "focus-first-field" },
	{ "g f", "read-or-hints" },
};

static void
sync_sequences(GsurfModalModule *self, gboolean running)
{
	GsurfKeymapManager *keymaps = gsurf_keymap_manager_get_default();
	guint i;

	gsurf_keymap_manager_unbind_module(keymaps, "modal");
	if (!self->normal_keys || !running)
		return;
	for (i = 0; i < G_N_ELEMENTS(g_sequences); i++) {
		g_autoptr(GError) error = NULL;

		if (!gsurf_keymap_manager_bind_module(keymaps, "modal", "normal",
				g_sequences[i].sequence, g_sequences[i].command, &error))
			g_warning("modal: cannot bind '%s': %s", g_sequences[i].sequence,
				error->message);
	}
}

/* g i: focus the first visible text field (vimium); its keys are then
 * the field's until it loses the focus. */
static gboolean
cmd_focus_first_field(GsurfWindow *window, GsurfView *view, const gchar *args,
                      gpointer user_data, GError **error)
{
	g_autofree gchar *res = NULL;

	(void)window;
	(void)args;
	(void)user_data;
	if (view == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "no view");
		return FALSE;
	}
	res = run_js_sync(view, FOCUS_FIRST_INPUT_JS);
	/* The field has the focus now (the script checked), but the page
	 * reports it asynchronously: record it at once, so the very next key
	 * is text and the indicator reads INSERT. It stays the field's until
	 * it loses the focus (Escape, a click elsewhere, a submit that loads
	 * the next page), as any focused field: no sticky INSERT. */
	if (g_strcmp0(res, "ok") == 0)
		gsurf_view_set_editing(view, TRUE);
	return TRUE;
}

/* g f: the 3D reading view (fly head-on, full-frame, then the flat page;
 * again to fly back); outside a 3D window nothing performs it, and the
 * key is link hints, as `f` alone. */
static gboolean
cmd_read_or_hints(GsurfWindow *window, GsurfView *view, const gchar *args,
                  gpointer user_data, GError **error)
{
	(void)args;
	(void)error;
	if (gsurf_module_manager_execute_action(gsurf_module_manager_get_default(), window,
			view, GSURF_ACTION_LRG_READING, NULL))
		return TRUE;
	if (view != NULL)
		start_hints(GSURF_MODAL_MODULE(user_data), view, FALSE);
	return TRUE;
}

static void
on_profile_changed(GsurfKeymapManager *keymaps, const gchar *profile, gpointer user_data)
{
	(void)keymaps;
	(void)profile;
	apply_profile(GSURF_MODAL_MODULE(user_data), TRUE);
	sync_sequences(GSURF_MODAL_MODULE(user_data), TRUE);
}

static gboolean
gsurf_modal_activate(GsurfModule *module)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(module);

	/* Run before other input handlers so modal commands win. */
	gsurf_module_set_priority(module, GSURF_PRIORITY_HIGHEST);
	/* Follow keymap profiles (docs/keymap.org). */
	if (self->profile_handler == 0)
		self->profile_handler = g_signal_connect(gsurf_keymap_manager_get_default(),
			"profile-changed", G_CALLBACK(on_profile_changed), self);
	apply_profile(self, FALSE);
	gsurf_module_manager_register_command(gsurf_module_manager_get_default(),
		"focus-first-field", "Focus the first text field (type until it loses focus)",
		GSURF_COMMAND_NONE, cmd_focus_first_field, self, NULL);
	gsurf_module_manager_register_command(gsurf_module_manager_get_default(),
		"read-or-hints", "3D: read the tab full-frame (again: back out); else link hints",
		GSURF_COMMAND_NONE, cmd_read_or_hints, self, NULL);
	sync_sequences(self, TRUE);   /* not yet "active" while activate() runs */
	publish_mode(self);           /* the start_mode configure() recorded */
	return TRUE;
}

/* Disabled: no module owns the modes any more, so the published mode
 * goes back to NORMAL (and passthrough off). */
static void
gsurf_modal_deactivate(GsurfModule *module)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(module);

	g_clear_signal_handler(&self->profile_handler, gsurf_keymap_manager_get_default());
	gsurf_keymap_manager_unbind_module(gsurf_keymap_manager_get_default(), "modal");
	gsurf_module_manager_unregister_command(gsurf_module_manager_get_default(),
		"focus-first-field");
	gsurf_module_manager_unregister_command(gsurf_module_manager_get_default(),
		"read-or-hints");
	set_mode(self, GSURF_MODE_NORMAL);
	publish_mode(self);   /* also when it is no longer counted active */
}

/* A key option: "" or NULL unbinds it. */
static void
set_key(gchar **field, const gchar *value)
{
	g_free(*field);
	*field = (value != NULL && *value != '\0') ? g_strdup(value) : NULL;
}

/* A color the hint labels need: "" or NULL means the default. */
static void
set_hint_string(gchar **field, const gchar *value, const gchar *fallback)
{
	if (value == NULL || *value == '\0')
		value = fallback;
	g_free(*field);
	*field = g_strdup(value);
}

/*
 * parse_hint_chars:
 * @value: (nullable): modules.modal.hint_chars
 *
 * The alphabet as the labels use it: lower case (labels are matched
 * without regard to case), each character once. With fewer than two
 * characters there is no way to tell links apart; a blank, a control
 * character or one outside the basic plane cannot be a label or a key.
 *
 * Returns: (transfer full) (nullable): the alphabet, %NULL if @value is
 *   none
 */
static gchar *
parse_hint_chars(const gchar *value)
{
	g_autoptr(GString) out = g_string_new(NULL);
	const gchar *p;

	if (value == NULL || !g_utf8_validate(value, -1, NULL))
		return NULL;
	for (p = value; *p != '\0'; p = g_utf8_next_char(p)) {
		gunichar ch = g_unichar_tolower(g_utf8_get_char(p));

		if (!g_unichar_isgraph(ch) || ch > 0xFFFF)
			return NULL;
		if (g_utf8_strchr(out->str, -1, ch) == NULL)
			g_string_append_unichar(out, ch);
	}
	if (g_utf8_strlen(out->str, -1) < 2)
		return NULL;
	return g_strdup(out->str);
}

/* Every option back to its default (also the state without a config). */
static void
reset_config(GsurfModalModule *self)
{
	static const gchar *const insert_keys[] = { "i", "a", NULL };

	self->scroll_step = DEFAULT_SCROLL_STEP;
	g_strfreev(self->insert_keys);
	self->insert_keys = g_strdupv((gchar **)insert_keys);
	set_key(&self->hint_key, DEFAULT_HINT_KEY);
	set_key(&self->hint_key_newview, DEFAULT_HINT_KEY_NEWVIEW);
	set_key(&self->hint_chars, DEFAULT_HINT_CHARS);
	set_key(&self->hint_bg, DEFAULT_HINT_BG);
	set_key(&self->hint_fg, DEFAULT_HINT_FG);
	self->hint_font_size = DEFAULT_HINT_FONT_SIZE;
	self->normal_keys_config = TRUE;
}

/**
 * gsurf_modal_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.modal, #GsurfModalConfig),
 * from YAML or a C config alike. Every call starts from the defaults;
 * values the types allow but the module does not (a font size below 1,
 * an empty hint alphabet) are reported and the default kept. start_mode
 * sets the mode now; the keymap profile's normal_keys applies at
 * activation and on every profile switch (apply_profile()).
 */
static void
gsurf_modal_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfModalConfig *opts;
	g_autofree gchar *hint_chars = NULL;

	/* 1. The defaults; without a config they are the configuration. */
	reset_config(self);
	if (config == NULL) {
		if (gsurf_module_is_active(module)) {
			apply_profile(self, FALSE);
			sync_sequences(self, TRUE);
		}
		return;
	}
	opts = &config->modules.modal;

	/* 2. Modes and keys. */
	self->scroll_step = opts->scroll_step;
	self->normal_keys_config = opts->normal_keys;
	set_mode(self, g_strcmp0(opts->start_mode, "insert") == 0
		? GSURF_MODE_INSERT : GSURF_MODE_NORMAL);
	g_strfreev(self->insert_keys);
	self->insert_keys = g_strdupv(opts->insert_keys);
	set_key(&self->hint_key, opts->hint_key);
	set_key(&self->hint_key_newview, opts->hint_key_newview);

	/* 3. The hint labels' looks. */
	hint_chars = parse_hint_chars(opts->hint_chars);
	if (hint_chars != NULL)
		set_key(&self->hint_chars, hint_chars);
	else
		g_warning("modal.hint_chars must be at least two different characters, "
			"without blanks (not \"%s\"); keeping %s",
			opts->hint_chars != NULL ? opts->hint_chars : "", self->hint_chars);
	set_hint_string(&self->hint_bg, opts->hint_bg, DEFAULT_HINT_BG);
	set_hint_string(&self->hint_fg, opts->hint_fg, DEFAULT_HINT_FG);
	if (opts->hint_font_size >= 1)
		self->hint_font_size = opts->hint_font_size;
	else
		g_warning("modal.hint_font_size must be a positive integer <= %d; keeping %dpx",
		          G_MAXINT, self->hint_font_size);

	/* 4. Reconfigured while running: normal_keys may have changed. */
	if (gsurf_module_is_active(module)) {
		apply_profile(self, FALSE);
		sync_sequences(self, TRUE);
	}
}

static void
gsurf_modal_module_finalize(GObject *object)
{
	GsurfModalModule *self = GSURF_MODAL_MODULE(object);

	g_clear_pointer(&self->insert_keys, g_strfreev);
	g_clear_pointer(&self->hint_key, g_free);
	g_clear_pointer(&self->hint_key_newview, g_free);
	g_clear_pointer(&self->hint_chars, g_free);
	g_clear_pointer(&self->hint_bg, g_free);
	g_clear_pointer(&self->hint_fg, g_free);
	unwatch_hints(self);
	g_clear_signal_handler(&self->profile_handler, gsurf_keymap_manager_get_default());

	G_OBJECT_CLASS(gsurf_modal_module_parent_class)->finalize(object);
}

static void
gsurf_modal_module_class_init(GsurfModalModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_modal_module_finalize;
	module_class->activate = gsurf_modal_activate;
	module_class->deactivate = gsurf_modal_deactivate;
	module_class->get_name = gsurf_modal_get_name;
	module_class->get_description = gsurf_modal_get_description;
	module_class->configure = gsurf_modal_configure;
}

static void
gsurf_modal_module_init(GsurfModalModule *self)
{
	self->mode = GSURF_MODE_NORMAL;
	reset_config(self);
	self->normal_keys = TRUE;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MODAL_MODULE;
}
