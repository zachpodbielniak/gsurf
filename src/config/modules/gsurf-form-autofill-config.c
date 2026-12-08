/*
 * gsurf-form-autofill-config.c - The form_autofill module's options:
 * defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The inline `profiles:` hold personal data: no warning here ever
 * contains a value, only the profile's position and the key.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

#include <string.h>

/* ===================================================================
 * Inline profiles
 * =================================================================== */

/* The keys of a profile with a single text value, in YAML order. */
static const struct {
	const gchar *key;
	gsize        offset;
} TEXT_KEYS[] = {
	{ "label",        G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, label) },
	{ "given_name",   G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, given_name) },
	{ "family_name",  G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, family_name) },
	{ "email",        G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, email) },
	{ "tel",          G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, tel) },
	{ "organization", G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, organization) },
	{ "city",         G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, city) },
	{ "region",       G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, region) },
	{ "postal_code",  G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, postal_code) },
	{ "country",      G_STRUCT_OFFSET(GsurfFormAutofillConfigProfile, country) },
};

#define TEXT_MEMBER(profile, i) \
	((gchar **)((guint8 *)(profile) + TEXT_KEYS[i].offset))
#define TEXT_CMEMBER(profile, i) \
	((gchar * const *)((const guint8 *)(profile) + TEXT_KEYS[i].offset))

/* Card keys: only the private profile file may hold them. */
static const gchar *const CARD_KEYS[] = { "cc_name", "cc_number", "cc_exp", NULL };

/* Overwrite, then free: the values are personal data. */
static void
scrub_free(gchar *text)
{
	if (text != NULL)
		memset(text, 0, strlen(text));
	g_free(text);
}

GsurfFormAutofillConfigProfile *
gsurf_form_autofill_config_profile_new(const gchar *label)
{
	GsurfFormAutofillConfigProfile *profile = g_new0(GsurfFormAutofillConfigProfile, 1);

	profile->label = g_strdup(label);
	return profile;
}

GsurfFormAutofillConfigProfile *
gsurf_form_autofill_config_profile_copy(const GsurfFormAutofillConfigProfile *profile)
{
	GsurfFormAutofillConfigProfile *copy;
	guint i;

	g_return_val_if_fail(profile != NULL, NULL);

	copy = g_new0(GsurfFormAutofillConfigProfile, 1);
	for (i = 0; i < G_N_ELEMENTS(TEXT_KEYS); i++)
		*TEXT_MEMBER(copy, i) = g_strdup(*TEXT_CMEMBER(profile, i));
	copy->street = g_strdupv(profile->street);
	return copy;
}

void
gsurf_form_autofill_config_profile_free(GsurfFormAutofillConfigProfile *profile)
{
	guint i;

	if (profile == NULL)
		return;
	for (i = 0; i < G_N_ELEMENTS(TEXT_KEYS); i++)
		scrub_free(*TEXT_MEMBER(profile, i));
	for (i = 0; profile->street != NULL && profile->street[i] != NULL; i++)
		scrub_free(profile->street[i]);
	g_free(profile->street);
	g_free(profile);
}

static GPtrArray *
profiles_new(void)
{
	return g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_form_autofill_config_profile_free);
}

/* `street`: one string or a list of strings; FALSE (reported) otherwise.
 * How many lines (one to three) and their text are the module's check. */
static gboolean
street_from_node(YamlNode *value, const gchar *where, guint index, gchar ***out)
{
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	YamlSequence *seq;
	guint i, n;

	if (yaml_node_get_node_type(value) == YAML_NODE_SCALAR) {
		g_strv_builder_add(builder, yaml_node_get_scalar(value));
		*out = g_strv_builder_end(builder);
		return TRUE;
	}
	if (yaml_node_get_node_type(value) == YAML_NODE_SEQUENCE) {
		seq = yaml_node_get_sequence(value);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			YamlNode *line = yaml_sequence_get_element(seq, i);

			if (line == NULL || yaml_node_get_node_type(line) != YAML_NODE_SCALAR)
				break;
			g_strv_builder_add(builder, yaml_node_get_scalar(line));
		}
		if (i == n) {
			*out = g_strv_builder_end(builder);
			return TRUE;
		}
	}
	g_warning("gsurf: config: %s: profile %u: street must be a string or a list of "
		"strings; ignoring it", where, index + 1);
	return FALSE;
}

