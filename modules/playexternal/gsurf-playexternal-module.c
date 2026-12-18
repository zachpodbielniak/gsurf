/*
 * gsurf-playexternal-module.c - Send the current URI to an external player
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfInputHandler (a configurable key pipes the active
 * view's URI to an external command, mpv by default) and
 * #GsurfContextMenuProvider (a "Play externally" entry on link/media
 * right-click). Ports surf's playexternal patch.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

/* The defaults of `command` and `key`. */
#define DEFAULT_COMMAND "mpv --"
#define DEFAULT_KEY     "Ctrl+m"

#define GSURF_TYPE_PLAYEXTERNAL_MODULE (gsurf_playexternal_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfPlayexternalModule, gsurf_playexternal_module,
                     GSURF, PLAYEXTERNAL_MODULE, GsurfModule)

struct _GsurfPlayexternalModule
{
	GsurfModule parent_instance;
	gchar *command;
	gchar *key;
};

static void gsurf_playexternal_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_playexternal_menu_init(GsurfContextMenuProviderInterface *iface);
static void gsurf_playexternal_keybind_init(GsurfKeybindProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfPlayexternalModule, gsurf_playexternal_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_playexternal_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_CONTEXT_MENU_PROVIDER, gsurf_playexternal_menu_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_playexternal_keybind_init))

static void play_external(GsurfPlayexternalModule *self, GsurfView *view);

static gboolean
gsurf_playexternal_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                                    guint keyval, guint keycode, guint state,
                                    GsurfModePolicy mode)
{
	GsurfPlayexternalModule *self = GSURF_PLAYEXTERNAL_MODULE(handler);

	if (view == NULL || self->key == NULL)
		return FALSE;
	if (!gsurf_keys_match(keyval, state, self->key))
		return FALSE;
	play_external(self, view);
	return TRUE;
}

/* Hand @view's URI to the external player command. */
static void
play_external(GsurfPlayexternalModule *self, GsurfView *view)
{
	const gchar *uri;
	gchar **argv = NULL;
	GPtrArray *args;
	g_autoptr(GError) error = NULL;
	gchar **cmd_parts;
	guint i;

	uri = gsurf_view_get_uri(view);
	if (uri == NULL || *uri == '\0')
		return;

	/* Build argv from the command plus the URI. The command is split as
	 * a shell would (quotes kept together), exactly as the context menu's
	 * "Play externally" runs it (g_spawn_command_line_async()): a key and
	 * the menu used to split "mpv --title 'My player'" differently. */
	if (!g_shell_parse_argv(self->command ? self->command : DEFAULT_COMMAND, NULL, &cmd_parts,
	                        &error)) {
		g_warning("gsurf playexternal: command: %s", error->message);
		return;
	}
	args = g_ptr_array_new();
	for (i = 0; cmd_parts[i] != NULL; i++)
		g_ptr_array_add(args, cmd_parts[i]);
	g_ptr_array_add(args, (gpointer)uri);
	g_ptr_array_add(args, NULL);
	argv = (gchar **)args->pdata;

	if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH,
			NULL, NULL, NULL, &error))
		g_warning("gsurf playexternal: %s", error->message);

	g_ptr_array_free(args, TRUE);
	g_strfreev(cmd_parts);
}

/* The play-external command (keymap profiles, M-x). */
static gboolean
cmd_play_external(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
                  GError **error)
{
	(void)window;
	(void)args;
	if (view == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"play-external: there is no view");
		return FALSE;
	}
	play_external(GSURF_PLAYEXTERNAL_MODULE(user_data), view);
	return TRUE;
}

static void
gsurf_playexternal_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_playexternal_handle_key_event;
}

static void
gsurf_playexternal_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfPlayexternalModule *self = GSURF_PLAYEXTERNAL_MODULE(provider);

	gsurf_keybind_help_append(entries, self->key,
		"Play the current URI in an external player", "playexternal", "play-external");
}

static void
gsurf_playexternal_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_playexternal_list_keybinds;
}

