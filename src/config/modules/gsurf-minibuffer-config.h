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
 * @label_width: characters of the name column (`label_width`, 8 to 200,
 *   default 32; out of range: reported, the default used)
 * @columns: 0.7.0's which-key grid columns (`columns`, default 0):
 *   accepted and ignored since 0.7.1, the hint line wraps instead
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
} GsurfMinibufferConfig;

G_END_DECLS

#endif /* GSURF_MINIBUFFER_CONFIG_H */
