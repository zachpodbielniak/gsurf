/*
 * gsurf-columns.h - Column layout for the minibuffer (which-key, matches)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure layout arithmetic, in character cells, shared by every minibuffer
 * renderer (the GTK minibuffer module and the core HTML overlay) so they
 * agree and so it can be tested without a display:
 *
 *   - gsurf_columns_layout_new() packs "key : description" items into as
 *     few rows as fit the available width, filled column by column as
 *     Emacs's which-key does, each column as wide as its own content.
 *     Nothing is hard-coded: the column count follows the width.
 *   - gsurf_columns_label_width() sizes the label column of completion
 *     matches as vertico + marginalia do: as wide as the longest label,
 *     within a cap.
 *   - gsurf_columns_key_compare() orders keys as which-key does.
 *   - gsurf_columns_text_width() / gsurf_columns_fit() measure and clip
 *     text in terminal-style cells (wide characters take two).
 */

#ifndef GSURF_COLUMNS_H
#define GSURF_COLUMNS_H

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * GSURF_COLUMNS_SEPARATOR:
 *
 * The text between a key and its description in a which-key cell.
 *
 * Since: 0.9.0
 */
#define GSURF_COLUMNS_SEPARATOR " : "

/**
 * GsurfColumnsLayout:
 * @n_items: how many items were laid out
 * @n_rows: rows used (0 when there are no items)
 * @n_cols: columns used (0 when there are no items)
 * @key_widths: (array length=n_cols): per column, the cells of its widest key
 * @desc_widths: (array length=n_cols): per column, the cells given to
 *   descriptions (the widest one, capped); longer ones are clipped
 * @gap: cells between two columns
 * @separator: cells of the key/description separator
 *
 * Where each item of a which-key grid goes. Item i sits in column
 * i / @n_rows, row i % @n_rows (column-major order). A column is
 * @key_widths[c] + @separator + @desc_widths[c] cells wide, keys are
 * right-aligned in their part, descriptions left-aligned.
 *
 * Since: 0.9.0
 */
typedef struct {
	guint  n_items;
	guint  n_rows;
	guint  n_cols;
	guint *key_widths;
	guint *desc_widths;
	guint  gap;
	guint  separator;
} GsurfColumnsLayout;

GType gsurf_columns_layout_get_type(void) G_GNUC_CONST;
#define GSURF_TYPE_COLUMNS_LAYOUT (gsurf_columns_layout_get_type())

/**
 * gsurf_columns_layout_new:
 * @key_widths: (array length=n_items): the cell width of each item's key
 * @desc_widths: (array length=n_items): the cell width of each description
 * @n_items: the number of items
 * @available: the cells a row may use (at least 1 is assumed)
 * @gap: cells between columns
 * @separator: cells between a key and its description
 * @max_desc: the most cells a description gets before it is clipped
 *   (0: no cap)
 *
 * Packs the items in as few rows as fit @available cells, column by
 * column. With r rows there are ceil(n / r) columns, each as wide as its
 * own widest key plus separator plus its widest (capped) description;
 * the first r whose columns and gaps fit wins. When even one column is
 * too wide, its descriptions are cut down to what is left after the key
 * (at least one cell).
 *
 * Returns: (transfer full): the layout; free with gsurf_columns_layout_free()
 *
 * Since: 0.9.0
 */
GsurfColumnsLayout *gsurf_columns_layout_new(const guint *key_widths, const guint *desc_widths,
                                             guint n_items, guint available, guint gap,
                                             guint separator, guint max_desc);

/**
 * gsurf_columns_layout_copy:
 * @layout: a #GsurfColumnsLayout
 *
 * Returns: (transfer full): a copy of @layout
 *
 * Since: 0.9.0
 */
GsurfColumnsLayout *gsurf_columns_layout_copy(const GsurfColumnsLayout *layout);

/**
 * gsurf_columns_layout_free:
 * @layout: (nullable): a #GsurfColumnsLayout
 *
 * Since: 0.9.0
 */
void gsurf_columns_layout_free(GsurfColumnsLayout *layout);

/**
 * gsurf_columns_layout_item:
 * @layout: a #GsurfColumnsLayout
 * @row: a row
 * @col: a column
 *
 * The item drawn at @row, @col (column-major order).
 *
 * Returns: its index, or -1 for an empty cell (the last column's tail)
 *
 * Since: 0.9.0
 */
gint gsurf_columns_layout_item(const GsurfColumnsLayout *layout, guint row, guint col);

/**
 * gsurf_columns_layout_width:
 * @layout: a #GsurfColumnsLayout
 *
 * Returns: the cells the whole grid takes: every column plus the gaps
 *
 * Since: 0.9.0
 */
guint gsurf_columns_layout_width(const GsurfColumnsLayout *layout);

/**
 * gsurf_columns_label_width:
 * @label_widths: (array length=n): the cell width of each label
 * @n: the number of labels
 * @available: the cells of a row
 * @cap: the most cells the column may take (0: no cap)
 *
 * The label column of completion matches, vertico + marginalia style: as
 * wide as the longest label, but no wider than @cap nor than half of
 * @available, so the detail column always has room.
 *
 * Returns: the column width in cells (at least 1 when @n > 0, 0 otherwise)
 *
 * Since: 0.9.0
 */
guint gsurf_columns_label_width(const guint *label_widths, guint n, guint available, guint cap);

/**
 * gsurf_columns_key_compare:
 * @a: a key ("C-f", "SPC", "b")
 * @b: another key
 *
 * which-key's order: named keys (DEL, ESC, RET, SPC, TAB, Left, F5) first,
 * then digits, punctuation, lowercase and uppercase letters, then keys
 * with modifiers -- C-, then M-, then C-M-, then the rest (s-, S-) --
 * each group ordered the same way by its base key.
 *
 * Returns: negative, zero or positive, as strcmp()
 *
 * Since: 0.9.0
 */
gint gsurf_columns_key_compare(const gchar *a, const gchar *b);

/**
 * gsurf_columns_text_width:
 * @text: (nullable): UTF-8 text
 *
 * The cells @text takes in a monospace font: wide (East Asian) characters
 * take two, combining and zero-width characters none, the rest one.
 *
 * Returns: the width in cells
 *
 * Since: 0.9.0
 */
guint gsurf_columns_text_width(const gchar *text);

/**
 * gsurf_columns_fit:
 * @text: (nullable): UTF-8 text
 * @width: the cells available
 * @right: %TRUE to right-align (pad on the left)
 *
 * @text padded with spaces to exactly @width cells, or clipped to
 * @width - 1 cells and ended with "…" when it is longer.
 *
 * Returns: (transfer full): the fitted text
 *
 * Since: 0.9.0
 */
gchar *gsurf_columns_fit(const gchar *text, guint width, gboolean right);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfColumnsLayout, gsurf_columns_layout_free)

G_END_DECLS

#endif /* GSURF_COLUMNS_H */
