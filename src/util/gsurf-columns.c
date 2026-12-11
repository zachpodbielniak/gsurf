/*
 * gsurf-columns.c - Column layout for the minibuffer (which-key, matches)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * See gsurf-columns.h. Everything here counts character cells of a
 * monospace font; renderers convert pixels to cells with their font's
 * character width.
 */

#include "util/gsurf-columns.h"

#include <string.h>

G_DEFINE_BOXED_TYPE(GsurfColumnsLayout, gsurf_columns_layout,
                    gsurf_columns_layout_copy, gsurf_columns_layout_free)

/* --- Measuring and fitting text --- */

guint
gsurf_columns_text_width(const gchar *text)
{
	const gchar *p;
	guint width = 0;

	if (text == NULL)
		return 0;
	for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);

		/* Marks and zero-width characters join the previous cell. */
		if (g_unichar_iszerowidth(c) || g_unichar_ismark(c))
			continue;
		width += g_unichar_iswide(c) ? 2 : 1;
	}
	return width;
}

gchar *
gsurf_columns_fit(const gchar *text, guint width, gboolean right)
{
	GString *out = g_string_new(NULL);
	const gchar *p;
	guint used = 0;
	guint total;

	if (text == NULL)
		text = "";
	if (width == 0)
		return g_string_free(out, FALSE);
	total = gsurf_columns_text_width(text);

	/* Clip: keep what fits in width - 1 cells, then the ellipsis. */
	if (total > width) {
		for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
			gunichar c = g_utf8_get_char(p);
			guint w = (g_unichar_iszerowidth(c) || g_unichar_ismark(c)) ? 0
				: (g_unichar_iswide(c) ? 2 : 1);

			if (used + w > width - 1)
				break;
			g_string_append_len(out, p, g_utf8_next_char(p) - p);
			used += w;
		}
		g_string_append(out, "…");
		used++;
		/* A wide character that did not fit leaves one cell over. */
		while (used < width) {
			g_string_append_c(out, ' ');
			used++;
		}
		return g_string_free(out, FALSE);
	}

	/* Pad: spaces before (right-aligned) or after the text. */
	if (right)
		for (used = total; used < width; used++)
			g_string_append_c(out, ' ');
	g_string_append(out, text);
	if (!right)
		for (used = total; used < width; used++)
			g_string_append_c(out, ' ');
	return g_string_free(out, FALSE);
}

/* --- which-key grid --- */

/* Fill @layout's column widths for @n_rows rows; returns the grid width. */
static guint
measure(GsurfColumnsLayout *layout, const guint *key_widths, const guint *desc_widths,
        guint n_rows, guint max_desc)
{
	guint c, i;
	guint total = 0;

	layout->n_rows = n_rows;
	layout->n_cols = (layout->n_items + n_rows - 1) / n_rows;
	for (c = 0; c < layout->n_cols; c++) {
		guint key = 0, desc = 0;

		/* Each column is as wide as its own widest key and description. */
		for (i = c * n_rows; i < (c + 1) * n_rows && i < layout->n_items; i++) {
			key = MAX(key, key_widths[i]);
			desc = MAX(desc, max_desc > 0 ? MIN(desc_widths[i], max_desc) : desc_widths[i]);
		}
		layout->key_widths[c] = key;
		layout->desc_widths[c] = desc;
		total += key + layout->separator + desc;
	}
	if (layout->n_cols > 1)
		total += layout->gap * (layout->n_cols - 1);
	return total;
}

GsurfColumnsLayout *
gsurf_columns_layout_new(const guint *key_widths, const guint *desc_widths, guint n_items,
                         guint available, guint gap, guint separator, guint max_desc)
{
	GsurfColumnsLayout *layout = g_new0(GsurfColumnsLayout, 1);
	guint rows;

	g_return_val_if_fail(n_items == 0 || (key_widths != NULL && desc_widths != NULL), layout);

	layout->n_items = n_items;
	layout->gap = gap;
	layout->separator = separator;
	if (n_items == 0)
		return layout;
	if (available == 0)
		available = 1;
	/* At most one column per item; every row count reuses these arrays. */
	layout->key_widths = g_new0(guint, n_items);
	layout->desc_widths = g_new0(guint, n_items);

	/* The fewest rows whose columns fit. One row per item (a single
	 * column) is the last resort and always taken. */
	for (rows = 1; rows < n_items; rows++) {
		if (measure(layout, key_widths, desc_widths, rows, max_desc) <= available)
			break;
	}
	if (rows >= n_items) {
		guint room;

		measure(layout, key_widths, desc_widths, n_items, max_desc);
		/* Even one column is too wide: cut its descriptions down to what
		 * the key and the separator leave, keeping at least one cell. */
		room = layout->key_widths[0] + layout->separator < available
			? available - layout->key_widths[0] - layout->separator : 1;
		layout->desc_widths[0] = MIN(layout->desc_widths[0], MAX(room, 1));
	}
	/* Every row count below the one found was measured and did not fit,
	 * so the columns are as few rows tall as the width allows. */
	return layout;
}

