/*
 * gsurf-minibuffer-module.c - The minibuffer and echo area as GTK widgets
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Draws the window's core #GsurfMinibuffer (src/core/gsurf-minibuffer.h)
 * at the bottom of the window, Emacs style: the candidate list (vertico
 * like) above the input line, the which-key grid of a half-typed key
 * sequence, and messages. All state and keys live in the core minibuffer;
 * this module only follows #GsurfMinibuffer::changed and claims the
 * window, so the HTML overlay the core draws otherwise stays off. A
 * window without GTK chrome (the --lrg backends) is left to the overlay.
 * Builds against GTK3 and GTK4 through modules/include/gsurf-chrome-compat.h.
 *
 * Options (modules.minibuffer): max_rows (candidates shown, default 12),
 * columns (which-key columns, default 4). See docs/minibuffer.org.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <yaml-glib.h>
#include <gtk/gtk.h>

#include "modules/include/gsurf-chrome-compat.h"

#define DEFAULT_MAX_ROWS 12
#define DEFAULT_COLUMNS  4

#define GSURF_TYPE_MINIBUFFER_MODULE (gsurf_minibuffer_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfMinibufferModule, gsurf_minibuffer_module,
                     GSURF, MINIBUFFER_MODULE, GsurfModule)

struct _GsurfMinibufferModule
{
	GsurfModule      parent_instance;

	gint             max_rows;
	gint             columns;

	GsurfWindow     *window;      /* weak */
	GsurfMinibuffer *minibuffer;  /* ref */
	gulong           changed_id;
	GtkWidget       *root;        /* owned (ref_sink): the whole area */
	GtkWidget       *list;        /* candidate rows */
	GtkWidget       *grid;        /* which-key */
	GtkWidget       *line;        /* prompt + input, or the message */
	GtkCssProvider  *css;
};

G_DEFINE_FINAL_TYPE(GsurfMinibufferModule, gsurf_minibuffer_module, GSURF_TYPE_MODULE)

/* Catppuccin Mocha, as the rest of gsurf's chrome. */
static const gchar module_css[] =
	".gsurf-minibuffer { background-color: #181825; color: #cdd6f4; "
	"  border-top: 1px solid #45475a; padding: 2px 6px; font-family: monospace; }"
	".gsurf-minibuffer label { color: #cdd6f4; }"
	".gsurf-minibuffer .mb-selected { background-color: #313244; }"
	".gsurf-minibuffer .mb-row { padding: 0 4px; }";

/* --- Drawing --- */

/* "label  detail" with the label coloured by the candidate's colour. */
static gchar *
row_markup(GsurfPromptCandidate *c, gboolean selected, gboolean marked)
{
	g_autofree gchar *label = g_markup_printf_escaped("%s", c->label);
	g_autofree gchar *detail = c->detail != NULL ? g_markup_printf_escaped("%s", c->detail)
	                                             : g_strdup("");
	const gchar *fg = selected ? "#89b4fa" : (c->color != NULL ? c->color : "#cdd6f4");

	return g_strdup_printf("%s<span foreground=\"%s\">%s</span>"
		"<span foreground=\"#6c7086\">  %s</span>",
		marked ? "<span foreground=\"#f38ba8\">D </span>" : "", fg, label, detail);
}

/* The prompt, the input with a block cursor, and a message beside it. */
static gchar *
line_markup(GsurfMinibuffer *mb)
{
	GsurfPromptRequest *req = gsurf_minibuffer_get_request(mb);
	const gchar *input = gsurf_minibuffer_get_input(mb);
	const gchar *message = gsurf_minibuffer_get_message(mb);
	guint cursor = gsurf_minibuffer_get_cursor(mb);
	const gchar *at = g_utf8_offset_to_pointer(input, cursor);
	const gchar *after = *at != '\0' ? g_utf8_next_char(at) : at;
	g_autofree gchar *before = g_strndup(input, (gsize)(at - input));
	g_autofree gchar *under = *at != '\0' ? g_strndup(at, (gsize)(after - at)) : g_strdup(" ");
	g_autofree gchar *prompt = NULL;
	g_autofree gchar *msg = NULL;

	if (gsurf_prompt_request_get_list_mode(req))
		prompt = g_markup_printf_escaped("<span foreground=\"#89b4fa\">%s</span>"
			"<span foreground=\"#6c7086\">  RET choose  d mark  u unmark  x kill  q quit</span>",
			gsurf_prompt_request_get_prompt(req));
	else
		prompt = g_markup_printf_escaped("<span foreground=\"#89b4fa\">%s</span>%s"
			"<span background=\"#cdd6f4\" foreground=\"#181825\">%s</span>%s",
			gsurf_prompt_request_get_prompt(req), before, under, after);
	msg = message != NULL
		? g_markup_printf_escaped("<span foreground=\"#f9e2af\">  %s</span>", message)
		: g_strdup("");
	return g_strconcat(prompt, msg, NULL);
}

static GtkWidget *
markup_label(const gchar *markup)
{
	GtkWidget *label = gtk_label_new(NULL);

	gtk_label_set_markup(GTK_LABEL(label), markup);
	gtk_label_set_xalign(GTK_LABEL(label), 0.0);
	gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
	gsurf_chrome_widget_add_class(label, "mb-row");
	return label;
}

