/*
 * gsurf-wmux-session.c - The tmux windows of a browser window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A browser window under wmux is a tmux session: a list of tmux windows
 * (GsurfWmuxWin), one of them current. Each tmux window has a pane layout
 * (GsurfWmuxLayout) whose pane payloads are the ids of the views the panes
 * show (0 for an empty pane). A view of the browser window that no pane
 * shows is a *background tab*: it stays in the window (and the tab tree),
 * not shown (its frame is parked in the grid).
 *
 * Invariants kept by every operation here:
 *   - a view id is in at most one pane of all tmux windows;
 *   - the window's active view is the view of the current tmux window's
 *     active pane (whenever that pane shows one);
 *   - the widgets (gsurf-wmux-ui.c) show exactly the panes of the current
 *     window, after gsurf_wmux_ui_sync().
 *
 * This file also implements #GsurfWindowLayout for the module: the window
 * hands views in (add_view), takes them out (remove_view), makes one
 * active (activate_view) and asks for visibility and a saved state; the
 * tab sidebar lists the tmux windows as layout groups (list_groups,
 * select_group, notified through gsurf_wmux_notify_groups()) and drops
 * dragged tabs on panes (begin/end_view_drag, show_view_at).
 */

#include <yaml-glib.h>

#include "gsurf-wmux-private.h"

static void on_view_title_changed(GsurfView *view, const gchar *title, gpointer user_data);
static gboolean clear_fresh(gpointer user_data);

/* ------------------------------------------------------------------ */
/* Windows and lookups                                                 */
/* ------------------------------------------------------------------ */

GsurfWmuxWin *
gsurf_wmux_win_new(GsurfWmuxModule *self, const gchar *name)
{
	GsurfWmuxWin *win = g_new0(GsurfWmuxWin, 1);

	win->name = g_strdup(name != NULL ? name : "");
	win->renamed = (name != NULL && *name != '\0');
	win->layout = gsurf_wmux_layout_new();
	gsurf_wmux_layout_set_min_pct(win->layout, (guint)self->min_pane_pct);
	return win;
}

void
gsurf_wmux_win_free(GsurfWmuxWin *win)
{
	if (win == NULL)
		return;
	g_free(win->name);
	g_clear_pointer(&win->layout, gsurf_wmux_layout_free);
	g_free(win);
}

GsurfWmuxWin *
gsurf_wmux_current(GsurfWmuxModule *self)
{
	if (self->wins == NULL || self->current >= self->wins->len)
		return NULL;
	if (self->solo_active && self->solo != NULL)
		return self->solo;
	return g_ptr_array_index(self->wins, self->current);
}

guint64
gsurf_wmux_solo_id(GsurfWmuxModule *self)
{
	if (!self->solo_active || self->solo == NULL)
		return 0;
	return gsurf_wmux_layout_get_payload(self->solo->layout,
		gsurf_wmux_layout_get_active(self->solo->layout));
}

gboolean
gsurf_wmux_leave_solo(GsurfWmuxModule *self)
{
	if (!self->solo_active)
		return FALSE;
	self->solo_active = FALSE;
	if (self->solo != NULL)
		gsurf_wmux_layout_set_payload(self->solo->layout,
			gsurf_wmux_layout_get_active(self->solo->layout), 0);
	return TRUE;
}

/* Show view @id solo (see the module struct): the tmux windows stay as
 * they are; the grid shows only @id until the solo view is left. */
static void
enter_solo(GsurfWmuxModule *self, guint64 id)
{
	if (self->solo == NULL)
		self->solo = gsurf_wmux_win_new(self, NULL);
	gsurf_wmux_layout_set_payload(self->solo->layout,
		gsurf_wmux_layout_get_active(self->solo->layout), id);
	self->solo_active = TRUE;
}

/* The view with @id while it belongs to the tracked window, else NULL. */
static GsurfView *
window_view(GsurfWmuxModule *self, guint64 id)
{
	GsurfView *view;

	if (self->window == NULL || id == 0)
		return NULL;
	view = gsurf_view_lookup(id);
	if (view == NULL || gsurf_window_get_view_index(self->window, view) < 0)
		return NULL;
	return view;
}

GsurfView *
gsurf_wmux_pane_view(GsurfWmuxModule *self, GsurfWmuxWin *win, guint pane)
{
	if (win == NULL || pane == GSURF_WMUX_PANE_NONE)
		return NULL;
	return window_view(self, gsurf_wmux_layout_get_payload(win->layout, pane));
}

gboolean
gsurf_wmux_find_view(GsurfWmuxModule *self, guint64 id, guint *win, guint *pane)
{
	guint i;

	if (self->wins == NULL || id == 0)
		return FALSE;
	for (i = 0; i < self->wins->len; i++) {
		GsurfWmuxWin *w = g_ptr_array_index(self->wins, i);
		guint p = gsurf_wmux_layout_find_payload(w->layout, id);

		if (p != GSURF_WMUX_PANE_NONE) {
			if (win != NULL)
				*win = i;
			if (pane != NULL)
				*pane = p;
			return TRUE;
		}
	}
	return FALSE;
}

gboolean
gsurf_wmux_view_visible(GsurfWmuxModule *self, GsurfView *view)
{
	GsurfWmuxWin *win;
	guint w;
	guint p;
	guint zoomed;

	/* While a solo view is shown, it is all that is on screen. */
	if (self->solo_active)
		return view != NULL && gsurf_view_get_id(view) == gsurf_wmux_solo_id(self);
	if (view == NULL || !gsurf_wmux_find_view(self, gsurf_view_get_id(view), &w, &p) ||
	    w != self->current)
		return FALSE;
	win = gsurf_wmux_current(self);
	zoomed = gsurf_wmux_layout_get_zoomed(win->layout);
	return zoomed == GSURF_WMUX_PANE_NONE || zoomed == p;
}

gchar *
gsurf_wmux_win_display_name(GsurfWmuxModule *self, guint index)
{
	GsurfWmuxWin *win;
	GsurfView *view;
	const gchar *name = NULL;
	glong max = MAX(self->window_name_max, 1);

	if (self->wins == NULL || index >= self->wins->len)
		return g_strdup("");
	win = g_ptr_array_index(self->wins, index);

	/* A renamed window keeps its name; otherwise it follows the page in
	 * its active pane (title, else address). */
	if (win->renamed) {
		name = win->name;
	} else {
		view = gsurf_wmux_pane_view(self, win, gsurf_wmux_layout_get_active(win->layout));
		if (view != NULL)
			name = gsurf_view_get_title(view);
		if ((name == NULL || *name == '\0') && view != NULL)
			name = gsurf_view_get_uri(view);
	}
	if (name == NULL || *name == '\0')
		name = "-";
	if (!g_utf8_validate(name, -1, NULL))
		return g_strdup("?");
	if (g_utf8_strlen(name, -1) <= max)
		return g_strdup(name);
	return g_utf8_substring(name, 0, max);
}

/* The next view in window order (after @exclude, wrapping) that no pane
 * shows, other than @exclude itself and the solo tab (it is on screen on
 * its own already); NULL when there is none. */