/* Add a "Play externally" entry when right-clicking a link or media. The
 * menu item carries the resolved shell command in its arg; the backend
 * spawns it on activation. */
static void
gsurf_playexternal_populate(GsurfContextMenuProvider *provider, GsurfHitTest *hit,
                            GPtrArray *items)
{
	GsurfPlayexternalModule *self = GSURF_PLAYEXTERNAL_MODULE(provider);
	const gchar *uri = NULL;
	GsurfMenuItem *item;
	g_autofree gchar *quoted = NULL;
	g_autofree gchar *cmd = NULL;

	if (gsurf_hit_test_context_is_media(hit))
		uri = gsurf_hit_test_get_media_uri(hit);
	else if (gsurf_hit_test_context_is_link(hit))
		uri = gsurf_hit_test_get_link_uri(hit);
	if (uri == NULL || *uri == '\0')
		return;

	quoted = g_shell_quote(uri);
	cmd = g_strdup_printf("%s %s", self->command ? self->command : DEFAULT_COMMAND, quoted);

	item = gsurf_menu_item_new();
	gsurf_menu_item_set_label(item, "Play externally");
	gsurf_menu_item_set_action(item, "spawn");
	gsurf_menu_item_set_arg(item, cmd);
	g_ptr_array_add(items, item);
}

static void
gsurf_playexternal_menu_init(GsurfContextMenuProviderInterface *iface)
{
	iface->populate = gsurf_playexternal_populate;
}

static const gchar *gsurf_playexternal_get_name(GsurfModule *m) { return "playexternal"; }
static const gchar *gsurf_playexternal_get_description(GsurfModule *m)
{
	return "Send the current URI to an external player (mpv)";
}

/**
 * gsurf_playexternal_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.playexternal,
 * #GsurfPlayexternalConfig), from YAML or a C config alike. A %NULL or
 * empty `command` is the default player; a %NULL or empty `key` unbinds
 * the key. Without a config both are their defaults.
 */
static void
gsurf_playexternal_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfPlayexternalModule *self = GSURF_PLAYEXTERNAL_MODULE(module);
	GsurfConfig *config = config_ptr;
	const gchar *command = (config != NULL) ? config->modules.playexternal.command : NULL;
	const gchar *key = (config != NULL) ? config->modules.playexternal.key : DEFAULT_KEY;

	g_free(self->command);
	self->command = g_strdup((command != NULL && *command != '\0') ? command : DEFAULT_COMMAND);
	g_free(self->key);
	self->key = (key != NULL && *key != '\0') ? g_strdup(key) : NULL;
}

static gboolean
gsurf_playexternal_activate(GsurfModule *m)
{
	gsurf_module_manager_register_command(gsurf_module_manager_get_default(),
		"play-external", "Play this page's media in the external player",
		GSURF_COMMAND_NONE, cmd_play_external, m, NULL);
	return TRUE;
}

static void
gsurf_playexternal_deactivate(GsurfModule *m)
{
	(void)m;
	gsurf_module_manager_unregister_command(gsurf_module_manager_get_default(),
		"play-external");
}

static void
gsurf_playexternal_module_finalize(GObject *object)
{
	GsurfPlayexternalModule *self = GSURF_PLAYEXTERNAL_MODULE(object);

	g_clear_pointer(&self->command, g_free);
	g_clear_pointer(&self->key, g_free);

	G_OBJECT_CLASS(gsurf_playexternal_module_parent_class)->finalize(object);
}

static void
gsurf_playexternal_module_class_init(GsurfPlayexternalModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_playexternal_module_finalize;
	module_class->activate = gsurf_playexternal_activate;
	module_class->deactivate = gsurf_playexternal_deactivate;
	module_class->get_name = gsurf_playexternal_get_name;
	module_class->get_description = gsurf_playexternal_get_description;
	module_class->configure = gsurf_playexternal_configure;
}

static void
gsurf_playexternal_module_init(GsurfPlayexternalModule *self)
{
	self->command = g_strdup(DEFAULT_COMMAND);
	self->key = g_strdup(DEFAULT_KEY);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_PLAYEXTERNAL_MODULE;
}
