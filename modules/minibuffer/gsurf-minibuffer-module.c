/*
 * gsurf-minibuffer-module.c - The minibuffer and echo area as GTK widgets
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Draws the window's core #GsurfMinibuffer (src/core/gsurf-minibuffer.h)
 * at the bottom of the window, laid out as Emacs with vertico, marginalia
 * and which-key:
 *
 *   +--------------------------------------------------------------+
 *   |  find-file           Find file: open a file or URL ...         |  matches
 *   |  find-file-new-tab   Find file in a new tab  (selected, bold)  |  (max_rows)
 *   | 2/97 M-x find▏                                                  |  status line
 *   |  b : switch-buffer     k : kill-buffer      C-f : find-file      |  which-key
 *   |  d : +downloads        o : other-window     C-s : save-page      |  grid
 *   +--------------------------------------------------------------+
 *
 * The matches' label column is as wide as the longest label shown,
 * capped by label_width and half the window, so every detail starts in
 * one column. The status line holds the match counter, the prompt and
 * its input with a thin caret at the cursor, the keys of a half-typed
 * sequence ("C-x-"), or a message. Under it, the keys that may follow a
 * half-typed sequence (which-key) or the prompt's own keys, as a grid of
 * "key : description" cells filled column by column, keys right-aligned:
 * as many columns as fit the window's width, recomputed whenever the
 * width changes (src/util/gsurf-columns.h does the arithmetic). All state
 * and keys live in the core minibuffer; this module only follows
 * #GsurfMinibuffer::changed and claims the window, so the HTML overlay
 * the core draws otherwise (in the same layout) stays off. A window
 * without GTK chrome (the --lrg backends) is left to the overlay. Builds
 * against GTK3 and GTK4 through modules/include/gsurf-chrome-compat.h.
 *
 * Options (modules.minibuffer): max_rows (matches shown, default 8),
 * label_width (the most cells of the label column, default 48),
 * which_key_max_desc (the most cells of a which-key description, default
 * 32), column_gap (cells between which-key columns, default 3). See
 * docs/minibuffer.org.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <gtk/gtk.h>
#include <string.h>

#include "modules/include/gsurf-chrome-compat.h"

#define DEFAULT_MAX_ROWS    GSURF_MINIBUFFER_ROWS
#define DEFAULT_LABEL_WIDTH GSURF_MINIBUFFER_LABEL_CHARS
#define DEFAULT_MAX_DESC    GSURF_MINIBUFFER_WHICH_KEY_DESC_CHARS
#define DEFAULT_COLUMN_GAP  GSURF_MINIBUFFER_COLUMN_GAP

/* Cells assumed before the window has been allocated a width. */
#define FALLBACK_CELLS 120
/* Horizontal padding of the hint grid and a match row, in pixels
 * (module_css: .mb-hints 8px, .mb-row 16px each side). */
#define HINTS_PADDING_PX (2 * 8)
#define ROW_PADDING_PX   (2 * 16)

/* Catppuccin Mocha, szzl's default theme and gsurf's chrome colours. */
#define C_TEXT     "#cdd6f4"
#define C_SUBTEXT0 "#a6adc8"
#define C_SUBTEXT1 "#bac2de"
#define C_OVERLAY1 "#7f849c"
#define C_ACCENT   "#cba6f7"   /* mauve: szzl's accent */
#define C_ACCENT2  "#89b4fa"   /* blue: prefixes */
#define C_WARNING  "#f9e2af"
#define C_ERROR    "#f38ba8"

#define GSURF_TYPE_MINIBUFFER_MODULE (gsurf_minibuffer_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfMinibufferModule, gsurf_minibuffer_module,
                     GSURF, MINIBUFFER_MODULE, GsurfModule)

struct _GsurfMinibufferModule
{
	GsurfModule      parent_instance;

	gint             max_rows;
	gint             label_width;
	gint             which_key_max_desc;
	gint             column_gap;
	gint             width;       /* the root's width in pixels; 0: not yet known */
	guint            redraw_source; /* a pending redraw for a new width */

