/*
 * gsurf-tab-discard-module.c - Unload background tabs to save memory
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Discards (gsurf_view_discard(), since 0.10.0) the pages of tabs the
 * user is not using, keeping the tabs themselves: their place in the
 * window and the tree, URI, title, favicon, back/forward history and
 * scroll position. Activating a discarded tab, a wmux pane showing it,
 * a navigation or a gsurfctl page command brings its page back
 * (gsurf_view_undiscard(); the window and the control socket call it).
 *
 * When:
 *   - `after_minutes` (default 30, 0 = never): a background tab that has
 *     been neither active nor on screen for that long;
 *   - `max_loaded` (default 0 = no cap): beyond that many loaded tabs,
 *     the least recently used background tabs go first;
 *   - the `tab-discard` / `tab-discard-others` commands, now.
 *
 * Never: the active tab, a tab on screen (a wmux pane), a tab playing
 * audio (`keep_playing`), one with a focused editable field, one with a
 * secret hold (a password typed into it), one holding page fullscreen,
 * a blank tab, a tab whose URI matches `exclude`, and — asked of the
 * page itself just before, in one script — a page with form fields
 * changed from their initial values or a beforeunload handler (it
 * would warn the user about losing something). That script also reads
 * the scroll position to bring back. When the page cannot be asked (its
 * scripts fail), the tab is kept.
 *
 * The beforeunload check: `window.onbeforeunload`, plus listeners added
 * with window.addEventListener('beforeunload', ...), which a small
 * document-start script counts (a page's own listeners are otherwise
 * invisible to a script).
 *
 * The clock is the monotonic one; the `clock` property overrides it
 * (tests), and setting it runs a sweep at once. See docs/tab-memory.org.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <json-glib/json-glib.h>
#include <string.h>

#define MODULE_NAME          "tab_discard"
#define DEFAULT_AFTER_MIN    (30)
#define SWEEP_INTERVAL_SEC   (60)     /* how often the timer looks */
#define USEC_PER_MINUTE      (G_GINT64_CONSTANT(60) * G_USEC_PER_SEC)

/* Object data on a view: the module already gave it the counting script. */
#define TRACKED_KEY          "gsurf-tab-discard-tracked"

/* Counts the page's beforeunload listeners on window (top document
 * only), readable by the probe through a non-enumerable property. */
static const gchar beforeunload_counter_js[] =
	"(function(){"
	"if(window!==window.top)return;"
	"try{"
	"var n=0,add=window.addEventListener,rm=window.removeEventListener;"
	"Object.defineProperty(window,'__gsurfBeforeUnload',"
	"{get:function(){return n>0;},configurable:false,enumerable:false});"
	"window.addEventListener=function(t){"
	"if(String(t)==='beforeunload')n++;return add.apply(this,arguments);};"
	"window.removeEventListener=function(t){"
	"if(String(t)==='beforeunload'&&n>0)n--;return rm.apply(this,arguments);};"
	"}catch(e){}"
	"})();";

/* Notes, in every frame, that the user edited rich text there (a
 * contenteditable composer, a designMode document): form controls are
 * compared with the values they shipped, but rich text has no shipped
 * value to compare with. Read by the probe through a non-enumerable
 * property the page cannot redefine. */
static const gchar edit_tracker_js[] =
	"(function(){"
	"try{"
	"var edited=false;"
	"Object.defineProperty(window,'__gsurfEdited',"
	"{get:function(){return edited;},configurable:false,enumerable:false});"
	"document.addEventListener('input',function(ev){"
	"var t=ev.target;"
	"if((t&&t.isContentEditable)||document.designMode==='on')edited=true;},true);"
	"}catch(e){}"
	"})();";

/* Asks the page what discarding it would lose, and where it is
 * scrolled: {x, y, dirty, beforeunload}. `dirty`: a form control whose
 * value differs from the one the page shipped (typed text, a changed
 * choice, a picked file), or rich text the user edited -- in the page or
 * in any frame of its own origin (a cross-origin frame cannot be read). */
