/*
 * gsurf-reader-module.c - Themeable reader mode
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Reader mode in the style of Firefox's: the vendored Mozilla
 * Readability (vendor/, Apache-2.0) extracts the article from a clone of
 * the page, and the page engine (js/reader.js) swaps the document for a
 * clean, themed article page in place, without navigating: the URL stays,
 * links and images keep working. Toggling again reloads the original.
 *
 * Commands (registered while the module is active; the lead's keymap
 * profiles bind them):
 *   - reader-toggle       the active view in or out of reader mode
 *   - reader-theme-next   the next theme (built-ins, then user themes),
 *                         applied live to every view in reader mode and
 *                         kept for the session (never written to config)
 *
 * Per-site settings (since 0.11.0, #GsurfSiteSettings): a site with
 * `reader: true` opens in reader mode by itself once each page has
 * loaded (until the user leaves reader mode on that site in the tab),
 * and `reader_theme` picks the theme of that site's reader pages.
 *
 * Every theme is a set of CSS custom properties (--reader-bg,
 * --reader-fg, ...), so a theme change rewrites one small rule. The
 * built-in themes are light, sepia, dark and the four Catppuccin
 * flavours; `themes:` adds or shadows themes. See docs/reader.org.
 */

#define G_LOG_DOMAIN "gsurf-reader"

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <json-glib/json-glib.h>
#include <string.h>

#include "gsurf-reader-resources.h"

/* The isolated script world the engine and Readability run in. */
#define GSURF_READER_WORLD               "gsurf-reader"
/* Keep in step with READABILITY_VERSION in the module Makefile. */
#define GSURF_READER_READABILITY_VERSION "0.6.0"

#define GSURF_READER_RES_ENGINE          "/org/gsurf/reader/reader.js"
#define GSURF_READER_RES_READABILITY     "/org/gsurf/reader/Readability.js"
#define GSURF_READER_RES_READERABLE      "/org/gsurf/reader/Readability-readerable.js"

#define GSURF_READER_CMD_TOGGLE          "reader-toggle"
#define GSURF_READER_CMD_THEME_NEXT      "reader-theme-next"

/* Object data on a view: the site the user left reader mode on, so the
 * automatic reader mode (`reader: true`) leaves it alone there. */
#define GSURF_READER_LEFT_SITE           "gsurf-reader-left-site"

/* The theme every unknown or missing name falls back to. */
#define GSURF_READER_FALLBACK_THEME      "light"

/* Typography ranges (values outside are clamped with a warning). */
#define GSURF_READER_FONT_SIZE_MIN       10
#define GSURF_READER_FONT_SIZE_MAX       48
#define GSURF_READER_LINE_HEIGHT_MIN     1.0
#define GSURF_READER_LINE_HEIGHT_MAX     3.0
#define GSURF_READER_MAX_WIDTH_MIN       30
#define GSURF_READER_MAX_WIDTH_MAX       200

/* The longest colour or font value taken (a sanity bound). */
#define GSURF_READER_VALUE_MAX           256

/* ------------------------------------------------------------------ */
/* Themes                                                              */
/* ------------------------------------------------------------------ */

/* The colours of a theme, in the order of colour_keys[]. */
#define N_COLOURS 11

/* The YAML/JSON key of each colour (as GsurfReaderConfigTheme's
 * members), with its member offset there. */
