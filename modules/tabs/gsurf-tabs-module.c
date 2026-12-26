/*
 * gsurf-tabs-module.c - Tab strip, tree sidebar and keyboard tab management
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The module core. It drives the library's multi-view GsurfWindow with
 * keyboard binds and actions (new/close/switch/reopen, plus the tree
 * actions: sidebar toggle, collapse, move up/down), and keeps a
 * GsurfTabTree in step with the window's view order:
 *
 *   - view-added: the tree places a view opened from another tab right
 *     after its opener's last descendant and the module moves the view
 *     there (gsurf_window_move_view());
 *   - view-removed: the tree promotes or closes the children
 *     (on_close_parent);
 *   - view-moved by anyone else: the tree re-syncs from the window order;
 *   - active-view-changed: collapsed ancestors of the new tab expand;
 *   - visible-views-changed (a window layout such as wmux): tabs shown
 *     in another pane get the "visible" style;
 *   - layout-groups-changed (a layout with groups, such as wmux's
 *     windows): the sidebar regroups (wmux_groups).
 *
 * Sidebar drags: a tab row dragged onto another row re-parents the tab
 * (gsurf_tab_tree_move_to()); while a drag runs the window layout is
 * told (gsurf_window_layout_begin_view_drag()) so it can take the drop
 * itself (wmux: show the tab in a pane, or split one).
 *
 * The strip and sidebar widgets live in gsurf-tabs-ui.c. Implements
 * #GsurfInputHandler, #GsurfKeybindProvider, #GsurfActionHandler and
 * #GsurfTabTreeProvider (the tree for the MCP server and other code that
 * does not link against this module).
 * Builds on GTK3 and GTK4.
 */

#include <gmodule.h>

#include "gsurf-tabs-private.h"

static void gsurf_tabs_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_tabs_keybind_init(GsurfKeybindProviderInterface *iface);
static void gsurf_tabs_action_init(GsurfActionHandlerInterface *iface);
static void gsurf_tabs_tree_provider_init(GsurfTabTreeProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfTabsModule, gsurf_tabs_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_tabs_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_tabs_keybind_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_ACTION_HANDLER, gsurf_tabs_action_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_TAB_TREE_PROVIDER, gsurf_tabs_tree_provider_init))

/* Default keys (docs/tabs.org lists them with their conflict check). */
#define DEFAULT_KEY_NEW       "Ctrl+t"
#define DEFAULT_KEY_CLOSE     "Ctrl+w"
#define DEFAULT_KEY_NEXT      "Ctrl+Tab"
#define DEFAULT_KEY_PREV      "Ctrl+Shift+Tab"
#define DEFAULT_KEY_REOPEN    "Ctrl+Shift+t"
#define DEFAULT_KEY_SIDEBAR   "Ctrl+Shift+greater"
#define DEFAULT_KEY_COLLAPSE  "Ctrl+Shift+bracketleft"
#define DEFAULT_KEY_MOVE_UP   "Ctrl+Shift+Page_Up"
#define DEFAULT_KEY_MOVE_DOWN "Ctrl+Shift+Page_Down"

/* Bounds for the numeric options. */
#define SIDEBAR_WIDTH_MIN (60)
#define SIDEBAR_WIDTH_MAX (2000)
#define INDENT_MAX        (64)
#define MAX_DEPTH_MAX     (64)

static void on_view_title_changed(GsurfView *view, const gchar *title, gpointer user_data);
static void on_view_audio_changed(GsurfView *view, GParamSpec *pspec, gpointer user_data);
static void on_view_favicon_changed(GsurfView *view, gpointer user_data);

/* ------------------------------------------------------------------ */
/* Widget ids                                                          */
/* ------------------------------------------------------------------ */

void
gsurf_tabs_set_widget_id(GtkWidget *widget, guint64 id)
{
	g_object_set_data_full(G_OBJECT(widget), GSURF_TABS_ID_DATA,
		g_memdup2(&id, sizeof(id)), g_free);
}

guint64
gsurf_tabs_get_widget_id(GtkWidget *widget)
{
	guint64 *id = g_object_get_data(G_OBJECT(widget), GSURF_TABS_ID_DATA);

	return id != NULL ? *id : 0;
}

/* ------------------------------------------------------------------ */
/* Window helpers                                                      */
/* ------------------------------------------------------------------ */

/* The window's view with @id, or NULL when it is not (or no longer) in
 * the tracked window. */
static GsurfView *
window_view(GsurfTabsModule *self, guint64 id)
{
	GsurfView *view;

	if (self->window == NULL || id == 0)
		return NULL;
	view = gsurf_view_lookup(id);
	if (view == NULL || gsurf_window_get_view_index(self->window, view) < 0)
		return NULL;
	return view;
}

static guint64
active_id(GsurfTabsModule *self)
{
	GsurfView *active;

	if (self->window == NULL)
		return 0;
	active = gsurf_window_get_active_view(self->window);
	return active != NULL ? gsurf_view_get_id(active) : 0;
}

/* Re-sync the tree from the window's view order and openers. */
static void
tree_sync_from_window(GsurfTabsModule *self)
{
	g_autofree guint64 *ids = NULL;
	g_autofree guint64 *openers = NULL;
	guint i;
	guint n;

	if (self->window == NULL || self->tree == NULL)
		return;
	n = gsurf_window_get_n_views(self->window);
	ids = g_new0(guint64, MAX(n, 1));
	openers = g_new0(guint64, MAX(n, 1));
	for (i = 0; i < n; i++) {
		GsurfView *view = gsurf_window_get_nth_view(self->window, i);

		ids[i] = gsurf_view_get_id(view);
		openers[i] = gsurf_view_get_opener_id(view);
	}
	gsurf_tab_tree_sync(self->tree, ids, openers, n);
}

/* Reorder the window's views to the tree's order. Our own view-moved
 * emissions are ignored while this runs. */
static void
apply_tree_order(GsurfTabsModule *self)
{
	guint i;
	guint n;

	if (self->window == NULL || self->tree == NULL)
		return;
	self->syncing = TRUE;
	n = gsurf_tab_tree_get_n_tabs(self->tree);
	for (i = 0; i < n; i++) {
		GsurfView *view = window_view(self, gsurf_tab_tree_get_nth(self->tree, i));

		if (view != NULL)
			gsurf_window_move_view(self->window, view, i);
	}
	self->syncing = FALSE;
}

/* Watch a view's title, favicon, audio state (the speaker glyph, since
 * 0.9.0) and discarded state (dimmed, since 0.10.0) for its row. */
