/*
 * gsurf-window.h - Abstract browser window (container of views)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * GsurfWindow is a backend-agnostic top-level window that holds one or
 * more #GsurfView instances (tabs/splits). The abstract base owns the
 * view list and active-view bookkeeping and emits view/key/button
 * signals; concrete subclasses (GsurfGtk3Window / GsurfGtk4Window)
 * implement the native widget operations. Mirrors gst's GstWindow.
 */

#ifndef GSURF_WINDOW_H
#define GSURF_WINDOW_H

#include <glib-object.h>

#include "gsurf-enums.h"
#include "core/gsurf-view.h"

G_BEGIN_DECLS

#define GSURF_TYPE_WINDOW (gsurf_window_get_type())

G_DECLARE_DERIVABLE_TYPE(GsurfWindow, gsurf_window, GSURF, WINDOW, GObject)

/**
 * GsurfWindowClass:
 * @parent_class: the parent class
 * @realize: create the native toplevel + container
 * @insert_view: insert a view's native widget into the container
 * @remove_view: remove a view's native widget from the container
 * @set_active_view: make a view the visible/focused one
 * @present: show and raise the window
 * @set_title: set the window title
 * @set_default_size: set the default window size
 * @set_fullscreen: enter/leave fullscreen
 * @get_native_widget: the native toplevel widget (as gpointer)
 * @add_chrome_widget: pack a chrome widget above or below the view area
 * @show_keybind_help: show the keybinding help overlay
 * @add_side_widget: pack a side panel beside the view area
 * @set_content: optional; show a native widget (a #GsurfWindowLayout's
 *   root) in place of the view stack, at the stack's position; %NULL
 *   shows the stack again. A backend without it (libregnum) cannot take
 *   a layout: gsurf_window_set_layout() refuses.
 * @connect_view: optional; wire a view's per-view event routing (mouse
 *   buttons, focus) without packing it into the stack; used for views
 *   added while a layout is set. Must be safe to call more than once for
 *   the same view, as must @insert_view (it also wires).
 * @snapshot_png: optional (since 0.9.0); render the whole toplevel --
 *   chrome, minibuffer, panels and the page -- to PNG bytes, or set
 *   @error and return %NULL.
 *
 * Virtual table for #GsurfWindow. @set_content and @connect_view took two
 * of the reserved padding slots in 0.4, and @snapshot_png a third in 0.9,
 * so the class size is unchanged.
 */
struct _GsurfWindowClass
{
	GObjectClass parent_class;

	void     (*realize)           (GsurfWindow *self);
	void     (*insert_view)       (GsurfWindow *self, GsurfView *view);
	void     (*remove_view)       (GsurfWindow *self, GsurfView *view);
	void     (*set_active_view)   (GsurfWindow *self, GsurfView *view);
	void     (*present)           (GsurfWindow *self);
	void     (*set_title)         (GsurfWindow *self, const gchar *title);
	void     (*set_default_size)  (GsurfWindow *self, gint width, gint height);
	void     (*set_fullscreen)    (GsurfWindow *self, gboolean fullscreen);
	gpointer (*get_native_widget) (GsurfWindow *self);

	/* Chrome: pack a native widget above (@top) or below the view area
	 * (used by chromebar / status-bar modules). */
	void     (*add_chrome_widget) (GsurfWindow *self, gpointer widget, gboolean top);

	/* Overlay listing currently active keybindings (the `?` help menu). */
	void     (*show_keybind_help) (GsurfWindow *self, GPtrArray *entries);

	/* Chrome: pack a native widget beside the view area (side panels such
	 * as the tree tab sidebar). */
	void     (*add_side_widget)   (GsurfWindow *self, gpointer widget, GsurfChromeEdge edge);

	/* Layouts (#GsurfWindowLayout): swap the view stack for the layout's
	 * root widget, and wire a view the stack never sees. */
	void     (*set_content)       (GsurfWindow *self, gpointer widget);
	void     (*connect_view)      (GsurfWindow *self, GsurfView *view);

	/* Screenshots of the whole window (since 0.9.0). */
	GBytes  *(*snapshot_png)      (GsurfWindow *self, GError **error);