static GsurfView *
next_background(GsurfWmuxModule *self, guint64 exclude)
{
	GPtrArray *views;
	gint start;
	guint n;
	guint k;

	if (self->window == NULL)
		return NULL;
	views = gsurf_window_get_views(self->window);
	n = views->len;
	start = gsurf_window_get_view_index(self->window, gsurf_view_lookup(exclude));
	for (k = 0; k < n; k++) {
		guint i = start >= 0 ? ((guint)start + 1 + k) % n : k;
		GsurfView *view = g_ptr_array_index(views, i);
		guint64 id = gsurf_view_get_id(view);

		if (id != exclude && id != gsurf_wmux_solo_id(self) &&
		    !gsurf_wmux_find_view(self, id, NULL, NULL))
			return view;
	}
	return NULL;
}

/* Drop tmux window @index from the list, keeping current and last_win
 * pointing at the same windows. The caller has moved current away. */
static void
remove_win_at(GsurfWmuxModule *self, guint index)
{
	if (index >= self->wins->len || self->wins->len <= 1)
		return;
	g_ptr_array_remove_index(self->wins, index);
	if (self->current > index)
		self->current--;
	else if (self->current >= self->wins->len)
		self->current = self->wins->len - 1;
	if (self->last_win == (gint)index)
		self->last_win = -1;
	else if (self->last_win > (gint)index)
		self->last_win--;
	if (self->last_win == (gint)self->current)
		self->last_win = -1;
}

/* Take view @id out of whatever pane shows it: the pane closes when its
 * window has others, a non-current window left without panes closes,
 * else the pane is left empty. */
static void
release_view(GsurfWmuxModule *self, guint64 id)
{
	GsurfWmuxWin *win;
	guint w;
	guint p;

	if (!gsurf_wmux_find_view(self, id, &w, &p))
		return;
	win = g_ptr_array_index(self->wins, w);
	if (gsurf_wmux_layout_get_n_panes(win->layout) > 1)
		gsurf_wmux_layout_remove(win->layout, p, NULL);
	else if (self->wins->len > 1 && w != self->current)
		remove_win_at(self, w);
	else
		gsurf_wmux_layout_set_payload(win->layout, p, 0);
}

/* ------------------------------------------------------------------ */
/* New views                                                           */
/* ------------------------------------------------------------------ */

/* A new view placed like Ctrl+t (the containers policy picks its
 * container from @uri), or a duplicate of @source (same address, same
 * container, a child of @source in the tab tree). Not yet in the window.
 * @load_out receives the address to load once it is. */
static GsurfView *
new_view(GsurfWmuxModule *self, GsurfView *source, const gchar *uri, gchar **load_out)
{
	GsurfConfig *config = gsurf_config_get_default();
	const gchar *fallback = (config != NULL && config->new_view_uri != NULL)
		? config->new_view_uri : "about:blank";
	GsurfView *view;

	(void)self;
	if (source != NULL) {
		const gchar *container = gsurf_view_get_container_id(source);
		const gchar *src_uri = gsurf_view_get_uri(source);

		if (src_uri == NULL || *src_uri == '\0')
			src_uri = gsurf_view_get_initial_uri(source);
		if (src_uri == NULL || *src_uri == '\0')
			src_uri = fallback;
		/* An explicit container (default included), so the containers
		 * module's new-tab policy does not pick another one. */
		view = gsurf_view_new_full(source,
			container != NULL ? container : GSURF_CONTAINER_DEFAULT, src_uri, FALSE);
		*load_out = g_strdup(src_uri);
	} else {
		const gchar *target = (uri != NULL && *uri != '\0') ? uri : fallback;
		g_autofree gchar *rewritten = NULL;

		/* A typed address goes through the URI handlers (search
		 * engines) like the address bar does; the default does not. */
		if (uri != NULL && *uri != '\0')
			rewritten = gsurf_module_manager_dispatch_rewrite_uri(
				gsurf_module_manager_get_default(), uri);
		if (rewritten != NULL)
			target = rewritten;
		view = gsurf_view_new_full(NULL, NULL, target, FALSE);
		*load_out = g_strdup(target);
	}
	if (view == NULL) {
		g_clear_pointer(load_out, g_free);
		return NULL;
	}
	if (config != NULL && config->settings != NULL)
		gsurf_view_apply_settings(view, config->settings);
	return view;
}

/* ------------------------------------------------------------------ */
/* Showing the active pane                                             */
/* ------------------------------------------------------------------ */

void
gsurf_wmux_show_active(GsurfWmuxModule *self)
{
	GsurfWmuxWin *win = gsurf_wmux_current(self);
	GsurfView *view;

	if (win == NULL || self->window == NULL)
		return;
	view = gsurf_wmux_pane_view(self, win, gsurf_wmux_layout_get_active(win->layout));

	/* The window's active view follows the active pane; activation comes
	 * back through activate_view, which syncs and focuses. */
	if (view != NULL && gsurf_window_get_active_view(self->window) != view) {
		gsurf_window_set_active_view(self->window, view);
		return;
	}
	gsurf_wmux_ui_sync(self);
	if (view != NULL)
		gsurf_view_focus(view);
}

/* ------------------------------------------------------------------ */
/* Operations                                                          */
/* ------------------------------------------------------------------ */

void
gsurf_wmux_select_pane(GsurfWmuxModule *self, guint pane)
{
	GsurfWmuxWin *win;

	/* @pane is a pane of the tmux window, never of the solo view. */
	gsurf_wmux_leave_solo(self);
	win = gsurf_wmux_current(self);

	if (win == NULL || !gsurf_wmux_layout_set_active(win->layout, pane))
		return;
	gsurf_wmux_show_active(self);
}

void
gsurf_wmux_select_window(GsurfWmuxModule *self, guint index)
{
	gboolean left;

	if (self->wins == NULL || index >= self->wins->len)
		return;
	/* Selecting the current window from the solo view goes back to it. */
	left = gsurf_wmux_leave_solo(self);
	if (index == self->current && !left)
		return;
	if (index != self->current) {
		self->last_win = (gint)self->current;
		self->current = index;
	}
	gsurf_wmux_show_active(self);
}

/*
 * gsurf_wmux_split:
 * @pane: the pane to split (of the current window)
 * @keep_active: split-window -d: the active pane stays active
 * @pct: the new pane's share, 0 for split_ratio
 * @duplicate: split-window -c: the new pane shows a copy of @pane's page
 * @uri: (nullable): the address for a new tab
 * @existing: (nullable): show this view in the new pane instead of a new
 *   tab (pane-split-* for a tab that is not on screen)
 * @error: (nullable): why the split was refused
 *
 * Splits @pane. The new view goes into the new pane *before* it joins the
 * window, so the window's add_view and the activation that follows find
 * it in the new pane (not the old one).
 *
 * A refused split changes nothing: asked from the solo view, it stays.
 *
 * Returns: whether the split happened
 */