	GsurfWindow     *window;      /* weak */
	GsurfMinibuffer *minibuffer;  /* ref */
	gulong           changed_id;
	GtkWidget       *root;        /* owned (ref_sink): the whole area */
	GtkWidget       *list;        /* the matches */
	GtkWidget       *line;        /* the status line */
	GtkWidget       *hints;       /* the hint line */
	GtkCssProvider  *css;
};

G_DEFINE_FINAL_TYPE(GsurfMinibufferModule, gsurf_minibuffer_module, GSURF_TYPE_MODULE)

/* szzl's rows: the matches on surface0 (the selected one on surface1, in
 * bold), the status line on mantle, the hint line on crust. */
static const gchar module_css[] =
	".gsurf-minibuffer { font-family: monospace; color: " C_TEXT "; }"
	".gsurf-minibuffer label { color: " C_TEXT "; }"
	".gsurf-minibuffer .mb-list { background-color: #313244; padding: 2px 0; }"
	".gsurf-minibuffer .mb-row { padding: 0 16px; }"
	".gsurf-minibuffer .mb-selected { background-color: #45475a; font-weight: bold; }"
	".gsurf-minibuffer .mb-status { background-color: #181825; padding: 1px 8px; }"
	".gsurf-minibuffer .mb-hints { background-color: #11111b; padding: 2px 8px; }";

/* --- Drawing --- */

static GtkWidget *
markup_label(const gchar *markup, PangoEllipsizeMode ellipsize)
{
	GtkWidget *label = gtk_label_new(NULL);

	gtk_label_set_markup(GTK_LABEL(label), markup);
	gtk_label_set_xalign(GTK_LABEL(label), 0.0);
	gtk_label_set_ellipsize(GTK_LABEL(label), ellipsize);
	return label;
}

/* Pango markup of @text in @color, the characters the input matched
 * (gsurf_prompt_match_positions()) in bold red, as fzf highlights. */
static gchar *
highlighted(const gchar *text, const gchar *input, const gchar *color)
{
	g_autoptr(GArray) pos = gsurf_prompt_match_positions(text, input);
	GString *out = g_string_new(NULL);
	const gchar *p;
	guint ci = 0, next = 0;

	g_string_append_printf(out, "<span foreground=\"%s\">", color);
	for (p = text; *p != '\0'; p = g_utf8_next_char(p), ci++) {
		g_autofree gchar *ch = g_markup_escape_text(p, g_utf8_next_char(p) - p);
		gboolean on = next < pos->len && g_array_index(pos, guint, next) == ci;

		if (on) {
			g_string_append_printf(out, "<span foreground=\"" C_ERROR "\"><b>%s</b></span>", ch);
			next++;
		} else {
			g_string_append(out, ch);
		}
	}
	g_string_append(out, "</span>");
	return g_string_free(out, FALSE);
}

/* The cells available in a row of @self's root, @padding pixels taken. */
static guint
available_cells(GsurfMinibufferModule *self, gint padding)
{
	gdouble cell;

	if (self->width <= 0 || self->hints == NULL)
		return FALLBACK_CELLS;
	cell = gsurf_chrome_cell_width(self->hints);
	return (guint)MAX((gdouble)(self->width - padding) / cell, 1.0);
}

/* How the visible matches line up: the label column's width and whether
 * any row carries a mark or a container swatch (then every row reserves
 * their cells, so labels start in one column). */
typedef struct {
	guint    label_cells;
	gboolean any_mark;
	gboolean any_swatch;
} MatchColumns;

/* One match: a mark, the container colour, the label in the accent
 * colour in the shared label column, then the detail dimmed. A match
 * without a detail gives its label the whole row. */