	gpointer padding[3];
};

/**
 * gsurf_window_snapshot_png:
 * @self: a #GsurfWindow
 * @error: return location for a #GError, or %NULL
 *
 * Renders the whole window -- the page, the chrome around it, the
 * minibuffer and side panels -- into a PNG, as it is on screen now. The
 * page's own snapshot (gsurf_view_get_snapshot_async()) shows only the
 * page; this is the one for the browser as a user sees it. A backend
 * that cannot render its toplevel sets %G_IO_ERROR_NOT_SUPPORTED.
 *
 * Returns: (transfer full) (nullable): the PNG bytes, or %NULL with
 *   @error set
 *
 * Since: 0.9.0
 */
GBytes     *gsurf_window_snapshot_png(GsurfWindow *self, GError **error);

/* --- View management (handled by the abstract base) --- */
/**
 * gsurf_window_add_view:
 * @self: a #GsurfWindow
 * @view: (transfer none): the view to add
 *
 * Takes a reference to @view and inserts it into the window. Adding the
 * same view again is a no-op, including native insertion and signals.
 * Kiosk mode prevents adding a second view.
 */
void        gsurf_window_add_view(GsurfWindow *self, GsurfView *view);
void        gsurf_window_remove_view(GsurfWindow *self, GsurfView *view);

/**
 * gsurf_window_insert_view:
 * @self: a #GsurfWindow
 * @view: (transfer none): the view to add
 * @index: position in the view list; values past the end append
 *
 * Like gsurf_window_add_view() but places @view at @index (the tab tree
 * puts a child right after its parent's subtree). The native stack has
 * no visible order, so only the list order changes.
 */
void        gsurf_window_insert_view(GsurfWindow *self, GsurfView *view, guint index);

/**
 * gsurf_window_move_view:
 * @self: a #GsurfWindow
 * @view: a view owned by @self
 * @index: its new position; values past the end move it last
 *
 * Reorders the view list and emits #GsurfWindow::view-moved. Moving a
 * view to where it already is does nothing.
 */
void        gsurf_window_move_view(GsurfWindow *self, GsurfView *view, guint index);

/**
 * gsurf_window_get_view_index:
 * @self: a #GsurfWindow
 * @view: a view
 *
 * Returns: the position of @view in the list, or -1 if @self does not
 *   own it
 */
gint        gsurf_window_get_view_index(GsurfWindow *self, GsurfView *view);
/**
 * gsurf_window_set_active_view:
 * @self: a #GsurfWindow
 * @view: (transfer none): a view already added to @self
 *
 * Selects an owned view. A view absent from this window's list is ignored
 * without changing the native selection or emitting a signal.
 */
void        gsurf_window_set_active_view(GsurfWindow *self, GsurfView *view);
/**
 * gsurf_window_get_active_view:
 * @self: a #GsurfWindow
 *
 * Returns: (transfer none) (nullable): the active view
 */
GsurfView  *gsurf_window_get_active_view(GsurfWindow *self);
/**
 * gsurf_window_get_views:
 * @self: a #GsurfWindow
 *
 * Returns: (transfer none) (element-type GsurfView): the window-owned views
 */
GPtrArray  *gsurf_window_get_views(GsurfWindow *self);
guint       gsurf_window_get_n_views(GsurfWindow *self);
/**
 * gsurf_window_get_nth_view:
 * @self: a #GsurfWindow
 * @index: zero-based view index
 *
 * Returns: (transfer none) (nullable): the view at @index
 */
GsurfView  *gsurf_window_get_nth_view(GsurfWindow *self, guint index);

/**
 * gsurf_window_get_view_visible:
 * @self: a #GsurfWindow
 * @view: a view
 *
 * Whether @view is on screen. Without a #GsurfWindowLayout only the
 * active view is; with one, the layout decides (several panes can show
 * several views). Changes are announced by
 * #GsurfWindow::visible-views-changed while a layout is set, and by
 * #GsurfWindow::active-view-changed otherwise.
 *
 * Returns: %TRUE when @view belongs to @self and is visible
 */
gboolean    gsurf_window_get_view_visible(GsurfWindow *self, GsurfView *view);

