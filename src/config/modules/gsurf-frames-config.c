/*
 * gsurf-frames-config.c - The frames module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_END
};

const GsurfModuleConfigClass gsurf_frames_config_class = {
	.name = "frames",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, frames),
	.size = sizeof(GsurfFramesConfig),
	.fields = fields,
	.legacy = TRUE,          /* the module still reads its YAML node itself */
};