static void
watch_view(GsurfTabsModule *self, GsurfView *view)
{
	if (g_signal_handler_find(view, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self) != 0)
		return;
	g_signal_connect(view, "title-changed", G_CALLBACK(on_view_title_changed), self);
	g_signal_connect(view, "favicon-changed", G_CALLBACK(on_view_favicon_changed), self);
	g_signal_connect(view, "notify::muted", G_CALLBACK(on_view_audio_changed), self);
	g_signal_connect(view, "notify::playing-audio", G_CALLBACK(on_view_audio_changed), self);
	/* Discarded or back (since 0.10.0): the row is dimmed or not. */
	g_signal_connect(view, "notify::discarded", G_CALLBACK(on_view_audio_changed), self);
}

static void
unwatch_view(GsurfTabsModule *self, GsurfView *view)
{
	g_signal_handlers_disconnect_by_data(view, self);
}

/* A closed tab, for tab-reopen. */
typedef struct {
	gchar *uri;
	gchar *container;   /* its container's id, NULL = the default one */
	gchar *name;        /* that container's display name, NULL likewise */
} ClosedTab;

static void
closed_tab_free(gpointer data)
{
	ClosedTab *tab = data;

	g_free(tab->uri);
	g_free(tab->container);
	g_free(tab->name);
	g_free(tab);
}

/* Remember a closing view's URI and container for tab-reopen (in memory
 * only, for this run). */
static void
remember_closed(GsurfTabsModule *self, GsurfView *view)
{
	const gchar *uri = gsurf_view_get_uri(view);
	const gchar *id = gsurf_view_get_container_id(view);
	GsurfContainer *container;
	ClosedTab *tab;

	if (uri == NULL || *uri == '\0' || g_strcmp0(uri, "about:blank") == 0)
		return;
	container = gsurf_container_registry_lookup(gsurf_container_registry_get_default(), id);
	tab = g_new0(ClosedTab, 1);
	tab->uri = g_strdup(uri);
	tab->container = g_strdup(id);
	tab->name = g_strdup(container != NULL ? gsurf_container_get_name(container) : id);
	g_queue_push_head(self->closed, tab);
}

/* ------------------------------------------------------------------ */
/* Tab operations (shared by keys, actions and the UI)                  */
/* ------------------------------------------------------------------ */

static GsurfView *
open_tab_uri(GsurfWindow *window, const gchar *uri, const gchar *container)
{
	GsurfConfig *config = gsurf_config_get_default();
	const gchar *target = (uri != NULL && *uri != '\0') ? uri
		: ((config && config->new_view_uri) ? config->new_view_uri : "about:blank");
	/* The target doubles as the container placement hint, so a new tab
	 * for a host with a containers rule starts in that container instead
	 * of being reassigned after its first request. A reopened tab names
	 * its @container, which wins. */
	GsurfView *view = gsurf_view_new_full(NULL, container, target, FALSE);

	if (view == NULL)
		return NULL;
	if (config != NULL && config->settings != NULL)
		gsurf_view_apply_settings(view, config->settings);
	gsurf_window_add_view(window, view);
	gsurf_window_set_active_view(window, view);
	gsurf_view_load_uri(view, target);
	g_object_unref(view);
	return view;
}

/*
 * reopen_closed:
 * @window: where the tab goes
 * @tab: the closed tab
 *
 * Reopens @tab in the container it was in, the default one included: a
 * temporary container survives its last tab for temp_cleanup_delay
 * seconds, so its cookies are still there. When the container is gone (a
 * temporary one cleaned up, a named one removed from the config) the tab
 * opens in a fresh temporary container and the echo area says so; the
 * default jar would mix what the user had kept apart.
 */
static void
reopen_closed(GsurfWindow *window, const ClosedTab *tab)
{
	GsurfContainerRegistry *registry = gsurf_container_registry_get_default();
	const gchar *container = tab->container != NULL ? tab->container : GSURF_CONTAINER_DEFAULT;

	if (tab->container != NULL &&
	    gsurf_container_registry_lookup(registry, tab->container) == NULL) {
		g_autofree gchar *text = g_strdup_printf("Container %s is gone; "
			"the tab reopened in a new temporary container", tab->name);

		g_message("gsurf: tabs: %s", text);
		gsurf_keymap_manager_show_message(gsurf_keymap_manager_get_default(), window, text);
		container = GSURF_CONTAINER_TEMPORARY;
	}
	open_tab_uri(window, tab->uri, container);
}

void
gsurf_tabs_activate_tab(GsurfTabsModule *self, guint64 id)
{
	GsurfView *view = window_view(self, id);

	if (view != NULL)
		gsurf_window_set_active_view(self->window, view);
}

/* Closing keeps at least one view: closing the last is the host's call. */
void
gsurf_tabs_close_tab(GsurfTabsModule *self, guint64 id)
{
	GsurfView *view = window_view(self, id);

	if (view == NULL || gsurf_window_get_n_views(self->window) <= 1)
		return;
	remember_closed(self, view);
	gsurf_window_remove_view(self->window, view);
}

/* Collapse or expand @id's subtree. Collapsing a subtree that holds the
 * active tab activates @id first, so the active tab stays visible (and
 * activation does not immediately expand it again). */
void
gsurf_tabs_toggle_collapse(GsurfTabsModule *self, guint64 id)
{
	gboolean collapse;
	gint index;
	gint active_index;
	gint last;

	if (self->tree == NULL || gsurf_tab_tree_get_n_children(self->tree, id) == 0)
		return;
	collapse = !gsurf_tab_tree_get_collapsed(self->tree, id);
	if (collapse) {
		index = gsurf_tab_tree_get_index(self->tree, id);
		last = gsurf_tab_tree_get_last_descendant_index(self->tree, id);
		active_index = gsurf_tab_tree_get_index(self->tree, active_id(self));
		if (active_index > index && active_index <= last)
			gsurf_tabs_activate_tab(self, id);
	}
	gsurf_tab_tree_set_collapsed(self->tree, id, collapse);
	gsurf_tabs_ui_sync(self);
}

/* Reload the tab with @id from the network cache rules (not bypassed). */
void
gsurf_tabs_reload_tab(GsurfTabsModule *self, guint64 id)
{
	GsurfView *view = window_view(self, id);

	if (view != NULL)
		gsurf_view_reload(view, FALSE);
}

/* Open a copy of the tab with @id as its child (so the tree shows it
 * right under the original), in the same container, and activate it. */