static const struct {
	const gchar *key;
	gsize        offset;
} colour_keys[N_COLOURS] = {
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

#define CONFIG_COLOUR(theme, i) \
	(*(gchar * const *)((const guint8 *)(theme) + colour_keys[(i)].offset))

/*
 * The built-in themes, in cycle order. Catppuccin values are the
 * official palette (github.com/catppuccin/palette): background = base,
 * foreground = text, muted = subtext0, accent = mauve, link = blue,
 * code_background = mantle, selection = surface1, heading = lavender,
 * quote = subtext1, code_foreground = peach, border = surface0. Latte's
 * lavender is too light for headings on its base (about 3:1), so Latte
 * headings use text.
 */
static const struct {
	const gchar *name;
	const gchar *colours[N_COLOURS];
} builtin_themes[] = {
	{ "light", {
		"#fdfdfc", "#1f2328", "#656d76", "#8250df", "#0969da", "#f3f4f6",
		"#cde4ff", "#111418", "#3d444d", "#1f2328", "#d8dee4" } },
	{ "sepia", {
		"#f4ecd8", "#5b4636", "#8a7560", "#b4531f", "#9c4a18", "#ebe0c6",
		"#e3cfa5", "#47352a", "#6b5442", "#5b4636", "#dccdaa" } },
	{ "dark", {
		"#1c1b22", "#e3e3e6", "#9a9aa2", "#a68bf0", "#7cb4ff", "#26252e",
		"#3d3a55", "#f4f4f6", "#c4c4cc", "#e3e3e6", "#36353f" } },
	{ "catppuccin-latte", {
		"#eff1f5", "#4c4f69", "#6c6f85", "#8839ef", "#1e66f5", "#e6e9ef",
		"#bcc0cc", "#4c4f69", "#5c5f77", "#fe640b", "#ccd0da" } },
	{ "catppuccin-frappe", {
		"#303446", "#c6d0f5", "#a5adce", "#ca9ee6", "#8caaee", "#292c3c",
		"#51576d", "#babbf1", "#b5bfe2", "#ef9f76", "#414559" } },
	{ "catppuccin-macchiato", {
		"#24273a", "#cad3f5", "#a5adcb", "#c6a0f6", "#8aadf4", "#1e2030",
		"#494d64", "#b7bdf8", "#b8c0e0", "#f5a97f", "#363a4f" } },
	{ "catppuccin-mocha", {
		"#1e1e2e", "#cdd6f4", "#a6adc8", "#cba6f7", "#89b4fa", "#181825",
		"#45475a", "#b4befe", "#bac2de", "#fab387", "#313244" } },
};

/*
 * ReaderTheme:
 * @name: the theme's name
 * @colours: every colour, resolved (never %NULL)
 * @user: defined (or shadowed) by `themes:`
 *
 * One theme as the module uses it: built-ins and user themes alike.
 */
typedef struct {
	gchar    *name;
	gchar    *colours[N_COLOURS];
	gboolean  user;
} ReaderTheme;

static void
reader_theme_free(gpointer data)
{
	ReaderTheme *theme = data;
	guint i;

	for (i = 0; i < N_COLOURS; i++)
		g_free(theme->colours[i]);
	g_free(theme->name);
	g_free(theme);
}

/*
 * ViewState:
 * @in_reader: the view shows the reader page (the module-side flag)
 * @load_handler: GsurfView::load-changed, which clears @in_reader when a
 *   new document commits
 *
 * What the module remembers about a view it has put into reader mode.
 */
typedef struct {
	gboolean in_reader;
	gulong   load_handler;
} ViewState;

#define GSURF_TYPE_READER_MODULE (gsurf_reader_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfReaderModule, gsurf_reader_module, GSURF, READER_MODULE, GsurfModule)

struct _GsurfReaderModule
{
	GsurfModule  parent_instance;

	/* Configuration (rebuilt as a whole by configure()). */
	GPtrArray   *themes;           /* ReaderTheme*, cycle order */
	gchar       *configured_theme; /* the validated `theme` */
	gchar       *font_family;
	gchar       *heading_font;
	gchar       *mono_font;
	gint         font_size;
	gdouble      line_height;
	gint         max_width;
	gchar       *text_align;       /* "left" | "justify" */
	gchar       *css;              /* `css` then `css_file`, or NULL */

	/* Session state (never written anywhere). */
	gchar       *session_theme;    /* reader-theme-next's choice, or NULL */

	/* The data-gsurf-reader value of our reader pages: random, made once
	 * per process, so a page cannot fake the marker (state.mark). */
	gchar       *mark;

	/* Views we have put into reader mode: GsurfView* (weak) -> ViewState*. */
	GHashTable  *views;

	/* The scripts, built from the GResource on first use: Readability +
	 * readerable + reader.js (entering), and reader.js alone (applying). */
	gchar       *engine_js;
	gchar       *apply_js;

	/* The per-site settings store followed (a ref), or NULL. */
	GsurfSiteSettings *store;
};

enum {
	PROP_0,
	PROP_THEME,
	PROP_THEME_NAMES,
	PROP_STATE_JSON,
	PROP_ACTIVE_VIEWS,
	N_PROPS
};

static GParamSpec *props[N_PROPS];

static void gsurf_reader_navigation_init(GsurfNavigationHookInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfReaderModule, gsurf_reader_module, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_NAVIGATION_HOOK, gsurf_reader_navigation_init))

/* ------------------------------------------------------------------ */
/* Validation helpers                                                  */
/* ------------------------------------------------------------------ */

/*
 * css_value_ok:
 * @value: (nullable): a colour or a font-family list
 *
 * A value goes into a CSS custom property, so it must not be able to end
 * the declaration or the rule: no ; { } < > \ and no control characters.
 * The page engine also asks CSS.supports() before using it.
 *
 * Returns: %TRUE when @value can be used
 */
static gboolean
css_value_ok(const gchar *value)
{
	const gchar *p;

	if (value == NULL || *value == '\0' || strlen(value) > GSURF_READER_VALUE_MAX)
		return FALSE;
	if (!g_utf8_validate(value, -1, NULL))
		return FALSE;
	for (p = value; *p != '\0'; p++) {
		if (strchr(";{}<>\\", *p) != NULL || (guchar)*p < 0x20 || *p == 0x7f)
			return FALSE;
	}
	return TRUE;
}

/* The index of the built-in theme @name, or -1. */
static gint
builtin_index(const gchar *name)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(builtin_themes); i++) {
		if (g_strcmp0(builtin_themes[i].name, name) == 0)
			return (gint)i;
	}
	return -1;
}

/* The theme @name in the module's list, or -1. */
static gint
theme_index(GsurfReaderModule *self, const gchar *name)
{
	guint i;

	for (i = 0; name != NULL && i < self->themes->len; i++) {
		const ReaderTheme *theme = g_ptr_array_index(self->themes, i);

		if (g_strcmp0(theme->name, name) == 0)
			return (gint)i;
	}
	return -1;
}

/* A theme from built-in @index. */
static ReaderTheme *
theme_from_builtin(guint index)
{
	ReaderTheme *theme = g_new0(ReaderTheme, 1);
	guint i;

	theme->name = g_strdup(builtin_themes[index].name);
	for (i = 0; i < N_COLOURS; i++)
		theme->colours[i] = g_strdup(builtin_themes[index].colours[i]);
	return theme;
}

/*
 * theme_from_config:
 * @src: a user theme (`themes.<name>`)
 *
 * Resolves a user theme: each colour it sets and that can be used, the
 * rest from the built-in theme it shadows or else from `light`. A colour
 * that cannot be used is reported and inherited too.
 *
 * Returns: (transfer full): the theme
 */
