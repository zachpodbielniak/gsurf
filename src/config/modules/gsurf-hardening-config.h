/*
 * gsurf-hardening-config.h - Typed options of the hardening module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.hardening:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.hardening.enabled = TRUE;
 */

#ifndef GSURF_HARDENING_CONFIG_H
#define GSURF_HARDENING_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfHardeningConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the hardening module (`modules.hardening:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfHardeningConfig
{
	gboolean enabled;
} GsurfHardeningConfig;

G_END_DECLS

#endif /* GSURF_HARDENING_CONFIG_H */
