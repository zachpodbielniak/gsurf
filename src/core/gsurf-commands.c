/*
 * gsurf-commands.c - The core commands of keymap profiles and M-x
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "core/gsurf-commands.h"

#include "config/gsurf-config.h"
#include "config/gsurf-keymap.h"
#include "core/gsurf-view.h"
#include "module/gsurf-module-manager.h"
#include "window/gsurf-window.h"
#include "window/gsurf-window-layout.h"

#include <gio/gio.h>

/* Every command but layout-command needs a view to act on. */
static gboolean
need_view(GsurfView *view, const gchar *command, GError **error)
{
	if (view != NULL)
		return TRUE;
	g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "%s: there is no view", command);
	return FALSE;
}

/* @input through the URI handler modules (a search for plain words). */
static gchar *
rewrite(const gchar *input)
{
	gchar *rewritten = gsurf_module_manager_dispatch_rewrite_uri(
		gsurf_module_manager_get_default(), input);

	return rewritten != NULL ? rewritten : g_strdup(input);
}

/* open URL: load in this view. */
static gboolean
cmd_open(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
         GError **error)
{
	g_autofree gchar *uri = NULL;

	(void)window;
	(void)data;
	if (!need_view(view, "open", error))
		return FALSE;
	uri = rewrite(args);
	gsurf_view_load_uri(view, uri);
	return TRUE;
}

/* tab-open URL: a new tab, opened by whoever hosts new views. */
static gboolean
cmd_tab_open(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
             GError **error)
{
	g_autofree gchar *uri = NULL;

	(void)window;
	(void)data;
	if (!need_view(view, "tab-open", error))
		return FALSE;
	if (!gsurf_view_has_new_view_handler(view)) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"tab-open: this host opens no new views");
		return FALSE;
	}
	uri = rewrite(args);
	if (!gsurf_view_request_new_view(view, uri, FALSE)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "tab-open: '%s' was not opened", uri);
		return FALSE;
	}
	return TRUE;
}

/* layout-command CMD: the window layout's command language (wmux). */
static gboolean
cmd_layout_command(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	GsurfWindowLayout *layout;

	(void)view;
	(void)data;
	layout = window != NULL ? gsurf_window_get_layout(window) : NULL;
	if (layout == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"layout-command: no window layout (wmux) is active");
		return FALSE;
	}
	return gsurf_window_layout_run_command(layout, window, args, error);
}

/* keymap-profile NAME */
static gboolean
cmd_keymap_profile(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	(void)window;
	(void)view;
	(void)data;
	return gsurf_keymap_manager_set_profile(gsurf_keymap_manager_get_default(), args, error);
}

/* js CODE: fire and forget, in the page's world. */
static gboolean
cmd_js(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data, GError **error)
{
	(void)window;
	(void)data;
	if (!need_view(view, "js", error))
		return FALSE;
	gsurf_view_run_javascript_async(view, args, NULL, NULL, NULL);
	return TRUE;
}

/* inspector: the web inspector of this view. */
static gboolean
cmd_inspector(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
              GError **error)
{
	(void)window;
	(void)args;
	(void)data;
	if (!need_view(view, "inspector", error))
		return FALSE;
	gsurf_view_show_inspector(view);
	return TRUE;
}

/* The boolean web engine settings toggle-setting flips, by config name. */
static gboolean *
setting_field(GsurfSettings *s, const gchar *name)
{
	static const struct { const gchar *name; gsize offset; } fields[] = {
		{ "javascript",       G_STRUCT_OFFSET(GsurfSettings, javascript) },
		{ "images",           G_STRUCT_OFFSET(GsurfSettings, images) },
		{ "webgl",            G_STRUCT_OFFSET(GsurfSettings, webgl) },
		{ "webaudio",         G_STRUCT_OFFSET(GsurfSettings, webaudio) },
		{ "media_stream",     G_STRUCT_OFFSET(GsurfSettings, media_stream) },
		{ "webrtc",           G_STRUCT_OFFSET(GsurfSettings, webrtc) },
		{ "plugins",          G_STRUCT_OFFSET(GsurfSettings, plugins) },
		{ "smooth_scrolling", G_STRUCT_OFFSET(GsurfSettings, smooth_scrolling) },
		{ "caret_browsing",   G_STRUCT_OFFSET(GsurfSettings, caret_browsing) },
		{ "site_quirks",      G_STRUCT_OFFSET(GsurfSettings, site_quirks) },
		{ "developer_extras", G_STRUCT_OFFSET(GsurfSettings, developer_extras) },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(fields); i++)
		if (g_strcmp0(name, fields[i].name) == 0)
			return &G_STRUCT_MEMBER(gboolean, s, fields[i].offset);
	return NULL;
}

/* toggle-setting NAME: flip a boolean web engine setting for this view,
 * as the toggles module's keys do. */
static gboolean
cmd_toggle_setting(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                   GError **error)
{
	GsurfConfig *config = gsurf_config_get_default();
	gboolean *field;

	(void)window;
	(void)data;
	if (!need_view(view, "toggle-setting", error))
		return FALSE;
	if (config == NULL || config->settings == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"toggle-setting: there is no configuration");
		return FALSE;
	}
	field = setting_field(config->settings, args);
	if (field == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"toggle-setting: '%s' is not a setting (javascript, images, webgl, webaudio, "
			"media_stream, webrtc, plugins, smooth_scrolling, caret_browsing, site_quirks, "
			"developer_extras)", args);
		return FALSE;
	}
	*field = !*field;
	gsurf_view_apply_settings(view, config->settings);
	return TRUE;
}

void
gsurf_commands_register_core(GsurfModuleManager *manager)
{
	gsurf_module_manager_register_command(manager, "inspector",
		"Show the web inspector of this view",
		GSURF_COMMAND_NONE, cmd_inspector, NULL, NULL);
	gsurf_module_manager_register_command(manager, "toggle-setting",
		"Flip a web engine setting for this view (javascript, images, webgl, ...)",
		GSURF_COMMAND_TAKES_ARGS, cmd_toggle_setting, NULL, NULL);
	gsurf_module_manager_register_command(manager, "open",
		"Load a URL (or search for the words) in this view",
		GSURF_COMMAND_TAKES_ARGS, cmd_open, NULL, NULL);
	gsurf_module_manager_register_command(manager, "tab-open",
		"Open a URL (or search for the words) in a new tab",
		GSURF_COMMAND_TAKES_ARGS, cmd_tab_open, NULL, NULL);
	gsurf_module_manager_register_command(manager, "layout-command",
		"Run a window layout command (wmux: split-window -h, select-pane -L, ...)",
		GSURF_COMMAND_TAKES_ARGS, cmd_layout_command, NULL, NULL);
	gsurf_module_manager_register_command(manager, "keymap-profile",
		"Switch keymap profiles (default, vim, doom, emacs, ...)",
		GSURF_COMMAND_TAKES_ARGS, cmd_keymap_profile, NULL, NULL);
	gsurf_module_manager_register_command(manager, "js",
		"Run JavaScript in the page",
		GSURF_COMMAND_TAKES_ARGS, cmd_js, NULL, NULL);
}