static ReaderTheme *
theme_from_config(const GsurfReaderConfigTheme *src)
{
	gint base = builtin_index(src->name);
	ReaderTheme *theme;
	guint i;

	if (base < 0)
		base = builtin_index(GSURF_READER_FALLBACK_THEME);
	theme = theme_from_builtin((guint)base);
	g_free(theme->name);
	theme->name = g_strdup(src->name);
	theme->user = TRUE;
	for (i = 0; i < N_COLOURS; i++) {
		const gchar *value = CONFIG_COLOUR(src, i);

		if (value == NULL || *value == '\0')
			continue;
		if (!css_value_ok(value)) {
			g_warning("reader.themes.%s.%s: '%s' is not a usable CSS colour; using %s",
				src->name, colour_keys[i].key, value, theme->colours[i]);
			continue;
		}
		g_free(theme->colours[i]);
		theme->colours[i] = g_strdup(value);
	}
	return theme;
}

/*
 * build_themes:
 * @self: the module
 * @user: (nullable) (element-type GsurfReaderConfigTheme): `themes`
 *
 * The cycle list: the built-ins in their order, a user theme named like
 * one replacing it in place, then the other user themes in the order the
 * config lists them (a repeated name replaces the earlier one). A theme
 * without a name is reported and skipped.
 */
static void
build_themes(GsurfReaderModule *self, GPtrArray *user)
{
	guint i;

	g_ptr_array_set_size(self->themes, 0);
	for (i = 0; i < G_N_ELEMENTS(builtin_themes); i++)
		g_ptr_array_add(self->themes, theme_from_builtin(i));

	for (i = 0; user != NULL && i < user->len; i++) {
		const GsurfReaderConfigTheme *src = g_ptr_array_index(user, i);
		ReaderTheme *theme;
		gint at;

		if (src == NULL || src->name == NULL || *src->name == '\0') {
			g_warning("reader.themes[%u]: a theme needs a name; skipped", i);
			continue;
		}
		theme = theme_from_config(src);
		at = theme_index(self, src->name);
		if (at >= 0) {
			/* Shadow (a built-in or an earlier user theme) in place. */
			reader_theme_free(g_ptr_array_index(self->themes, at));
			g_ptr_array_index(self->themes, at) = theme;
		} else {
			g_ptr_array_add(self->themes, theme);
		}
	}
}

/* A font list option: the value when usable, else @fallback (reported
 * unless the option was left unset). */
static gchar *
parse_font(const gchar *key, const gchar *value, const gchar *fallback)
{
	if (value == NULL || *value == '\0')
		return g_strdup(fallback);
	if (!css_value_ok(value)) {
		g_warning("reader.%s: '%s' is not a usable CSS font-family list; using the default",
			key, value);
		return g_strdup(fallback);
	}
	return g_strdup(value);
}

/* An integer option clamped to [@min, @max], reported when it was not. */
static gint
clamp_int(const gchar *key, gint value, gint min, gint max)
{
	if (value < min || value > max) {
		gint clamped = CLAMP(value, min, max);

		g_warning("reader.%s: %d is outside %d-%d; using %d", key, value, min, max, clamped);
		return clamped;
	}
	return value;
}

/* A number option clamped to [@min, @max], reported when it was not (a
 * NaN becomes @fallback). */
static gdouble
clamp_double(const gchar *key, gdouble value, gdouble min, gdouble max, gdouble fallback)
{
	gchar buf[4][G_ASCII_DTOSTR_BUF_SIZE];
	gdouble clamped;

	if (value != value) {
		g_warning("reader.%s: not a number; using %s", key,
			g_ascii_dtostr(buf[0], sizeof(buf[0]), fallback));
		return fallback;
	}
	if (value >= min && value <= max)
		return value;
	clamped = CLAMP(value, min, max);
	g_warning("reader.%s: %s is outside %s-%s; using %s", key,
		g_ascii_dtostr(buf[0], sizeof(buf[0]), value),
		g_ascii_dtostr(buf[1], sizeof(buf[1]), min),
		g_ascii_dtostr(buf[2], sizeof(buf[2]), max),
		g_ascii_dtostr(buf[3], sizeof(buf[3]), clamped));
	return clamped;
}

/*
 * load_css:
 * @inline_css: (nullable): `css`
 * @css_file: (nullable): `css_file`
 *
 * The extra stylesheet: @inline_css, then the file's contents. A file
 * that cannot be read is reported and left out.
 *
 * Returns: (transfer full) (nullable): the CSS, or %NULL when there is none
 */
static gchar *
load_css(const gchar *inline_css, const gchar *css_file)
{
	g_autoptr(GString) css = g_string_new(NULL);

	if (inline_css != NULL && *inline_css != '\0')
		g_string_append(css, inline_css);
	if (css_file != NULL && *css_file != '\0') {
		g_autofree gchar *path = gsurf_resolve_path(css_file);
		g_autofree gchar *contents = NULL;
		g_autoptr(GError) error = NULL;

		if (!g_file_get_contents(path, &contents, NULL, &error)) {
			g_warning("reader.css_file: %s", error->message);
		} else if (!g_utf8_validate(contents, -1, NULL)) {
			g_warning("reader.css_file: %s is not UTF-8 text; ignored", path);
		} else {
			if (css->len > 0)
				g_string_append_c(css, '\n');
			g_string_append(css, contents);
		}
	}
	if (css->len == 0)
		return NULL;
	return g_string_free(g_steal_pointer(&css), FALSE);
}

/* ------------------------------------------------------------------ */
/* State                                                               */
/* ------------------------------------------------------------------ */

/* The theme in force: the session's choice, else the configured one,
 * else light (always present). */
static const ReaderTheme *
current_theme(GsurfReaderModule *self)
{
	gint at = theme_index(self, self->session_theme);

	if (at < 0)
		at = theme_index(self, self->configured_theme);
	if (at < 0)
		at = theme_index(self, GSURF_READER_FALLBACK_THEME);
	if (at < 0)
		at = 0;
	return g_ptr_array_index(self->themes, at);
}