void
gsurf_tabs_duplicate_tab(GsurfTabsModule *self, guint64 id)
{
	GsurfConfig *config = gsurf_config_get_default();
	GsurfView *view = window_view(self, id);
	g_autoptr(GsurfView) copy = NULL;
	const gchar *container;
	const gchar *uri;

	if (view == NULL)
		return;
	uri = gsurf_view_get_uri(view);
	if (uri == NULL || *uri == '\0')
		uri = gsurf_view_get_initial_uri(view);
	if (uri == NULL || *uri == '\0')
		uri = (config != NULL && config->new_view_uri != NULL)
			? config->new_view_uri : "about:blank";
	/* An explicit container (default included), so the containers
	 * module's new-tab policy does not pick another one. */
	container = gsurf_view_get_container_id(view);
	copy = gsurf_view_new_full(view, container != NULL ? container : GSURF_CONTAINER_DEFAULT,
		uri, FALSE);
	if (copy == NULL)
		return;
	if (config != NULL && config->settings != NULL)
		gsurf_view_apply_settings(copy, config->settings);
	gsurf_window_add_view(self->window, copy);
	gsurf_window_set_active_view(self->window, copy);
	/* With the rights the page has here: a gopher address a web page made
	 * is no address of the user in the copy either. A discarded view holds
	 * only what the user had open. */
	if (gsurf_view_get_discarded(view))
		gsurf_view_load_uri(copy, uri);
	else
		gsurf_view_load_link(copy, view, uri);
}

/* Close every descendant of the tab with @id, keeping the tab itself
 * (and, as always, at least one view in the window). */
void
gsurf_tabs_close_children(GsurfTabsModule *self, guint64 id)
{
	g_autoptr(GArray) doomed = NULL;
	gint index;
	gint last;
	gint i;
	guint j;

	if (self->tree == NULL || window_view(self, id) == NULL)
		return;
	index = gsurf_tab_tree_get_index(self->tree, id);
	last = gsurf_tab_tree_get_last_descendant_index(self->tree, id);
	if (index < 0 || last <= index)
		return;

	/* Collect first: every removal re-derives the tree. */
	doomed = g_array_new(FALSE, FALSE, sizeof(guint64));
	for (i = index + 1; i <= last; i++) {
		guint64 child = gsurf_tab_tree_get_nth(self->tree, (guint)i);

		g_array_append_val(doomed, child);
	}
	for (j = 0; j < doomed->len; j++)
		gsurf_tabs_close_tab(self, g_array_index(doomed, guint64, j));
}

/* Reopen the tab with @id in @container, in its place in the tree (the
 * view-replaced handler hands the new view its children). */
void
gsurf_tabs_reopen_tab(GsurfTabsModule *self, guint64 id, const gchar *container)
{
	GsurfView *view = window_view(self, id);

	if (view == NULL || gsurf_kiosk_is_enabled())
		return;
	gsurf_window_reopen_view(self->window, view, container);
}

/* Open the tab with @id in a split: the module that owns the window
 * layout (wmux) handles GSURF_ACTION_PANE_SPLIT_RIGHT / _DOWN for the
 * given view: it splits that tab's pane when the tab is on screen, else
 * shows the tab in a new pane. Without a layout nothing handles it, so
 * the menu only offers it while a layout is installed. */
void
gsurf_tabs_split_tab(GsurfTabsModule *self, guint64 id, GsurfAction action)
{
	GsurfView *view = window_view(self, id);

	if (view == NULL || gsurf_window_get_layout(self->window) == NULL)
		return;
	gsurf_module_manager_dispatch_action(gsurf_module_manager_get_default(), view, action);
}

/* ------------------------------------------------------------------ */
/* Layout groups                                                       */
/* ------------------------------------------------------------------ */

GPtrArray *
gsurf_tabs_list_groups(GsurfTabsModule *self)
{
	GsurfWindowLayout *layout;

	if (!self->wmux_groups || self->window == NULL)
		return NULL;
	layout = gsurf_window_get_layout(self->window);
	if (layout == NULL)
		return NULL;
	return gsurf_window_layout_list_groups(layout, self->window);
}

void
gsurf_tabs_select_group(GsurfTabsModule *self, guint index)
{
	GsurfWindowLayout *layout;

	if (self->window == NULL || index == GSURF_TAB_GROUP_BACKGROUND)
		return;
	layout = gsurf_window_get_layout(self->window);
	if (layout != NULL)
		gsurf_window_layout_select_group(layout, self->window, index);
}

gboolean
gsurf_tabs_rename_group(GsurfTabsModule *self, guint index, const gchar *name)
{
	GsurfWindowLayout *layout;

	if (self->window == NULL || index == GSURF_TAB_GROUP_BACKGROUND)
		return FALSE;
	layout = gsurf_window_get_layout(self->window);
	return layout != NULL &&
	       gsurf_window_layout_rename_group(layout, self->window, index, name);
}

gboolean
gsurf_tabs_group_collapsed(GsurfTabsModule *self, guint index)
{
	if (index == GSURF_TAB_GROUP_BACKGROUND)
		return self->background_collapsed;
	return self->collapsed_groups != NULL &&
	       g_hash_table_contains(self->collapsed_groups, GUINT_TO_POINTER(index + 1));
}

void
gsurf_tabs_toggle_group(GsurfTabsModule *self, guint index)
{
	if (index == GSURF_TAB_GROUP_BACKGROUND) {
		self->background_collapsed = !self->background_collapsed;
	} else if (self->collapsed_groups != NULL) {
		gpointer key = GUINT_TO_POINTER(index + 1);

		if (!g_hash_table_remove(self->collapsed_groups, key))
			g_hash_table_add(self->collapsed_groups, key);
	}
	gsurf_tabs_ui_sync(self);
}

/* ------------------------------------------------------------------ */
/* Sidebar drag and drop                                               */
/* ------------------------------------------------------------------ */

void
gsurf_tabs_drag_begin(GsurfTabsModule *self, guint64 id)
{
	GsurfView *view = window_view(self, id);
	GsurfWindowLayout *layout;

	if (view == NULL)
		return;
	self->drag_id = id;
	layout = gsurf_window_get_layout(self->window);
	if (layout != NULL)
		gsurf_window_layout_begin_view_drag(layout, self->window, view);
}

void
gsurf_tabs_drag_end(GsurfTabsModule *self)
{
	GsurfWindowLayout *layout;

	self->drag_id = 0;
	if (self->window == NULL)
		return;
	layout = gsurf_window_get_layout(self->window);
	if (layout != NULL)
		gsurf_window_layout_end_view_drag(layout, self->window);
}

/* A tab row accepts the dragged tab unless it is that tab or lies in its
 * subtree. */
