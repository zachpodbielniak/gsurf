/*
 * gsurf-minibuffer-config.h - Typed options of the minibuffer module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.minibuffer:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.minibuffer.enabled = TRUE;
 *   config->modules.minibuffer.max_rows = 12;
 *   config->modules.minibuffer.label_width = 40;
 *
 * See docs/minibuffer.org, "The core minibuffer".
 */

#ifndef GSURF_MINIBUFFER_CONFIG_H
#define GSURF_MINIBUFFER_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfMinibufferConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @max_rows: matches shown at once (`max_rows`, 1 to 100, default 8; a
 *   value out of range is reported and the default used)
 * @label_width: the most cells of the matches' label column
 *   (`label_width`, 8 to 200, default 48; the column is as wide as the
 *   longest label shown, at most this and half the window; out of range:
 *   reported, the default used). A fixed width of 32 before 0.9.0.
 * @columns: 0.7.0's which-key grid columns (`columns`, default 0):
 *   accepted and ignored; since 0.9.0 the grid takes as many columns as
 *   the window's width allows
 * @which_key_max_desc: the most cells of a which-key description before
 *   it is cut with "…" (`which_key_max_desc`, 8 to 200, default 32; since
 *   0.9.0)
 * @column_gap: cells between which-key columns (`column_gap`, 1 to 16,
 *   default 3; since 0.9.0)
 *
 * The options of the minibuffer module (`modules.minibuffer:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfMinibufferConfig
{
	gboolean enabled;
	gint     max_rows;
	gint     label_width;
	gint     columns;
	gint     which_key_max_desc;
	gint     column_gap;
} GsurfMinibufferConfig;

G_END_DECLS

#endif /* GSURF_MINIBUFFER_CONFIG_H */