/* The theme of @view's reader page: its site's `reader_theme` when that
 * names a theme, else the theme in force. */
static const ReaderTheme *
view_theme(GsurfReaderModule *self, GsurfView *view)
{
	g_autofree gchar *host = NULL;
	g_autofree gchar *name = NULL;
	gint at;

	if (view == NULL || self->store == NULL)
		return current_theme(self);
	host = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));
	name = gsurf_site_settings_lookup(self->store, host, "reader_theme", NULL);
	at = theme_index(self, name);
	if (name != NULL && at < 0)
		g_debug("reader: %s: unknown reader_theme '%s'; using %s", host, name,
			current_theme(self)->name);
	return at >= 0 ? g_ptr_array_index(self->themes, at) : current_theme(self);
}

/*
 * build_state_json:
 * @self: the module
 * @view: (nullable): the view the state is for (its site may pick the
 *   theme), or %NULL for the theme in force
 *
 * What the page engine receives (see js/reader.js): the theme with every
 * colour, the typography and the extra CSS.
 *
 * Returns: (transfer full): the state as a JSON object string
 */
static gchar *
build_state_json(GsurfReaderModule *self, GsurfView *view)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonGenerator) gen = json_generator_new();
	g_autoptr(JsonNode) root = NULL;
	const ReaderTheme *theme = view_theme(self, view);
	guint i;

	json_builder_begin_object(b);

	/* 1. The theme. */
	json_builder_set_member_name(b, "theme");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "name");
	json_builder_add_string_value(b, theme->name);
	for (i = 0; i < N_COLOURS; i++) {
		json_builder_set_member_name(b, colour_keys[i].key);
		json_builder_add_string_value(b, theme->colours[i]);
	}
	json_builder_end_object(b);

	/* 2. Typography. */
	json_builder_set_member_name(b, "font_family");
	json_builder_add_string_value(b, self->font_family);
	json_builder_set_member_name(b, "heading_font");
	json_builder_add_string_value(b, self->heading_font);
	json_builder_set_member_name(b, "mono_font");
	json_builder_add_string_value(b, self->mono_font);
	json_builder_set_member_name(b, "font_size");
	json_builder_add_int_value(b, self->font_size);
	json_builder_set_member_name(b, "line_height");
	json_builder_add_double_value(b, self->line_height);
	json_builder_set_member_name(b, "max_width");
	json_builder_add_int_value(b, self->max_width);
	json_builder_set_member_name(b, "text_align");
	json_builder_add_string_value(b, self->text_align);

	/* 3. Extra CSS. */
	json_builder_set_member_name(b, "css");
	json_builder_add_string_value(b, self->css != NULL ? self->css : "");

	/* Last: the marker value of our reader pages. */
	json_builder_set_member_name(b, "mark");
	json_builder_add_string_value(b, self->mark);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	json_generator_set_root(gen, root);
	return json_generator_to_data(gen, NULL);
}

/* ------------------------------------------------------------------ */
/* Assets                                                              */
/* ------------------------------------------------------------------ */

/* Append a compiled-in asset to @out. */
static void
append_resource(GString *out, const gchar *path)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) bytes = g_resource_lookup_data(gsurf_reader_res_get_resource(),
		path, G_RESOURCE_LOOKUP_FLAGS_NONE, &error);
	gsize size = 0;
	const gchar *data;

	if (bytes == NULL) {
		g_critical("reader: missing built-in asset %s: %s", path, error->message);
		return;
	}
	data = g_bytes_get_data(bytes, &size);
	g_string_append_len(out, data, (gssize)size);
	g_string_append_c(out, '\n');
}

/* Readability, its readerable check and the page engine, in one script
 * (evaluated on each reader-toggle: an ad-hoc script world keeps no
 * globals between evaluations). */
static const gchar *
engine_source(GsurfReaderModule *self)
{
	if (self->engine_js == NULL) {
		g_autoptr(GString) js = g_string_new(NULL);

		append_resource(js, GSURF_READER_RES_READABILITY);
		append_resource(js, GSURF_READER_RES_READERABLE);
		append_resource(js, GSURF_READER_RES_ENGINE);
		g_debug("reader: engine loaded (Readability %s, %" G_GSIZE_FORMAT " bytes)",
			GSURF_READER_READABILITY_VERSION, js->len);
		self->engine_js = g_string_free(g_steal_pointer(&js), FALSE);
	}
	return self->engine_js;
}

/* The page engine alone, for apply() on a page already in reader mode. */
static const gchar *
apply_source(GsurfReaderModule *self)
{
	if (self->apply_js == NULL) {
		g_autoptr(GString) js = g_string_new(NULL);

		append_resource(js, GSURF_READER_RES_ENGINE);
		self->apply_js = g_string_free(g_steal_pointer(&js), FALSE);
	}
	return self->apply_js;
}

/* ------------------------------------------------------------------ */
/* Views                                                               */
/* ------------------------------------------------------------------ */

static void on_view_finalized(gpointer data, GObject *where_the_object_was);

/* A new document replaces the reader page: the view is out of reader
 * mode (same-document navigations, e.g. #fragment links, do not commit). */
static void
on_load_changed(GsurfView *view, GsurfLoadEvent event, gpointer data)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(data);
	ViewState *state;

	if (event != GSURF_LOAD_COMMITTED)
		return;
	state = g_hash_table_lookup(self->views, view);
	if (state != NULL && state->in_reader) {
		state->in_reader = FALSE;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ACTIVE_VIEWS]);
	}
}