gboolean
gsurf_tabs_can_drop(GsurfTabsModule *self, guint64 target)
{
	return self->tree != NULL && self->drag_id != 0 && target != 0 &&
	       window_view(self, self->drag_id) != NULL && window_view(self, target) != NULL &&
	       !gsurf_tab_tree_is_in_subtree(self->tree, target, self->drag_id);
}

gboolean
gsurf_tabs_drop(GsurfTabsModule *self, guint64 target, GsurfTabTreeDrop where)
{
	if (!gsurf_tabs_can_drop(self, target) ||
	    !gsurf_tab_tree_move_to(self->tree, self->drag_id, target, where))
		return FALSE;
	apply_tree_order(self);
	gsurf_tabs_ui_sync(self);
	gsurf_tab_tree_provider_notify_changed(GSURF_TAB_TREE_PROVIDER(self), self->window);
	return TRUE;
}

gboolean
gsurf_tabs_view_in_other_pane(GsurfTabsModule *self, GsurfView *view)
{
	if (self->window == NULL || view == NULL ||
	    view == gsurf_window_get_active_view(self->window))
		return FALSE;
	return gsurf_window_get_view_visible(self->window, view);
}

/* tab-tree-collapse on the active tab: toggle its subtree; on a leaf,
 * collapse its parent (activating the parent). */
static void
collapse_active(GsurfTabsModule *self)
{
	guint64 id = active_id(self);
	guint64 parent;

	if (self->tree == NULL || id == 0)
		return;
	if (gsurf_tab_tree_get_n_children(self->tree, id) > 0) {
		gsurf_tabs_toggle_collapse(self, id);
		return;
	}
	parent = gsurf_tab_tree_get_parent(self->tree, id);
	if (parent != 0 && !gsurf_tab_tree_get_collapsed(self->tree, parent))
		gsurf_tabs_toggle_collapse(self, parent);
}

/* tab-move-up / tab-move-down: move the active tab and its subtree
 * among its siblings, then apply the new order to the window. */
static void
move_active(GsurfTabsModule *self, gint direction)
{
	guint64 id = active_id(self);

	if (self->tree == NULL || id == 0)
		return;
	if (gsurf_tab_tree_move_subtree(self->tree, id, direction)) {
		apply_tree_order(self);
		gsurf_tabs_ui_sync(self);
	}
}

static void
remove_active_tab(GsurfTabsModule *self, GsurfWindow *window)
{
	GsurfView *active = gsurf_window_get_active_view(window);

	if (active != NULL)
		gsurf_tabs_close_tab(self, gsurf_view_get_id(active));
}

static void
switch_tab(GsurfWindow *window, gint delta)
{
	gint n = (gint)gsurf_window_get_n_views(window);
	gint cur;
	gint next;

	cur = gsurf_window_get_view_index(window, gsurf_window_get_active_view(window));
	if (n <= 1 || cur < 0)
		return;
	next = ((cur + delta) % n + n) % n;
	gsurf_window_set_active_view(window, gsurf_window_get_nth_view(window, (guint)next));
}

/* ------------------------------------------------------------------ */
/* Window, view and container signals                                  */
/* ------------------------------------------------------------------ */

static void
on_view_title_changed(GsurfView *view, const gchar *title, gpointer user_data)
{
	gsurf_tabs_ui_update_tab(GSURF_TABS_MODULE(user_data), gsurf_view_get_id(view));
}

static void
on_view_favicon_changed(GsurfView *view, gpointer user_data)
{
	gsurf_tabs_ui_update_tab(GSURF_TABS_MODULE(user_data), gsurf_view_get_id(view));
}

/* Muted, playing-audio or discarded changed: the row's speaker glyph
 * and dimming. */
static void
on_view_audio_changed(GsurfView *view, GParamSpec *pspec, gpointer user_data)
{
	(void)pspec;
	gsurf_tabs_ui_update_tab(GSURF_TABS_MODULE(user_data), gsurf_view_get_id(view));
}

/* A new view: place it in the tree and move it to its tree position. */
static void
on_view_added(GsurfWindow *window, GsurfView *view, gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);
	gint at;
	guint target;

	watch_view(self, view);
	if (self->tree == NULL)
		return;
	at = gsurf_window_get_view_index(window, view);
	target = gsurf_tab_tree_add(self->tree, gsurf_view_get_id(view),
		gsurf_view_get_opener_id(view), at >= 0 ? (guint)at : G_MAXUINT);
	if (at >= 0 && (guint)at != target) {
		self->syncing = TRUE;
		gsurf_window_move_view(window, view, target);
		self->syncing = FALSE;
	}
	/* Anything we could not mirror exactly (a stray reorder) is fixed by
	 * re-syncing from the window, the source of truth for the order. */
	if (gsurf_tab_tree_get_n_tabs(self->tree) != gsurf_window_get_n_views(window))
		tree_sync_from_window(self);
	gsurf_tabs_ui_sync(self);
}

/* A view left: promote or close its children per on_close_parent. */
static void
on_view_removed(GsurfWindow *window, GsurfView *view, gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);
	g_autoptr(GArray) closed = NULL;
	guint i;

	unwatch_view(self, view);
	if (self->tree == NULL)
		return;

	closed = g_array_new(FALSE, FALSE, sizeof(guint64));
	gsurf_tab_tree_remove(self->tree, gsurf_view_get_id(view), self->on_close_parent, closed);

	/* close_children: close the descendants too. Their own view-removed
	 * finds them gone from the tree already. The last view is never
	 * closed; it stays open as a root. */
	for (i = 0; i < closed->len; i++) {
		GsurfView *child = window_view(self, g_array_index(closed, guint64, i));

		if (child == NULL || gsurf_window_get_n_views(window) <= 1)
			continue;
		remember_closed(self, child);
		gsurf_window_remove_view(window, child);
	}
	if (closed->len > 0 ||
	    gsurf_tab_tree_get_n_tabs(self->tree) != gsurf_window_get_n_views(window))
		tree_sync_from_window(self);
	gsurf_tabs_ui_sync(self);
}

/* gsurf_window_reopen_view() (this module's menu, the containers
 * module's container-reopen-next, anyone): the new view takes the old
 * one's place in the tree, children and collapse state included, so the
 * old view's removal right after finds nothing to promote or close. */
static void
on_view_replaced(GsurfWindow *window, GsurfView *old_view, GsurfView *new_view,
                 gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);

	(void)window;
	if (self->tree == NULL)
		return;
	if (gsurf_tab_tree_replace(self->tree, gsurf_view_get_id(old_view),
	                           gsurf_view_get_id(new_view))) {
		apply_tree_order(self);
		gsurf_tabs_ui_sync(self);
	}
}