/*
 * One inline profile from a YAML mapping, or NULL (reported) when the
 * element is not a mapping. Unknown keys and values that are not text
 * are reported and skipped; card keys are refused (*saw_card set) and
 * cc_csc is never stored.
 */
static GsurfFormAutofillConfigProfile *
profile_from_node(YamlNode *node, const gchar *where, guint index, gboolean *saw_card)
{
	GsurfFormAutofillConfigProfile *profile;
	YamlMapping *mapping;
	guint i, j, n;

	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		g_warning("gsurf: config: %s: profile %u is not a mapping; ignoring it",
			where, index + 1);
		return NULL;
	}
	mapping = yaml_node_get_mapping(node);
	profile = gsurf_form_autofill_config_profile_new(NULL);
	n = yaml_mapping_get_size(mapping);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		gboolean known = FALSE;

		/* 1. A text key: a scalar (null: unset). */
		for (j = 0; j < G_N_ELEMENTS(TEXT_KEYS); j++) {
			if (g_strcmp0(TEXT_KEYS[j].key, key) != 0)
				continue;
			known = TRUE;
			if (value == NULL || yaml_node_is_null(value)) {
				g_clear_pointer(TEXT_MEMBER(profile, j), scrub_free);
			} else if (yaml_node_get_node_type(value) != YAML_NODE_SCALAR) {
				g_warning("gsurf: config: %s: profile %u: %s must be a string; "
					"ignoring it", where, index + 1, key);
			} else {
				scrub_free(*TEXT_MEMBER(profile, j));
				*TEXT_MEMBER(profile, j) = g_strdup(yaml_node_get_scalar(value));
			}
			break;
		}
		if (known)
			continue;

		/* 2. street, card data, cc_csc, anything else. */
		if (g_strcmp0(key, "street") == 0) {
			gchar **street = NULL;

			if (value == NULL || yaml_node_is_null(value)) {
				g_clear_pointer(&profile->street, g_strfreev);
			} else if (street_from_node(value, where, index, &street)) {
				g_strfreev(profile->street);
				profile->street = street;
			}
		} else if (g_strv_contains(CARD_KEYS, key)) {
			*saw_card = TRUE;
		} else if (g_strcmp0(key, "cc_csc") == 0) {
			g_warning("gsurf: config: %s: profile %u: cc_csc is never stored or filled "
				"(the card security code must not be kept); ignoring it",
				where, index + 1);
		} else {
			g_warning("gsurf: config: %s: profile %u: unknown key '%s'; ignoring it",
				where, index + 1, key);
		}
	}
	return profile;
}

/* `profiles:` replaces the whole list; null empties it. */
static void
profiles_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **member = field;
	g_autoptr(GPtrArray) profiles = profiles_new();
	gboolean saw_card = FALSE;
	YamlSequence *seq;
	guint i, n;

	if (node != NULL && !yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_SEQUENCE) {
			g_warning("gsurf: config: %s: profiles must be a list; ignoring them", where);
			return;
		}
		seq = yaml_node_get_sequence(node);
		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			GsurfFormAutofillConfigProfile *profile = profile_from_node(
				yaml_sequence_get_element(seq, i), where, i, &saw_card);

			if (profile != NULL)
				g_ptr_array_add(profiles, profile);
		}
	}
	if (saw_card)
		g_warning("gsurf: config: %s: card data (cc_*) is only read from the private "
			"profile file (form_autofill.file); ignoring it", where);
	if (*member != NULL)
		g_ptr_array_unref(*member);
	*member = g_steal_pointer(&profiles);
}

static void
profiles_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