static GtkWidget *
match_row(GsurfPromptCandidate *c, const MatchColumns *cols, gboolean selected,
          gboolean marked, const gchar *input)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gboolean has_detail = c->detail != NULL && *c->detail != '\0';
	g_autofree gchar *label = highlighted(c->label, input, C_ACCENT);
	GtkWidget *name = markup_label(label, PANGO_ELLIPSIZE_END);

	gsurf_chrome_widget_add_class(row, "mb-row");
	if (selected)
		gsurf_chrome_widget_add_class(row, "mb-selected");
	/* The mark and swatch columns: present on every row or none. */
	if (cols->any_mark)
		gsurf_chrome_box_pack(row, markup_label(marked
			? "<span foreground=\"" C_ERROR "\">D </span>" : "  ",
			PANGO_ELLIPSIZE_NONE), FALSE, 0);
	if (cols->any_swatch) {
		g_autofree gchar *swatch = (c->color != NULL && *c->color != '\0')
			? g_markup_printf_escaped("<span foreground=\"%s\">\u258C </span>", c->color)
			: g_strdup("  ");

		gsurf_chrome_box_pack(row, markup_label(swatch, PANGO_ELLIPSIZE_NONE), FALSE, 0);
	}
	if (has_detail) {
		g_autofree gchar *detail = highlighted(c->detail, input, C_SUBTEXT0);
		GtkWidget *rest = markup_label(detail, PANGO_ELLIPSIZE_END);

		/* Monospace: width_chars cells line every detail up. */
		gtk_label_set_width_chars(GTK_LABEL(name), (gint)cols->label_cells);
		gtk_label_set_max_width_chars(GTK_LABEL(name), (gint)cols->label_cells);
		gsurf_chrome_box_pack(row, name, FALSE, 0);
		gtk_widget_set_margin_start(rest, 16);
		gtk_widget_set_hexpand(rest, TRUE);
		gsurf_chrome_box_pack(row, rest, TRUE, 0);
	} else {
		gtk_widget_set_hexpand(name, TRUE);
		gsurf_chrome_box_pack(row, name, TRUE, 0);
	}
	return row;
}

/* The matches: a window of max_rows around the selection, their labels
 * in one column as wide as the longest of them (vertico + marginalia). */
static gboolean
draw_matches(GsurfMinibufferModule *self, GsurfMinibuffer *mb)
{
	GPtrArray *matches = gsurf_minibuffer_get_matches(mb);
	gint selected = gsurf_minibuffer_get_selected(mb);
	gint n = (gint)matches->len;
	gint first = CLAMP(selected - self->max_rows / 2, 0, MAX(0, n - self->max_rows));
	gint last = MIN(n, first + self->max_rows);
	g_autofree guint *widths = g_new0(guint, (gsize)MAX(last - first, 1));
	MatchColumns cols = { 0, FALSE, FALSE };
	guint extra;
	gint i;

	/* Measure the rows on screen: label widths, marks and swatches. */
	for (i = first; i < last; i++) {
		GsurfPromptCandidate *c = g_ptr_array_index(matches, i);

		widths[i - first] = gsurf_columns_text_width(c->label);
		cols.any_mark = cols.any_mark || gsurf_minibuffer_is_marked(mb, (guint)i);
		cols.any_swatch = cols.any_swatch || (c->color != NULL && *c->color != '\0');
	}
	/* The mark and swatch take two cells each out of the row. */
	extra = (cols.any_mark ? 2 : 0) + (cols.any_swatch ? 2 : 0);
	cols.label_cells = gsurf_columns_label_width(widths, (guint)(last - first),
		available_cells(self, ROW_PADDING_PX) > extra
			? available_cells(self, ROW_PADDING_PX) - extra : 1,
		(guint)self->label_width);

	for (i = first; i < last; i++) {
		GtkWidget *row = match_row(g_ptr_array_index(matches, i), &cols, i == selected,
			gsurf_minibuffer_is_marked(mb, (guint)i), gsurf_minibuffer_get_input(mb));

		/* Shown one by one: on GTK3 the root is no-show-all (it starts
		 * hidden), so a show-all of it never reaches rows packed later. */
		gsurf_chrome_widget_show_all(row);
		gsurf_chrome_box_pack(self->list, row, FALSE, 0);
	}
	return n > 0;
}