gboolean
gsurf_wmux_split(GsurfWmuxModule *self, guint pane, GsurfWmuxSplit split, gboolean before,
                 gboolean keep_active, guint pct, gboolean duplicate, const gchar *uri,
                 GsurfView *existing, GError **error)
{
	GsurfWmuxWin *win;
	guint64 solo = gsurf_wmux_solo_id(self);
	gboolean from_solo = gsurf_wmux_leave_solo(self);
	g_autoptr(GError) local = NULL;
	g_autofree gchar *load = NULL;
	g_autoptr(GsurfView) view = NULL;
	guint new_pane;

	win = gsurf_wmux_current(self);
	if (win == NULL || self->window == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_INITIALIZED,
			"wmux is not attached to a window");
		return FALSE;
	}
	/* Asked from the solo view (its one pane is not a pane of the tmux
	 * window): split the tmux window's active pane, which brings a solo
	 * tab given as @existing into the layout. */
	if (from_solo && !gsurf_wmux_layout_has_pane(win->layout, pane))
		pane = gsurf_wmux_layout_get_active(win->layout);

	/* 1. A view shown elsewhere leaves its old pane first -- but only
	 *    once the split is known to fit: try it on a copy of this
	 *    window's layout with the view's pane gone (as release_view()
	 *    will leave it), so a refused split moves nothing. */
	if (existing != NULL) {
		GsurfWmuxLayout *trial = gsurf_wmux_layout_copy(win->layout);
		guint old_pane = gsurf_wmux_layout_find_payload(trial, gsurf_view_get_id(existing));
		guint fits;

		if (old_pane != GSURF_WMUX_PANE_NONE && gsurf_wmux_layout_get_n_panes(trial) > 1)
			gsurf_wmux_layout_remove(trial, old_pane, NULL);
		fits = gsurf_wmux_layout_split(trial, pane, split, before,
			pct > 0 ? pct : (guint)self->split_ratio, &local);
		gsurf_wmux_layout_free(trial);
		if (fits == GSURF_WMUX_PANE_NONE) {
			if (solo != 0)
				enter_solo(self, solo);
			gsurf_wmux_ui_message(self, local->message);
			gsurf_wmux_ui_sync(self);
			g_propagate_error(error, g_steal_pointer(&local));
			return FALSE;
		}
		release_view(self, gsurf_view_get_id(existing));
	}

	/* 2. The new pane, refused when either side would get too small. */
	new_pane = gsurf_wmux_layout_split(win->layout, pane, split, before,
		pct > 0 ? pct : (guint)self->split_ratio, &local);
	if (new_pane == GSURF_WMUX_PANE_NONE) {
		if (solo != 0)
			enter_solo(self, solo);
		gsurf_wmux_ui_message(self, local->message);
		gsurf_wmux_ui_sync(self);
		g_propagate_error(error, g_steal_pointer(&local));
		return FALSE;
	}

	/* 3. What it shows: the given view, a duplicate, or a new tab. */
	if (existing != NULL) {
		view = g_object_ref(existing);
	} else {
		view = new_view(self, duplicate ? gsurf_wmux_pane_view(self, win, pane) : NULL,
			uri, &load);
		if (view == NULL) {
			gsurf_wmux_layout_remove(win->layout, new_pane, NULL);
			if (solo != 0)
				enter_solo(self, solo);
			gsurf_wmux_ui_sync(self);
			g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
				"split-window: could not create a view");
			return FALSE;
		}
	}
	gsurf_wmux_layout_set_payload(win->layout, new_pane, gsurf_view_get_id(view));

	/* 4. Into the window (a new tab), then activate the new pane. */
	if (existing == NULL)
		gsurf_window_add_view(self->window, view);
	if (!keep_active)
		gsurf_wmux_layout_set_active(win->layout, new_pane);
	gsurf_wmux_show_active(self);
	if (load != NULL)
		gsurf_view_load_uri(view, load);
	return TRUE;
}

void
gsurf_wmux_kill_window(GsurfWmuxModule *self, guint index)
{
	g_autoptr(GArray) ids = NULL;
	g_autoptr(GArray) panes = NULL;
	GsurfWmuxWin *win;
	guint i;

	gsurf_wmux_leave_solo(self);
	if (self->wins == NULL || index >= self->wins->len || self->window == NULL)
		return;

	/* 1. The last window is replaced by a fresh one with a blank tab. */
	if (self->wins->len == 1)
		gsurf_wmux_new_window(self, NULL, NULL);

	/* 2. Remember the views it shows (their tabs close afterwards). */
	win = g_ptr_array_index(self->wins, index);
	ids = g_array_new(FALSE, FALSE, sizeof(guint64));
	panes = gsurf_wmux_layout_list_panes(win->layout);
	for (i = 0; i < panes->len; i++) {
		guint64 id = gsurf_wmux_layout_get_payload(win->layout,
			g_array_index(panes, guint, i));

		if (id != 0)
			g_array_append_val(ids, id);
	}

	/* 3. Leave it (to the last window, or a neighbour) and drop it. */
	if (index == self->current) {
		if (self->last_win >= 0 && (guint)self->last_win != index &&
		    (guint)self->last_win < self->wins->len)
			self->current = (guint)self->last_win;
		else
			self->current = index + 1 < self->wins->len ? index + 1 : index - 1;
		self->last_win = -1;
	}
	remove_win_at(self, index);
	gsurf_wmux_show_active(self);

	/* 4. on_pane_kill: close_tab closes the tabs too. */
	if (self->keep_tab)
		return;
	for (i = 0; i < ids->len; i++) {
		GsurfView *view = window_view(self, g_array_index(ids, guint64, i));

		if (view != NULL && !gsurf_wmux_find_view(self, gsurf_view_get_id(view), NULL, NULL))
			gsurf_window_remove_view(self->window, view);
	}
}

void
gsurf_wmux_kill_pane(GsurfWmuxModule *self, guint index, guint pane)
{
	GsurfWmuxWin *win;
	GsurfView *view;

	gsurf_wmux_leave_solo(self);
	if (self->wins == NULL || index >= self->wins->len || self->window == NULL)
		return;
	win = g_ptr_array_index(self->wins, index);
	if (!gsurf_wmux_layout_has_pane(win->layout, pane))
		return;
	view = gsurf_wmux_pane_view(self, win, pane);

	/* 1. The pane goes; its window's next pane becomes active. */
	if (gsurf_wmux_layout_get_n_panes(win->layout) > 1) {
		gsurf_wmux_layout_remove(win->layout, pane, NULL);
		gsurf_wmux_show_active(self);
	} else if (self->wins->len > 1) {
		/* 2. The only pane of a window: the window goes (tmux). */
		gsurf_wmux_kill_window(self, index);
		return;
	} else {
		/* 3. The last pane of the last window stays: a new blank tab
		 *    takes its place. */
		g_autofree gchar *load = NULL;
		g_autoptr(GsurfView) blank = new_view(self, NULL, NULL, &load);

		if (blank == NULL)
			return;
		gsurf_wmux_layout_set_payload(win->layout, pane, gsurf_view_get_id(blank));
		gsurf_window_add_view(self->window, blank);
		gsurf_wmux_show_active(self);
		gsurf_view_load_uri(blank, load);
	}

	/* 4. on_pane_kill: close_tab closes the pane's tab as well. */
	if (view != NULL && !self->keep_tab &&
	    !gsurf_wmux_find_view(self, gsurf_view_get_id(view), NULL, NULL))
		gsurf_window_remove_view(self->window, view);
}

