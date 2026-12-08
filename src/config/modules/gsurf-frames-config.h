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
 *   GSURF_CONFIG_SET_STRING(config->modules.frames.web_process_extension,
 *       "~/lib/gsurf-frames-webext.so");
 */

#ifndef GSURF_FRAMES_CONFIG_H
#define GSURF_FRAMES_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfFramesConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @web_process_extension: (nullable): the frames web-process
 *   extension (`web_process_extension`; %NULL or "": the one built next
 *   to frames.so, `frames-webext/gsurf-frames-webext.so`; `~/` is
 *   expanded, a relative path is relative to the launch directory)
 *
 * The options of the frames module (`modules.frames:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFramesConfig
{
	gboolean  enabled;
	gchar    *web_process_extension;
} GsurfFramesConfig;

G_END_DECLS

#endif /* GSURF_FRAMES_CONFIG_H */
