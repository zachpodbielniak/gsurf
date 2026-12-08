/*
 * gsurf-minibuffer-module.c - The minibuffer and echo area as GTK widgets
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Draws the window's core #GsurfMinibuffer (src/core/gsurf-minibuffer.h)
 * at the bottom of the window, laid out as szzl's bottom rows:
 *
 *   +----------------------------------------------------------+
 *   |  label of a match (32 chars)    its detail, dimmed       |  matches
 *   |  the selected match             (lighter row, bold)      |  (max_rows)
 *   | Find file: ~/src/gsurf/docs▏                             |  status line
 *   | RET accept  TAB complete  C-j/C-k move  C-g cancel       |  hint line
 *   +----------------------------------------------------------+
 *
 * The status line holds the prompt and its input with a thin caret at the
 * cursor, the keys of a half-typed sequence ("C-x-"), or a message. The
 * hint line names keys and what they do: the prompt's keys while one is
 * open, and while a key sequence is half typed every key that may follow
 * it (which-key), wrapping onto more lines when they do not fit. All
 * state and keys live in the core minibuffer; this module only follows
 * #GsurfMinibuffer::changed and claims the window, so the HTML overlay
 * the core draws otherwise (in the same layout) stays off. A window
 * without GTK chrome (the --lrg backends) is left to the overlay. Builds
 * against GTK3 and GTK4 through modules/include/gsurf-chrome-compat.h.
 *
 * Options (modules.minibuffer): max_rows (matches shown, default 8),
 * label_width (characters of the label column, default 32). See
 * docs/minibuffer.org.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <gtk/gtk.h>

#include "modules/include/gsurf-chrome-compat.h"

#define DEFAULT_MAX_ROWS    GSURF_MINIBUFFER_ROWS
#define DEFAULT_LABEL_WIDTH GSURF_MINIBUFFER_LABEL_CHARS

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
	".gsurf-minibuffer .mb-hints { background-color: #11111b; padding: 1px 8px; }";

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

/* One match: a mark, the container colour, the label in the accent
 * colour in a column of label_width characters, then the detail dimmed.
 * A match without a detail gives its label the whole row. */
