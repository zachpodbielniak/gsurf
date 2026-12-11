/*
 * test-columns.c - The minibuffer's column layout (src/util/gsurf-columns.c)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure arithmetic, no display: the which-key grid (fewest rows that fit,
 * column-major, per-column widths, the description cap, a too-narrow
 * window), the matches' label column, which-key's key order, and text
 * measuring and fitting with wide characters.
 */

#include <gsurf.h>
#include <string.h>

/* The cells a layout really needs: what gsurf_columns_layout_width()
 * reports, recomputed independently from the items it placed. */
static guint
needed_width(const GsurfColumnsLayout *l, const guint *keys, const guint *descs, guint max_desc)
{
	guint c, r, total = 0;

	for (c = 0; c < l->n_cols; c++) {
		guint key = 0, desc = 0;

		for (r = 0; r < l->n_rows; r++) {
			gint i = gsurf_columns_layout_item(l, r, c);

			if (i < 0)
				continue;
			key = MAX(key, keys[i]);
			desc = MAX(desc, max_desc > 0 ? MIN(descs[i], max_desc) : descs[i]);
		}
		total += key + l->separator + desc;
	}
	return total + (l->n_cols > 1 ? l->gap * (l->n_cols - 1) : 0);
}

static void
test_empty_and_single(void)
{
	guint key = 3, desc = 10;
	g_autoptr(GsurfColumnsLayout) none = gsurf_columns_layout_new(NULL, NULL, 0, 80, 3, 3, 32);
	g_autoptr(GsurfColumnsLayout) one = gsurf_columns_layout_new(&key, &desc, 1, 80, 3, 3, 32);

	g_assert_cmpuint(none->n_rows, ==, 0);
	g_assert_cmpuint(none->n_cols, ==, 0);
	g_assert_cmpuint(gsurf_columns_layout_width(none), ==, 0);
	g_assert_cmpint(gsurf_columns_layout_item(none, 0, 0), ==, -1);

	g_assert_cmpuint(one->n_rows, ==, 1);
	g_assert_cmpuint(one->n_cols, ==, 1);
	g_assert_cmpuint(one->key_widths[0], ==, 3);
	g_assert_cmpuint(one->desc_widths[0], ==, 10);
	g_assert_cmpuint(gsurf_columns_layout_width(one), ==, 3 + 3 + 10);
	g_assert_cmpint(gsurf_columns_layout_item(one, 0, 0), ==, 0);
	g_assert_cmpint(gsurf_columns_layout_item(one, 1, 0), ==, -1);
}

/* Column-major order: item i at column i / rows, row i % rows; the last
 * column's tail is empty. */
static void
test_column_major(void)
{
	guint keys[7] = { 1, 1, 1, 1, 1, 1, 1 };
	guint descs[7] = { 5, 5, 5, 5, 5, 5, 5 };
	/* Each column is 1 + 3 + 5 = 9 cells; with gap 2, three take 31. */
	g_autoptr(GsurfColumnsLayout) l = gsurf_columns_layout_new(keys, descs, 7, 31, 2, 3, 0);

	g_assert_cmpuint(l->n_cols, ==, 3);
	g_assert_cmpuint(l->n_rows, ==, 3);
	g_assert_cmpint(gsurf_columns_layout_item(l, 0, 0), ==, 0);
	g_assert_cmpint(gsurf_columns_layout_item(l, 2, 0), ==, 2);
	g_assert_cmpint(gsurf_columns_layout_item(l, 0, 1), ==, 3);
	g_assert_cmpint(gsurf_columns_layout_item(l, 0, 2), ==, 6);
	g_assert_cmpint(gsurf_columns_layout_item(l, 1, 2), ==, -1);
	g_assert_cmpint(gsurf_columns_layout_item(l, 3, 0), ==, -1);
	g_assert_cmpint(gsurf_columns_layout_item(l, 0, 3), ==, -1);
}

/* The exact-fit boundary: width == needed fits in one row; one cell less
 * takes another row. */
static void
test_exact_fit(void)
{
	guint keys[4] = { 2, 2, 2, 2 };
	guint descs[4] = { 6, 6, 6, 6 };
	guint row = 4 * (2 + 3 + 6) + 3 * 2;
	g_autoptr(GsurfColumnsLayout) fits = gsurf_columns_layout_new(keys, descs, 4, row, 2, 3, 0);
	g_autoptr(GsurfColumnsLayout) short_by_one =
		gsurf_columns_layout_new(keys, descs, 4, row - 1, 2, 3, 0);

	g_assert_cmpuint(fits->n_rows, ==, 1);
	g_assert_cmpuint(fits->n_cols, ==, 4);
	g_assert_cmpuint(gsurf_columns_layout_width(fits), ==, row);
	g_assert_cmpuint(short_by_one->n_rows, ==, 2);
	g_assert_cmpuint(short_by_one->n_cols, ==, 2);
}

/* Each column is as wide as its own content: a long key in one column
 * does not widen the others. */
