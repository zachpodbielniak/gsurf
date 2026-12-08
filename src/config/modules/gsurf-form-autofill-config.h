/*
 * gsurf-form-autofill-config.h - Typed options of the form_autofill module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.form_autofill:` section as a plain C struct, the module's
 * member of #GsurfModuleConfigs (GsurfConfig::modules). A YAML config
 * overlays it; a C config assigns it:
 *
 *   GsurfFormAutofillConfigProfile *home;
 *
 *   config->modules.form_autofill.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.form_autofill.key_fill, "Ctrl+Alt+a");
 *   GSURF_CONFIG_SET_STRV(config->modules.form_autofill.exclude,
 *       ((const gchar *[]){ "(^|\\.)paypal\\.com$", NULL }));
 *   home = gsurf_form_autofill_config_profile_new("home");
 *   GSURF_CONFIG_SET_STRING(home->email, "zach@example.org");
 *   g_ptr_array_add(config->modules.form_autofill.profiles, home);
 *
 * Only the options live here. The profiles kept in the private profile
 * file (`file`, chmod 600) are data the module reads itself; the inline
 * `profiles:` are an option, without card data (cc_*), which is refused
 * in the config. Values are checked (e-mail, telephone, country, ...)
 * when the module is configured, so a C config is checked like YAML.
 * See docs/form-autofill.org, "Configuration".
 */

#ifndef GSURF_FORM_AUTOFILL_CONFIG_H
#define GSURF_FORM_AUTOFILL_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfFormAutofillConfigProfile: (copy-func gsurf_form_autofill_config_profile_copy) (free-func gsurf_form_autofill_config_profile_free)
 * @label: (nullable): the name the picker shows (`label`; a profile
 *   without one is reported and ignored)
 * @given_name: (nullable): `given_name`
 * @family_name: (nullable): `family_name`
 * @email: (nullable): `email`
 * @tel: (nullable): `tel`
 * @organization: (nullable): `organization`
 * @street: (nullable) (array zero-terminated=1): one to three address
 *   lines (`street`, a string or a list of strings)
 * @city: (nullable): `city`
 * @region: (nullable): `region`
 * @postal_code: (nullable): `postal_code`
 * @country: (nullable): `country`, an ISO 3166-1 alpha-2 code
 *
 * One inline `profiles:` entry of the form_autofill module. %NULL means
 * the field is not set. There are no card fields: card data is read only
 * from the private profile file.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFormAutofillConfigProfile
{
	gchar  *label;
	gchar  *given_name;
	gchar  *family_name;
	gchar  *email;
	gchar  *tel;
	gchar  *organization;
	gchar **street;
	gchar  *city;
	gchar  *region;
	gchar  *postal_code;
	gchar  *country;
} GsurfFormAutofillConfigProfile;

/**
 * gsurf_form_autofill_config_profile_new:
 * @label: (nullable): the profile's label
 *
 * Makes an inline profile with only a label, for
 * config->modules.form_autofill.profiles. Set its fields with
 * GSURF_CONFIG_SET_STRING() / GSURF_CONFIG_SET_STRV().
 *
 * Returns: (transfer full): a new profile; free with
 *   gsurf_form_autofill_config_profile_free()
 *
 * Since: 0.8.0
 */
GsurfFormAutofillConfigProfile *gsurf_form_autofill_config_profile_new  (const gchar *label);

/**
 * gsurf_form_autofill_config_profile_copy:
 * @profile: a profile
 *
 * Returns: (transfer full): a deep copy of @profile
 *
 * Since: 0.8.0
 */
GsurfFormAutofillConfigProfile *gsurf_form_autofill_config_profile_copy (const GsurfFormAutofillConfigProfile *profile);

/**
 * gsurf_form_autofill_config_profile_free:
 * @profile: (nullable) (transfer full): a profile
 *
 * Frees @profile, overwriting its values first (they are personal data).
 *
 * Since: 0.8.0
 */
void                            gsurf_form_autofill_config_profile_free (GsurfFormAutofillConfigProfile *profile);

/**
 * GsurfFormAutofillConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @file: (nullable): the private profile file (`file`; %NULL: the
 *   default, `$XDG_CONFIG_HOME/gsurf/autofill.yaml`, optional; "" turns
 *   the file off; a path set here must exist; `~/` is expanded)
 * @suggest_on_focus: list the profile labels when a recognised field
 *   gets focus (`suggest_on_focus`, default %TRUE)
 * @key_fill: (nullable): the fill key, with Ctrl, Alt or Super
 *   (`key_fill`, default "Ctrl+Alt+f"; %NULL or "" removes the key)
 * @exclude: (nullable) (array zero-terminated=1): regular expressions
 *   for top-level hosts where autofill does nothing (`exclude`, default
 *   empty; one bad pattern turns autofill off on every host)
 * @exclude_invalid: set by the YAML loader when `exclude` was not a list
 *   of patterns (a mapping, or list items that are not text): the module
 *   then fails closed, autofill off on every host, as for a bad pattern.
 *   Not a YAML key; a C config leaves it %FALSE
 * @profiles: (element-type GsurfFormAutofillConfigProfile): inline
 *   profiles, merged over the file's by label (`profiles`, default
 *   empty; never %NULL from YAML; frees its entries)
 *
 * The options of the form_autofill module (`modules.form_autofill:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfFormAutofillConfig
{
	gboolean    enabled;
	gchar      *file;
	gboolean    suggest_on_focus;
	gchar      *key_fill;
	gchar     **exclude;
	gboolean    exclude_invalid;
	GPtrArray  *profiles;
} GsurfFormAutofillConfig;

G_END_DECLS

#endif /* GSURF_FORM_AUTOFILL_CONFIG_H */