static GtkWidget *
match_row(GsurfMinibufferModule *self, GsurfPromptCandidate *c, gboolean selected,
          gboolean marked, const gchar *input)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gboolean has_detail = c->detail != NULL && *c->detail != '\0';
	g_autofree gchar *label = highlighted(c->label, input, C_ACCENT);
	GtkWidget *name = markup_label(label, PANGO_ELLIPSIZE_END);

	gsurf_chrome_widget_add_class(row, "mb-row");
	if (selected)
		gsurf_chrome_widget_add_class(row, "mb-selected");
	if (marked)
		gsurf_chrome_box_pack(row, markup_label(
			"<span foreground=\"" C_ERROR "\">D </span>", PANGO_ELLIPSIZE_NONE), FALSE, 0);
	if (c->color != NULL && *c->color != '\0') {
		g_autofree gchar *swatch = g_markup_printf_escaped(
			"<span foreground=\"%s\">\u258C </span>", c->color);

		gsurf_chrome_box_pack(row, markup_label(swatch, PANGO_ELLIPSIZE_NONE), FALSE, 0);
	}
	if (has_detail) {
		g_autofree gchar *detail = highlighted(c->detail, input, C_SUBTEXT0);
		GtkWidget *rest = markup_label(detail, PANGO_ELLIPSIZE_END);

		gtk_label_set_width_chars(GTK_LABEL(name), self->label_width);
		gtk_label_set_max_width_chars(GTK_LABEL(name), self->label_width);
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

/* The matches: a window of max_rows around the selection. */
static gboolean
draw_matches(GsurfMinibufferModule *self, GsurfMinibuffer *mb)
{
	GPtrArray *matches = gsurf_minibuffer_get_matches(mb);
	gint selected = gsurf_minibuffer_get_selected(mb);
	gint n = (gint)matches->len;
	gint first = CLAMP(selected - self->max_rows / 2, 0, MAX(0, n - self->max_rows));
	gint i;

	for (i = first; i < n && i < first + self->max_rows; i++) {
		GtkWidget *row = match_row(self, g_ptr_array_index(matches, i), i == selected,
			gsurf_minibuffer_is_marked(mb, (guint)i), gsurf_minibuffer_get_input(mb));

		/* Shown one by one: on GTK3 the root is no-show-all (it starts
		 * hidden), so a show-all of it never reaches rows packed later. */
		gsurf_chrome_widget_show_all(row);
		gsurf_chrome_box_pack(self->list, row, FALSE, 0);
	}
	return n > 0;
}

/* The status line of a prompt: "Prompt: " in the accent colour, the
 * input with a thin caret at the cursor (none in a buffer list), and a
 * message beside it. */
static gchar *
prompt_markup(GsurfMinibuffer *mb)
{
	GsurfPromptRequest *req = gsurf_minibuffer_get_request(mb);
	const gchar *input = gsurf_minibuffer_get_input(mb);
	const gchar *message = gsurf_minibuffer_get_message(mb);
	const gchar *at = g_utf8_offset_to_pointer(input, gsurf_minibuffer_get_cursor(mb));
	g_autofree gchar *before = g_strndup(input, (gsize)(at - input));
	g_autofree gchar *prompt = NULL;
	g_autofree gchar *msg = NULL;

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
	return g_strconcat(prompt, msg, NULL);
}

/* Keep a "key what-it-does" pair whole on a wrapped hint line: spaces
 * become no-break spaces, and a word joiner follows each hyphen (Pango
 * would break "C-w" after its "C-"). */
static gchar *
no_break(const gchar *text)
{
	g_auto(GStrv) words = g_strsplit(text, " ", -1);
	g_autofree gchar *joined = g_strjoinv("\u00A0", words);
	g_auto(GStrv) parts = g_strsplit(joined, "-", -1);

	return g_strjoinv("-\u2060", parts);
}

/* The hint line: "key what-it-does" pairs, the key in the accent colour
 * and bold, what it does dimmed (a prefix in blue); %NULL when empty. */
static gchar *
hints_markup(GsurfMinibuffer *mb)
{
	GPtrArray *hints = gsurf_minibuffer_get_hints(mb);
	g_autoptr(GString) out = g_string_new(NULL);
	guint i;

	if (hints->len == 0)
		return NULL;
	for (i = 0; i < hints->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(hints, i);
		g_autofree gchar *description = gsurf_keymap_entry_describe(e);
		g_autofree gchar *key = no_break(e->key);
		g_autofree gchar *what = no_break(description);
		g_autofree gchar *pair = g_markup_printf_escaped(
			"<span foreground=\"" C_ACCENT "\"><b>%s</b></span>"
			"\u00A0<span foreground=\"%s\">%s</span>",
			key, e->is_prefix ? C_ACCENT2 : C_OVERLAY1, what);

		if (i > 0)
			g_string_append(out, "   ");
		g_string_append(out, pair);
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
	hints = hints_markup(mb);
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

/* --- Module --- */

static const gchar *gsurf_minibuffer_get_name(GsurfModule *m) { return "minibuffer"; }
static const gchar *gsurf_minibuffer_get_description(GsurfModule *m)
{
	return "Emacs-style minibuffer at the bottom of the window, szzl style: matches, "
	       "the prompt line and a hint line of keys and what they do";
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
	gsurf_chrome_label_set_wrap(self->hints, TRUE);
	gsurf_chrome_box_pack(self->root, self->list, FALSE, 0);
	gsurf_chrome_box_pack(self->root, self->line, FALSE, 0);
	gsurf_chrome_box_pack(self->root, self->hints, FALSE, 0);
	gsurf_chrome_widget_start_hidden(self->root);
	self->css = gsurf_chrome_css_provider_new(module_css);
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
	if (self->root != NULL) {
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
	/* columns (0.7.0, the which-key grid) is accepted and has no effect:
	 * the hint line wraps instead. */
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
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MINIBUFFER_MODULE;
}