void
gsurf_wmux_new_window(GsurfWmuxModule *self, const gchar *name, const gchar *uri)
{
	GsurfWmuxWin *win;
	g_autofree gchar *load = NULL;
	g_autoptr(GsurfView) view = NULL;

	gsurf_wmux_leave_solo(self);
	if (self->wins == NULL || self->window == NULL)
		return;
	win = gsurf_wmux_win_new(self, name);
	g_ptr_array_add(self->wins, win);
	self->last_win = (gint)self->current;
	self->current = self->wins->len - 1;

	/* Its one pane shows a new tab (placed like Ctrl+t). */
	view = new_view(self, NULL, uri, &load);
	if (view == NULL) {
		gsurf_wmux_ui_sync(self);
		return;
	}
	gsurf_wmux_layout_set_payload(win->layout, gsurf_wmux_layout_get_active(win->layout),
		gsurf_view_get_id(view));
	gsurf_window_add_view(self->window, view);
	gsurf_wmux_show_active(self);
	gsurf_view_load_uri(view, load);
}

gboolean
gsurf_wmux_break_pane(GsurfWmuxModule *self, GError **error)
{
	GsurfWmuxWin *win = gsurf_wmux_current(self);
	GsurfWmuxWin *fresh;
	guint pane;
	guint64 id;

	/* From the solo view, break-pane makes the solo tab a tmux window of
	 * its own (it joins the layouts). */
	if (self->solo_active) {
		id = gsurf_wmux_solo_id(self);
		gsurf_wmux_leave_solo(self);
		if (id == 0)
			return TRUE;
		fresh = gsurf_wmux_win_new(self, NULL);
		gsurf_wmux_layout_set_payload(fresh->layout,
			gsurf_wmux_layout_get_active(fresh->layout), id);
		g_ptr_array_add(self->wins, fresh);
		self->last_win = (gint)self->current;
		self->current = self->wins->len - 1;
		gsurf_wmux_show_active(self);
		return TRUE;
	}

	if (win == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_INITIALIZED,
			"wmux is not attached to a window");
		return FALSE;
	}
	if (gsurf_wmux_layout_get_n_panes(win->layout) <= 1) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"break-pane: the window has only one pane");
		return FALSE;
	}

	/* The active pane's view leaves its window for a new one of its own;
	 * it stays the window's active view. */
	pane = gsurf_wmux_layout_get_active(win->layout);
	id = gsurf_wmux_layout_get_payload(win->layout, pane);
	gsurf_wmux_layout_remove(win->layout, pane, NULL);
	fresh = gsurf_wmux_win_new(self, NULL);
	gsurf_wmux_layout_set_payload(fresh->layout, gsurf_wmux_layout_get_active(fresh->layout), id);
	g_ptr_array_add(self->wins, fresh);
	self->last_win = (gint)self->current;
	self->current = self->wins->len - 1;
	gsurf_wmux_show_active(self);
	return TRUE;
}

/*
 * gsurf_wmux_show_view_at:
 * @view: a view of the window, on screen or a background tab
 * @target: a view in a pane of the current window, on screen
 * @zone: CENTER, or the edge of @target's pane to split
 *
 * A tab dropped on a pane:
 *   - CENTER: @target's pane shows @view and becomes active. When @view
 *     was in another pane (of any window), the two swap places (tmux
 *     swap-pane): nothing leaves the screen. Otherwise @target becomes a
 *     background tab;
 *   - an edge: @target's pane splits on that side (split_ratio) and the
 *     new pane shows @view. When @view was in another pane, that pane
 *     closes first (tmux join-pane), so a tab is never in two panes.
 * Dropping a pane's own tab on its centre just selects the pane; on an
 * edge it does nothing.
 *
 * Returns: whether the arrangement changed (or the pane was selected)
 */
gboolean
gsurf_wmux_show_view_at(GsurfWmuxModule *self, GsurfView *view, GsurfView *target,
                        GsurfWmuxDrop zone)
{
	GsurfWmuxWin *win = gsurf_wmux_current(self);
	guint64 id;

	/* No panes are on screen while a solo view is: nothing to drop on. */
	if (self->solo_active)
		return FALSE;
	guint64 target_id;
	guint tw;
	guint tp;
	guint vw;
	guint vp;

	if (win == NULL || self->window == NULL || !self->attached || view == NULL ||
	    target == NULL || gsurf_window_get_view_index(self->window, view) < 0)
		return FALSE;
	id = gsurf_view_get_id(view);
	target_id = gsurf_view_get_id(target);

	/* 1. The target must be on screen: in a pane of the current window,
	 *    not hidden by a zoom. */
	if (!gsurf_wmux_view_visible(self, target) ||
	    !gsurf_wmux_find_view(self, target_id, &tw, &tp))
		return FALSE;

	/* 2. A pane's own tab. */
	if (id == target_id) {
		if (zone != GSURF_WMUX_DROP_CENTER)
			return FALSE;
		gsurf_wmux_select_pane(self, tp);
		return TRUE;
	}

	/* 3. An edge: split the target's pane, the tab in the new one
	 *    (gsurf_wmux_split() takes it out of its old pane first). */
	if (zone != GSURF_WMUX_DROP_CENTER)
		return gsurf_wmux_split(self, tp,
			(zone == GSURF_WMUX_DROP_LEFT || zone == GSURF_WMUX_DROP_RIGHT)
				? GSURF_WMUX_SPLIT_H : GSURF_WMUX_SPLIT_V,
			zone == GSURF_WMUX_DROP_LEFT || zone == GSURF_WMUX_DROP_TOP,
			FALSE, 0, FALSE, NULL, view, NULL);

	/* 4. The centre: swap with the tab's old pane, or replace. */
	if (gsurf_wmux_find_view(self, id, &vw, &vp)) {
		GsurfWmuxWin *other = g_ptr_array_index(self->wins, vw);

		gsurf_wmux_layout_set_payload(other->layout, vp, target_id);
	}
	gsurf_wmux_layout_set_payload(win->layout, tp, id);
	gsurf_wmux_layout_set_active(win->layout, tp);
	gsurf_wmux_show_active(self);
	return TRUE;
}

/* rename-window and the sidebar's rename share this: the status line,
 * the C-b , prompt's initial text, the sidebar heading and the saved
 * session all read win->name / win->renamed. */
gboolean
gsurf_wmux_rename_window_at(GsurfWmuxModule *self, guint index, const gchar *name)
{
	GsurfWmuxWin *win;

	if (self->wins == NULL || index >= self->wins->len)
		return FALSE;
	win = g_ptr_array_index(self->wins, index);
	g_free(win->name);
	win->name = g_strdup(name != NULL ? name : "");
	win->renamed = (name != NULL && *name != '\0');
	gsurf_wmux_ui_sync(self);
	return TRUE;
}

void
gsurf_wmux_rename_window(GsurfWmuxModule *self, const gchar *name)
{
	gsurf_wmux_rename_window_at(self, self->current, name);
}

/* ------------------------------------------------------------------ */
/* View signals                                                        */
/* ------------------------------------------------------------------ */

/* The groups as the sidebar shows them: each window's display name,
 * whether it is current, and the views its panes show. */
