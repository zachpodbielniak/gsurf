/*
 * gsurf-config-binds.c - Bind a key or a mouse button to a C callback
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Registers the callback as a command and binds the key or button to the
 * command's name. See gsurf-config-binds.h.
 */

#include "config/gsurf-config-binds.h"
#include "util/gsurf-keys.h"

/* Register @func as @name, then bind @binding to it with @set. A name
 * that is an action, or a binding that does not normalize, is refused
 * before anything is registered (the destroy notify still runs, as the
 * caller gave up @user_data). */
static gboolean
bind_func(GsurfConfig *self, const gchar *binding, const gchar *name,
          const gchar *description, GsurfCommandFunc func, gpointer user_data,
          GDestroyNotify destroy,
          void (*set)(GsurfConfig *, const gchar *, const gchar *), const gchar *what)
{
	g_autofree gchar *norm = NULL;

	/* 1. Check everything first. */
	norm = (binding != NULL) ? gsurf_keys_normalize(binding) : NULL;
	if (norm == NULL || name == NULL || *name == '\0' || func == NULL ||
	    gsurf_action_from_string(name) != GSURF_ACTION_NONE) {
		g_warning("gsurf: %s '%s': cannot bind to '%s' (%s)", what,
			binding != NULL ? binding : "(null)", name != NULL ? name : "(null)",
			norm == NULL ? "not a valid binding"
			: (name == NULL || *name == '\0' || func == NULL) ? "no name or function"
			: "the name of an action");
		if (destroy != NULL)
			destroy(user_data);
		return FALSE;
	}

	/* 2. The command, then the binding to its name. */
	gsurf_module_manager_register_command(gsurf_module_manager_get_default(), name,
		description != NULL ? description : name, GSURF_COMMAND_NONE,
		func, user_data, destroy);
	set(self, binding, name);
	return TRUE;
}

gboolean
gsurf_config_bind_key_func(GsurfConfig *self, const gchar *keystring, const gchar *name,
                           const gchar *description, GsurfCommandFunc func,
                           gpointer user_data, GDestroyNotify destroy)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), FALSE);
	return bind_func(self, keystring, name, description, func, user_data, destroy,
		gsurf_config_set_keybind_command, "key");
}

gboolean
gsurf_config_bind_mouse_func(GsurfConfig *self, const gchar *binding, const gchar *name,
                             const gchar *description, GsurfCommandFunc func,
                             gpointer user_data, GDestroyNotify destroy)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), FALSE);
	return bind_func(self, binding, name, description, func, user_data, destroy,
		gsurf_config_set_mousebind_command, "button");
}
