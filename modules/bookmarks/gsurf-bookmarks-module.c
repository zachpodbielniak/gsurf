/*
 * gsurf-bookmarks-module.c - Save and recall bookmarks
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfInputHandler: a key appends the current URI to a
 * bookmarks file; another runs dmenu over it and loads the selection.
 * Ports surf's bookmarking patch.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>

/* The defaults of `dmenu_cmd`, `key_add` and `key_open`. */
#define DEFAULT_DMENU_CMD "dmenu -l 20 -i"
#define DEFAULT_KEY_ADD   "Ctrl+d"
#define DEFAULT_KEY_OPEN  "Ctrl+Shift+d"

#define GSURF_TYPE_BOOKMARKS_MODULE (gsurf_bookmarks_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfBookmarksModule, gsurf_bookmarks_module,
                     GSURF, BOOKMARKS_MODULE, GsurfModule)

struct _GsurfBookmarksModule
{
	GsurfModule parent_instance;
	gchar *file;
	gchar *dmenu_cmd;
	gchar *key_add;
	gchar *key_open;
};

static void gsurf_bookmarks_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_bookmarks_keybind_init(GsurfKeybindProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfBookmarksModule, gsurf_bookmarks_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_bookmarks_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_bookmarks_keybind_init))

/* The bookmarks file when `file` is not set: $XDG_DATA_HOME/gsurf/bookmarks. */
static gchar *
default_file(void)
{
	return g_build_filename(g_get_user_data_dir(), "gsurf", "bookmarks", NULL);
}

/* Run "dmenu_cmd < file" and return the selected line, or NULL. */
static gchar *
dmenu_pick(GsurfBookmarksModule *self)
{
	g_autofree gchar *quoted = g_shell_quote(self->file);
	g_autofree gchar *cmd = g_strdup_printf("%s < %s", self->dmenu_cmd, quoted);
	gchar *argv[] = { "sh", "-c", cmd, NULL };
	g_autofree gchar *out = NULL;
	g_autoptr(GError) error = NULL;

	if (!g_spawn_sync(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL,
			&out, NULL, NULL, &error)) {
		g_warning("gsurf bookmarks: %s", error->message);
		return NULL;
	}
	if (out != NULL)
		g_strstrip(out);
	if (out == NULL || *out == '\0')
		return NULL;
	return g_steal_pointer(&out);
}

/*
 * bookmark_add:
 * @self: the module
 * @view: the view whose page to bookmark
 * @error: return location for a #GError
 *
 * Appends @view's URI to the bookmarks file.
 *
 * Returns: whether the bookmark is in the file; %FALSE with @error set
 *   when the view has no address or the file cannot be written
 */
static gboolean
bookmark_add(GsurfBookmarksModule *self, GsurfView *view, GError **error)
{
	const gchar *uri = gsurf_view_get_uri(view);
	gboolean written;
	gint err;
	FILE *f;

	if (uri == NULL || *uri == '\0') {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"bookmarks: this tab has no address");
		return FALSE;
	}
	f = fopen(self->file, "a");
	err = errno;
	if (f != NULL) {
		/* A full disk shows at the flush, and some file systems report
		 * it only at the close: both count. */
		written = fprintf(f, "%s\n", uri) >= 0 && fflush(f) == 0;
		err = errno;
		if (fclose(f) != 0 && written) {
			written = FALSE;
			err = errno;
		}
		if (written)
			return TRUE;
	}
	g_set_error(error, G_IO_ERROR, g_io_error_from_errno(err),
		"bookmarks: cannot write '%s': %s", self->file, g_strerror(err));
	return FALSE;
}

/* Pick a bookmark with dmenu and load it in @view. */
static void
bookmark_open(GsurfBookmarksModule *self, GsurfView *view)
{
	g_autofree gchar *sel = dmenu_pick(self);

	if (sel != NULL)
		gsurf_view_load_uri(view, sel);
}

static gboolean
gsurf_bookmarks_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                                 guint keyval, guint keycode, guint state, GsurfModePolicy mode)
{
	GsurfBookmarksModule *self = GSURF_BOOKMARKS_MODULE(handler);

	if (view == NULL || self->file == NULL)
		return FALSE;

	if (self->key_add && gsurf_keys_match(keyval, state, self->key_add)) {
		g_autoptr(GError) error = NULL;

		if (!bookmark_add(self, view, &error)) {
			g_warning("gsurf %s", error->message);
			gsurf_keymap_manager_show_message(gsurf_keymap_manager_get_default(),
				gsurf_module_manager_get_active_window(
					gsurf_module_manager_get_default()), error->message);
		}
		return TRUE;
	}
	if (self->key_open && gsurf_keys_match(keyval, state, self->key_open)) {
		bookmark_open(self, view);
		return TRUE;
	}
	return FALSE;
}

/* The bookmark-add and bookmark-open commands (keymap profiles, M-x). */
static gboolean
cmd_bookmark(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
             GError **error, gboolean add)
{
	GsurfBookmarksModule *self = GSURF_BOOKMARKS_MODULE(user_data);

	(void)window;
	(void)args;
	if (view == NULL || self->file == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			view == NULL ? "bookmarks: there is no view" : "bookmarks: no bookmarks file");
		return FALSE;
	}
	if (add)
		return bookmark_add(self, view, error);
	bookmark_open(self, view);
	return TRUE;
}