/**
 * gsurf_window_set_key_grab:
 * @self: a #GsurfWindow
 * @grab: whether the next keys must reach the window's key handlers
 *
 * While the grab is set, every key press goes to #GsurfWindow::key-press
 * even when the user is typing: the GTK backends no longer hand bare keys
 * to a focused chrome entry (address bar, find box) first, and the
 * gsurf binary skips its typing guard (a focused page field, a modal
 * INSERT passthrough). A module sets it after a prefix key (the wmux
 * `C-b`) so the next key reaches it, and clears it once handled. Escape
 * reaches modules as usual.
 */
void        gsurf_window_set_key_grab(GsurfWindow *self, gboolean grab);

/**
 * gsurf_window_get_key_grab:
 * @self: a #GsurfWindow
 *
 * Returns: whether gsurf_window_set_key_grab() set the grab
 */
gboolean    gsurf_window_get_key_grab(GsurfWindow *self);

/**
 * gsurf_window_set_entry_focus:
 * @self: a #GsurfWindow
 * @focused: whether a chrome text entry has keyboard focus
 *
 * Records whether a text entry of the window's own chrome (the address
 * bar, the find box, a prompt, the LRG URL editor) holds keyboard focus,
 * so bare keys type into it. The backends call it whenever the focus
 * moves; it feeds #GsurfWindow:typing. Not normally called otherwise.
 *
 * Since: 0.5.9
 */
void        gsurf_window_set_entry_focus(GsurfWindow *self, gboolean focused);

/**
 * gsurf_window_get_entry_focus:
 * @self: a #GsurfWindow
 *
 * Returns: whether a chrome text entry has keyboard focus
 *   (#GsurfWindow:entry-focus)
 *
 * Since: 0.5.9
 */
gboolean    gsurf_window_get_entry_focus(GsurfWindow *self);

/**
 * gsurf_window_get_typing:
 * @self: a #GsurfWindow
 *
 * Whether bare keys pressed in this window type text: a chrome text
 * entry has keyboard focus (gsurf_window_get_entry_focus()), or the
 * active view has a focused page field (gsurf_view_get_editing()). It
 * follows the active view as it changes. The published input mode
 * (gsurf_module_manager_get_mode()) reads INSERT while it is set and
 * the mode is otherwise NORMAL.
 *
 * Returns: the #GsurfWindow:typing state
 *
 * Since: 0.5.9
 */
gboolean    gsurf_window_get_typing(GsurfWindow *self);

/* --- Native operations --- */
void        gsurf_window_present(GsurfWindow *self);
void        gsurf_window_set_title(GsurfWindow *self, const gchar *title);
void        gsurf_window_set_default_size(GsurfWindow *self, gint width, gint height);
void        gsurf_window_set_fullscreen(GsurfWindow *self, gboolean fullscreen);
gboolean    gsurf_window_get_fullscreen(GsurfWindow *self);
gpointer    gsurf_window_get_native_widget(GsurfWindow *self);

/**
 * gsurf_window_add_top_widget:
 * @self: a #GsurfWindow
 * @widget: a native widget (a #GtkWidget as gpointer)
 *
 * Packs a chrome widget above the view area (e.g. an address bar).
 * No-op while kiosk mode is enabled so the page fills the window.
 */
void        gsurf_window_add_top_widget(GsurfWindow *self, gpointer widget);

/**
 * GSURF_CHROME_OUTERMOST_KEY:
 *
 * Object data (any non-%NULL value) set on a widget before
 * gsurf_window_add_bottom_widget(): it stays at the window's bottom edge.
 *
 * Since: 0.11.3
 */
#define GSURF_CHROME_OUTERMOST_KEY "gsurf-chrome-outermost"

/**
 * gsurf_window_add_bottom_widget:
 * @self: a #GsurfWindow
 * @widget: a native widget (a #GtkWidget as gpointer)
 *
 * Packs a chrome widget below the view area (e.g. a status bar). The
 * first one packed is at the window's edge and later ones go above it, on
 * every toolkit (since 0.11.3), except that a widget with the object data
 * #GSURF_CHROME_OUTERMOST_KEY stays below all others whenever they come
 * (the minibuffer).
 * No-op while kiosk mode is enabled so the page fills the window.
 */