/* The status line of a prompt: vertico's counter ("2/97 ", dimmed), the
 * prompt in the accent colour, the input with a thin caret at the cursor
 * (none in a buffer list), and a message beside it. */
static gchar *
prompt_markup(GsurfMinibuffer *mb)
{
	GsurfPromptRequest *req = gsurf_minibuffer_get_request(mb);
	const gchar *input = gsurf_minibuffer_get_input(mb);
	const gchar *message = gsurf_minibuffer_get_message(mb);
	const gchar *at = g_utf8_offset_to_pointer(input, gsurf_minibuffer_get_cursor(mb));
	guint total = gsurf_minibuffer_get_matches(mb)->len;
	g_autofree gchar *before = g_strndup(input, (gsize)(at - input));
	g_autofree gchar *count = NULL;
	g_autofree gchar *prompt = NULL;
	g_autofree gchar *msg = NULL;

	count = g_strdup_printf("<span foreground=\"" C_OVERLAY1 "\">%u/%u </span>",
		total > 0 ? (guint)gsurf_minibuffer_get_selected(mb) + 1 : 0, total);
	if (gsurf_prompt_request_get_list_mode(req))
		prompt = g_markup_printf_escaped("<span foreground=\"" C_ACCENT "\"><b>%s</b></span>",
			gsurf_prompt_request_get_prompt(req));
	else
		prompt = g_markup_printf_escaped("<span foreground=\"" C_ACCENT "\"><b>%s</b></span>"
			"%s<span foreground=\"" C_ACCENT "\">\u258F</span>%s",
			gsurf_prompt_request_get_prompt(req), before, at);
	msg = message != NULL
		? g_markup_printf_escaped("<span foreground=\"" C_WARNING "\">  %s</span>", message)
		: g_strdup("");
	return g_strconcat(count, prompt, msg, NULL);
}

/* The which-key grid: the hints as "key : description" cells laid out by
 * gsurf_columns_layout_new() for the cells the window has, one line per
 * row, keys right-aligned in their column in the accent colour (bold),
 * the separator dimmed, descriptions dimmed or, for a prefix, in blue.
 * Monospace text padded with spaces keeps the columns exact on GTK3 and
 * GTK4 alike. %NULL when there are no hints. */
static gchar *
hints_markup(GsurfMinibufferModule *self, GsurfMinibuffer *mb)
{
	GPtrArray *hints = gsurf_minibuffer_get_hints(mb);
	g_autoptr(GsurfColumnsLayout) layout = NULL;
	g_autoptr(GString) out = NULL;
	g_autoptr(GPtrArray) descriptions = NULL;
	g_autofree guint *key_widths = NULL;
	g_autofree guint *desc_widths = NULL;
	guint n = hints->len;
	guint i, row, col;

	if (n == 0)
		return NULL;

	/* Measure every key and description in cells. */
	descriptions = g_ptr_array_new_with_free_func(g_free);
	key_widths = g_new0(guint, n);
	desc_widths = g_new0(guint, n);
	for (i = 0; i < n; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(hints, i);
		gchar *description = gsurf_keymap_entry_describe(e);

		key_widths[i] = gsurf_columns_text_width(e->key);
		desc_widths[i] = gsurf_columns_text_width(description);
		g_ptr_array_add(descriptions, description);
	}
	layout = gsurf_columns_layout_new(key_widths, desc_widths, n,
		available_cells(self, HINTS_PADDING_PX), (guint)self->column_gap,
		(guint)strlen(GSURF_COLUMNS_SEPARATOR), (guint)self->which_key_max_desc);

	/* Row by row, column by column. */
	out = g_string_new(NULL);
	for (row = 0; row < layout->n_rows; row++) {
		if (row > 0)
			g_string_append_c(out, '\n');
		for (col = 0; col < layout->n_cols; col++) {
			gint item = gsurf_columns_layout_item(layout, row, col);
			GsurfKeymapEntry *e;
			g_autofree gchar *key = NULL;
			g_autofree gchar *what = NULL;
			g_autofree gchar *cell = NULL;

			if (item < 0)
				break;
			e = g_ptr_array_index(hints, (guint)item);
			key = gsurf_columns_fit(e->key, layout->key_widths[col], TRUE);
			/* The last column needs no trailing padding. */
			what = gsurf_columns_fit(g_ptr_array_index(descriptions, (guint)item),
				col + 1 < layout->n_cols ? layout->desc_widths[col]
					: MIN(layout->desc_widths[col], desc_widths[item]), FALSE);
			cell = g_markup_printf_escaped(
				"<span foreground=\"" C_ACCENT "\"><b>%s</b></span>"
				"<span foreground=\"" C_OVERLAY1 "\">%s</span>"
				"<span foreground=\"%s\">%s</span>",
				key, GSURF_COLUMNS_SEPARATOR, e->is_prefix ? C_ACCENT2 : C_SUBTEXT0, what);
			if (col > 0)
				g_string_append_printf(out, "%*s", self->column_gap, "");
			g_string_append(out, cell);
		}
	}
	return g_string_free(g_steal_pointer(&out), FALSE);
}