/* The state of @view, made (and watched) on first use. */
static ViewState *
view_state(GsurfReaderModule *self, GsurfView *view)
{
	ViewState *state = g_hash_table_lookup(self->views, view);

	if (state == NULL) {
		state = g_new0(ViewState, 1);
		state->load_handler = g_signal_connect(view, "load-changed",
			G_CALLBACK(on_load_changed), self);
		g_object_weak_ref(G_OBJECT(view), on_view_finalized, self);
		g_hash_table_insert(self->views, view, state);
	}
	return state;
}

static void
on_view_finalized(gpointer data, GObject *where_the_object_was)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(data);
	ViewState *state = g_hash_table_lookup(self->views, where_the_object_was);
	gboolean was_in = state != NULL && state->in_reader;

	/* The view (and its handler) is gone; only forget it. */
	g_hash_table_remove(self->views, where_the_object_was);
	if (was_in)
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ACTIVE_VIEWS]);
}

static gboolean
view_in_reader(GsurfReaderModule *self, GsurfView *view)
{
	ViewState *state = g_hash_table_lookup(self->views, view);

	return state != NULL && state->in_reader;
}

static guint
count_active(GsurfReaderModule *self)
{
	GHashTableIter iter;
	gpointer value;
	guint n = 0;

	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, NULL, &value)) {
		if (((ViewState *)value)->in_reader)
			n++;
	}
	return n;
}

/* ------------------------------------------------------------------ */
/* Running the engine                                                  */
/* ------------------------------------------------------------------ */

/*
 * reader_leave:
 * @self: the module
 * @view: a view in reader mode
 *
 * Brings the original page back with a reload. The site is remembered so
 * `reader: true` does not enter again at once.
 */
static void
reader_leave(GsurfReaderModule *self, GsurfView *view)
{
	g_object_set_data_full(G_OBJECT(view), GSURF_READER_LEFT_SITE,
		gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view)), g_free);
	view_state(self, view)->in_reader = FALSE;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_ACTIVE_VIEWS]);
	gsurf_view_reload(view, FALSE);
}

/*
 * ToggleCall:
 *
 * One reader-toggle in flight: the module, the window to message (may
 * be %NULL: the active window) and the view.
 */
typedef struct {
	GsurfReaderModule *self;
	GsurfWindow       *window;
	GsurfView         *view;
	gboolean           quiet;   /* automatic (reader: true): no "No article" */
} ToggleCall;

static void
toggle_call_free(ToggleCall *call)
{
	g_clear_object(&call->self);
	g_clear_object(&call->window);
	g_clear_object(&call->view);
	g_free(call);
}

/* The "result" member of the engine's JSON answer (and its message). */
static gchar *
engine_result(const gchar *json, gchar **message)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonNode *root;
	JsonObject *object;

	*message = NULL;
	if (json == NULL || !json_parser_load_from_data(parser, json, -1, NULL))
		return NULL;
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root))
		return NULL;
	object = json_node_get_object(root);
	if (json_object_has_member(object, "message"))
		*message = g_strdup(json_object_get_string_member(object, "message"));
	if (!json_object_has_member(object, "result"))
		return NULL;
	return g_strdup(json_object_get_string_member(object, "result"));
}

/*
 * toggle_done:
 *
 * The engine's answer to enter(): "on" puts the view in reader mode.
 * "already" is the reader page of a document this module lost track of
 * (Back brought it out of the back/forward cache): the user asked to
 * toggle, so it is left; the automatic entry only notes it. "none" says so in the echo area and leaves the page
 * alone; anything else is an error, logged and shown.
 */
static void
toggle_done(GObject *source, GAsyncResult *res, gpointer data)
{
	ToggleCall *call = data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *json = NULL;
	g_autofree gchar *result = NULL;
	g_autofree gchar *message = NULL;

	json = gsurf_view_run_javascript_in_world_finish(GSURF_VIEW(source), res, &error);
	if (json == NULL) {
		if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
			gsurf_prompt_message(call->window, "Reader mode is not available here");
		} else {
			g_warning("reader-toggle: %s", error != NULL ? error->message : "no answer");
			gsurf_prompt_message(call->window, "Reader mode failed");
		}
		toggle_call_free(call);
		return;
	}

	result = engine_result(json, &message);
	if (g_strcmp0(result, "on") == 0 || g_strcmp0(result, "already") == 0) {
		view_state(call->self, call->view)->in_reader = TRUE;
		g_object_notify_by_pspec(G_OBJECT(call->self), props[PROP_ACTIVE_VIEWS]);
		if (!call->quiet && g_strcmp0(result, "already") == 0)
			reader_leave(call->self, call->view);
	} else if (g_strcmp0(result, "none") == 0) {
		if (!call->quiet)
			gsurf_prompt_message(call->window, "No article found");
	} else {
		g_autofree gchar *text = g_strdup_printf("Reader mode failed: %s",
			message != NULL ? message : json);

		g_warning("reader-toggle: %s", text);
		gsurf_prompt_message(call->window, text);
	}
	toggle_call_free(call);
}

/* Apply the current state to every view in reader mode (theme change,
 * reconfigure); the answers are not needed. */
static void
push_state(GsurfReaderModule *self)
{
	g_autofree gchar *state = NULL;
	g_autofree gchar *script = NULL;
	GHashTableIter iter;
	gpointer key, value;

	if (count_active(self) == 0)
		return;
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		if (!((ViewState *)value)->in_reader)
			continue;
		/* Each view's own state: its site may have a theme of its own. */
		g_free(state);
		g_free(script);
		state = build_state_json(self, GSURF_VIEW(key));
		script = g_strdup_printf("%s\n__gsurf_reader.apply(%s);", apply_source(self), state);
		gsurf_view_run_javascript_in_world_async(GSURF_VIEW(key), script,
			GSURF_READER_WORLD, NULL, NULL, NULL);
	}
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

