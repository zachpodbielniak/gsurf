/*
 * gsurf-cert-manager-config.c - The cert_manager module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfCertManagerConfig, STRMAP, "pins", pins),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: off, no exceptions. */
static void
cert_manager_config_init(gpointer data)
{
	GsurfCertManagerConfig *config = data;

	config->enabled = FALSE;
	config->pins = gsurf_config_strmap_new();
}

const GsurfModuleConfigClass gsurf_cert_manager_config_class = {
	.name = "cert_manager",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, cert_manager),
	.size = sizeof(GsurfCertManagerConfig),
	.fields = fields,
	.init = cert_manager_config_init,
};