static const gchar probe_js[] =
	"(function(){"
	/* A choice other than the one the markup alone gives (HTML's
	 * selectedness reset): the options with a `selected` attribute, the
	 * last one in a single choice; without one a drop-down shows its first
	 * option that is not disabled, and a list box none. WebKit does not
	 * look at a disabled optgroup there, so neither does this: the other
	 * reading would take the user's choice for the default. With every
	 * option disabled there is nothing the user could have chosen. */
	"function chosen(e){"
	"var o=e.options,want=-1,open=false,j;"
	"if(e.multiple){for(j=0;j<o.length;j++)"
	"if(o[j].selected!==o[j].defaultSelected)return true;return false;}"
	"for(j=0;j<o.length;j++){if(!o[j].disabled)open=true;"
	"if(o[j].defaultSelected)want=j;}"
	"if(!open)return false;"
	"if(want<0&&e.size<=1)for(want=0;o[want].disabled;)want++;"
	"return e.selectedIndex!==want;}"
	"function scan(w,depth){"
	"var d;"
	"try{d=w.document;}catch(err){return false;}"
	"if(!d)return false;"
	"try{"
	"if(w.__gsurfEdited===true)return true;"
	"var els=d.querySelectorAll('input,textarea,select');"
	"for(var i=0;i<els.length;i++){"
	"var e=els[i],t=String(e.type||'').toLowerCase();"
	"if(e.tagName==='SELECT'){if(chosen(e))return true;}"
	"else if(t==='checkbox'||t==='radio'){if(e.checked!==e.defaultChecked)return true;}"
	"else if(t==='file'){if(e.value!=='')return true;}"
	"else if(t!=='hidden'&&t!=='submit'&&t!=='button'&&t!=='reset'&&t!=='image'){"
	"if(e.value!==e.defaultValue)return true;}"
	"}"
	"if(depth<8)for(var k=0;k<w.frames.length;k++)if(scan(w.frames[k],depth+1))return true;"
	"}catch(err){}"
	"return false;}"
	"var dirty=scan(window,0);"
	"var bu=typeof window.onbeforeunload==='function'||window.__gsurfBeforeUnload===true;"
	"return JSON.stringify({x:window.scrollX,y:window.scrollY,dirty:dirty,beforeunload:bu});"
	"})()";

#define GSURF_TYPE_TAB_DISCARD_MODULE (gsurf_tab_discard_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfTabDiscardModule, gsurf_tab_discard_module,
                     GSURF, TAB_DISCARD_MODULE, GsurfModule)

struct _GsurfTabDiscardModule
{
	GsurfModule parent_instance;

	/* The validated options (configure()). */
	guint       after_minutes;  /* 0 = never by time */
	guint       max_loaded;     /* 0 = no cap */
	GPtrArray  *exclude;        /* GRegex*, compiled `exclude` */
	gboolean    keep_playing;

	/* State. */
	GHashTable *last_used;      /* view id (guint64*) -> gint64 time last active or shown */
	GHashTable *probing;        /* view ids whose probe is in flight */
	GHashTable *on_screen;      /* view ids active or shown at the last look */
	gint64      clock;          /* fixed time (µs) for tests, 0 = monotonic */
	guint       timer_id;       /* the periodic sweep */
	guint       sweep_idle;     /* a sweep after a tab switch, coalesced */
	gboolean    connected;      /* window and application signals connected */
};

enum {
	PROP_0,
	PROP_CLOCK,
	N_PROPS
};

static GParamSpec *props[N_PROPS];

static void gsurf_tab_discard_injector_init(GsurfScriptInjectorInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfTabDiscardModule, gsurf_tab_discard_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_tab_discard_injector_init))

/* ===================================================================
 * Time and windows
 * =================================================================== */

/* Now, in µs: the fixed test clock, else the monotonic clock. */
static gint64
now_usec(GsurfTabDiscardModule *self)
{
	return self->clock != 0 ? self->clock : g_get_monotonic_time();
}

/* The windows to look at: every window of the host application, else
 * the module manager's active window. */
static GPtrArray *
host_windows(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfApplication *app = gsurf_module_manager_get_application(mgr);
	GPtrArray *out = g_ptr_array_new();
	GsurfWindow *active;

	if (app != NULL) {
		GPtrArray *windows = gsurf_application_get_windows(app);
		guint i;

		for (i = 0; windows != NULL && i < windows->len; i++)
			g_ptr_array_add(out, g_ptr_array_index(windows, i));
	}
	active = gsurf_module_manager_get_active_window(mgr);
	if (out->len == 0 && active != NULL)
		g_ptr_array_add(out, active);
	return out;
}

