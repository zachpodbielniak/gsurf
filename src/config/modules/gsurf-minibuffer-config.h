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
 */

#ifndef GSURF_MINIBUFFER_CONFIG_H
#define GSURF_MINIBUFFER_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfMinibufferConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the minibuffer module (`modules.minibuffer:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfMinibufferConfig
{
	gboolean enabled;
} GsurfMinibufferConfig;

G_END_DECLS

#endif /* GSURF_MINIBUFFER_CONFIG_H */