static gchar *
groups_signature(GsurfWmuxModule *self)
{
	GString *sig = g_string_new(NULL);
	guint i;
	guint j;

	if (!self->attached || self->wins == NULL)
		return g_string_free(sig, FALSE);
	for (i = 0; i < self->wins->len; i++) {
		GsurfWmuxWin *win = g_ptr_array_index(self->wins, i);
		g_autoptr(GArray) panes = gsurf_wmux_layout_list_panes(win->layout);
		g_autofree gchar *name = gsurf_wmux_win_display_name(self, i);

		g_string_append_printf(sig, "%u%s%s:", i, i == self->current ? "*" : "", name);
		for (j = 0; j < panes->len; j++) {
			GsurfView *view = gsurf_wmux_pane_view(self, win, g_array_index(panes, guint, j));

			if (view != NULL)
				g_string_append_printf(sig, "%" G_GUINT64_FORMAT ",", gsurf_view_get_id(view));
		}
		g_string_append_c(sig, '\n');
	}
	return g_string_free(sig, FALSE);
}

void
gsurf_wmux_notify_groups(GsurfWmuxModule *self)
{
	g_autofree gchar *sig = groups_signature(self);

	if (g_strcmp0(sig, self->groups_sig) == 0)
		return;
	g_free(self->groups_sig);
	self->groups_sig = g_steal_pointer(&sig);
	if (self->window != NULL && self->installed && self->attached)
		gsurf_window_layout_notify_groups(self->window);
}

static void
on_view_title_changed(GsurfView *view, const gchar *title, gpointer user_data)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(user_data);

	(void)view;
	(void)title;
	/* An automatically named window follows its active pane's title. */
	gsurf_wmux_notify_groups(self);
	gsurf_wmux_ui_update_status(self);
	if (self->chooser_open)
		gsurf_wmux_ui_chooser_refresh(self);
}

static void
watch_view(GsurfWmuxModule *self, GsurfView *view)
{
	if (g_signal_handler_find(view, G_SIGNAL_MATCH_FUNC | G_SIGNAL_MATCH_DATA, 0, 0, NULL,
			on_view_title_changed, self) != 0)
		return;
	g_signal_connect(view, "title-changed", G_CALLBACK(on_view_title_changed), self);
}

static void
unwatch_view(GsurfWmuxModule *self, GsurfView *view)
{
	g_signal_handlers_disconnect_by_func(view, on_view_title_changed, self);
}

void
gsurf_wmux_session_clear(GsurfWmuxModule *self)
{
	guint i;

	if (self->window != NULL) {
		GPtrArray *views = gsurf_window_get_views(self->window);

		for (i = 0; i < views->len; i++)
			unwatch_view(self, g_ptr_array_index(views, i));
	}
	g_clear_pointer(&self->wins, g_ptr_array_unref);
	g_clear_pointer(&self->solo, gsurf_wmux_win_free);
	self->solo_active = FALSE;
	self->fresh_view = 0;
	g_clear_handle_id(&self->fresh_id, g_source_remove);
	self->current = 0;
	self->last_win = -1;
	self->in_activate = 0;
	self->drag_view = 0;
	g_clear_pointer(&self->visible_sig, g_free);
	g_clear_pointer(&self->groups_sig, g_free);
}

/* ------------------------------------------------------------------ */
/* GsurfWindowLayout                                                   */
/* ------------------------------------------------------------------ */

static gpointer
wmux_get_root(GsurfWindowLayout *layout)
{
	return GSURF_WMUX_MODULE(layout)->root;
}

/* The window installs us: one tmux window with one empty pane; the
 * window's views arrive next (add_view), then the active one is
 * activated into that pane. */
static void
wmux_attach(GsurfWindowLayout *layout, GsurfWindow *window)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (window != self->window) {
		g_warning("wmux: the layout serves the window it was activated for only");
		return;
	}
	gsurf_wmux_session_clear(self);
	self->wins = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_wmux_win_free);
	g_ptr_array_add(self->wins, gsurf_wmux_win_new(self, NULL));
	self->current = 0;
	self->last_win = -1;
	self->attached = TRUE;
}

/* The window removes us (deactivate, or the window going away): every
 * web view leaves its frame; the window stacks them again. */
static void
wmux_detach(GsurfWindowLayout *layout, GsurfWindow *window)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (!self->attached || window != self->window)
		return;
	gsurf_wmux_ui_prompt_close(self);
	gsurf_wmux_ui_chooser_close(self);
	gsurf_wmux_ui_display_panes(self, FALSE);
	gsurf_wmux_ui_clear_frames(self);
	gsurf_wmux_session_clear(self);
	self->attached = FALSE;
	self->prefix_active = FALSE;
	self->dragging = FALSE;
	gsurf_window_set_key_grab(window, FALSE);
}

/* A new view is a background tab unless an operation already put it in
 * a pane (a split or a new window set the pane's payload first). */
static void
wmux_add_view(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (!self->attached || window != self->window)
		return;
	watch_view(self, view);
	/* A tab opened now and activated in this main loop turn (Ctrl+t, a
	 * link opened in a new tab) keeps the active-pane rule; a background
	 * tab selected later goes solo. */
	if (!gsurf_wmux_find_view(self, gsurf_view_get_id(view), NULL, NULL)) {
		self->fresh_view = gsurf_view_get_id(view);
		if (self->fresh_id == 0)
			self->fresh_id = g_idle_add(clear_fresh, self);
	}
	gsurf_wmux_ui_sync(self);
}

/* A tab closes. If a pane showed it: on_tab_close close_pane closes the
 * pane (the last pane of the last window shows the next background tab
 * instead), keep_pane keeps the pane with the next background tab. When
 * it was the active view, the view of the new active pane takes over
 * right away (before the window picks a neighbour by list order). */
static void
wmux_remove_view(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	guint64 id = gsurf_view_get_id(view);
	GsurfWmuxWin *win;
	GsurfView *next;
	gboolean was_active;
	guint w;
	guint p;

	if (!self->attached || window != self->window)
		return;
	unwatch_view(self, view);
	/* The view leaves the window: its web view leaves its frame (and no
	 * sync below makes it a new one; it is still in the window's list
	 * until this returns). */
	gsurf_wmux_ui_drop_frame(self, id);
	self->removing = id;
	if (self->fresh_view == id)
		self->fresh_view = 0;
	if (!gsurf_wmux_find_view(self, id, &w, &p)) {
		/* The solo tab closes: back to the tmux window, whose active
		 * pane's view takes over (not the window's list neighbour). */
		if (self->solo_active && gsurf_wmux_solo_id(self) == id) {
			was_active = (gsurf_window_get_active_view(window) == view);
			gsurf_wmux_leave_solo(self);
			gsurf_wmux_ui_sync(self);
			win = gsurf_wmux_current(self);
			next = win != NULL
				? gsurf_wmux_pane_view(self, win, gsurf_wmux_layout_get_active(win->layout))
				: NULL;
			if (was_active && next != NULL && next != view)
				gsurf_window_set_active_view(window, next);
			self->removing = 0;
			return;
		}
		gsurf_wmux_ui_sync(self);
		self->removing = 0;
		return;
	}
	win = g_ptr_array_index(self->wins, w);
	was_active = (gsurf_window_get_active_view(window) == view);

	if (!self->keep_pane && gsurf_wmux_layout_get_n_panes(win->layout) > 1) {
		gsurf_wmux_layout_remove(win->layout, p, NULL);
	} else if (!self->keep_pane && self->wins->len > 1) {
		/* The window's only pane: the window closes (tmux). */
		if (w == self->current) {
			if (self->last_win >= 0 && (guint)self->last_win != w &&
			    (guint)self->last_win < self->wins->len)
				self->current = (guint)self->last_win;
			else
				self->current = w + 1 < self->wins->len ? w + 1 : w - 1;
			self->last_win = -1;
		}
		remove_win_at(self, w);
	} else {
		next = next_background(self, id);
		/* Only the solo tab is left, and the tmux window has this one
		 * pane: the tab moves into it, which looks the same. */
		if (next == NULL && self->solo_active && w == self->current &&
		    gsurf_wmux_layout_get_n_panes(win->layout) == 1) {
			next = window_view(self, gsurf_wmux_solo_id(self));
			gsurf_wmux_leave_solo(self);
		}
		gsurf_wmux_layout_set_payload(win->layout, p, next != NULL ? gsurf_view_get_id(next) : 0);
	}

	gsurf_wmux_ui_sync(self);
	if (was_active) {
		win = gsurf_wmux_current(self);
		next = gsurf_wmux_pane_view(self, win, gsurf_wmux_layout_get_active(win->layout));
		if (next != NULL && next != view)
			gsurf_window_set_active_view(window, next);
	}
	self->removing = 0;
}