/* The window @view belongs to, or %NULL. */
static GsurfWindow *
window_of(GsurfView *view)
{
	g_autoptr(GPtrArray) windows = host_windows();
	guint i;

	for (i = 0; i < windows->len; i++) {
		GsurfWindow *window = g_ptr_array_index(windows, i);

		if (gsurf_window_get_view_index(window, view) >= 0)
			return window;
	}
	return NULL;
}

/* Note @view as used at @now. */
static void
mark_used(GsurfTabDiscardModule *self, GsurfView *view, gint64 now)
{
	guint64 *key = g_new(guint64, 1);

	*key = gsurf_view_get_id(view);
	g_hash_table_replace(self->last_used, key, g_memdup2(&now, sizeof(now)));
}

/* When @view was last active or on screen; a view never seen counts as
 * used now (it just appeared). */
static gint64
last_used(GsurfTabDiscardModule *self, GsurfView *view, gint64 now)
{
	guint64 id = gsurf_view_get_id(view);
	gint64 *when = g_hash_table_lookup(self->last_used, &id);

	if (when == NULL) {
		mark_used(self, view, now);
		return now;
	}
	return *when;
}

/* Refresh the use time of every view of @window on screen (active or
 * in a pane) and of every view that was at the last look: a tab the
 * user just switched away from was in use until now. */
static void
mark_visible(GsurfTabDiscardModule *self, GsurfWindow *window, gint64 now)
{
	guint i, n = gsurf_window_get_n_views(window);

	for (i = 0; i < n; i++) {
		GsurfView *view = gsurf_window_get_nth_view(window, i);
		guint64 id = gsurf_view_get_id(view);
		gboolean shown = view == gsurf_window_get_active_view(window) ||
			gsurf_window_get_view_visible(window, view);

		if (shown || g_hash_table_contains(self->on_screen, &id))
			mark_used(self, view, now);
		if (shown)
			g_hash_table_add(self->on_screen, g_memdup2(&id, sizeof(id)));
		else
			g_hash_table_remove(self->on_screen, &id);
	}
}

/* ===================================================================
 * Rules
 * =================================================================== */

/*
 * excluded:
 * @self: the module
 * @uri: (nullable): a tab's URI
 *
 * Returns: whether an `exclude` expression matches @uri
 */
static gboolean
excluded(GsurfTabDiscardModule *self, const gchar *uri)
{
	guint i;

	for (i = 0; uri != NULL && i < self->exclude->len; i++) {
		if (g_regex_match(g_ptr_array_index(self->exclude, i), uri, 0, NULL))
			return TRUE;
	}
	return FALSE;
}

/*
 * blocker:
 * @self: the module
 * @window: the window of @view
 * @view: a tab
 *
 * The rules that need nothing from the page, in the order the docs list
 * them.
 *
 * Returns: (nullable): why @view may not be discarded now, or %NULL
 *   when it may
 */
static const gchar *
blocker(GsurfTabDiscardModule *self, GsurfWindow *window, GsurfView *view)
{
	const gchar *uri = gsurf_view_get_uri(view);
	guint64 id = gsurf_view_get_id(view);

	if (gsurf_view_get_discarded(view))
		return "it is already discarded";
	if (uri == NULL || *uri == '\0' || g_strcmp0(uri, "about:blank") == 0)
		return "it shows no page";
	if (window != NULL && view == gsurf_window_get_active_view(window))
		return "it is the active tab";
	if (window != NULL && gsurf_window_get_view_visible(window, view))
		return "it is on screen";
	if (self->keep_playing && gsurf_view_get_playing_audio(view))
		return "it is playing audio";
	if (gsurf_view_get_editing(view))
		return "a field in it is being edited";
	if (gsurf_view_get_secret_hold(view))
		return "a secret was typed into it";
	if (gsurf_view_get_page_fullscreen(view))
		return "it is in fullscreen";
	if (excluded(self, uri))
		return "its address matches `exclude`";
	if (g_hash_table_contains(self->probing, &id))
		return "it is being checked already";
	return NULL;
}

