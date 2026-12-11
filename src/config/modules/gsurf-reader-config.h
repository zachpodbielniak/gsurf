/*
 * gsurf-reader-config.h - Typed options of the reader module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.reader:` section as a plain C struct, the module's member
 * of #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays
 * it; a C config assigns it:
 *
 *   GsurfReaderConfigTheme *paper;
 *
 *   config->modules.reader.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.reader.theme, "catppuccin-mocha");
 *   config->modules.reader.font_size = 21;
 *   config->modules.reader.line_height = 1.7;
 *   paper = gsurf_reader_config_theme_new("paper");
 *   paper->background = g_strdup("#fbfaf7");
 *   paper->foreground = g_strdup("#222222");
 *   paper->link = g_strdup("#0b62c4");
 *   g_ptr_array_add(config->modules.reader.themes, paper);
 *
 * Colours, fonts, the theme name, the ranges of the numbers and the
 * alignment are checked by the module's configure(), so a value set
 * from C is reported like one from YAML.
 *
 * See docs/reader.org.
 */

#ifndef GSURF_READER_CONFIG_H
#define GSURF_READER_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_READER_DEFAULT_FONT_FAMILY:
 *
 * The default body font of reader mode (`font_family`): a serif stack
 * that falls back to whatever serif face the system has.
 *
 * Since: 0.9.0
 */
#define GSURF_READER_DEFAULT_FONT_FAMILY \
	"Charter, 'Bitstream Charter', 'Iowan Old Style', 'Source Serif 4', 'Noto Serif', Georgia, 'DejaVu Serif', serif"

/**
 * GSURF_READER_DEFAULT_HEADING_FONT:
 *
 * The default heading font of reader mode (`heading_font`): a
 * sans-serif stack.
 *
 * Since: 0.9.0
 */
#define GSURF_READER_DEFAULT_HEADING_FONT \
	"Inter, 'Source Sans 3', 'Noto Sans', Cantarell, 'DejaVu Sans', sans-serif"

/**
 * GSURF_READER_DEFAULT_MONO_FONT:
 *
 * The default code font of reader mode (`mono_font`): a monospace stack.
 *
 * Since: 0.9.0
 */
#define GSURF_READER_DEFAULT_MONO_FONT \
	"'JetBrains Mono', 'Fira Code', 'Source Code Pro', 'Noto Sans Mono', 'DejaVu Sans Mono', monospace"

/**
 * GsurfReaderConfigTheme: (copy-func gsurf_reader_config_theme_copy) (free-func gsurf_reader_config_theme_free)
 * @name: (nullable): the theme's name, as `theme:` and reader-theme-next
 *   use it (the key of the `themes:` mapping in YAML)
 * @background: (nullable): page background (`background`)
 * @foreground: (nullable): body text (`foreground`)
 * @muted: (nullable): byline, captions, metadata, rules (`muted`)
 * @accent: (nullable): blockquote bar, list markers, highlights (`accent`)
 * @link: (nullable): links (`link`)
 * @code_background: (nullable): code blocks and inline code
 *   (`code_background`)
 * @selection: (nullable): selected text background (`selection`)
 * @heading: (nullable): title and headings (`heading`)
 * @quote: (nullable): blockquote text (`quote`)
 * @code_foreground: (nullable): inline code and kbd text
 *   (`code_foreground`; code blocks use @foreground)
 * @border: (nullable): rules, code block and table borders (`border`)
 *
 * One user-defined reader theme (an element of
 * `modules.reader.themes`). Every colour is a CSS colour string ("#1e1e2e",
 * "rgb(30 30 46)", "teal"). A member left %NULL is taken from the built-in
 * theme of the same name when the theme shadows one, otherwise from the
 * built-in `light` theme (so a theme may set only the colours it changes).
 *
 * Since: 0.9.0
 */
typedef struct _GsurfReaderConfigTheme
{
	gchar *name;
	gchar *background;
	gchar *foreground;
	gchar *muted;
	gchar *accent;
	gchar *link;
	gchar *code_background;
	gchar *selection;
	gchar *heading;
	gchar *quote;
	gchar *code_foreground;
	gchar *border;
} GsurfReaderConfigTheme;

/**
 * GsurfReaderConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @theme: (nullable): the theme reader mode starts in (`theme`, default
 *   "light"): a built-in (light, sepia, dark, catppuccin-latte,
 *   catppuccin-frappe, catppuccin-macchiato, catppuccin-mocha) or a
 *   name from @themes; an unknown name is reported and "light" used
 * @themes: (element-type GsurfReaderConfigTheme): user themes in order
 *   (`themes`, a mapping of name -> colours; default empty, never %NULL;
 *   frees its elements). A user theme named like a built-in replaces it
 * @font_family: (nullable): body font, a CSS font-family list
 *   (`font_family`, default a serif stack)
 * @heading_font: (nullable): heading font (`heading_font`, default a
 *   sans-serif stack)
 * @mono_font: (nullable): code font (`mono_font`, default a monospace
 *   stack)
 * @font_size: body text size in CSS pixels (`font_size`, default 20;
 *   clamped to 10-48 with a warning)
 * @line_height: body line height (`line_height`, default 1.6; clamped to
 *   1.0-3.0 with a warning)
 * @max_width: the measure, in `ch` (`max_width`, default 70; clamped to
 *   30-200 with a warning)
 * @text_align: (nullable): "left" or "justify" (`text_align`, default
 *   "left"; anything else is reported and "left" used)
 * @css: (nullable): extra CSS appended to the reader stylesheet (`css`,
 *   default none)
 * @css_file: (nullable): a CSS file appended after @css (`css_file`;
 *   "~/" and relative paths resolved; default none; an unreadable file
 *   is reported and skipped)
 *
 * The options of the reader module (`modules.reader:`).
 *
 * Since: 0.9.0
 */
typedef struct _GsurfReaderConfig
{
	gboolean   enabled;
	gchar     *theme;
	GPtrArray *themes;
	gchar     *font_family;
	gchar     *heading_font;
	gchar     *mono_font;
	gint       font_size;
	gdouble    line_height;
	gint       max_width;
	gchar     *text_align;
	gchar     *css;
	gchar     *css_file;
} GsurfReaderConfig;

/**
 * gsurf_reader_config_theme_new:
 * @name: (nullable): the theme's name
 *
 * Makes a theme for GsurfReaderConfig::themes with every colour unset;
 * set the colours it should change (owned strings) directly, then add it
 * to `config->modules.reader.themes`, which takes ownership.
 *
 * Returns: (transfer full): a new theme; free with
 *   gsurf_reader_config_theme_free()
 *
 * Since: 0.9.0
 */
GsurfReaderConfigTheme *gsurf_reader_config_theme_new  (const gchar *name);

/**
 * gsurf_reader_config_theme_copy:
 * @theme: a theme
 *
 * Returns: (transfer full): a deep copy of @theme
 *
 * Since: 0.9.0
 */
GsurfReaderConfigTheme *gsurf_reader_config_theme_copy (const GsurfReaderConfigTheme *theme);

/**
 * gsurf_reader_config_theme_free:
 * @theme: (nullable) (transfer full): a theme
 *
 * Frees a theme and every member.
 *
 * Since: 0.9.0
 */
void                    gsurf_reader_config_theme_free (GsurfReaderConfigTheme *theme);

G_END_DECLS

#endif /* GSURF_READER_CONFIG_H */