/* Rows of the candidate list: a window of max_rows around the selection. */
static void
draw_matches(GsurfMinibufferModule *self, GsurfMinibuffer *mb)
{
	GPtrArray *matches = gsurf_minibuffer_get_matches(mb);
	gint selected = gsurf_minibuffer_get_selected(mb);
	gint n = (gint)matches->len;
	gint first = CLAMP(selected - self->max_rows / 2, 0, MAX(0, n - self->max_rows));
	gint i;

	for (i = first; i < n && i < first + self->max_rows; i++) {
		g_autofree gchar *markup = row_markup(g_ptr_array_index(matches, i), i == selected,
			gsurf_minibuffer_is_marked(mb, (guint)i));
		GtkWidget *row = markup_label(markup);

		if (i == selected)
			gsurf_chrome_widget_add_class(row, "mb-selected");
		gsurf_chrome_box_pack(self->list, row, FALSE, 0);
	}
}

/* which-key: "C-x-" then a grid of "key  description". */
static void
draw_echo(GsurfMinibufferModule *self, GsurfMinibuffer *mb)
{
	GPtrArray *entries = gsurf_minibuffer_get_echo_entries(mb);
	g_autofree gchar *head = g_markup_printf_escaped("<span foreground=\"#89b4fa\">%s-</span>",
		gsurf_minibuffer_get_echo_sequence(mb));
	guint i;

	gtk_label_set_markup(GTK_LABEL(self->line), head);
	for (i = 0; entries != NULL && i < entries->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(entries, i);
		g_autofree gchar *description = gsurf_keymap_entry_describe(e);
		g_autofree gchar *markup = g_markup_printf_escaped(
			"<span foreground=\"#f9e2af\">%s</span>  <span foreground=\"%s\">%s</span>",
			e->key, e->is_prefix ? "#cba6f7" : "#a6adc8", description);

		gtk_grid_attach(GTK_GRID(self->grid), markup_label(markup),
			(gint)(i % (guint)self->columns), (gint)(i / (guint)self->columns), 1, 1);
	}
}

/* Redraw from the minibuffer's state. */
static void
redraw(GsurfMinibufferModule *self)
{
	GsurfMinibuffer *mb = self->minibuffer;
	GsurfMinibufferState state;

	if (mb == NULL || self->root == NULL)
		return;
	state = gsurf_minibuffer_get_state(mb);
	gsurf_chrome_box_clear(self->list);
	gsurf_chrome_grid_clear(self->grid);

	switch (state) {
	case GSURF_MINIBUFFER_PROMPT: {
		g_autofree gchar *markup = line_markup(mb);

		draw_matches(self, mb);
		gtk_label_set_markup(GTK_LABEL(self->line), markup);
		break;
	}
	case GSURF_MINIBUFFER_ECHO:
		draw_echo(self, mb);
		break;
	case GSURF_MINIBUFFER_MESSAGE: {
		g_autofree gchar *markup = g_markup_printf_escaped(
			"<span foreground=\"#f9e2af\">%s</span>", gsurf_minibuffer_get_message(mb));

		gtk_label_set_markup(GTK_LABEL(self->line), markup);
		break;
	}
	case GSURF_MINIBUFFER_HIDDEN:
	default:
		gtk_widget_set_visible(self->root, FALSE);
		return;
	}
	gsurf_chrome_widget_show_all(self->root);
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
	return "Emacs-style minibuffer and which-key echo area at the bottom of the window";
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
	self->grid = gtk_grid_new();
	gtk_grid_set_column_spacing(GTK_GRID(self->grid), 24);
	gtk_grid_set_column_homogeneous(GTK_GRID(self->grid), TRUE);
	self->line = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(self->line), 0.0);
	gtk_label_set_ellipsize(GTK_LABEL(self->line), PANGO_ELLIPSIZE_END);
	gsurf_chrome_box_pack(self->root, self->list, FALSE, 0);
	gsurf_chrome_box_pack(self->root, self->line, FALSE, 0);
	gsurf_chrome_box_pack(self->root, self->grid, FALSE, 0);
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
		self->list = self->grid = self->line = NULL;
	}
	if (self->css != NULL) {
		gsurf_chrome_css_provider_remove(self->css);
		g_clear_object(&self->css);
	}
}

static void
gsurf_minibuffer_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfMinibufferModule *self = GSURF_MINIBUFFER_MODULE(module);
	YamlNode *node = gsurf_config_get_module_node(config_ptr, "minibuffer");
	YamlMapping *m;

	self->max_rows = DEFAULT_MAX_ROWS;
	self->columns = DEFAULT_COLUMNS;
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING)
		return;
	m = yaml_node_get_mapping(node);
	if (yaml_mapping_has_member(m, "max_rows")) {
		gint64 v = yaml_mapping_get_int_member(m, "max_rows");

		if (v < 1 || v > 100)
			g_warning("minibuffer.max_rows must be 1 to 100; keeping %d", self->max_rows);
		else
			self->max_rows = (gint)v;
	}
	if (yaml_mapping_has_member(m, "columns")) {
		gint64 v = yaml_mapping_get_int_member(m, "columns");

		if (v < 1 || v > 12)
			g_warning("minibuffer.columns must be 1 to 12; keeping %d", self->columns);
		else
			self->columns = (gint)v;
	}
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
	self->columns = DEFAULT_COLUMNS;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MINIBUFFER_MODULE;
}