/* ===================================================================
 * Discarding: ask the page, then discard
 * =================================================================== */

/* One probe in flight: the view is held weakly (it may close). */
typedef struct {
	GsurfTabDiscardModule *self;   /* strong */
	GWeakRef               view;
	guint64                id;
} Probe;

static void
probe_free(Probe *probe)
{
	g_hash_table_remove(probe->self->probing, &probe->id);
	g_weak_ref_clear(&probe->view);
	g_object_unref(probe->self);
	g_free(probe);
}

/*
 * on_probed:
 *
 * The page answered (or failed to). A page with changed form fields or a
 * beforeunload handler is kept, and so is one whose answer is missing or
 * malformed; otherwise, if the rules still allow it (the user may have
 * switched to it meanwhile), the tab is discarded with the scroll
 * position the page reported.
 */
static void
on_probed(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Probe *probe = user_data;
	GsurfTabDiscardModule *self = probe->self;
	g_autoptr(GsurfView) view = g_weak_ref_get(&probe->view);
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *json = NULL;
	JsonObject *answer;
	const gchar *why;

	/* 1. The answer, if the view is still there and the page spoke. The
	 *    result's source is the backend's (the native web view), so it is
	 *    finished through the view held here. */
	(void)source;
	if (view == NULL) {
		probe_free(probe);
		return;
	}
	json = gsurf_view_run_javascript_finish(view, result, &error);
	if (!gsurf_module_is_active(GSURF_MODULE(self))) {
		probe_free(probe);
		return;
	}
	if (json == NULL || !json_parser_load_from_data(parser, json, -1, NULL) ||
	    !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser))) {
		g_debug("gsurf: tab_discard: view %" G_GUINT64_FORMAT ": the page did not "
			"answer (%s); kept", probe->id, error != NULL ? error->message : "no answer");
		probe_free(probe);
		return;
	}
	answer = json_node_get_object(json_parser_get_root(parser));

	/* 2. What the page would lose. */
	if (json_object_get_boolean_member_with_default(answer, "dirty", FALSE) ||
	    json_object_get_boolean_member_with_default(answer, "beforeunload", FALSE)) {
		g_debug("gsurf: tab_discard: view %" G_GUINT64_FORMAT ": unsaved input or a "
			"beforeunload handler; kept", probe->id);
		probe_free(probe);
		return;
	}

	/* 3. The rules again (the probe took a moment), then discard. */
	g_hash_table_remove(self->probing, &probe->id);
	why = blocker(self, window_of(view), view);
	if (why == NULL && !gsurf_view_discard(view,
	        json_object_get_double_member_with_default(answer, "x", 0.0),
	        json_object_get_double_member_with_default(answer, "y", 0.0), &error))
		g_debug("gsurf: tab_discard: view %" G_GUINT64_FORMAT ": %s", probe->id,
			error->message);
	probe_free(probe);
}

/* Ask @view's page, then discard it (on_probed()). The caller checked
 * blocker(). */
static void
start_discard(GsurfTabDiscardModule *self, GsurfView *view)
{
	Probe *probe = g_new0(Probe, 1);
	guint64 *key = g_new(guint64, 1);

	probe->self = g_object_ref(self);
	g_weak_ref_init(&probe->view, view);
	probe->id = gsurf_view_get_id(view);
	*key = probe->id;
	g_hash_table_add(self->probing, key);
	gsurf_view_run_javascript_async(view, probe_js, NULL, on_probed, probe);
}

/* A candidate for a sweep: a view and when it was last used. */
typedef struct {
	GsurfView *view;
	gint64     used;
} Candidate;

static gint
compare_candidates(gconstpointer a, gconstpointer b)
{
	const Candidate *x = a;
	const Candidate *y = b;

	return (x->used > y->used) - (x->used < y->used);
}

/*
 * sweep:
 * @self: the module
 *
 * The automatic part: in every window, refresh the use time of what is
 * on screen, then discard the background tabs unused for
 * `after_minutes`, and, while more than `max_loaded` tabs are loaded,
 * the least recently used ones (a probe in flight counts as discarded
 * already, so a burst of sweeps does not overshoot).
 */