/* Whether the tmux window's active pane shows a tab.  An empty one (wmux
 * just attached, or keep_pane left one) is filled by the next selected
 * tab instead of going solo. */
static gboolean
active_pane_filled(GsurfWmuxModule *self)
{
	GsurfWmuxWin *win;

	if (self->wins == NULL || self->current >= self->wins->len)
		return FALSE;
	win = g_ptr_array_index(self->wins, self->current);
	return gsurf_wmux_pane_view(self, win, gsurf_wmux_layout_get_active(win->layout)) != NULL;
}

/* The fresh-tab window closes after the main loop turn that added it. */
static gboolean
clear_fresh(gpointer user_data)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(user_data);

	self->fresh_view = 0;
	self->fresh_id = 0;
	return G_SOURCE_REMOVE;
}

/* A tab just opened, that no pane shows, goes where new_tab says while
 * the active pane shows a tab: the solo view, a new pane split off the
 * active one (to the right, split_ratio; a refused split falls back to
 * the active pane), or a new tmux window of its own. */
static void
place_fresh(GsurfWmuxModule *self, GsurfView *view)
{
	guint64 id = gsurf_view_get_id(view);
	GsurfWmuxWin *win;
	GsurfWmuxWin *fresh;

	switch (self->new_tab) {
	case GSURF_WMUX_NEW_TAB_SOLO:
		enter_solo(self, id);
		return;
	case GSURF_WMUX_NEW_TAB_SPLIT:
		gsurf_wmux_leave_solo(self);
		win = gsurf_wmux_current(self);
		if (gsurf_wmux_split(self, gsurf_wmux_layout_get_active(win->layout),
		                     GSURF_WMUX_SPLIT_H, FALSE, FALSE, 0, FALSE, NULL, view, NULL))
			return;
		/* Too small to split: the active pane shows it after all. */
		win = gsurf_wmux_current(self);
		gsurf_wmux_layout_set_payload(win->layout, gsurf_wmux_layout_get_active(win->layout), id);
		return;
	case GSURF_WMUX_NEW_TAB_WINDOW:
		gsurf_wmux_leave_solo(self);
		fresh = gsurf_wmux_win_new(self, NULL);
		gsurf_wmux_layout_set_payload(fresh->layout,
			gsurf_wmux_layout_get_active(fresh->layout), id);
		g_ptr_array_add(self->wins, fresh);
		self->last_win = (gint)self->current;
		self->current = self->wins->len - 1;
		return;
	case GSURF_WMUX_NEW_TAB_PANE:
	default:
		gsurf_wmux_leave_solo(self);
		win = gsurf_wmux_current(self);
		gsurf_wmux_layout_set_payload(win->layout, gsurf_wmux_layout_get_active(win->layout), id);
		return;
	}
}

/* The window made @view active (a tab was selected, a new tab, a popup,
 * focus followed a click): a pane of the current window that shows it
 * becomes active; a pane of another window switches to that window.
 * A tab no pane shows:
 *   - select_background: solo (the default): shown alone, full-window,
 *     outside every tmux window, which stay as they were;
 *   - select_background: active_pane: the active pane shows it and its
 *     old view becomes a background tab;
 *   - a tab just opened (Ctrl+t, a link opened in a new tab, a popup)
 *     goes where new_tab says (see place_fresh()).
 * An empty active pane always takes the tab. */
static void
wmux_activate_view(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	GsurfWmuxWin *win;
	guint w;
	guint p;
	guint i;

	if (!self->attached || window != self->window)
		return;
	/* A focus change caused by our own reparenting (a sync below) must
	 * not rearrange the panes; the outer activation sets things right. */
	if (self->in_activate > 0)
		return;

	self->in_activate++;
	{
		guint64 id = gsurf_view_get_id(view);
		gboolean fresh = (id == self->fresh_view);

		self->fresh_view = 0;
		if (gsurf_wmux_find_view(self, id, &w, &p)) {
			gsurf_wmux_leave_solo(self);
			if (w != self->current) {
				self->last_win = (gint)self->current;
				self->current = w;
			}
			win = gsurf_wmux_current(self);
			gsurf_wmux_layout_set_active(win->layout, p);
		} else if (fresh && active_pane_filled(self) &&
		           self->new_tab != GSURF_WMUX_NEW_TAB_PANE) {
			place_fresh(self, view);
		} else if (!self->select_active_pane && !fresh && active_pane_filled(self)) {
			enter_solo(self, id);
		} else {
			gsurf_wmux_leave_solo(self);
			win = gsurf_wmux_current(self);
			gsurf_wmux_layout_set_payload(win->layout,
				gsurf_wmux_layout_get_active(win->layout), id);
		}
	}
	gsurf_wmux_ui_sync(self);
	gsurf_view_focus(view);
	self->in_activate--;

	/* A stray activation during the sync (GTK moved the focus into
	 * another pane) left the window pointing elsewhere: point it back,
	 * a bounded number of times. */
	for (i = 0; i < 2 && gsurf_window_get_active_view(window) != view &&
	            gsurf_window_get_view_index(window, view) >= 0; i++)
		gsurf_window_set_active_view(window, view);
}

static gboolean
wmux_is_view_visible(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (!self->attached || window != self->window)
		return FALSE;
	return gsurf_wmux_view_visible(self, view);
}

/* The state string ("wmux1 current=... [ ... layout=...]", see
 * docs/wmux.org) with each pane's payload the index @map gives its view.
 * Panes whose view is not saved are left out (a window left without
 * panes too); NULL when nothing is left or remember_layout is off. */