static void
test_per_column_widths(void)
{
	guint keys[4] = { 1, 1, 9, 1 };
	guint descs[4] = { 4, 4, 4, 20 };
	g_autoptr(GsurfColumnsLayout) l = gsurf_columns_layout_new(keys, descs, 4, 50, 2, 3, 0);

	g_assert_cmpuint(l->n_rows, ==, 2);
	g_assert_cmpuint(l->key_widths[0], ==, 1);
	g_assert_cmpuint(l->desc_widths[0], ==, 4);
	g_assert_cmpuint(l->key_widths[1], ==, 9);
	g_assert_cmpuint(l->desc_widths[1], ==, 20);
}

/* A long description is capped at max_desc, so it cannot push every
 * other item into fewer columns. */
static void
test_description_cap(void)
{
	guint keys[6] = { 1, 1, 1, 1, 1, 1 };
	guint descs[6] = { 8, 8, 200, 8, 8, 8 };
	g_autoptr(GsurfColumnsLayout) capped = gsurf_columns_layout_new(keys, descs, 6, 80, 2, 3, 12);
	g_autoptr(GsurfColumnsLayout) uncapped = gsurf_columns_layout_new(keys, descs, 6, 80, 2, 3, 0);
	guint c;

	for (c = 0; c < capped->n_cols; c++)
		g_assert_cmpuint(capped->desc_widths[c], <=, 12);
	g_assert_cmpuint(capped->n_cols, >, 1);
	g_assert_cmpuint(gsurf_columns_layout_width(capped), <=, 80);
	/* Uncapped, the 200-cell description forces a single, clipped column. */
	g_assert_cmpuint(uncapped->n_cols, ==, 1);
	g_assert_cmpuint(gsurf_columns_layout_width(uncapped), <=, 80);
}

/* Narrower than one column: descriptions shrink to what the key leaves,
 * never below one cell, and nothing overflows when that is possible. */
static void
test_too_narrow(void)
{
	guint keys[3] = { 5, 5, 5 };
	guint descs[3] = { 30, 30, 30 };
	g_autoptr(GsurfColumnsLayout) l = gsurf_columns_layout_new(keys, descs, 3, 20, 2, 3, 0);
	g_autoptr(GsurfColumnsLayout) tiny = gsurf_columns_layout_new(keys, descs, 3, 4, 2, 3, 0);

	g_assert_cmpuint(l->n_cols, ==, 1);
	g_assert_cmpuint(l->n_rows, ==, 3);
	g_assert_cmpuint(l->desc_widths[0], ==, 20 - 5 - 3);
	g_assert_cmpuint(gsurf_columns_layout_width(l), ==, 20);
	g_assert_cmpuint(tiny->desc_widths[0], ==, 1);
}

/* Over a sweep of widths: the grid never overflows (when a column fits at
 * all), widths agree with an independent recount, every item is placed
 * once, and widening never adds rows. */
static void
test_width_sweep(void)
{
	guint keys[40], descs[40];
	guint i, width, prev_rows = G_MAXUINT;

	for (i = 0; i < G_N_ELEMENTS(keys); i++) {
		keys[i] = 1 + (i * 7) % 5;
		descs[i] = 4 + (i * 13) % 27;
	}
	for (width = 40; width <= 1200; width += 7) {
		g_autoptr(GsurfColumnsLayout) l = gsurf_columns_layout_new(keys, descs,
			G_N_ELEMENTS(keys), width, 3, 3, 32);
		g_autofree gboolean *seen = g_new0(gboolean, G_N_ELEMENTS(keys));
		guint r, c;

		g_assert_cmpuint(gsurf_columns_layout_width(l), <=, width);
		g_assert_cmpuint(gsurf_columns_layout_width(l), ==, needed_width(l, keys, descs, 32));
		g_assert_cmpuint(l->n_rows * l->n_cols, >=, G_N_ELEMENTS(keys));
		g_assert_cmpuint((l->n_cols - 1) * l->n_rows, <, G_N_ELEMENTS(keys));
		for (c = 0; c < l->n_cols; c++) {
			for (r = 0; r < l->n_rows; r++) {
				gint item = gsurf_columns_layout_item(l, r, c);

				if (item < 0)
					continue;
				g_assert_false(seen[item]);
				seen[item] = TRUE;
			}
		}
		for (i = 0; i < G_N_ELEMENTS(keys); i++)
			g_assert_true(seen[i]);
		g_assert_cmpuint(l->n_rows, <=, prev_rows);
		prev_rows = l->n_rows;
	}
	/* At the widest, everything is on one row. */
	g_assert_cmpuint(prev_rows, ==, 1);
}

static void
test_copy(void)
{
	guint keys[3] = { 1, 2, 3 };
	guint descs[3] = { 4, 5, 6 };
	g_autoptr(GsurfColumnsLayout) l = gsurf_columns_layout_new(keys, descs, 3, 80, 2, 3, 0);
	g_autoptr(GsurfColumnsLayout) copy = gsurf_columns_layout_copy(l);

	g_assert_cmpuint(copy->n_rows, ==, l->n_rows);
	g_assert_cmpuint(copy->n_cols, ==, l->n_cols);
	g_assert_true(copy->key_widths != l->key_widths);
	g_assert_cmpmem(copy->key_widths, sizeof(guint) * l->n_cols,
		l->key_widths, sizeof(guint) * l->n_cols);
	g_assert_cmpuint(gsurf_columns_layout_width(copy), ==, gsurf_columns_layout_width(l));
}