static void
sweep(GsurfTabDiscardModule *self)
{
	g_autoptr(GPtrArray) windows = host_windows();
	gint64 now = now_usec(self);
	guint w;

	if (!gsurf_module_is_active(GSURF_MODULE(self)))
		return;
	for (w = 0; w < windows->len; w++) {
		GsurfWindow *window = g_ptr_array_index(windows, w);
		g_autoptr(GArray) candidates = g_array_new(FALSE, FALSE, sizeof(Candidate));
		guint i, n = gsurf_window_get_n_views(window);
		guint loaded = 0;

		/* 1. What is on screen is in use now; count the loaded tabs. */
		mark_visible(self, window, now);
		for (i = 0; i < n; i++) {
			GsurfView *view = gsurf_window_get_nth_view(window, i);
			guint64 id = gsurf_view_get_id(view);
			Candidate c;

			if (!gsurf_view_get_discarded(view) && !g_hash_table_contains(self->probing, &id))
				loaded++;
			if (blocker(self, window, view) != NULL)
				continue;
			c.view = view;
			c.used = last_used(self, view, now);
			g_array_append_val(candidates, c);
		}

		/* 2. Least recently used first: the cap takes from the front,
		 *    the age limit takes every one old enough. */
		g_array_sort(candidates, compare_candidates);
		for (i = 0; i < candidates->len; i++) {
			Candidate *c = &g_array_index(candidates, Candidate, i);
			gboolean too_old = self->after_minutes > 0 &&
				now - c->used >= (gint64)self->after_minutes * USEC_PER_MINUTE;
			gboolean over_cap = self->max_loaded > 0 && loaded > self->max_loaded;

			if (!too_old && !over_cap)
				continue;
			start_discard(self, c->view);
			loaded--;
		}
	}
}

static gboolean
sweep_timer_cb(gpointer data)
{
	sweep(data);
	return G_SOURCE_CONTINUE;
}

static gboolean
sweep_idle_cb(gpointer data)
{
	GsurfTabDiscardModule *self = data;

	self->sweep_idle = 0;
	sweep(self);
	return G_SOURCE_REMOVE;
}

/* Sweep soon, once for a burst of tab switches. */
static void
schedule_sweep(GsurfTabDiscardModule *self)
{
	if (self->sweep_idle == 0 && gsurf_module_is_active(GSURF_MODULE(self)))
		self->sweep_idle = g_idle_add(sweep_idle_cb, self);
}

/* ===================================================================
 * Commands
 * =================================================================== */

/*
 * discard_all:
 * @self: the module
 *
 * Discards every background tab the rules allow, in every window.
 *
 * Returns: how many probes were started
 */
static guint
discard_all(GsurfTabDiscardModule *self)
{
	g_autoptr(GPtrArray) windows = host_windows();
	guint started = 0;
	guint w;

	for (w = 0; w < windows->len; w++) {
		GsurfWindow *window = g_ptr_array_index(windows, w);
		guint i, n = gsurf_window_get_n_views(window);

		for (i = 0; i < n; i++) {
			GsurfView *view = gsurf_window_get_nth_view(window, i);

			if (blocker(self, window, view) != NULL)
				continue;
			start_discard(self, view);
			started++;
		}
	}
	return started;
}

/*
 * cmd_tab_discard:
 * @args: (nullable): a view id (`gsurfctl tabs` lists them), or nothing
 *
 * `tab-discard ID` discards that tab, or says why it may not; without
 * an argument every background tab the rules allow goes. The page is
 * asked first, so the discard itself happens a moment later (and not
 * at all when the page has unsaved input or a beforeunload handler).
 */
static gboolean
cmd_tab_discard(GsurfWindow *window, GsurfView *view, const gchar *args,
                gpointer user_data, GError **error)
{
	GsurfTabDiscardModule *self = user_data;
	g_autofree gchar *text = g_strstrip(g_strdup(args != NULL ? args : ""));
	guint64 id = 0;
	GsurfView *target;
	const gchar *why;

	(void)window;
	(void)view;

	/* 1. No argument: every eligible background tab. */
	if (*text == '\0') {
		discard_all(self);
		return TRUE;
	}

	/* 2. One tab, by id. */
	if (!g_ascii_string_to_unsigned(text, 10, 1, G_MAXUINT64, &id, NULL) ||
	    (target = gsurf_view_lookup(id)) == NULL || window_of(target) == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"tab-discard: no tab with id '%s' (gsurfctl tabs lists the ids)", text);
		return FALSE;
	}
	why = blocker(self, window_of(target), target);
	if (why != NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"tab-discard: tab %" G_GUINT64_FORMAT " is kept: %s", id, why);
		return FALSE;
	}
	start_discard(self, target);
	return TRUE;
}

