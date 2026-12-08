/*
 * gsurf-modal-config.c - The modal module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* --- insert_keys: a string list with the module's own YAML rules --- */

/*
 * insert_keys_load:
 * @field: the `gchar **` member
 * @node: a list of bare key names, or one name
 * @where: "modules.modal.insert_keys"
 *
 * Unlike a plain string list, the whole value is refused (reported,
 * the previous keys kept) when an entry is not a key name, rather than
 * the entry being skipped: a list with a hole would silently drop the
 * key the user meant. A YAML null or an empty name is the empty list.
 */
static void
insert_keys_load(gpointer field, YamlNode *node, const gchar *where)
{
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	YamlSequence *seq;
	guint i;

	(void)where;
	if (yaml_node_is_null(node)) {
		/* nothing: the empty list */
	} else if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR) {
		const gchar *one = yaml_node_get_scalar(node);

		if (one != NULL && *one != '\0')
			g_strv_builder_add(builder, one);
	} else if (yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE) {
		seq = yaml_node_get_sequence(node);
		for (i = 0; i < yaml_sequence_get_length(seq); i++) {
			YamlNode *e = yaml_sequence_get_element(seq, i);
			const gchar *key = (e != NULL && !yaml_node_is_null(e) &&
			                    yaml_node_get_node_type(e) == YAML_NODE_SCALAR)
				? yaml_node_get_scalar(e) : NULL;

			if (key == NULL || *key == '\0') {
				g_warning("modal.insert_keys: entry %u is not a key name; keeping %s",
					i, "the previous keys");
				return;
			}
			g_strv_builder_add(builder, key);
		}
	} else {
		g_warning("modal.insert_keys must be a list of key names; keeping the previous keys");
		return;
	}
	g_strfreev(*(gchar ***)field);
	*(gchar ***)field = g_strv_builder_end(builder);
}

static void
insert_keys_clear(gpointer field)
{
	g_clear_pointer((gchar ***)field, g_strfreev);
}

static JsonNode *
insert_keys_to_json(gconstpointer field)
{
	return gsurf_config_json_strv((const gchar * const *)*(gchar ** const *)field);
}

static void
insert_keys_copy(gpointer dest, gconstpointer src)
{
	*(gchar ***)dest = g_strdupv(*(gchar ** const *)src);
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, STRING, "start_mode",       start_mode),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfModalConfig, "insert_keys",       insert_keys,
		insert_keys_load, insert_keys_clear, insert_keys_to_json, insert_keys_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, BOOL,   "normal_keys",      normal_keys),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, INT,    "scroll_step",      scroll_step),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, STRING, "hint_key",         hint_key),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, STRING, "hint_key_newview", hint_key_newview),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, STRING, "hint_chars",       hint_chars),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, STRING, "hint_bg",          hint_bg),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, STRING, "hint_fg",          hint_fg),
	GSURF_CONFIG_FIELD_ROW(GsurfModalConfig, INT,    "hint_font_size",   hint_font_size),
	GSURF_CONFIG_FIELD_END
};

/* The defaults the module used when a key was absent. */
static void
modal_config_init(gpointer data)
{
	static const gchar *const insert_keys[] = { "i", "a", NULL };
	GsurfModalConfig *config = data;

	config->enabled = FALSE;
	config->start_mode = g_strdup("normal");
	config->insert_keys = g_strdupv((gchar **)insert_keys);
	config->normal_keys = TRUE;
	config->scroll_step = 40;
	config->hint_key = g_strdup("f");
	config->hint_key_newview = g_strdup("F");
	config->hint_chars = g_strdup("asdfghjkl");
	config->hint_bg = g_strdup("#ffd700");
	config->hint_fg = g_strdup("#000000");
	config->hint_font_size = 11;
}

const GsurfModuleConfigClass gsurf_modal_config_class = {
	.name = "modal",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, modal),
	.size = sizeof(GsurfModalConfig),
	.fields = fields,
	.init = modal_config_init,
};