static gchar *
wmux_serialize(GsurfWindowLayout *layout, GsurfWindow *window,
               GsurfWindowLayoutIndexFunc map, gpointer user_data)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	g_autoptr(GsurfWmuxState) state = NULL;
	gint current = 0;
	gint last = -1;
	guint i;
	guint j;

	if (!self->attached || window != self->window || !self->remember_layout || map == NULL)
		return NULL;
	state = gsurf_wmux_state_new();
	for (i = 0; i < self->wins->len; i++) {
		GsurfWmuxWin *win = g_ptr_array_index(self->wins, i);
		g_autoptr(GsurfWmuxLayout) copy = gsurf_wmux_layout_copy(win->layout);
		g_autoptr(GArray) panes = gsurf_wmux_layout_list_panes(copy);
		gboolean empty = FALSE;
		guint index;

		/* 1. Each pane's payload becomes its view's saved index; a pane
		 *    whose view is not saved goes. */
		for (j = 0; j < panes->len && !empty; j++) {
			guint pane = g_array_index(panes, guint, j);
			GsurfView *view = gsurf_wmux_pane_view(self, win, pane);
			gint saved = view != NULL ? map(view, user_data) : -1;

			if (saved >= 0)
				gsurf_wmux_layout_set_payload(copy, pane, (guint64)saved);
			else if (!gsurf_wmux_layout_remove(copy, pane, NULL))
				empty = TRUE;
		}
		if (empty)
			continue;

		/* 2. Keep current and last pointing at the same windows. */
		index = gsurf_wmux_state_add_window(state, win->name, win->renamed,
			g_steal_pointer(&copy));
		if (i == self->current)
			current = (gint)index;
		if ((gint)i == self->last_win)
			last = (gint)index;
	}
	if (state->windows->len == 0)
		return NULL;
	state->current = current;
	state->last = last != current ? last : -1;
	return gsurf_wmux_state_serialize(state);
}

/* Rebuild the tmux windows from a saved state; @views[i] is the view
 * saved at index i. Every pane must name a distinct live view of the
 * window, or nothing changes. */
static gboolean
wmux_restore(GsurfWindowLayout *layout, GsurfWindow *window, const gchar *text,
             GsurfView **views, guint n_views)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	g_autoptr(GsurfWmuxState) state = NULL;
	g_autoptr(GPtrArray) wins = NULL;
	g_autoptr(GHashTable) used = NULL;
	g_autoptr(GError) error = NULL;
	guint i;
	guint j;

	if (!self->attached || window != self->window || text == NULL)
		return FALSE;

	/* 1. Parse strictly. */
	state = gsurf_wmux_state_parse(text, NULL, &error);
	if (state == NULL) {
		g_debug("wmux: cannot restore the layout: %s", error->message);
		return FALSE;
	}

	/* 2. Map every pane's saved index to a live, unused view. */
	used = g_hash_table_new(g_direct_hash, g_direct_equal);
	wins = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_wmux_win_free);
	for (i = 0; i < state->windows->len; i++) {
		GsurfWmuxWindowState *ws = g_ptr_array_index(state->windows, i);
		GsurfWmuxWin *win = g_new0(GsurfWmuxWin, 1);
		g_autoptr(GArray) panes = NULL;

		win->name = g_strdup(ws->name != NULL ? ws->name : "");
		win->renamed = ws->renamed;
		win->layout = gsurf_wmux_layout_copy(ws->layout);
		gsurf_wmux_layout_set_min_pct(win->layout, (guint)self->min_pane_pct);
		g_ptr_array_add(wins, win);
		panes = gsurf_wmux_layout_list_panes(win->layout);
		for (j = 0; j < panes->len; j++) {
			guint pane = g_array_index(panes, guint, j);
			guint64 saved = gsurf_wmux_layout_get_payload(win->layout, pane);
			GsurfView *view;

			if (saved >= n_views || views[saved] == NULL ||
			    gsurf_window_get_view_index(window, views[saved]) < 0 ||
			    g_hash_table_contains(used, views[saved])) {
				g_debug("wmux: the saved layout does not fit the restored tabs");
				return FALSE;
			}
			view = views[saved];
			g_hash_table_add(used, view);
			gsurf_wmux_layout_set_payload(win->layout, pane, gsurf_view_get_id(view));
		}
	}

	/* 3. Swap the windows in; the views no pane shows become background
	 *    tabs, and the current window's active pane is shown. */
	g_clear_pointer(&self->wins, g_ptr_array_unref);
	self->wins = g_steal_pointer(&wins);
	self->current = (guint)CLAMP(state->current, 0, (gint)self->wins->len - 1);
	self->last_win = state->last >= 0 && state->last < (gint)self->wins->len &&
		state->last != (gint)self->current ? state->last : -1;
	/* The restored layout wins over a tab the restore activated first. */
	gsurf_wmux_leave_solo(self);
	gsurf_wmux_show_active(self);
	return TRUE;
}

/* The tmux windows as layout groups: index, status-line name, current,
 * and the views their panes show in pane (layout) order. */
static GPtrArray *
wmux_list_groups(GsurfWindowLayout *layout, GsurfWindow *window)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	GPtrArray *groups;
	guint i;
	guint j;

	if (!self->attached || window != self->window || self->wins == NULL)
		return NULL;
	groups = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_layout_group_unref);
	for (i = 0; i < self->wins->len; i++) {
		GsurfWmuxWin *win = g_ptr_array_index(self->wins, i);
		g_autoptr(GArray) panes = gsurf_wmux_layout_list_panes(win->layout);
		g_autofree gchar *name = gsurf_wmux_win_display_name(self, i);
		GsurfLayoutGroup *group = gsurf_layout_group_new(i, name, i == self->current);

		gsurf_layout_group_set_last(group, self->last_win >= 0 && (guint)self->last_win == i);
		gsurf_layout_group_set_zoomed(group,
			gsurf_wmux_layout_get_zoomed(win->layout) != GSURF_WMUX_PANE_NONE);
		for (j = 0; j < panes->len; j++) {
			GsurfView *view = gsurf_wmux_pane_view(self, win, g_array_index(panes, guint, j));

			if (view != NULL)
				gsurf_layout_group_add_view_id(group, gsurf_view_get_id(view));
		}
		g_ptr_array_add(groups, group);
	}
	return groups;
}

/* select-window from the sidebar. */
static gboolean
wmux_select_group(GsurfWindowLayout *layout, GsurfWindow *window, guint index)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (!self->attached || window != self->window || self->wins == NULL ||
	    index >= self->wins->len)
		return FALSE;
	gsurf_wmux_select_window(self, index);
	return TRUE;
}

static gboolean
wmux_show_view_at(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view,
                  GsurfView *target, GsurfLayoutDropZone zone)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	GsurfWmuxDrop drop;

	if (window != self->window)
		return FALSE;
	switch (zone) {
	case GSURF_LAYOUT_DROP_LEFT:   drop = GSURF_WMUX_DROP_LEFT; break;
	case GSURF_LAYOUT_DROP_RIGHT:  drop = GSURF_WMUX_DROP_RIGHT; break;
	case GSURF_LAYOUT_DROP_TOP:    drop = GSURF_WMUX_DROP_TOP; break;
	case GSURF_LAYOUT_DROP_BOTTOM: drop = GSURF_WMUX_DROP_BOTTOM; break;
	case GSURF_LAYOUT_DROP_CENTER:
	default:                       drop = GSURF_WMUX_DROP_CENTER; break;
	}
	return gsurf_wmux_show_view_at(self, view, target, drop);
}

/* rename-window for any window, from the sidebar. */
static gboolean
wmux_rename_group(GsurfWindowLayout *layout, GsurfWindow *window, guint index,
                  const gchar *name)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (!self->attached || window != self->window)
		return FALSE;
	return gsurf_wmux_rename_window_at(self, index, name);
}