/* `tab-discard-others`: every eligible tab but the current one (the
 * same as `tab-discard` without an argument, for a plain binding). */
static gboolean
cmd_tab_discard_others(GsurfWindow *window, GsurfView *view, const gchar *args,
                       gpointer user_data, GError **error)
{
	(void)window;
	(void)view;
	(void)args;
	(void)error;
	discard_all(user_data);
	return TRUE;
}

/* ===================================================================
 * Signals
 * =================================================================== */

/* Another tab is active: the old one was in use until now. */
static void
on_active_view_changed(GsurfWindow *window, GsurfView *view, gpointer data)
{
	GsurfTabDiscardModule *self = data;

	(void)view;
	mark_visible(self, window, now_usec(self));
	schedule_sweep(self);
}

/* Panes changed: what left the screen was in use until now. */
static void
on_visible_views_changed(GsurfWindow *window, gpointer data)
{
	GsurfTabDiscardModule *self = data;

	mark_visible(self, window, now_usec(self));
	schedule_sweep(self);
}

/* The beforeunload counter and the edit tracker, once per view (see
 * the file comment). */
static void
track_view(GsurfTabDiscardModule *self, GsurfView *view)
{
	if (view == NULL || g_object_get_data(G_OBJECT(view), TRACKED_KEY) != NULL)
		return;
	g_object_set_data(G_OBJECT(view), TRACKED_KEY, GINT_TO_POINTER(1));
	gsurf_view_add_user_script(view, beforeunload_counter_js, FALSE);
	gsurf_view_add_user_script(view, edit_tracker_js, FALSE);
	(void)self;
}

/* A new tab: it was just used, and counts its page's beforeunload
 * listeners. A closed one is forgotten. */
static void
on_view_added(GsurfWindow *window, GsurfView *view, gpointer data)
{
	GsurfTabDiscardModule *self = data;

	(void)window;
	track_view(self, view);
	mark_used(self, view, now_usec(self));
	schedule_sweep(self);
}

static void
on_view_removed(GsurfWindow *window, GsurfView *view, gpointer data)
{
	GsurfTabDiscardModule *self = data;
	guint64 id = gsurf_view_get_id(view);

	(void)window;
	g_hash_table_remove(self->last_used, &id);
	g_hash_table_remove(self->on_screen, &id);
}

static void
watch_window(GsurfTabDiscardModule *self, GsurfWindow *window)
{
	guint i, n = gsurf_window_get_n_views(window);
	gint64 now = now_usec(self);

	g_signal_handlers_disconnect_by_data(window, self);
	g_signal_connect_object(window, "active-view-changed",
		G_CALLBACK(on_active_view_changed), self, 0);
	g_signal_connect_object(window, "visible-views-changed",
		G_CALLBACK(on_visible_views_changed), self, 0);
	g_signal_connect_object(window, "view-added", G_CALLBACK(on_view_added), self, 0);
	g_signal_connect_object(window, "view-removed", G_CALLBACK(on_view_removed), self, 0);
	for (i = 0; i < n; i++) {
		GsurfView *view = gsurf_window_get_nth_view(window, i);

		track_view(self, view);
		mark_used(self, view, now);
	}
}

static void
on_window_added(GsurfApplication *app, GsurfWindow *window, gpointer data)
{
	(void)app;
	watch_window(data, window);
}

static void
watch_host(GsurfTabDiscardModule *self)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfApplication *app = gsurf_module_manager_get_application(mgr);
	g_autoptr(GPtrArray) windows = host_windows();
	guint i;

	for (i = 0; i < windows->len; i++)
		watch_window(self, g_ptr_array_index(windows, i));
	if (app != NULL) {
		g_signal_handlers_disconnect_by_data(app, self);
		g_signal_connect_object(app, "window-added", G_CALLBACK(on_window_added), self, 0);
	}
	self->connected = TRUE;
}