/* Someone else reordered the window: the window order wins. */
static void
on_view_moved(GsurfWindow *window, GsurfView *view, guint from, guint to, gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);

	if (self->syncing)
		return;
	tree_sync_from_window(self);
	gsurf_tabs_ui_sync(self);
}

/* Activating a hidden tab (tab-next, a click in the strip, the host)
 * expands its collapsed ancestors. */
static void
on_active_view_changed(GsurfWindow *window, GsurfView *view, gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);

	if (self->tree != NULL && view != NULL)
		gsurf_tab_tree_expand_ancestors(self->tree, gsurf_view_get_id(view));
	gsurf_tabs_ui_sync(self);
}

/* The window layout showed or hid views (a split, a closed pane, another
 * tab in a pane): restyle the tabs that are on screen. Rows only change
 * when their state did. */
static void
on_visible_views_changed(GsurfWindow *window, gpointer user_data)
{
	(void)window;
	gsurf_tabs_ui_sync(GSURF_TABS_MODULE(user_data));
}

/* The layout's groups changed (a wmux window created, killed, renamed or
 * selected, a pane showing another tab): regroup the sidebar. */
static void
on_layout_groups_changed(GsurfWindow *window, gpointer user_data)
{
	(void)window;
	gsurf_tabs_ui_sync(GSURF_TABS_MODULE(user_data));
}

static void
on_container_notify(GObject *container, GParamSpec *pspec, gpointer user_data)
{
	gsurf_tabs_ui_update_containers(GSURF_TABS_MODULE(user_data));
}

static void
watch_container(GsurfTabsModule *self, GsurfContainer *container)
{
	if (g_signal_handler_find(container, G_SIGNAL_MATCH_DATA, 0, 0, NULL, NULL, self) != 0)
		return;
	g_signal_connect(container, "notify::color", G_CALLBACK(on_container_notify), self);
	g_signal_connect(container, "notify::name", G_CALLBACK(on_container_notify), self);
}

static void
on_container_added(GsurfContainerRegistry *registry, GsurfContainer *container,
                   gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);

	watch_container(self, container);
	gsurf_tabs_ui_update_containers(self);
}

static void
on_container_removed(GsurfContainerRegistry *registry, GsurfContainer *container,
                     gpointer user_data)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);

	g_signal_handlers_disconnect_by_data(container, self);
	gsurf_tabs_ui_update_containers(self);
}

/* Follow the container registry for stripe colours and names. */
static void
connect_registry(GsurfTabsModule *self)
{
	g_autoptr(GPtrArray) containers = NULL;
	guint i;

	self->registry = g_object_ref(gsurf_container_registry_get_default());
	g_signal_connect(self->registry, "container-added", G_CALLBACK(on_container_added), self);
	g_signal_connect(self->registry, "container-removed", G_CALLBACK(on_container_removed), self);
	containers = gsurf_container_registry_list(self->registry);
	for (i = 0; i < containers->len; i++)
		watch_container(self, g_ptr_array_index(containers, i));
}

static void
disconnect_registry(GsurfTabsModule *self)
{
	g_autoptr(GPtrArray) containers = NULL;
	guint i;

	if (self->registry == NULL)
		return;
	g_signal_handlers_disconnect_by_data(self->registry, self);
	containers = gsurf_container_registry_list(self->registry);
	for (i = 0; i < containers->len; i++)
		g_signal_handlers_disconnect_by_data(g_ptr_array_index(containers, i), self);
	g_clear_object(&self->registry);
}

/* ------------------------------------------------------------------ */
/* Keys and actions                                                    */
/* ------------------------------------------------------------------ */

/* Perform a tab action; shared by the module's own keys and the core
 * keybind actions forwarded through GsurfActionHandler. */
static gboolean
tabs_perform(GsurfTabsModule *self, GsurfWindow *window, GsurfAction action)
{
	/* Kiosk keeps the module loaded but never opens extra views. */
	if (gsurf_kiosk_is_enabled() &&
	    (action == GSURF_ACTION_TAB_NEW || action == GSURF_ACTION_TAB_REOPEN))
		return TRUE;

	switch (action) {
	case GSURF_ACTION_TAB_NEW:
		open_tab_uri(window, NULL, NULL);
		return TRUE;
	case GSURF_ACTION_TAB_CLOSE:
		remove_active_tab(self, window);
		return TRUE;
	case GSURF_ACTION_TAB_REOPEN:
		if (!g_queue_is_empty(self->closed)) {
			ClosedTab *tab = g_queue_pop_head(self->closed);

			reopen_closed(window, tab);
			closed_tab_free(tab);
		}
		return TRUE;
	case GSURF_ACTION_TAB_NEXT:
		switch_tab(window, +1);
		return TRUE;
	case GSURF_ACTION_TAB_PREV:
		switch_tab(window, -1);
		return TRUE;
	case GSURF_ACTION_TAB_SIDEBAR_TOGGLE:
		self->sidebar_shown = !self->sidebar_shown;
		gsurf_tabs_ui_update_visibility(self);
		return TRUE;
	case GSURF_ACTION_TAB_TREE_COLLAPSE:
		collapse_active(self);
		return TRUE;
	case GSURF_ACTION_TAB_MOVE_UP:
		move_active(self, -1);
		return TRUE;
	case GSURF_ACTION_TAB_MOVE_DOWN:
		move_active(self, +1);
		return TRUE;
	default:
		return FALSE;
	}
}

static gboolean
key_is(const gchar *key, guint keyval, guint state)
{
	return key != NULL && *key != '\0' && gsurf_keys_match(keyval, state, key);
}

static gboolean
gsurf_tabs_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                            guint keyval, guint keycode, guint state,
                            GsurfModePolicy mode)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(handler);
	GsurfWindow *window = gsurf_module_manager_get_active_window(
		gsurf_module_manager_get_default());
	GsurfAction action = GSURF_ACTION_NONE;

	if (window == NULL)
		return FALSE;

	if (key_is(self->key_new, keyval, state))
		action = GSURF_ACTION_TAB_NEW;
	else if (key_is(self->key_close, keyval, state))
		action = GSURF_ACTION_TAB_CLOSE;
	else if (key_is(self->key_reopen, keyval, state))
		action = GSURF_ACTION_TAB_REOPEN;
	else if (key_is(self->key_next, keyval, state))
		action = GSURF_ACTION_TAB_NEXT;
	else if (key_is(self->key_prev, keyval, state))
		action = GSURF_ACTION_TAB_PREV;
	else if (key_is(self->key_sidebar, keyval, state))
		action = GSURF_ACTION_TAB_SIDEBAR_TOGGLE;
	else if (key_is(self->key_collapse, keyval, state))
		action = GSURF_ACTION_TAB_TREE_COLLAPSE;
	else if (key_is(self->key_move_up, keyval, state))
		action = GSURF_ACTION_TAB_MOVE_UP;
	else if (key_is(self->key_move_down, keyval, state))
		action = GSURF_ACTION_TAB_MOVE_DOWN;

	return tabs_perform(self, window, action);
}