/* A sidebar drag: drop targets over the panes for its duration. */
static void
wmux_begin_view_drag(GsurfWindowLayout *layout, GsurfWindow *window, GsurfView *view)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (!self->attached || window != self->window || !self->mouse)
		return;
	gsurf_wmux_ui_set_drag(self, view);
}

static void
wmux_end_view_drag(GsurfWindowLayout *layout, GsurfWindow *window)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);

	if (window != self->window)
		return;
	gsurf_wmux_ui_set_drag(self, NULL);
}

/* The rectangle of @pane in @rects (from gsurf_wmux_layout_geometry()). */
static const GsurfWmuxRect *
find_rect(GArray *rects, guint pane)
{
	guint i;

	for (i = 0; rects != NULL && i < rects->len; i++) {
		const GsurfWmuxRect *r = &g_array_index(rects, GsurfWmuxRect, i);

		if (r->pane == pane)
			return r;
	}
	return NULL;
}

/* The fractions use a large virtual area without gaps, so they do not
 * depend on the window size or on rounding to whole pixels. */
#define WMUX_FRACTION_AREA (1000000)

/*
 * wmux_list_panes:
 * @group: a tmux window index
 *
 * The panes of tmux window @group in layout order (what select-pane -t
 * counts), each with its view, whether it is the window's active pane,
 * and its rectangle. Rectangles are the unzoomed arrangement, in pixels
 * of the grid (its current size, with the configured gap) and as
 * fractions of it; a zoomed pane gets the whole area instead (that is
 * what is on screen while the zoom lasts).
 */
static GPtrArray *
wmux_list_panes(GsurfWindowLayout *layout, GsurfWindow *window, guint group)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	g_autoptr(GsurfWmuxLayout) flat = NULL;
	g_autoptr(GArray) panes = NULL;
	g_autoptr(GArray) pixels = NULL;
	g_autoptr(GArray) fractions = NULL;
	GsurfWmuxWin *win;
	GPtrArray *out;
	guint active;
	guint zoomed;
	gint width;
	gint height;
	guint i;

	if (!self->attached || window != self->window || self->wins == NULL ||
	    group >= self->wins->len)
		return NULL;
	win = g_ptr_array_index(self->wins, group);
	active = gsurf_wmux_layout_get_active(win->layout);
	zoomed = gsurf_wmux_layout_get_zoomed(win->layout);

	/* 1. Geometry of the unzoomed arrangement, in pixels and fractions. */
	gsurf_wmux_ui_area(self, &width, &height);
	flat = gsurf_wmux_layout_copy(win->layout);
	gsurf_wmux_layout_set_zoomed(flat, GSURF_WMUX_PANE_NONE);
	pixels = gsurf_wmux_layout_geometry(flat, width, height, self->gap);
	fractions = gsurf_wmux_layout_geometry(flat, WMUX_FRACTION_AREA, WMUX_FRACTION_AREA, 0);

	/* 2. One GsurfLayoutPane per pane, in layout order. */
	out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_layout_pane_unref);
	panes = gsurf_wmux_layout_list_panes(win->layout);
	for (i = 0; i < panes->len; i++) {
		guint pane = g_array_index(panes, guint, i);
		GsurfView *view = gsurf_wmux_pane_view(self, win, pane);
		GsurfLayoutPane *p = gsurf_layout_pane_new(i, pane,
			view != NULL ? gsurf_view_get_id(view) : 0, pane == active);
		const GsurfWmuxRect *px = find_rect(pixels, pane);
		const GsurfWmuxRect *fr = find_rect(fractions, pane);

		gsurf_layout_pane_set_zoomed(p, pane == zoomed);
		if (pane == zoomed) {
			gsurf_layout_pane_set_rect(p, 0, 0, width, height);
			gsurf_layout_pane_set_fraction(p, 0.0, 0.0, 1.0, 1.0);
		} else {
			if (px != NULL)
				gsurf_layout_pane_set_rect(p, px->x, px->y, px->width, px->height);
			if (fr != NULL)
				gsurf_layout_pane_set_fraction(p,
					(gdouble)fr->x / WMUX_FRACTION_AREA,
					(gdouble)fr->y / WMUX_FRACTION_AREA,
					(gdouble)fr->width / WMUX_FRACTION_AREA,
					(gdouble)fr->height / WMUX_FRACTION_AREA);
		}
		g_ptr_array_add(out, p);
	}
	return out;
}

/* Any command of the command language, as typed at the prompt, but the
 * error goes back to the caller instead of the status line (the MCP
 * server's wmux_command). */
static gboolean
wmux_run_command(GsurfWindowLayout *layout, GsurfWindow *window, const gchar *command,
                 GError **error)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	g_autoptr(GsurfWmuxCommand) cmd = NULL;

	if (!self->attached || window != self->window) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_INITIALIZED,
			"wmux is not attached to this window");
		return FALSE;
	}
	cmd = gsurf_wmux_command_parse(command, NULL, error);
	if (cmd == NULL)
		return FALSE;
	return gsurf_wmux_run(self, cmd, error);
}

/* What an agent needs to know before driving wmux: the prefix key, the
 * status line and mouse options, the pane area and the windows. */
static GVariant *
wmux_describe(GsurfWindowLayout *layout, GsurfWindow *window)
{
	GsurfWmuxModule *self = GSURF_WMUX_MODULE(layout);
	GVariantBuilder b;
	gint width;
	gint height;

	if (window != self->window)
		return NULL;
	gsurf_wmux_ui_area(self, &width, &height);
	g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
	g_variant_builder_add(&b, "{sv}", "name", g_variant_new_string("wmux"));
	g_variant_builder_add(&b, "{sv}", "prefix",
		g_variant_new_string(self->prefix != NULL ? self->prefix : ""));
	g_variant_builder_add(&b, "{sv}", "status", g_variant_new_boolean(self->status));
	g_variant_builder_add(&b, "{sv}", "mouse", g_variant_new_boolean(self->mouse));
	g_variant_builder_add(&b, "{sv}", "width", g_variant_new_int32(width));
	g_variant_builder_add(&b, "{sv}", "height", g_variant_new_int32(height));
	g_variant_builder_add(&b, "{sv}", "windows",
		g_variant_new_uint32(self->wins != NULL ? self->wins->len : 0));
	g_variant_builder_add(&b, "{sv}", "current", g_variant_new_uint32(self->current));
	return g_variant_builder_end(&b);
}

void
gsurf_wmux_layout_iface_init(GsurfWindowLayoutInterface *iface)
{
	iface->get_root = wmux_get_root;
	iface->attach = wmux_attach;
	iface->detach = wmux_detach;
	iface->add_view = wmux_add_view;
	iface->remove_view = wmux_remove_view;
	iface->activate_view = wmux_activate_view;
	iface->is_view_visible = wmux_is_view_visible;
	iface->serialize = wmux_serialize;
	iface->restore = wmux_restore;
	iface->list_groups = wmux_list_groups;
	iface->select_group = wmux_select_group;
	iface->show_view_at = wmux_show_view_at;
	iface->begin_view_drag = wmux_begin_view_drag;
	iface->end_view_drag = wmux_end_view_drag;
	iface->rename_group = wmux_rename_group;
	iface->list_panes = wmux_list_panes;
	iface->run_command = wmux_run_command;
	iface->describe = wmux_describe;
}
