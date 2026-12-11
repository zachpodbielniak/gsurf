/*
 * gsurf-reader-config.c - The reader module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every scalar is a generic field; `themes` (a YAML mapping of theme name
 * -> mapping of colours) is a CUSTOM field kept as an ordered list of
 * #GsurfReaderConfigTheme, so reader-theme-next cycles user themes in the
 * order the file lists them. The loader checks shapes only (a theme that
 * is not a mapping, a colour that is not a scalar, an unknown colour
 * key); colour values, the theme name, ranges and the alignment are the
 * module's configure() to report, for C configs too.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

/* ===================================================================
 * Themes
 * =================================================================== */

/* The colour keys of a theme, in the order JSON and the docs list them,
 * with their member in the struct. */
static const struct {
	const gchar *key;
	gsize        offset;
} theme_keys[] = {
	{ "background",      G_STRUCT_OFFSET(GsurfReaderConfigTheme, background) },
	{ "foreground",      G_STRUCT_OFFSET(GsurfReaderConfigTheme, foreground) },
	{ "muted",           G_STRUCT_OFFSET(GsurfReaderConfigTheme, muted) },
	{ "accent",          G_STRUCT_OFFSET(GsurfReaderConfigTheme, accent) },
	{ "link",            G_STRUCT_OFFSET(GsurfReaderConfigTheme, link) },
	{ "code_background", G_STRUCT_OFFSET(GsurfReaderConfigTheme, code_background) },
	{ "selection",       G_STRUCT_OFFSET(GsurfReaderConfigTheme, selection) },
	{ "heading",         G_STRUCT_OFFSET(GsurfReaderConfigTheme, heading) },
	{ "quote",           G_STRUCT_OFFSET(GsurfReaderConfigTheme, quote) },
	{ "code_foreground", G_STRUCT_OFFSET(GsurfReaderConfigTheme, code_foreground) },
	{ "border",          G_STRUCT_OFFSET(GsurfReaderConfigTheme, border) },
};

#define THEME_MEMBER(theme, i) \
	((gchar **)((guint8 *)(theme) + theme_keys[(i)].offset))
#define THEME_CMEMBER(theme, i) \
	((gchar * const *)((const guint8 *)(theme) + theme_keys[(i)].offset))

GsurfReaderConfigTheme *
gsurf_reader_config_theme_new(const gchar *name)
{
	GsurfReaderConfigTheme *theme = g_new0(GsurfReaderConfigTheme, 1);

	/* Every colour starts unset: it inherits (see the header). */
	theme->name = g_strdup(name);
	return theme;
}

GsurfReaderConfigTheme *
gsurf_reader_config_theme_copy(const GsurfReaderConfigTheme *theme)
{
	GsurfReaderConfigTheme *copy;
	guint i;

	g_return_val_if_fail(theme != NULL, NULL);
	copy = gsurf_reader_config_theme_new(theme->name);
	for (i = 0; i < G_N_ELEMENTS(theme_keys); i++)
		*THEME_MEMBER(copy, i) = g_strdup(*THEME_CMEMBER(theme, i));
	return copy;
}

void
gsurf_reader_config_theme_free(GsurfReaderConfigTheme *theme)
{
	guint i;

	if (theme == NULL)
		return;
	for (i = 0; i < G_N_ELEMENTS(theme_keys); i++)
		g_free(*THEME_MEMBER(theme, i));
	g_free(theme->name);
	g_free(theme);
}

static GPtrArray *
themes_new(void)
{
	return g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_reader_config_theme_free);
}

/* ===================================================================
 * The `themes` field
 * =================================================================== */

/*
 * theme_load:
 * @name: the theme's name (its key in `themes:`)
 * @mapping: its colours
 * @where: "modules.reader.themes.<name>"
 *
 * Reads one theme. A colour that is not a scalar, and a key that is no
 * colour, are reported and dropped; the rest of the theme is kept. A
 * null colour stays unset (it inherits).
 *
 * Returns: (transfer full): the theme
 */
static GsurfReaderConfigTheme *
theme_load(const gchar *name, YamlMapping *mapping, const gchar *where)
{
	GsurfReaderConfigTheme *theme = gsurf_reader_config_theme_new(name);
	guint i, j, n = yaml_mapping_get_size(mapping);

	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(mapping, i);
		YamlNode *value = yaml_mapping_get_value(mapping, i);
		g_autofree gchar *key_where = g_strdup_printf("%s.%s", where, key);
		gboolean known = FALSE;

		for (j = 0; j < G_N_ELEMENTS(theme_keys); j++) {
			gboolean is_null = FALSE;
			const gchar *text;

			if (g_strcmp0(key, theme_keys[j].key) != 0)
				continue;
			known = TRUE;

			/* A scalar is taken as the colour's text; null unsets it;
			 * anything else is reported and the colour left unset. */
			text = gsurf_config_node_scalar(value, key_where, &is_null);
			if (text == NULL && !is_null)
				break;
			g_free(*THEME_MEMBER(theme, j));
			*THEME_MEMBER(theme, j) = (text != NULL && *text != '\0') ? g_strdup(text) : NULL;
			break;
		}
		if (!known)
			g_warning("gsurf: config: %s: unknown colour '%s' (expected background, "
				"foreground, muted, accent, link, code_background, selection, heading, "
				"quote, code_foreground or border); ignored", where, key);
	}
	return theme;
}

