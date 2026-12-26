/*
 * gsurf-remote.c - What runs on behalf of a program, not of the user
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "core/gsurf-remote.h"

#include <string.h>

static guint       remote_depth;
static GHashTable *remote_commands;   /* command lines a program bound */

void
gsurf_remote_enter(void)
{
	remote_depth++;
}

void
gsurf_remote_leave(void)
{
	g_return_if_fail(remote_depth > 0);
	remote_depth--;
}

gboolean
gsurf_remote_is_active(void)
{
	return remote_depth > 0;
}

guint
gsurf_remote_suspend(void)
{
	guint depth = remote_depth;

	remote_depth = 0;
	return depth;
}

void
gsurf_remote_resume(guint depth)
{
	remote_depth = depth;
}

void
gsurf_remote_mark_command(const gchar *command)
{
	g_autofree gchar *line = g_strstrip(g_strdup(command != NULL ? command : ""));

	if (strpbrk(line, " \t") == NULL)
		return;
	if (remote_commands == NULL)
		remote_commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_hash_table_add(remote_commands, g_steal_pointer(&line));
}

gboolean
gsurf_remote_is_marked(const gchar *command)
{
	g_autofree gchar *line = NULL;

	if (remote_commands == NULL || command == NULL)
		return FALSE;
	line = g_strstrip(g_strdup(command));
	return g_hash_table_contains(remote_commands, line);
}

gboolean
gsurf_remote_check_command(GsurfView *view, const gchar *command, GError **error)
{
	/* no view: nothing to read, and the command says so itself */
	if (view == NULL || command == NULL)
		return TRUE;
	if (!gsurf_remote_is_active() && !gsurf_remote_is_marked(command))
		return TRUE;
	return gsurf_view_check_secret_hold_run(view, command, error);
}

/* Whether the engine takes @uri for a script: leading blanks and control
 * characters and any tab or newline do not count, nor does the case. */
static gboolean
is_script_uri(const gchar *uri)
{
	const gchar *want = "javascript:";

	while (*uri != '\0' && (guchar)*uri <= ' ')
		uri++;
	for (; *want != '\0'; uri++) {
		if (*uri == '\t' || *uri == '\n' || *uri == '\r')
			continue;
		if (g_ascii_tolower(*uri) != *want)
			return FALSE;
		want++;
	}
	return TRUE;
}

gboolean
gsurf_remote_check_uri(GsurfView *view, const gchar *uri, GError **error)
{
	if (view == NULL || uri == NULL || !gsurf_remote_is_active() || !is_script_uri(uri))
		return TRUE;
	return gsurf_view_check_secret_hold(view, "a javascript: address", error);
}