/* Redraw from the minibuffer's state. */
static void
redraw(GsurfMinibufferModule *self)
{
	GsurfMinibuffer *mb = self->minibuffer;
	GsurfMinibufferState state;
	g_autofree gchar *line = NULL;
	g_autofree gchar *hints = NULL;
	gboolean has_matches = FALSE;

	if (mb == NULL || self->root == NULL)
		return;
	state = gsurf_minibuffer_get_state(mb);
	gsurf_chrome_box_clear(self->list);

	switch (state) {
	case GSURF_MINIBUFFER_PROMPT:
		has_matches = draw_matches(self, mb);
		line = prompt_markup(mb);
		break;
	case GSURF_MINIBUFFER_ECHO:
		line = g_markup_printf_escaped("<span foreground=\"" C_ACCENT "\"><b>%s-</b></span>",
			gsurf_minibuffer_get_echo_sequence(mb));
		break;
	case GSURF_MINIBUFFER_MESSAGE:
		line = g_markup_printf_escaped("<span foreground=\"" C_SUBTEXT1 "\">%s</span>",
			gsurf_minibuffer_get_message(mb));
		break;
	case GSURF_MINIBUFFER_HIDDEN:
	default:
		gtk_widget_set_visible(self->root, FALSE);
		return;
	}
	hints = hints_markup(self, mb);
	gtk_label_set_markup(GTK_LABEL(self->line), line);
	gtk_label_set_markup(GTK_LABEL(self->hints), hints != NULL ? hints : "");
	gtk_widget_set_visible(self->line, TRUE);
	gtk_widget_set_visible(self->list, has_matches);
	gtk_widget_set_visible(self->hints, hints != NULL);
	gtk_widget_set_visible(self->root, TRUE);
}

static void
on_changed(GsurfMinibuffer *mb, gpointer user_data)
{
	(void)mb;
	redraw(GSURF_MINIBUFFER_MODULE(user_data));
}

/* A redraw for the new width, after the allocation that reported it:
 * changing a label's text inside size-allocate would relayout mid-pass. */
static gboolean
redraw_idle(gpointer user_data)
{
	GsurfMinibufferModule *self = GSURF_MINIBUFFER_MODULE(user_data);

	self->redraw_source = 0;
	redraw(self);
	return G_SOURCE_REMOVE;
}

/* The minibuffer's width changed (a resize, a monitor with another
 * resolution): the which-key grid and the label column depend on it. */
static void
on_width(GtkWidget *root, gint width, gpointer user_data)
{
	GsurfMinibufferModule *self = GSURF_MINIBUFFER_MODULE(user_data);

	(void)root;
	self->width = width;
	if (self->redraw_source == 0)
		self->redraw_source = g_idle_add(redraw_idle, self);
}

/* --- Module --- */

static const gchar *gsurf_minibuffer_get_name(GsurfModule *m) { return "minibuffer"; }
static const gchar *gsurf_minibuffer_get_description(GsurfModule *m)
{
	return "Emacs-style minibuffer at the bottom of the window: vertico-style matches "
	       "in aligned columns, the prompt line and a which-key grid of keys";
}

