/*
 * gsurf-mpris-module.h - Internal declarations of the mpris module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Shared between the module's sources only; not installed.
 */

#ifndef GSURF_MPRIS_MODULE_H
#define GSURF_MPRIS_MODULE_H

#include <glib.h>

G_BEGIN_DECLS

/* The script message handler the page script posts its reports to. */
#define GSURF_MPRIS_HANDLER "gsurf_mpris"

/* Milliseconds the page script gathers media events into one report. */
#define GSURF_MPRIS_DEBOUNCE_MS (100)

/* The page script up to its configuration: append "{...});" (see
 * gsurf-mpris-page.c). */
extern const gchar gsurf_mpris_page_js[];

G_END_DECLS

#endif /* GSURF_MPRIS_MODULE_H */