static void
profiles_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = profiles_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, gsurf_form_autofill_config_profile_copy(
			g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* Every profile as a mapping of the fields it sets (street as a list). */
static JsonNode *
profiles_to_json(gconstpointer field)
{
	GPtrArray *profiles = *(GPtrArray * const *)field;
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i, j;

	for (i = 0; profiles != NULL && i < profiles->len; i++) {
		const GsurfFormAutofillConfigProfile *profile = g_ptr_array_index(profiles, i);
		JsonObject *object = json_object_new();

		for (j = 0; j < G_N_ELEMENTS(TEXT_KEYS); j++) {
			const gchar *text = *TEXT_CMEMBER(profile, j);

			if (text != NULL)
				json_object_set_string_member(object, TEXT_KEYS[j].key, text);
		}
		if (profile->street != NULL)
			json_object_set_member(object, "street",
				gsurf_config_json_strv((const gchar * const *)profile->street));
		json_array_add_object_element(array, object);
	}
	json_node_take_array(node, array);
	return node;
}

/* ===================================================================
 * exclude: a list of patterns that fails closed
 * =================================================================== */

/* The struct an `exclude` member belongs to. */
#define CONFIG_OF_EXCLUDE(member) \
	((GsurfFormAutofillConfig *)((guint8 *)(member) - G_STRUCT_OFFSET(GsurfFormAutofillConfig, exclude)))

/* A list (or one pattern) replaces the patterns. Any other shape, or a
 * list item that is not text, is reported and marks the struct
 * exclude_invalid: the module then disables autofill everywhere rather
 * than ignore an exclusion the user wrote (fail closed, like a bad
 * pattern). */
static void
exclude_load(gpointer field, YamlNode *node, const gchar *where)
{
	GsurfFormAutofillConfig *config = CONFIG_OF_EXCLUDE(field);
	gchar **patterns = NULL;
	gboolean ok = TRUE;
	guint i, n;

	if (yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE) {
		YamlSequence *seq = yaml_node_get_sequence(node);

		n = yaml_sequence_get_length(seq);
		for (i = 0; i < n; i++) {
			YamlNode *item = yaml_sequence_get_element(seq, i);

			if (item == NULL || yaml_node_get_node_type(item) != YAML_NODE_SCALAR)
				ok = FALSE;
		}
	} else if (yaml_node_get_node_type(node) == YAML_NODE_MAPPING) {
		ok = FALSE;
	}
	if (!ok || !gsurf_config_node_strv(node, where, &patterns)) {
		g_warning("gsurf: config: %s: expected a list of host patterns; autofill is "
			"disabled on every host until this is fixed", where);
		g_strfreev(patterns);
		config->exclude_invalid = TRUE;
		return;
	}
	g_strfreev(config->exclude);
	config->exclude = patterns != NULL ? patterns : g_new0(gchar *, 1);
	config->exclude_invalid = FALSE;
}

static void
exclude_clear(gpointer field)
{
	g_clear_pointer((gchar ***)field, g_strfreev);
	CONFIG_OF_EXCLUDE(field)->exclude_invalid = FALSE;
}

static JsonNode *
exclude_to_json(gconstpointer field)
{
	return gsurf_config_json_strv((const gchar * const *)*(gchar ** const *)field);
}

static void
exclude_copy(gpointer dest, gconstpointer src)
{
	*(gchar ***)dest = g_strdupv(*(gchar ** const *)src);
	CONFIG_OF_EXCLUDE(dest)->exclude_invalid =
		CONFIG_OF_EXCLUDE((gpointer)src)->exclude_invalid;
}

/* ===================================================================
 * The struct
 * =================================================================== */

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfFormAutofillConfig, STRING, "file",             file),
	GSURF_CONFIG_FIELD_ROW(GsurfFormAutofillConfig, BOOL,   "suggest_on_focus", suggest_on_focus),
	GSURF_CONFIG_FIELD_ROW(GsurfFormAutofillConfig, STRING, "key_fill",         key_fill),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfFormAutofillConfig, "exclude", exclude,
		exclude_load, exclude_clear, exclude_to_json, exclude_copy),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfFormAutofillConfig, "profiles", profiles,
		profiles_load, profiles_clear, profiles_to_json, profiles_copy),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: what the module used when a key was absent. `exclude`
 * is empty (not NULL), as a YAML `[]` loads it. */
static void
form_autofill_config_init(gpointer data)
{
	GsurfFormAutofillConfig *config = data;

	config->enabled = FALSE;
	config->file = NULL;
	config->suggest_on_focus = TRUE;
	config->key_fill = g_strdup("Ctrl+Alt+f");
	config->exclude = g_new0(gchar *, 1);
	config->profiles = profiles_new();
}

const GsurfModuleConfigClass gsurf_form_autofill_config_class = {
	.name = "form_autofill",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, form_autofill),
	.size = sizeof(GsurfFormAutofillConfig),
	.fields = fields,
	.init = form_autofill_config_init,
};