static void
unwatch_host(GsurfTabDiscardModule *self)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfApplication *app = gsurf_module_manager_get_application(mgr);
	g_autoptr(GPtrArray) windows = NULL;
	guint i;

	if (!self->connected)
		return;
	windows = host_windows();
	for (i = 0; i < windows->len; i++)
		g_signal_handlers_disconnect_by_data(g_ptr_array_index(windows, i), self);
	if (app != NULL)
		g_signal_handlers_disconnect_by_data(app, self);
	self->connected = FALSE;
}

/* ===================================================================
 * Script injection
 * =================================================================== */

static void
gsurf_tab_discard_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	(void)uri;
	track_view(GSURF_TAB_DISCARD_MODULE(injector), view);
}

static void
gsurf_tab_discard_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_tab_discard_inject;
}

/* ===================================================================
 * Module lifecycle
 * =================================================================== */

static const gchar *
gsurf_tab_discard_get_name(GsurfModule *module)
{
	(void)module;
	return MODULE_NAME;
}

static const gchar *
gsurf_tab_discard_get_description(GsurfModule *module)
{
	(void)module;
	return "Unload background tabs to save memory (history and scroll kept)";
}

/* The options before any config: the struct's defaults. */
static void
set_defaults(GsurfTabDiscardModule *self)
{
	self->after_minutes = DEFAULT_AFTER_MIN;
	self->max_loaded = 0;
	self->keep_playing = TRUE;
	g_ptr_array_set_size(self->exclude, 0);
}

static void
stop_timer(GsurfTabDiscardModule *self)
{
	if (self->timer_id != 0) {
		g_source_remove(self->timer_id);
		self->timer_id = 0;
	}
	if (self->sweep_idle != 0) {
		g_source_remove(self->sweep_idle);
		self->sweep_idle = 0;
	}
}

/* The periodic sweep runs while there is something automatic to do. */
static void
start_timer(GsurfTabDiscardModule *self)
{
	stop_timer(self);
	if (self->after_minutes > 0 || self->max_loaded > 0)
		self->timer_id = g_timeout_add_seconds(SWEEP_INTERVAL_SEC, sweep_timer_cb, self);
}

/**
 * gsurf_tab_discard_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.tab_discard,
 * #GsurfTabDiscardConfig), from YAML or a C config alike, starting from
 * the defaults each time. A negative or too large `after_minutes` or
 * `max_loaded` is reported and the default used; an `exclude`
 * expression that does not compile is reported and skipped.
 */
static void
gsurf_tab_discard_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfTabDiscardModule *self = GSURF_TAB_DISCARD_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfTabDiscardConfig *opts;
	guint i;

	/* 1. Every configure() starts from the defaults. */
	set_defaults(self);
	if (config == NULL)
		goto done;
	opts = &config->modules.tab_discard;

	/* 2. Ranges. */
	if (opts->after_minutes < 0 || opts->after_minutes > GSURF_TAB_DISCARD_MAX_MINUTES)
		g_warning("gsurf: tab_discard: after_minutes %d is out of range (0-%d); using %d",
			opts->after_minutes, GSURF_TAB_DISCARD_MAX_MINUTES, DEFAULT_AFTER_MIN);
	else
		self->after_minutes = (guint)opts->after_minutes;
	if (opts->max_loaded < 0 || opts->max_loaded > GSURF_TAB_DISCARD_MAX_LOADED)
		g_warning("gsurf: tab_discard: max_loaded %d is out of range (0-%d); using 0 "
			"(no cap)", opts->max_loaded, GSURF_TAB_DISCARD_MAX_LOADED);
	else
		self->max_loaded = (guint)opts->max_loaded;
	self->keep_playing = opts->keep_playing;

	/* 3. The exclude expressions; a broken one is skipped. */
	for (i = 0; opts->exclude != NULL && opts->exclude[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		GRegex *regex;

		if (*opts->exclude[i] == '\0') {
			g_warning("gsurf: tab_discard: exclude[%u] is empty; skipped", i);
			continue;
		}
		regex = g_regex_new(opts->exclude[i], G_REGEX_OPTIMIZE, 0, &error);
		if (regex == NULL) {
			g_warning("gsurf: tab_discard: exclude[%u] '%s' is not a valid regular "
				"expression: %s; skipped", i, opts->exclude[i], error->message);
			continue;
		}
		g_ptr_array_add(self->exclude, regex);
	}

done:
	/* 4. Running: the timer follows the new options. */
	if (gsurf_module_is_active(module))
		start_timer(self);
}