static gboolean
gsurf_tabs_handle_action(GsurfActionHandler *handler, GsurfView *view,
                         GsurfAction action)
{
	GsurfWindow *window = gsurf_module_manager_get_active_window(
		gsurf_module_manager_get_default());

	if (window == NULL)
		return FALSE;
	return tabs_perform(GSURF_TABS_MODULE(handler), window, action);
}

static void
gsurf_tabs_action_init(GsurfActionHandlerInterface *iface)
{
	iface->handle_action = gsurf_tabs_handle_action;
}

/* ------------------------------------------------------------------ */
/* GsurfTabTreeProvider                                                */
/* ------------------------------------------------------------------ */

/* The id of @view when it is a tab of our window in the tree, else 0. */
static guint64
provider_tab(GsurfTabsModule *self, GsurfWindow *window, GsurfView *view)
{
	guint64 id;

	if (self->tree == NULL || self->window == NULL || window != self->window)
		return 0;
	id = gsurf_view_get_id(view);
	return gsurf_tab_tree_contains(self->tree, id) ? id : 0;
}

static guint64
gsurf_tabs_provider_get_parent(GsurfTabTreeProvider *provider, GsurfWindow *window,
                               GsurfView *view)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(provider);
	guint64 id = provider_tab(self, window, view);

	return id != 0 ? gsurf_tab_tree_get_parent(self->tree, id) : 0;
}

static gboolean
gsurf_tabs_provider_get_collapsed(GsurfTabTreeProvider *provider, GsurfWindow *window,
                                  GsurfView *view)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(provider);
	guint64 id = provider_tab(self, window, view);

	return id != 0 && gsurf_tab_tree_get_collapsed(self->tree, id);
}

/* Like a click on the twisty (gsurf_tabs_toggle_collapse()), but to a
 * given state. */
static gboolean
gsurf_tabs_provider_set_collapsed(GsurfTabTreeProvider *provider, GsurfWindow *window,
                                  GsurfView *view, gboolean collapsed)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(provider);
	guint64 id = provider_tab(self, window, view);

	if (id == 0 || gsurf_tab_tree_get_n_children(self->tree, id) == 0)
		return FALSE;
	if (gsurf_tab_tree_get_collapsed(self->tree, id) != collapsed)
		gsurf_tabs_toggle_collapse(self, id);
	return TRUE;
}

/*
 * A sidebar drop without the drag (gsurf_tabs_drop()): @view and its
 * subtree go before, after or under @target, or, for a NULL @target,
 * after the last root's subtree as a root. The window order follows.
 */
static gboolean
gsurf_tabs_provider_move_view(GsurfTabTreeProvider *provider, GsurfWindow *window,
                              GsurfView *view, GsurfView *target,
                              GsurfTabTreePosition position)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(provider);
	guint64 id = provider_tab(self, window, view);
	guint64 target_id;
	GsurfTabTreeDrop where;
	guint n;

	if (id == 0)
		return FALSE;

	/* 1. The target: a given tab, or the last root. */
	if (target != NULL) {
		target_id = provider_tab(self, window, target);
		if (target_id == 0)
			return FALSE;
		switch (position) {
		case GSURF_TAB_TREE_POSITION_BEFORE: where = GSURF_TAB_TREE_DROP_BEFORE; break;
		case GSURF_TAB_TREE_POSITION_AFTER:  where = GSURF_TAB_TREE_DROP_AFTER; break;
		case GSURF_TAB_TREE_POSITION_CHILD:
		default:                             where = GSURF_TAB_TREE_DROP_CHILD; break;
		}
	} else {
		n = gsurf_tab_tree_get_n_tabs(self->tree);
		target_id = gsurf_tab_tree_get_nth(self->tree, n - 1);
		while (gsurf_tab_tree_get_parent(self->tree, target_id) != 0)
			target_id = gsurf_tab_tree_get_parent(self->tree, target_id);
		/* Already the last root. */
		if (target_id == id)
			return TRUE;
		where = GSURF_TAB_TREE_DROP_AFTER;
	}

	/* 2. Move in the model (refused into its own subtree), then the
	 *    window order and the sidebar. */
	if (!gsurf_tab_tree_move_to(self->tree, id, target_id, where))
		return FALSE;
	apply_tree_order(self);
	gsurf_tabs_ui_sync(self);
	gsurf_tab_tree_provider_notify_changed(provider, window);
	return TRUE;
}

static void
gsurf_tabs_tree_provider_init(GsurfTabTreeProviderInterface *iface)
{
	iface->get_parent = gsurf_tabs_provider_get_parent;
	iface->get_collapsed = gsurf_tabs_provider_get_collapsed;
	iface->set_collapsed = gsurf_tabs_provider_set_collapsed;
	iface->move_view = gsurf_tabs_provider_move_view;
}

static void
gsurf_tabs_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_tabs_handle_key_event;
}

static void
gsurf_tabs_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(provider);

	gsurf_keybind_help_append(entries, self->key_new,
		"Open a new tab", "tabs", "tab-new");
	gsurf_keybind_help_append(entries, self->key_close,
		"Close the current tab", "tabs", "tab-close");
	gsurf_keybind_help_append(entries, self->key_next,
		"Switch to the next tab", "tabs", "tab-next");
	gsurf_keybind_help_append(entries, self->key_prev,
		"Switch to the previous tab", "tabs", "tab-prev");
	gsurf_keybind_help_append(entries, self->key_reopen,
		"Reopen the last closed tab", "tabs", "tab-reopen");
	gsurf_keybind_help_append(entries, self->key_sidebar,
		"Show or hide the tree tab sidebar", "tabs", "tab-sidebar-toggle");
	gsurf_keybind_help_append(entries, self->key_collapse,
		"Collapse or expand the current tab's subtree", "tabs", "tab-tree-collapse");
	gsurf_keybind_help_append(entries, self->key_move_up,
		"Move the current tab (and its subtree) up", "tabs", "tab-move-up");
	gsurf_keybind_help_append(entries, self->key_move_down,
		"Move the current tab (and its subtree) down", "tabs", "tab-move-down");
}