/*
 * reader_toggle:
 * @self: the module
 * @window: (nullable): where to show messages
 * @view: the view
 *
 * Out of reader mode: a reload brings the original page back. Into it:
 * the engine (with Readability) runs in the view's isolated world; the
 * answer arrives in toggle_done().
 */
static void
reader_toggle(GsurfReaderModule *self, GsurfWindow *window, GsurfView *view, gboolean quiet)
{
	g_autofree gchar *state = NULL;
	g_autofree gchar *script = NULL;
	ToggleCall *call;

	/* 1. Toggling back: a reload restores the page as it was. */
	if (view_in_reader(self, view)) {
		reader_leave(self, view);
		return;
	}

	/* 2. Into reader mode. */
	state = build_state_json(self, view);
	script = g_strdup_printf("%s\n__gsurf_reader.enter(%s);", engine_source(self), state);
	call = g_new0(ToggleCall, 1);
	call->self = g_object_ref(self);
	call->window = window != NULL ? g_object_ref(window) : NULL;
	call->view = g_object_ref(view);
	call->quiet = quiet;
	gsurf_view_run_javascript_in_world_async(view, script, GSURF_READER_WORLD, NULL,
		toggle_done, call);
}

/*
 * reader_theme_next:
 * @self: the module
 * @window: (nullable): where to show the theme's name
 *
 * Moves to the next theme of the cycle (wrapping), for this session
 * only, applies it to every view in reader mode and names it.
 */
static void
reader_theme_next(GsurfReaderModule *self, GsurfWindow *window)
{
	const ReaderTheme *theme = current_theme(self);
	g_autofree gchar *text = NULL;
	gint at = theme_index(self, theme->name);
	const ReaderTheme *next;

	next = g_ptr_array_index(self->themes, ((guint)at + 1) % self->themes->len);
	g_free(self->session_theme);
	self->session_theme = g_strdup(next->name);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_THEME]);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
	push_state(self);

	text = g_strdup_printf("Reader theme: %s", next->name);
	gsurf_prompt_message(window, text);
}

static gboolean
cmd_reader_toggle(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
                  GError **error)
{
	(void)args;
	if (view == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"reader: there is no view");
		return FALSE;
	}
	reader_toggle(GSURF_READER_MODULE(user_data), window, view, FALSE);
	return TRUE;
}

static gboolean
cmd_reader_theme_next(GsurfWindow *window, GsurfView *view, const gchar *args,
                      gpointer user_data, GError **error)
{
	(void)view;
	(void)args;
	(void)error;
	reader_theme_next(GSURF_READER_MODULE(user_data), window);
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* Per-site settings                                                   */
/* ------------------------------------------------------------------ */

/* Whether @view's site wants reader mode and the user has not left it
 * there in this tab. */
static gboolean
wants_reader(GsurfReaderModule *self, GsurfView *view)
{
	g_autofree gchar *host = NULL;
	gboolean on = FALSE;

	if (self->store == NULL)
		return FALSE;
	host = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));
	if (host == NULL || !gsurf_site_settings_lookup_boolean(self->store, host, "reader", &on) ||
	    !on)
		return FALSE;
	return g_strcmp0(g_object_get_data(G_OBJECT(view), GSURF_READER_LEFT_SITE), host) != 0;
}

/* A page committed elsewhere ends "left reader mode here"; a page of a
 * `reader: true` site that finished loading enters reader mode. */
static void
gsurf_reader_load_changed(GsurfNavigationHook *hook, GsurfView *view, GsurfLoadEvent event)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(hook);

	if (view == NULL)
		return;
	if (event == GSURF_LOAD_COMMITTED) {
		g_autofree gchar *host = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));

		if (g_strcmp0(g_object_get_data(G_OBJECT(view), GSURF_READER_LEFT_SITE), host) != 0)
			g_object_set_data(G_OBJECT(view), GSURF_READER_LEFT_SITE, NULL);
		return;
	}
	if (event == GSURF_LOAD_FINISHED && !view_in_reader(self, view) && wants_reader(self, view))
		reader_toggle(self, NULL, view, TRUE);
}

static void
gsurf_reader_navigation_init(GsurfNavigationHookInterface *iface)
{
	iface->load_changed = gsurf_reader_load_changed;
}

/* reader or reader_theme changed (or a site was reset): reader pages
 * take the theme at once, and the site's open tabs enter reader mode
 * when it was switched on. */
static void
on_site_changed(GsurfSiteSettings *store, const gchar *pattern, const gchar *key,
                gpointer data)
{
	GsurfReaderModule *self = data;
	g_autoptr(GPtrArray) views = NULL;
	guint i;

	(void)store;
	if (key == NULL || g_strcmp0(key, "reader_theme") == 0)
		push_state(self);
	if (key == NULL || g_strcmp0(key, "reader") != 0)
		return;
	views = gsurf_site_settings_views_for_site(pattern);
	for (i = 0; i < views->len; i++) {
		GsurfView *view = g_ptr_array_index(views, i);

		g_object_set_data(G_OBJECT(view), GSURF_READER_LEFT_SITE, NULL);
		if (!view_in_reader(self, view) && wants_reader(self, view) &&
		    gsurf_view_get_estimated_load_progress(view) >= 1.0)
			reader_toggle(self, NULL, view, TRUE);
	}
}

/* What the module gives @host without a per-site setting. */
static gchar *
on_query_default(GsurfSiteSettings *store, const gchar *host, const gchar *key,
                 gpointer data)
{
	GsurfReaderModule *self = data;

	(void)store;
	(void)host;
	if (!gsurf_module_is_active(GSURF_MODULE(self)))
		return NULL;
	if (g_strcmp0(key, "reader") == 0)
		return g_strdup("false");
	if (g_strcmp0(key, "reader_theme") == 0)
		return g_strdup(current_theme(self)->name);
	return NULL;
}