/* The area was destroyed with the window that holds it (GTK3 destroys
 * every child of a destroyed toplevel, ours included, whatever we hold):
 * forget the widgets, which are gone or going, and the minibuffer, whose
 * next change would otherwise redraw into them. */
static void
on_root_destroy(GtkWidget *root, gpointer user_data)
{
	GsurfMinibufferModule *self = user_data;

	(void)root;
	if (self->minibuffer != NULL) {
		g_clear_signal_handler(&self->changed_id, self->minibuffer);
		gsurf_minibuffer_set_claimed(self->minibuffer, FALSE);
		g_clear_object(&self->minibuffer);
	}
	g_clear_handle_id(&self->redraw_source, g_source_remove);
	self->list = self->line = self->hints = NULL;
	g_clear_object(&self->root);
}

static gboolean
gsurf_minibuffer_activate(GsurfModule *module)
{
	GsurfMinibufferModule *self = GSURF_MINIBUFFER_MODULE(module);
	GsurfWindow *window = gsurf_module_manager_get_active_window(
		gsurf_module_manager_get_default());
	GObject *native;

	if (window == NULL || self->root != NULL)
		return TRUE;
	/* Only a GTK window has room for chrome; the rest keep the overlay. */
	native = gsurf_window_get_native_widget(window);
	if (native == NULL || !GTK_IS_WIDGET(native))
		return TRUE;

	self->root = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	g_object_ref_sink(self->root);
	g_signal_connect(self->root, "destroy", G_CALLBACK(on_root_destroy), self);
	gsurf_chrome_widget_add_class(self->root, "gsurf-minibuffer");
	self->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_name(self->list, "gsurf-minibuffer-list");
	gsurf_chrome_widget_add_class(self->list, "mb-list");
	self->line = gtk_label_new(NULL);
	gtk_widget_set_name(self->line, "gsurf-minibuffer-status");
	gsurf_chrome_widget_add_class(self->line, "mb-status");
	gtk_label_set_xalign(GTK_LABEL(self->line), 0.0);
	gtk_label_set_ellipsize(GTK_LABEL(self->line), PANGO_ELLIPSIZE_END);
	self->hints = gtk_label_new(NULL);
	gtk_widget_set_name(self->hints, "gsurf-minibuffer-hints");
	gsurf_chrome_widget_add_class(self->hints, "mb-hints");
	gtk_label_set_xalign(GTK_LABEL(self->hints), 0.0);
	/* Lines are laid out to the width; never wrap them again. Ellipsized,
	 * the label asks for no minimum width of its own: a grid laid out
	 * for a wide window must not keep the window from narrowing (the
	 * next layout fits the new width anyway). */
	gsurf_chrome_label_set_wrap(self->hints, FALSE);
	gtk_label_set_ellipsize(GTK_LABEL(self->hints), PANGO_ELLIPSIZE_END);
	gsurf_chrome_box_pack(self->root, self->list, FALSE, 0);
	gsurf_chrome_box_pack(self->root, self->line, FALSE, 0);
	gsurf_chrome_box_pack(self->root, self->hints, FALSE, 0);
	gsurf_chrome_watch_width(self->root, on_width, self);
	gsurf_chrome_widget_start_hidden(self->root);
	self->css = gsurf_chrome_css_provider_new(module_css);
	/* At the very bottom, whatever else is packed there and when. */
	g_object_set_data(G_OBJECT(self->root), GSURF_CHROME_OUTERMOST_KEY, GINT_TO_POINTER(1));
	gsurf_window_add_bottom_widget(window, self->root);

	self->window = window;
	g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&self->window);
	self->minibuffer = g_object_ref(gsurf_minibuffer_get_for_window(window));
	gsurf_minibuffer_set_claimed(self->minibuffer, TRUE);
	self->changed_id = g_signal_connect(self->minibuffer, "changed",
		G_CALLBACK(on_changed), self);
	redraw(self);
	return TRUE;
}