static gboolean
gsurf_tab_discard_activate(GsurfModule *module)
{
	GsurfTabDiscardModule *self = GSURF_TAB_DISCARD_MODULE(module);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	watch_host(self);
	start_timer(self);
	gsurf_module_manager_register_command(mgr, "tab-discard",
		"Unload a background tab's page to save memory (argument: a tab id; "
		"none: every background tab that may go)",
		GSURF_COMMAND_NONE, cmd_tab_discard, self, NULL);
	gsurf_module_manager_register_command(mgr, "tab-discard-others",
		"Unload the pages of every background tab that may go",
		GSURF_COMMAND_NONE, cmd_tab_discard_others, self, NULL);
	return TRUE;
}

static void
gsurf_tab_discard_deactivate(GsurfModule *module)
{
	GsurfTabDiscardModule *self = GSURF_TAB_DISCARD_MODULE(module);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	stop_timer(self);
	unwatch_host(self);
	gsurf_module_manager_unregister_command(mgr, "tab-discard");
	gsurf_module_manager_unregister_command(mgr, "tab-discard-others");
}

static void
gsurf_tab_discard_set_property(GObject *object, guint prop_id, const GValue *value,
                               GParamSpec *pspec)
{
	GsurfTabDiscardModule *self = GSURF_TAB_DISCARD_MODULE(object);

	switch (prop_id) {
	case PROP_CLOCK:
		/* A test sets the time, and wants to see what it causes. */
		self->clock = g_value_get_int64(value);
		sweep(self);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
gsurf_tab_discard_get_property(GObject *object, guint prop_id, GValue *value,
                               GParamSpec *pspec)
{
	GsurfTabDiscardModule *self = GSURF_TAB_DISCARD_MODULE(object);

	switch (prop_id) {
	case PROP_CLOCK:
		g_value_set_int64(value, self->clock);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
	}
}

static void
gsurf_tab_discard_module_finalize(GObject *object)
{
	GsurfTabDiscardModule *self = GSURF_TAB_DISCARD_MODULE(object);

	stop_timer(self);
	g_clear_pointer(&self->exclude, g_ptr_array_unref);
	g_clear_pointer(&self->last_used, g_hash_table_unref);
	g_clear_pointer(&self->probing, g_hash_table_unref);
	g_clear_pointer(&self->on_screen, g_hash_table_unref);
	G_OBJECT_CLASS(gsurf_tab_discard_module_parent_class)->finalize(object);
}

static void
gsurf_tab_discard_module_class_init(GsurfTabDiscardModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_tab_discard_module_finalize;
	object_class->set_property = gsurf_tab_discard_set_property;
	object_class->get_property = gsurf_tab_discard_get_property;
	module_class->activate = gsurf_tab_discard_activate;
	module_class->deactivate = gsurf_tab_discard_deactivate;
	module_class->get_name = gsurf_tab_discard_get_name;
	module_class->get_description = gsurf_tab_discard_get_description;
	module_class->configure = gsurf_tab_discard_configure;

	/*
	 * GsurfTabDiscardModule:clock:
	 *
	 * A fixed "now" in microseconds on the monotonic clock's scale, for
	 * tests; 0 (the default) uses g_get_monotonic_time(). Setting it
	 * sweeps at once.
	 */
	props[PROP_CLOCK] = g_param_spec_int64("clock", NULL, NULL,
		0, G_MAXINT64, 0, G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
}

static void
gsurf_tab_discard_module_init(GsurfTabDiscardModule *self)
{
	self->exclude = g_ptr_array_new_with_free_func((GDestroyNotify)g_regex_unref);
	self->last_used = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, g_free);
	self->probing = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	self->on_screen = g_hash_table_new_full(g_int64_hash, g_int64_equal, g_free, NULL);
	set_defaults(self);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_TAB_DISCARD_MODULE;
}
