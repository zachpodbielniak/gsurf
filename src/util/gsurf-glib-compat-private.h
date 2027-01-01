/*
 * gsurf-glib-compat-private.h - Newer GLib functions for an older GLib
 *
 * Copyright (C) 2027 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * What gsurf uses of GLib 2.82, for a GLib that does not have it yet
 * (Ubuntu 24.04 has 2.80). With a newer GLib this header is empty.
 */

#ifndef GSURF_GLIB_COMPAT_PRIVATE_H
#define GSURF_GLIB_COMPAT_PRIVATE_H

#include <glib.h>

#if !GLIB_CHECK_VERSION(2, 82, 0)

/* The same call, with the length as an int; deprecated from 2.82 on. */
#define g_sort_array(array, n_elements, element_size, compare_func, user_data) \
	g_qsort_with_data((array), (gint)(n_elements), (element_size), (compare_func), (user_data))

static inline GStrv
g_strv_builder_unref_to_strv(GStrvBuilder *builder)
{
	GStrv strv;

	strv = g_strv_builder_end(builder);
	g_strv_builder_unref(builder);
	return strv;
}

#endif

#endif /* GSURF_GLIB_COMPAT_PRIVATE_H */
