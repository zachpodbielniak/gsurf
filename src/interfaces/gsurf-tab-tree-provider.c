/*
 * gsurf-tab-tree-provider.c - Module hook: a window's tab tree
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The interface and its wrappers; every vfunc is optional and a missing
 * one answers "root", "expanded" or "cannot".
 */

#include "interfaces/gsurf-tab-tree-provider.h"

G_DEFINE_INTERFACE(GsurfTabTreeProvider, gsurf_tab_tree_provider, G_TYPE_OBJECT)

enum { SIG_TREE_CHANGED, N_SIGNALS };
static guint signals[N_SIGNALS];

static void
gsurf_tab_tree_provider_default_init(GsurfTabTreeProviderInterface *iface)
{
	/**
	 * GsurfTabTreeProvider::tree-changed:
	 * @self: the provider
	 * @window: the window whose tree changed
	 *
	 * Emitted after a tab got another parent or place in the tree by a
	 * move (a drop in the sidebar, gsurf_tab_tree_provider_move_view()).
	 * The window's view order may be the same as before, so
	 * #GsurfWindow::view-moved does not always tell.
	 *
	 * Since: 0.11.3
	 */
	signals[SIG_TREE_CHANGED] = g_signal_new("tree-changed",
		G_TYPE_FROM_INTERFACE(iface), G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, GSURF_TYPE_WINDOW);
}

void
gsurf_tab_tree_provider_notify_changed(GsurfTabTreeProvider *self, GsurfWindow *window)
{
	g_return_if_fail(GSURF_IS_TAB_TREE_PROVIDER(self));
	g_return_if_fail(GSURF_IS_WINDOW(window));

	g_signal_emit(self, signals[SIG_TREE_CHANGED], 0, window);
}

guint64
gsurf_tab_tree_provider_get_parent(GsurfTabTreeProvider *self, GsurfWindow *window,
                                   GsurfView *view)
{
	GsurfTabTreeProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_TAB_TREE_PROVIDER(self), 0);
	g_return_val_if_fail(GSURF_IS_WINDOW(window), 0);
	g_return_val_if_fail(GSURF_IS_VIEW(view), 0);

	iface = GSURF_TAB_TREE_PROVIDER_GET_IFACE(self);
	return iface->get_parent != NULL ? iface->get_parent(self, window, view) : 0;
}

gboolean
gsurf_tab_tree_provider_get_collapsed(GsurfTabTreeProvider *self, GsurfWindow *window,
                                      GsurfView *view)
{
	GsurfTabTreeProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_TAB_TREE_PROVIDER(self), FALSE);
	g_return_val_if_fail(GSURF_IS_WINDOW(window), FALSE);
	g_return_val_if_fail(GSURF_IS_VIEW(view), FALSE);

	iface = GSURF_TAB_TREE_PROVIDER_GET_IFACE(self);
	return iface->get_collapsed != NULL ? iface->get_collapsed(self, window, view) : FALSE;
}

gboolean
gsurf_tab_tree_provider_set_collapsed(GsurfTabTreeProvider *self, GsurfWindow *window,
                                      GsurfView *view, gboolean collapsed)
{
	GsurfTabTreeProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_TAB_TREE_PROVIDER(self), FALSE);
	g_return_val_if_fail(GSURF_IS_WINDOW(window), FALSE);
	g_return_val_if_fail(GSURF_IS_VIEW(view), FALSE);

	iface = GSURF_TAB_TREE_PROVIDER_GET_IFACE(self);
	return iface->set_collapsed != NULL
		? iface->set_collapsed(self, window, view, collapsed != FALSE) : FALSE;
}

gboolean
gsurf_tab_tree_provider_move_view(GsurfTabTreeProvider *self, GsurfWindow *window,
                                  GsurfView *view, GsurfView *target,
                                  GsurfTabTreePosition position)
{
	GsurfTabTreeProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_TAB_TREE_PROVIDER(self), FALSE);
	g_return_val_if_fail(GSURF_IS_WINDOW(window), FALSE);
	g_return_val_if_fail(GSURF_IS_VIEW(view), FALSE);
	g_return_val_if_fail(target == NULL || GSURF_IS_VIEW(target), FALSE);

	iface = GSURF_TAB_TREE_PROVIDER_GET_IFACE(self);
	return iface->move_view != NULL
		? iface->move_view(self, window, view, target, position) : FALSE;
}