static void
gsurf_tabs_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_tabs_list_keybinds;
}

/* ------------------------------------------------------------------ */
/* Module lifecycle                                                    */
/* ------------------------------------------------------------------ */

static const gchar *gsurf_tabs_get_name(GsurfModule *m) { return "tabs"; }
static const gchar *gsurf_tabs_get_description(GsurfModule *m)
{
	return "Tab strip, tree-style tab sidebar and keyboard tab management";
}

static void gsurf_tabs_deactivate(GsurfModule *module);

/* Release the views' handlers, the registry, the UI and the tree; the
 * window's own handlers are the caller's business. */
static void
release_activation(GsurfTabsModule *self)
{
	guint i;

	gsurf_tabs_ui_uninstall(self);
	disconnect_registry(self);
	if (self->tree != NULL) {
		for (i = 0; i < gsurf_tab_tree_get_n_tabs(self->tree); i++) {
			GsurfView *view = gsurf_view_lookup(gsurf_tab_tree_get_nth(self->tree, i));

			if (view != NULL)
				unwatch_view(self, view);
		}
	}
	g_clear_pointer(&self->tree, gsurf_tab_tree_free);
	if (self->collapsed_groups != NULL)
		g_hash_table_remove_all(self->collapsed_groups);
	self->background_collapsed = FALSE;
	self->drag_id = 0;
	self->syncing = FALSE;
}

/* The host destroyed the window first: drop everything that referred to
 * it (its views stay alive until the window finalizes, so their handlers
 * can still be removed). */
static void
on_window_finalized(gpointer user_data, GObject *where_the_window_was)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(user_data);

	self->window = NULL;
	release_activation(self);
}

static gboolean
gsurf_tabs_activate(GsurfModule *module)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(module);
	GsurfWindow *window = gsurf_module_manager_get_active_window(
		gsurf_module_manager_get_default());
	guint i;

	if (window == NULL)
		return TRUE;
	/* A second activate() starts from a clean slate. */
	gsurf_tabs_deactivate(module);

	self->window = window;
	g_object_weak_ref(G_OBJECT(window), on_window_finalized, self);
	self->tree = gsurf_tab_tree_new();
	self->sidebar_shown = self->sidebar;

	/* 1. Mirror the views the window already has (startup, session). */
	tree_sync_from_window(self);
	for (i = 0; i < gsurf_window_get_n_views(window); i++)
		watch_view(self, gsurf_window_get_nth_view(window, i));

	/* 2. Follow the window from now on. */
	g_signal_connect(window, "view-added", G_CALLBACK(on_view_added), self);
	g_signal_connect(window, "view-removed", G_CALLBACK(on_view_removed), self);
	g_signal_connect(window, "view-moved", G_CALLBACK(on_view_moved), self);
	g_signal_connect(window, "view-replaced", G_CALLBACK(on_view_replaced), self);
	g_signal_connect(window, "active-view-changed", G_CALLBACK(on_active_view_changed), self);
	g_signal_connect(window, "visible-views-changed", G_CALLBACK(on_visible_views_changed), self);
	g_signal_connect(window, "layout-groups-changed", G_CALLBACK(on_layout_groups_changed), self);

	/* 3. Kiosk shows no strip and no sidebar; the keys still work. */
	if (gsurf_kiosk_is_enabled())
		return TRUE;
	connect_registry(self);
	gsurf_tabs_ui_install(self);
	return TRUE;
}

/* Release every activation resource; safe to call any number of times. */
static void
gsurf_tabs_deactivate(GsurfModule *module)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(module);
	guint i;

	if (self->window != NULL) {
		for (i = 0; i < gsurf_window_get_n_views(self->window); i++)
			unwatch_view(self, gsurf_window_get_nth_view(self->window, i));
		g_signal_handlers_disconnect_by_data(self->window, self);
		g_object_weak_unref(G_OBJECT(self->window), on_window_finalized, self);
		self->window = NULL;
	}
	release_activation(self);
}

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

static void
set_string(gchar **field, const gchar *value)
{
	g_free(*field);
	*field = g_strdup(value);
}

/* A key string; %NULL or "" unbinds the key. */
static void
take_key(const gchar *value, gchar **field)
{
	set_string(field, (value != NULL && *value != '\0') ? value : NULL);
}

/* A CSS colour, validated with GdkRGBA and stored normalized. Invalid
 * colours warn and keep the default (normalized too). */
static void
take_color(const gchar *member, const gchar *text, gchar **field)
{
	GdkRGBA rgba;

	if (text == NULL || !gdk_rgba_parse(&rgba, text)) {
		g_warning("tabs.%s: '%s' is not a CSS colour; keeping %s",
		          member, text != NULL ? text : "", *field);
		text = *field;
		if (text == NULL || !gdk_rgba_parse(&rgba, text))
			return;
	}
	g_free(*field);
	*field = gdk_rgba_to_string(&rgba);
}

/* An integer in [min, max]; anything else warns and keeps the default. */
static void
take_int(const gchar *member, gint value, gint min, gint max, gint *field)
{
	if (value < min || value > max) {
		g_warning("tabs.%s must be an integer from %d to %d; keeping %d",
		          member, min, max, *field);
		return;
	}
	*field = value;
}

/* One of two words; anything else warns and keeps the default. */
static void
take_choice(const gchar *member, const gchar *text, const gchar *first,
            const gchar *second, gboolean *is_second)
{
	if (g_strcmp0(text, first) == 0)
		*is_second = FALSE;
	else if (g_strcmp0(text, second) == 0)
		*is_second = TRUE;
	else
		g_warning("tabs.%s must be '%s' or '%s', not '%s'; keeping '%s'",
		          member, first, second, text != NULL ? text : "",
		          *is_second ? second : first);
}