void        gsurf_window_add_bottom_widget(GsurfWindow *self, gpointer widget);

/**
 * gsurf_window_add_on_demand_widget:
 * @self: a #GsurfWindow
 * @widget: a native widget (a #GtkWidget as gpointer)
 *
 * Packs a bar below the view area like gsurf_window_add_bottom_widget(),
 * but in kiosk mode too: for a bar that stays hidden until the user asks
 * for it and goes away again (the find bar), not for permanent chrome.
 * The caller keeps it hidden. It must not let the user leave the kiosk's
 * page (no address entry).
 *
 * Since: 0.11.4
 */
void        gsurf_window_add_on_demand_widget(GsurfWindow *self, gpointer widget);

/**
 * gsurf_window_add_side_widget:
 * @self: a #GsurfWindow
 * @widget: a native widget (a #GtkWidget as gpointer)
 * @edge: which side of the view area
 *
 * Packs a side panel beside the view area, between the top and bottom
 * chrome. The panel never takes extra width: it gets its own size
 * request and the page gets the rest of the window. On the left a later
 * panel goes to the window's edge, on the right next to the page. No-op while kiosk mode is enabled, and on backends without
 * native chrome (libregnum).
 */
void        gsurf_window_add_side_widget(GsurfWindow *self, gpointer widget,
                                         GsurfChromeEdge edge);

/**
 * gsurf_window_show_keybind_help:
 * @self: a #GsurfWindow
 * @entries: (element-type GsurfKeybindHelp) (nullable): rows to display
 *
 * Shows a popup listing currently active keybindings. GTK backends use a
 * native dialog; other backends inject an in-page overlay. `hjkl` move
 * through the list; `q`, `?`, or Escape dismisses it.
 */
void        gsurf_window_show_keybind_help(GsurfWindow *self, GPtrArray *entries);

/* --- Event emission helpers (for backend subclasses) --- */
gboolean    gsurf_window_emit_key_press(GsurfWindow *self, guint keyval, guint keycode, guint state);
gboolean    gsurf_window_emit_button_press(GsurfWindow *self, guint button, guint state);
gboolean    gsurf_window_emit_close_request(GsurfWindow *self);

/**
 * gsurf_window_emit_wheel:
 * @self: a #GsurfWindow
 * @view: (nullable): the view under the pointer, or %NULL for the active one
 * @dx: horizontal travel in wheel notches (positive: content to the right)
 * @dy: vertical travel in wheel notches (positive: content down)
 * @state: #GsurfKeyMod flags held
 *
 * Reports a wheel or touchpad scroll as button presses: each whole notch
 * of travel emits #GsurfWindow::button-press with
 * %GSURF_BUTTON_WHEEL_UP, %GSURF_BUTTON_WHEEL_DOWN,
 * %GSURF_BUTTON_WHEEL_LEFT or %GSURF_BUTTON_WHEEL_RIGHT (buttons 4-7), so
 * mousebinds ("Ctrl+Button4": zoom-in) and modules act on the wheel. The
 * first event in a new direction, or with other modifiers, is a notch at
 * once; fractional deltas (a touchpad) add up. While a handler runs,
 * gsurf_window_get_pointer_view() returns @view.
 *
 * Returns: %TRUE when a handler consumed the scroll (the page must not
 *   scroll); between notches, whether the last notch was consumed
 */
gboolean    gsurf_window_emit_wheel(GsurfWindow *self, GsurfView *view,
                                    gdouble dx, gdouble dy, guint state);

/**
 * gsurf_window_get_pointer_view:
 * @self: a #GsurfWindow
 *
 * The view a wheel event is over, while gsurf_window_emit_wheel() emits
 * it; actions bound to the wheel apply to it rather than the active view
 * (a wmux pane under the pointer).
 *
 * Returns: (transfer none) (nullable): that view, or %NULL outside a
 *   wheel emission or when the backend did not say
 */
GsurfView  *gsurf_window_get_pointer_view(GsurfWindow *self);

G_END_DECLS

#endif /* GSURF_WINDOW_H */