static gboolean
cmd_bookmark_add(GsurfWindow *w, GsurfView *v, const gchar *a, gpointer d, GError **e)
{
	return cmd_bookmark(w, v, a, d, e, TRUE);
}

static gboolean
cmd_bookmark_open(GsurfWindow *w, GsurfView *v, const gchar *a, gpointer d, GError **e)
{
	return cmd_bookmark(w, v, a, d, e, FALSE);
}

static void
gsurf_bookmarks_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_bookmarks_handle_key_event;
}

static void
gsurf_bookmarks_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfBookmarksModule *self = GSURF_BOOKMARKS_MODULE(provider);

	gsurf_keybind_help_append(entries, self->key_add,
		"Bookmark the current URI", "bookmarks", "bookmark-add");
	gsurf_keybind_help_append(entries, self->key_open,
		"Open a bookmark", "bookmarks", "bookmark-open");
}

static void
gsurf_bookmarks_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_bookmarks_list_keybinds;
}

static const gchar *gsurf_bookmarks_get_name(GsurfModule *m) { return "bookmarks"; }
static const gchar *gsurf_bookmarks_get_description(GsurfModule *m)
{
	return "Save and recall bookmarks via dmenu";
}

static gchar *
expand(const gchar *p)
{
	/* "~/" and relative paths (against the launch directory). */
	return gsurf_resolve_path(p);
}

/* A key option: %NULL or "" unbinds it. */
static gchar *
dup_key(const gchar *key)
{
	return (key != NULL && *key != '\0') ? g_strdup(key) : NULL;
}

/**
 * gsurf_bookmarks_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.bookmarks,
 * #GsurfBookmarksConfig), from YAML or a C config alike: a %NULL `file` is
 * the default ($XDG_DATA_HOME/gsurf/bookmarks) and "" turns bookmarks
 * off; a %NULL or empty `dmenu_cmd` is the default picker; a %NULL or
 * empty key unbinds it. The file's directory is created. Without a
 * config every option is its default.
 */
static void
gsurf_bookmarks_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfBookmarksModule *self = GSURF_BOOKMARKS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfBookmarksConfig *opts = (config != NULL) ? &config->modules.bookmarks : NULL;

	/* 1. The file: the default, a path, or none at all. */
	g_free(self->file);
	if (opts == NULL || opts->file == NULL)
		self->file = default_file();
	else if (*opts->file == '\0')
		self->file = NULL;
	else
		self->file = expand(opts->file);
	if (self->file != NULL) {
		g_autofree gchar *dir = g_path_get_dirname(self->file);

		g_mkdir_with_parents(dir, 0755);
	}

	/* 2. The picker and the keys. */
	g_free(self->dmenu_cmd);
	self->dmenu_cmd = g_strdup((opts != NULL && opts->dmenu_cmd != NULL && *opts->dmenu_cmd != '\0')
		? opts->dmenu_cmd : DEFAULT_DMENU_CMD);
	g_free(self->key_add);
	self->key_add = dup_key(opts != NULL ? opts->key_add : DEFAULT_KEY_ADD);
	g_free(self->key_open);
	self->key_open = dup_key(opts != NULL ? opts->key_open : DEFAULT_KEY_OPEN);
}

static gboolean
gsurf_bookmarks_activate(GsurfModule *m)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_module_manager_register_command(mgr, "bookmark-add",
		"Add this page to the bookmarks", GSURF_COMMAND_NONE, cmd_bookmark_add, m, NULL);
	gsurf_module_manager_register_command(mgr, "bookmark-open",
		"Pick a bookmark and open it", GSURF_COMMAND_NONE, cmd_bookmark_open, m, NULL);
	return TRUE;
}

static void
gsurf_bookmarks_deactivate(GsurfModule *m)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	(void)m;
	gsurf_module_manager_unregister_command(mgr, "bookmark-add");
	gsurf_module_manager_unregister_command(mgr, "bookmark-open");
}

static void
gsurf_bookmarks_module_finalize(GObject *object)
{
	GsurfBookmarksModule *self = GSURF_BOOKMARKS_MODULE(object);
	g_clear_pointer(&self->file, g_free);
	g_clear_pointer(&self->dmenu_cmd, g_free);
	g_clear_pointer(&self->key_add, g_free);
	g_clear_pointer(&self->key_open, g_free);
	G_OBJECT_CLASS(gsurf_bookmarks_module_parent_class)->finalize(object);
}

static void
gsurf_bookmarks_module_class_init(GsurfBookmarksModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_bookmarks_module_finalize;
	module_class->activate = gsurf_bookmarks_activate;
	module_class->deactivate = gsurf_bookmarks_deactivate;
	module_class->get_name = gsurf_bookmarks_get_name;
	module_class->get_description = gsurf_bookmarks_get_description;
	module_class->configure = gsurf_bookmarks_configure;
}

static void
gsurf_bookmarks_module_init(GsurfBookmarksModule *self)
{
	self->file = default_file();
	self->dmenu_cmd = g_strdup(DEFAULT_DMENU_CMD);
	self->key_add = g_strdup(DEFAULT_KEY_ADD);
	self->key_open = g_strdup(DEFAULT_KEY_OPEN);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_BOOKMARKS_MODULE;
}
