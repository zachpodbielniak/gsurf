/*
 * gsurf-frames-config.h - Typed options of the frames module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.frames:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.frames.enabled = TRUE;
 */

#ifndef GSURF_FRAMES_CONFIG_H
#define GSURF_FRAMES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfFramesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the frames module (`modules.frames:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFramesConfig
{
	gboolean enabled;
} GsurfFramesConfig;

G_END_DECLS

#endif /* GSURF_FRAMES_CONFIG_H */
