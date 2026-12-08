/*
 * gsurf-externalpipe-config.h - Typed options of the externalpipe module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.externalpipe:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.externalpipe.enabled = TRUE;
 */

#ifndef GSURF_EXTERNALPIPE_CONFIG_H
#define GSURF_EXTERNALPIPE_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfExternalpipeConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the externalpipe module (`modules.externalpipe:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfExternalpipeConfig
{
	gboolean enabled;
} GsurfExternalpipeConfig;

G_END_DECLS

#endif /* GSURF_EXTERNALPIPE_CONFIG_H */