/*
 * themes_load:
 * @field: the `themes` member (GPtrArray **)
 * @node: its YAML value
 * @where: "modules.reader.themes"
 *
 * A mapping of name -> colours replaces the whole list, keeping the
 * file's order; null empties it. A theme that is not a mapping, or has
 * an empty name, is reported and skipped; a value that is not a mapping
 * at all is reported and the old list kept.
 */
static void
themes_load(gpointer field, YamlNode *node, const gchar *where)
{
	GPtrArray **themes = field;
	g_autoptr(GPtrArray) loaded = themes_new();
	YamlMapping *mapping;
	guint i, n;

	/* 1. null is the empty list; anything but a mapping is an error. */
	if (node != NULL && !yaml_node_is_null(node)) {
		if (yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			g_warning("gsurf: config: %s: expected a mapping of theme name -> colours; "
				"ignored", where);
			return;
		}
		mapping = yaml_node_get_mapping(node);
		n = yaml_mapping_get_size(mapping);

		/* 2. One theme per member, in the file's order. */
		for (i = 0; i < n; i++) {
			const gchar *name = yaml_mapping_get_key(mapping, i);
			YamlNode *value = yaml_mapping_get_value(mapping, i);
			g_autofree gchar *theme_where = g_strdup_printf("%s.%s", where,
				name != NULL ? name : "");

			if (name == NULL || *name == '\0') {
				g_warning("gsurf: config: %s: a theme needs a name; skipped", where);
				continue;
			}
			if (value == NULL || yaml_node_get_node_type(value) != YAML_NODE_MAPPING) {
				g_warning("gsurf: config: %s: expected a mapping of colours; skipped",
					theme_where);
				continue;
			}
			g_ptr_array_add(loaded, theme_load(name, yaml_node_get_mapping(value),
				theme_where));
		}
	}

	/* 3. Replace the list as a whole. */
	if (*themes != NULL)
		g_ptr_array_unref(*themes);
	*themes = g_steal_pointer(&loaded);
}

static void
themes_clear(gpointer field)
{
	g_clear_pointer((GPtrArray **)field, g_ptr_array_unref);
}

static void
themes_copy(gpointer dest, gconstpointer src)
{
	GPtrArray *from = *(GPtrArray * const *)src;
	GPtrArray *to = themes_new();
	guint i;

	for (i = 0; from != NULL && i < from->len; i++)
		g_ptr_array_add(to, gsurf_reader_config_theme_copy(g_ptr_array_index(from, i)));
	*(GPtrArray **)dest = to;
}

/* The list as YAML writes it: an object of name -> the colours it sets.
 * A theme without a name (possible from C only) is left out; a later
 * theme of the same name wins, as it does in the module. */
static JsonNode *
themes_to_json(gconstpointer field)
{
	GPtrArray *themes = *(GPtrArray * const *)field;
	JsonObject *object = json_object_new();
	JsonNode *node = json_node_new(JSON_NODE_OBJECT);
	guint i, j;

	for (i = 0; themes != NULL && i < themes->len; i++) {
		const GsurfReaderConfigTheme *theme = g_ptr_array_index(themes, i);
		JsonObject *colours;

		if (theme->name == NULL || *theme->name == '\0')
			continue;
		colours = json_object_new();
		for (j = 0; j < G_N_ELEMENTS(theme_keys); j++) {
			const gchar *value = *THEME_CMEMBER(theme, j);

			if (value != NULL)
				json_object_set_string_member(colours, theme_keys[j].key, value);
		}
		json_object_set_object_member(object, theme->name, colours);
	}
	json_node_take_object(node, object);
	return node;
}

/* ===================================================================
 * The struct
 * =================================================================== */

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "theme",        theme),
	GSURF_CONFIG_FIELD_CUSTOM_ROW(GsurfReaderConfig, "themes", themes,
		themes_load, themes_clear, themes_to_json, themes_copy),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "font_family",  font_family),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "heading_font", heading_font),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "mono_font",    mono_font),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, INT,    "font_size",    font_size),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, DOUBLE, "line_height",  line_height),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, INT,    "max_width",    max_width),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "text_align",   text_align),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "css",          css),
	GSURF_CONFIG_FIELD_ROW(GsurfReaderConfig, STRING, "css_file",     css_file),
	GSURF_CONFIG_FIELD_END
};

/* The defaults (docs/reader.org): the light theme, a serif body with
 * sans-serif headings, 20px text at 1.6 on a 70ch measure, no extra CSS. */
static void
reader_config_init(gpointer data)
{
	GsurfReaderConfig *config = data;

	config->enabled = FALSE;
	config->theme = g_strdup("light");
	config->themes = themes_new();
	config->font_family = g_strdup(GSURF_READER_DEFAULT_FONT_FAMILY);
	config->heading_font = g_strdup(GSURF_READER_DEFAULT_HEADING_FONT);
	config->mono_font = g_strdup(GSURF_READER_DEFAULT_MONO_FONT);
	config->font_size = 20;
	config->line_height = 1.6;
	config->max_width = 70;
	config->text_align = g_strdup("left");
	config->css = NULL;
	config->css_file = NULL;
}

const GsurfModuleConfigClass gsurf_reader_config_class = {
	.name = "reader",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, reader),
	.size = sizeof(GsurfReaderConfig),
	.fields = fields,
	.init = reader_config_init,
};