/* Every option back to its default (also the state with no tabs: block). */
static void
reset_config(GsurfTabsModule *self)
{
	set_string(&self->key_new, DEFAULT_KEY_NEW);
	set_string(&self->key_close, DEFAULT_KEY_CLOSE);
	set_string(&self->key_next, DEFAULT_KEY_NEXT);
	set_string(&self->key_prev, DEFAULT_KEY_PREV);
	set_string(&self->key_reopen, DEFAULT_KEY_REOPEN);
	set_string(&self->key_sidebar, DEFAULT_KEY_SIDEBAR);
	set_string(&self->key_collapse, DEFAULT_KEY_COLLAPSE);
	set_string(&self->key_move_up, DEFAULT_KEY_MOVE_UP);
	set_string(&self->key_move_down, DEFAULT_KEY_MOVE_DOWN);
	set_string(&self->bg_color, GSURF_TABS_DEFAULT_BG_COLOR);
	set_string(&self->active_color, GSURF_TABS_DEFAULT_ACTIVE_COLOR);
	set_string(&self->fg_color, GSURF_TABS_DEFAULT_FG_COLOR);
	set_string(&self->visible_color, GSURF_TABS_DEFAULT_VISIBLE_COLOR);
	self->position_top = TRUE;
	self->strip = TRUE;
	self->show_single = FALSE;
	self->sidebar = FALSE;
	self->sidebar_right = FALSE;
	self->sidebar_width = GSURF_TABS_DEFAULT_SIDEBAR_WIDTH;
	self->sidebar_hides_strip = TRUE;
	self->indent = GSURF_TABS_DEFAULT_INDENT;
	self->max_depth = GSURF_TABS_DEFAULT_MAX_DEPTH;
	self->on_close_parent = GSURF_TAB_TREE_CLOSE_PROMOTE;
	self->wmux_groups = TRUE;
	set_string(&self->background_label, GSURF_TABS_DEFAULT_BACKGROUND_LABEL);
}

/**
 * gsurf_tabs_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.tabs, #GsurfTabsConfig), from
 * YAML or a C config alike. Each configure() starts from the defaults,
 * so a second call replaces the previous configuration entirely. Bad
 * values (an unknown word, a colour GdkRGBA cannot parse, a number out
 * of range, an empty background_label) are reported and the default
 * kept. It takes effect at the next activate().
 */
static void
gsurf_tabs_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfTabsConfig *opts;
	gboolean bottom;
	gboolean close_children;

	reset_config(self);
	if (config == NULL)
		return;
	opts = &config->modules.tabs;

	/* 1. Keys: "" or NULL unbinds. */
	take_key(opts->key_new, &self->key_new);
	take_key(opts->key_close, &self->key_close);
	take_key(opts->key_next, &self->key_next);
	take_key(opts->key_prev, &self->key_prev);
	take_key(opts->key_reopen, &self->key_reopen);
	take_key(opts->key_sidebar, &self->key_sidebar);
	take_key(opts->key_collapse, &self->key_collapse);
	take_key(opts->key_move_up, &self->key_move_up);
	take_key(opts->key_move_down, &self->key_move_down);

	/* 2. The strip and the colours. */
	bottom = !self->position_top;
	take_choice("position", opts->position, "top", "bottom", &bottom);
	self->position_top = !bottom;
	self->strip = opts->strip;
	self->show_single = opts->show_single;
	take_color("bg_color", opts->bg_color, &self->bg_color);
	take_color("active_color", opts->active_color, &self->active_color);
	take_color("fg_color", opts->fg_color, &self->fg_color);
	take_color("visible_color", opts->visible_color, &self->visible_color);

	/* 3. The sidebar and the tree. */
	self->sidebar = opts->sidebar;
	take_choice("sidebar_position", opts->sidebar_position, "left", "right",
	            &self->sidebar_right);
	take_int("sidebar_width", opts->sidebar_width, SIDEBAR_WIDTH_MIN, SIDEBAR_WIDTH_MAX,
	         &self->sidebar_width);
	self->sidebar_hides_strip = opts->sidebar_hides_strip;
	take_int("indent", opts->indent, 0, INDENT_MAX, &self->indent);
	take_int("max_depth", opts->max_depth, 0, MAX_DEPTH_MAX, &self->max_depth);

	close_children = (self->on_close_parent == GSURF_TAB_TREE_CLOSE_CHILDREN);
	take_choice("on_close_parent", opts->on_close_parent, "promote", "close_children",
	            &close_children);
	self->on_close_parent = close_children ? GSURF_TAB_TREE_CLOSE_CHILDREN
		: GSURF_TAB_TREE_CLOSE_PROMOTE;

	/* 4. Grouping by wmux window. */
	self->wmux_groups = opts->wmux_groups;
	if (opts->background_label == NULL || *opts->background_label == '\0' ||
	    !g_utf8_validate(opts->background_label, -1, NULL))
		g_warning("tabs.background_label must be a non-empty string; keeping '%s'",
		          self->background_label);
	else
		set_string(&self->background_label, opts->background_label);
}

static void
gsurf_tabs_module_dispose(GObject *object)
{
	gsurf_tabs_deactivate(GSURF_MODULE(object));
	G_OBJECT_CLASS(gsurf_tabs_module_parent_class)->dispose(object);
}

static void
gsurf_tabs_module_finalize(GObject *object)
{
	GsurfTabsModule *self = GSURF_TABS_MODULE(object);

	g_clear_pointer(&self->key_new, g_free);
	g_clear_pointer(&self->key_close, g_free);
	g_clear_pointer(&self->key_next, g_free);
	g_clear_pointer(&self->key_prev, g_free);
	g_clear_pointer(&self->key_reopen, g_free);
	g_clear_pointer(&self->key_sidebar, g_free);
	g_clear_pointer(&self->key_collapse, g_free);
	g_clear_pointer(&self->key_move_up, g_free);
	g_clear_pointer(&self->key_move_down, g_free);
	g_clear_pointer(&self->bg_color, g_free);
	g_clear_pointer(&self->active_color, g_free);
	g_clear_pointer(&self->fg_color, g_free);
	g_clear_pointer(&self->visible_color, g_free);
	g_clear_pointer(&self->background_label, g_free);
	g_clear_pointer(&self->collapsed_groups, g_hash_table_unref);
	if (self->closed != NULL) {
		g_queue_free_full(self->closed, closed_tab_free);
		self->closed = NULL;
	}

	G_OBJECT_CLASS(gsurf_tabs_module_parent_class)->finalize(object);
}

static void
gsurf_tabs_module_class_init(GsurfTabsModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->dispose = gsurf_tabs_module_dispose;
	object_class->finalize = gsurf_tabs_module_finalize;
	module_class->activate = gsurf_tabs_activate;
	module_class->deactivate = gsurf_tabs_deactivate;
	module_class->get_name = gsurf_tabs_get_name;
	module_class->get_description = gsurf_tabs_get_description;
	module_class->configure = gsurf_tabs_configure;
}

static void
gsurf_tabs_module_init(GsurfTabsModule *self)
{
	reset_config(self);
	self->closed = g_queue_new();
	self->collapsed_groups = g_hash_table_new(g_direct_hash, g_direct_equal);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_TABS_MODULE;
}