/* Give the window back to the HTML overlay and drop the widgets. */
static void
gsurf_minibuffer_deactivate(GsurfModule *module)
{
	GsurfMinibufferModule *self = GSURF_MINIBUFFER_MODULE(module);

	if (self->minibuffer != NULL) {
		g_clear_signal_handler(&self->changed_id, self->minibuffer);
		gsurf_minibuffer_set_claimed(self->minibuffer, FALSE);
		g_clear_object(&self->minibuffer);
	}
	if (self->window != NULL) {
		g_object_remove_weak_pointer(G_OBJECT(self->window), (gpointer *)&self->window);
		self->window = NULL;
	}
	g_clear_handle_id(&self->redraw_source, g_source_remove);
	self->width = 0;
	if (self->root != NULL) {
		g_signal_handlers_disconnect_by_func(self->root, on_root_destroy, self);
		gsurf_chrome_widget_detach(self->root);
		g_clear_object(&self->root);
		self->list = self->line = self->hints = NULL;
	}
	if (self->css != NULL) {
		gsurf_chrome_css_provider_remove(self->css);
		g_clear_object(&self->css);
	}
}

/**
 * gsurf_minibuffer_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.minibuffer,
 * #GsurfMinibufferConfig), from YAML or a C config alike. Every call
 * starts from the defaults; a size out of range is reported and its
 * default kept.
 */
static void
gsurf_minibuffer_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfMinibufferModule *self = GSURF_MINIBUFFER_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfMinibufferConfig *opts;

	self->max_rows = DEFAULT_MAX_ROWS;
	self->label_width = DEFAULT_LABEL_WIDTH;
	self->which_key_max_desc = DEFAULT_MAX_DESC;
	self->column_gap = DEFAULT_COLUMN_GAP;
	if (config == NULL)
		return;
	opts = &config->modules.minibuffer;
	if (opts->max_rows < 1 || opts->max_rows > 100)
		g_warning("minibuffer.max_rows must be 1 to 100; keeping %d", self->max_rows);
	else
		self->max_rows = opts->max_rows;
	if (opts->label_width < 8 || opts->label_width > 200)
		g_warning("minibuffer.label_width must be 8 to 200; keeping %d",
			self->label_width);
	else
		self->label_width = opts->label_width;
	if (opts->which_key_max_desc < 8 || opts->which_key_max_desc > 200)
		g_warning("minibuffer.which_key_max_desc must be 8 to 200; keeping %d",
			self->which_key_max_desc);
	else
		self->which_key_max_desc = opts->which_key_max_desc;
	if (opts->column_gap < 1 || opts->column_gap > 16)
		g_warning("minibuffer.column_gap must be 1 to 16; keeping %d", self->column_gap);
	else
		self->column_gap = opts->column_gap;
	/* columns (0.7.0's fixed column count) is accepted and has no effect:
	 * the grid takes as many columns as the width allows. */
	if (self->root != NULL)
		redraw(self);
}

static void
gsurf_minibuffer_module_dispose(GObject *object)
{
	gsurf_minibuffer_deactivate(GSURF_MODULE(object));
	G_OBJECT_CLASS(gsurf_minibuffer_module_parent_class)->dispose(object);
}

static void
gsurf_minibuffer_module_class_init(GsurfMinibufferModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->dispose = gsurf_minibuffer_module_dispose;
	module_class->activate = gsurf_minibuffer_activate;
	module_class->deactivate = gsurf_minibuffer_deactivate;
	module_class->get_name = gsurf_minibuffer_get_name;
	module_class->get_description = gsurf_minibuffer_get_description;
	module_class->configure = gsurf_minibuffer_configure;
}

static void
gsurf_minibuffer_module_init(GsurfMinibufferModule *self)
{
	self->max_rows = DEFAULT_MAX_ROWS;
	self->label_width = DEFAULT_LABEL_WIDTH;
	self->which_key_max_desc = DEFAULT_MAX_DESC;
	self->column_gap = DEFAULT_COLUMN_GAP;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MINIBUFFER_MODULE;
}