/* vertico + marginalia: the longest label, capped, at most half the row. */
static void
test_label_width(void)
{
	guint labels[4] = { 6, 22, 9, 14 };
	guint huge[2] = { 3, 500 };

	g_assert_cmpuint(gsurf_columns_label_width(labels, 0, 200, 48), ==, 0);
	g_assert_cmpuint(gsurf_columns_label_width(labels, 4, 200, 48), ==, 22);
	g_assert_cmpuint(gsurf_columns_label_width(labels, 4, 200, 10), ==, 10);
	g_assert_cmpuint(gsurf_columns_label_width(labels, 4, 30, 48), ==, 15);
	g_assert_cmpuint(gsurf_columns_label_width(labels, 4, 30, 0), ==, 15);
	g_assert_cmpuint(gsurf_columns_label_width(huge, 2, 1000, 0), ==, 500);
	g_assert_cmpuint(gsurf_columns_label_width(huge, 2, 1, 0), ==, 1);
}

/* which-key's order, as in the user's Emacs C-x screenshot. */
static void
test_key_order(void)
{
	const gchar *keys[] = {
		"C-M-+", "b", "M-x", "C-f", "SPC", "O", "o", "1", "DEL", "C-SPC", "+", "a",
		"s-a", "C--", "-", NULL
	};
	const gchar *want[] = {
		"DEL", "SPC", "+", "-", "1", "a", "b", "o", "O",
		"C-SPC", "C--", "C-f", "C-M-+", "M-x", "s-a", NULL
	};
	g_autoptr(GPtrArray) sorted = g_ptr_array_new();
	guint i;

	for (i = 0; keys[i] != NULL; i++)
		g_ptr_array_add(sorted, (gpointer)keys[i]);
	g_ptr_array_sort_values(sorted, (GCompareFunc)gsurf_columns_key_compare);
	for (i = 0; want[i] != NULL; i++)
		g_assert_cmpstr(g_ptr_array_index(sorted, i), ==, want[i]);
	g_assert_cmpint(gsurf_columns_key_compare("a", "a"), ==, 0);
	g_assert_cmpint(gsurf_columns_key_compare(NULL, "a"), >, 0);
}

static void
test_text_width_and_fit(void)
{
	g_autofree gchar *right = gsurf_columns_fit("C-x", 6, TRUE);
	g_autofree gchar *left = gsurf_columns_fit("find", 6, FALSE);
	g_autofree gchar *clipped = gsurf_columns_fit("find-file-other-tab", 8, FALSE);
	g_autofree gchar *wide = gsurf_columns_fit("漢字漢字", 5, FALSE);
	g_autofree gchar *zero = gsurf_columns_fit("abc", 0, FALSE);
	g_autofree gchar *null_text = gsurf_columns_fit(NULL, 3, FALSE);

	g_assert_cmpuint(gsurf_columns_text_width(NULL), ==, 0);
	g_assert_cmpuint(gsurf_columns_text_width("abc"), ==, 3);
	g_assert_cmpuint(gsurf_columns_text_width("漢字"), ==, 4);
	/* e + combining acute: one cell. */
	g_assert_cmpuint(gsurf_columns_text_width("é"), ==, 1);

	g_assert_cmpstr(right, ==, "   C-x");
	g_assert_cmpstr(left, ==, "find  ");
	g_assert_cmpstr(clipped, ==, "find-fi…");
	g_assert_cmpuint(gsurf_columns_text_width(clipped), ==, 8);
	/* Two wide characters (4 cells) fit before the ellipsis in 5 cells. */
	g_assert_cmpstr(wide, ==, "漢字…");
	g_assert_cmpuint(gsurf_columns_text_width(wide), ==, 5);
	g_assert_cmpstr(zero, ==, "");
	g_assert_cmpstr(null_text, ==, "   ");
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/columns/empty-and-single", test_empty_and_single);
	g_test_add_func("/gsurf/columns/column-major", test_column_major);
	g_test_add_func("/gsurf/columns/exact-fit", test_exact_fit);
	g_test_add_func("/gsurf/columns/per-column-widths", test_per_column_widths);
	g_test_add_func("/gsurf/columns/description-cap", test_description_cap);
	g_test_add_func("/gsurf/columns/too-narrow", test_too_narrow);
	g_test_add_func("/gsurf/columns/width-sweep", test_width_sweep);
	g_test_add_func("/gsurf/columns/copy", test_copy);
	g_test_add_func("/gsurf/columns/label-width", test_label_width);
	g_test_add_func("/gsurf/columns/key-order", test_key_order);
	g_test_add_func("/gsurf/columns/text-width-and-fit", test_text_width_and_fit);
	return g_test_run();
}
