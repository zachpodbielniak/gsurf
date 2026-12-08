/*
 * gsurf-history-config.h - Typed options of the history module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.history:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.history.enabled = TRUE;
 */

#ifndef GSURF_HISTORY_CONFIG_H
#define GSURF_HISTORY_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfHistoryConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the history module (`modules.history:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfHistoryConfig
{
	gboolean enabled;
} GsurfHistoryConfig;

G_END_DECLS

#endif /* GSURF_HISTORY_CONFIG_H */