/* Follow the default site settings store (connect, or move over). */
static void
follow_store(GsurfReaderModule *self)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();

	if (store == self->store)
		return;
	if (self->store != NULL) {
		g_signal_handlers_disconnect_by_data(self->store, self);
		g_clear_object(&self->store);
	}
	if (store == NULL)
		return;
	self->store = g_object_ref(store);
	g_signal_connect(store, "changed", G_CALLBACK(on_site_changed), self);
	g_signal_connect(store, "query-default", G_CALLBACK(on_query_default), self);
}

/* ------------------------------------------------------------------ */
/* GsurfModule                                                         */
/* ------------------------------------------------------------------ */

static const gchar *gsurf_reader_get_name(GsurfModule *m) { return "reader"; }
static const gchar *gsurf_reader_get_description(GsurfModule *m)
{
	return "Reader mode (Mozilla Readability) with themes and typography";
}

/*
 * configure:
 *
 * Takes config->modules.reader (#GsurfReaderConfig; YAML and C configs
 * alike) and rebuilds the whole configuration from it: themes, the
 * starting theme, typography and the extra CSS. Bad values are reported
 * and replaced (unknown theme -> light, numbers clamped, a bad font or
 * alignment -> the default). The session's reader-theme-next choice
 * survives unless the configured theme changed or the theme is gone.
 * Views in reader mode take the new state at once.
 */
static void
gsurf_reader_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfReaderConfig *opts = (config != NULL) ? &config->modules.reader : NULL;
	g_autofree gchar *old_theme = g_steal_pointer(&self->configured_theme);
	const gchar *theme;
	const gchar *align;

	/* 1. Themes: built-ins, then `themes:`. */
	build_themes(self, opts != NULL ? opts->themes : NULL);

	/* 2. The starting theme; an unknown name falls back to light. */
	theme = (opts != NULL && opts->theme != NULL && *opts->theme != '\0')
		? opts->theme : GSURF_READER_FALLBACK_THEME;
	if (theme_index(self, theme) < 0) {
		g_autoptr(GString) names = g_string_new(NULL);
		guint i;

		for (i = 0; i < self->themes->len; i++) {
			const ReaderTheme *t = g_ptr_array_index(self->themes, i);

			g_string_append_printf(names, "%s%s", i > 0 ? ", " : "", t->name);
		}
		g_warning("reader.theme: unknown theme '%s' (known: %s); using %s",
			theme, names->str, GSURF_READER_FALLBACK_THEME);
		theme = GSURF_READER_FALLBACK_THEME;
	}
	self->configured_theme = g_strdup(theme);

	/* 3. Typography. */
	g_free(self->font_family);
	self->font_family = parse_font("font_family", opts != NULL ? opts->font_family : NULL,
		GSURF_READER_DEFAULT_FONT_FAMILY);
	g_free(self->heading_font);
	self->heading_font = parse_font("heading_font", opts != NULL ? opts->heading_font : NULL,
		GSURF_READER_DEFAULT_HEADING_FONT);
	g_free(self->mono_font);
	self->mono_font = parse_font("mono_font", opts != NULL ? opts->mono_font : NULL,
		GSURF_READER_DEFAULT_MONO_FONT);
	self->font_size = clamp_int("font_size", opts != NULL ? opts->font_size : 20,
		GSURF_READER_FONT_SIZE_MIN, GSURF_READER_FONT_SIZE_MAX);
	self->line_height = clamp_double("line_height", opts != NULL ? opts->line_height : 1.6,
		GSURF_READER_LINE_HEIGHT_MIN, GSURF_READER_LINE_HEIGHT_MAX, 1.6);
	self->max_width = clamp_int("max_width", opts != NULL ? opts->max_width : 70,
		GSURF_READER_MAX_WIDTH_MIN, GSURF_READER_MAX_WIDTH_MAX);
	align = (opts != NULL && opts->text_align != NULL && *opts->text_align != '\0')
		? opts->text_align : "left";
	g_free(self->text_align);
	if (g_ascii_strcasecmp(align, "left") == 0 || g_ascii_strcasecmp(align, "justify") == 0) {
		self->text_align = g_ascii_strdown(align, -1);
	} else {
		g_warning("reader.text_align: '%s' is not left or justify; using left", align);
		self->text_align = g_strdup("left");
	}

	/* 4. Extra CSS (inline, then the file). */
	g_free(self->css);
	self->css = load_css(opts != NULL ? opts->css : NULL, opts != NULL ? opts->css_file : NULL);

	/* 5. The session choice goes with a new configured theme, or with
	 *    its theme. */
	if (g_strcmp0(old_theme, self->configured_theme) != 0 ||
	    theme_index(self, self->session_theme) < 0)
		g_clear_pointer(&self->session_theme, g_free);

	/* 6. Open reader pages follow (and the site settings' themes); the
	 *    store is watched only while the module runs (activate()). */
	if (gsurf_module_is_active(GSURF_MODULE(self)))
		follow_store(self);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_THEME]);
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE_JSON]);
	push_state(self);
}

static gboolean
gsurf_reader_activate(GsurfModule *m)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	follow_store(GSURF_READER_MODULE(m));
	gsurf_module_manager_register_command(mgr, GSURF_READER_CMD_TOGGLE,
		"Show this page's article in reader mode, or the original page again",
		GSURF_COMMAND_NONE, cmd_reader_toggle, m, NULL);
	gsurf_module_manager_register_command(mgr, GSURF_READER_CMD_THEME_NEXT,
		"Switch reader mode to the next theme (this session)",
		GSURF_COMMAND_NONE, cmd_reader_theme_next, m, NULL);
	return TRUE;
}