GsurfColumnsLayout *
gsurf_columns_layout_copy(const GsurfColumnsLayout *layout)
{
	GsurfColumnsLayout *copy;

	g_return_val_if_fail(layout != NULL, NULL);

	copy = g_new0(GsurfColumnsLayout, 1);
	*copy = *layout;
	copy->key_widths = layout->n_items > 0
		? g_memdup2(layout->key_widths, sizeof(guint) * layout->n_items) : NULL;
	copy->desc_widths = layout->n_items > 0
		? g_memdup2(layout->desc_widths, sizeof(guint) * layout->n_items) : NULL;
	return copy;
}

void
gsurf_columns_layout_free(GsurfColumnsLayout *layout)
{
	if (layout == NULL)
		return;
	g_free(layout->key_widths);
	g_free(layout->desc_widths);
	g_free(layout);
}

gint
gsurf_columns_layout_item(const GsurfColumnsLayout *layout, guint row, guint col)
{
	guint index;

	g_return_val_if_fail(layout != NULL, -1);

	if (row >= layout->n_rows || col >= layout->n_cols)
		return -1;
	index = col * layout->n_rows + row;
	return index < layout->n_items ? (gint)index : -1;
}

guint
gsurf_columns_layout_width(const GsurfColumnsLayout *layout)
{
	guint c, total = 0;

	g_return_val_if_fail(layout != NULL, 0);

	for (c = 0; c < layout->n_cols; c++)
		total += layout->key_widths[c] + layout->separator + layout->desc_widths[c];
	if (layout->n_cols > 1)
		total += layout->gap * (layout->n_cols - 1);
	return total;
}

/* --- Completion matches --- */

guint
gsurf_columns_label_width(const guint *label_widths, guint n, guint available, guint cap)
{
	guint i, longest = 0, limit;

	if (n == 0)
		return 0;
	g_return_val_if_fail(label_widths != NULL, 0);

	for (i = 0; i < n; i++)
		longest = MAX(longest, label_widths[i]);
	/* Half the row at most, so the detail column always shows. */
	limit = MAX(available / 2, 1);
	if (cap > 0)
		limit = MIN(limit, cap);
	return MAX(MIN(longest, limit), 1);
}

/* --- which-key's key order --- */

/* Split @key into its modifier group and its base key. Groups: 0 none,
 * 1 C-, 2 C-M-, 3 M-, 4 anything else (s-, S-, H-, A-...). */
static const gchar *
split_key(const gchar *key, gint *group)
{
	gboolean ctrl = FALSE, meta = FALSE, other = FALSE;
	const gchar *p = key;

	/* "C-x" has a modifier; "-" alone and "C--" end in a literal "-". */
	while (p[0] != '\0' && p[1] == '-' && p[2] != '\0') {
		if (p[0] == 'C')
			ctrl = TRUE;
		else if (p[0] == 'M')
			meta = TRUE;
		else
			other = TRUE;
		p += 2;
	}
	if (other)
		*group = 4;
	else if (ctrl && meta)
		*group = 2;
	else if (ctrl)
		*group = 1;
	else if (meta)
		*group = 3;
	else
		*group = 0;
	return p;
}

gint
gsurf_columns_key_compare(const gchar *a, const gchar *b)
{
	const gchar *base_a, *base_b;
	gint group_a, group_b;
	gboolean named_a, named_b;
	gunichar ca, cb, la, lb;

	if (a == NULL || b == NULL)
		return (a == NULL) - (b == NULL);

	/* Modifier groups first: none, C-, C-M-, M-, the rest. */
	base_a = split_key(a, &group_a);
	base_b = split_key(b, &group_b);
	if (group_a != group_b)
		return group_a - group_b;

	/* Within a group named keys (SPC, TAB, Left, F5) lead, by name. */
	named_a = g_utf8_strlen(base_a, -1) > 1;
	named_b = g_utf8_strlen(base_b, -1) > 1;
	if (named_a != named_b)
		return named_a ? -1 : 1;
	if (named_a)
		return strcmp(base_a, base_b);

	/* Single characters: by character ignoring case, lowercase first,
	 * so o and O sit together as in which-key. */
	ca = g_utf8_get_char(base_a);
	cb = g_utf8_get_char(base_b);
	la = g_unichar_tolower(ca);
	lb = g_unichar_tolower(cb);
	if (la != lb)
		return la < lb ? -1 : 1;
	if (ca != cb)
		return g_unichar_islower(ca) ? -1 : 1;
	return 0;
}
