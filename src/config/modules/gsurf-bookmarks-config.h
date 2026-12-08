/*
 * gsurf-bookmarks-config.h - Typed options of the bookmarks module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.bookmarks:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.bookmarks.enabled = TRUE;
 */

#ifndef GSURF_BOOKMARKS_CONFIG_H
#define GSURF_BOOKMARKS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfBookmarksConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the bookmarks module (`modules.bookmarks:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfBookmarksConfig
{
	gboolean enabled;
} GsurfBookmarksConfig;

G_END_DECLS

#endif /* GSURF_BOOKMARKS_CONFIG_H */