static void
gsurf_reader_deactivate(GsurfModule *m)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(m);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_module_manager_unregister_command(mgr, GSURF_READER_CMD_TOGGLE);
	gsurf_module_manager_unregister_command(mgr, GSURF_READER_CMD_THEME_NEXT);
	/* Switched off: no more reacting to site changes (entering reader
	 * mode on a site switched on), nor answering its defaults. */
	if (self->store != NULL) {
		g_signal_handlers_disconnect_by_data(self->store, self);
		g_clear_object(&self->store);
	}
}

/* ------------------------------------------------------------------ */
/* GObject                                                             */
/* ------------------------------------------------------------------ */

static void
gsurf_reader_module_get_property(GObject *object, guint prop_id, GValue *value,
                                 GParamSpec *pspec)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(object);

	switch (prop_id) {
	case PROP_THEME:
		g_value_set_string(value, current_theme(self)->name);
		break;
	case PROP_THEME_NAMES: {
		GStrvBuilder *builder = g_strv_builder_new();
		guint i;

		for (i = 0; i < self->themes->len; i++)
			g_strv_builder_add(builder,
				((const ReaderTheme *)g_ptr_array_index(self->themes, i))->name);
		g_value_take_boxed(value, g_strv_builder_end(builder));
		g_strv_builder_unref(builder);
		break;
	}
	case PROP_STATE_JSON:
		g_value_take_string(value, build_state_json(self, NULL));
		break;
	case PROP_ACTIVE_VIEWS:
		g_value_set_uint(value, count_active(self));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
gsurf_reader_module_finalize(GObject *object)
{
	GsurfReaderModule *self = GSURF_READER_MODULE(object);
	GHashTableIter iter;
	gpointer key, value;

	/* Stop watching views that outlive the module. */
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		g_signal_handler_disconnect(key, ((ViewState *)value)->load_handler);
		g_object_weak_unref(G_OBJECT(key), on_view_finalized, self);
	}
	g_clear_pointer(&self->views, g_hash_table_unref);

	if (self->store != NULL)
		g_signal_handlers_disconnect_by_data(self->store, self);
	g_clear_object(&self->store);
	g_clear_pointer(&self->themes, g_ptr_array_unref);
	g_clear_pointer(&self->configured_theme, g_free);
	g_clear_pointer(&self->font_family, g_free);
	g_clear_pointer(&self->heading_font, g_free);
	g_clear_pointer(&self->mono_font, g_free);
	g_clear_pointer(&self->text_align, g_free);
	g_clear_pointer(&self->css, g_free);
	g_clear_pointer(&self->session_theme, g_free);
	g_clear_pointer(&self->engine_js, g_free);
	g_clear_pointer(&self->apply_js, g_free);
	g_clear_pointer(&self->mark, g_free);
	G_OBJECT_CLASS(gsurf_reader_module_parent_class)->finalize(object);
}

static void
gsurf_reader_module_class_init(GsurfReaderModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->get_property = gsurf_reader_module_get_property;
	object_class->finalize = gsurf_reader_module_finalize;
	module_class->activate = gsurf_reader_activate;
	module_class->deactivate = gsurf_reader_deactivate;
	module_class->get_name = gsurf_reader_get_name;
	module_class->get_description = gsurf_reader_get_description;
	module_class->configure = gsurf_reader_configure;

	/* The compiled-in assets (once per process; the module stays loaded
	 * for as long as its type is registered). */
	gsurf_reader_res_register_resource();

	/**
	 * GsurfReaderModule:theme:
	 *
	 * The theme in force: the session's reader-theme-next choice, or the
	 * configured `theme`.
	 */
	props[PROP_THEME] = g_param_spec_string("theme", NULL, NULL, NULL,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfReaderModule:theme-names:
	 *
	 * Every theme in cycle order: the built-ins, then user themes.
	 */
	props[PROP_THEME_NAMES] = g_param_spec_boxed("theme-names", NULL, NULL, G_TYPE_STRV,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfReaderModule:state-json:
	 *
	 * The state handed to the page engine, as JSON (for tests and
	 * debugging; see docs/reader.org).
	 */
	props[PROP_STATE_JSON] = g_param_spec_string("state-json", NULL, NULL, NULL,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	/**
	 * GsurfReaderModule:active-views:
	 *
	 * How many views are in reader mode.
	 */
	props[PROP_ACTIVE_VIEWS] = g_param_spec_uint("active-views", NULL, NULL, 0, G_MAXUINT, 0,
		G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
	g_object_class_install_properties(object_class, N_PROPS, props);
}

static void
gsurf_reader_module_init(GsurfReaderModule *self)
{
	self->mark = g_strdup_printf("%08x%08x%08x%08x", (guint)g_random_int(),
		(guint)g_random_int(), (guint)g_random_int(), (guint)g_random_int());
	/* Usable before configure(): the built-ins, light, the defaults. */
	self->themes = g_ptr_array_new_with_free_func(reader_theme_free);
	build_themes(self, NULL);
	self->configured_theme = g_strdup(GSURF_READER_FALLBACK_THEME);
	self->font_family = g_strdup(GSURF_READER_DEFAULT_FONT_FAMILY);
	self->heading_font = g_strdup(GSURF_READER_DEFAULT_HEADING_FONT);
	self->mono_font = g_strdup(GSURF_READER_DEFAULT_MONO_FONT);
	self->font_size = 20;
	self->line_height = 1.6;
	self->max_width = 70;
	self->text_align = g_strdup("left");
	self->views = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, g_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_READER_MODULE;
}
