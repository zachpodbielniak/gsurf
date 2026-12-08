/*
 * gsurf-form-autofill-config.c - The form_autofill module's options: defaults and fields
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

const GsurfModuleConfigClass gsurf_form_autofill_config_class = {
	.name = "form_autofill",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, form_autofill),
	.size = sizeof(GsurfFormAutofillConfig),
	.fields = fields,
	.legacy = TRUE,          /* the module still reads its YAML node itself */
};
