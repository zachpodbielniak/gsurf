/*
 * gsurf-form-autofill-config.h - Typed options of the form_autofill module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.form_autofill:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.form_autofill.enabled = TRUE;
 */

#ifndef GSURF_FORM_AUTOFILL_CONFIG_H
#define GSURF_FORM_AUTOFILL_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfFormAutofillConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the form_autofill module (`modules.form_autofill:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFormAutofillConfig
{
	gboolean enabled;
} GsurfFormAutofillConfig;

G_END_DECLS

#endif /* GSURF_FORM_AUTOFILL_CONFIG_H */
