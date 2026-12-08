/*
 * gsurf-modal-config.h - Typed options of the modal module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.modal:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.modal.enabled = TRUE;
 */

#ifndef GSURF_MODAL_CONFIG_H
#define GSURF_MODAL_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfModalConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the modal module (`modules.modal:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfModalConfig
{
	gboolean enabled;
} GsurfModalConfig;

G_END_DECLS

#endif /* GSURF_MODAL_CONFIG_H */
