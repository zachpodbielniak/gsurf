/*
 * test-playexternal.c - the playexternal module, headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real playexternal.so: the key runs the command with the
 * page's URI, the command split as a shell would split it -- the same
 * way the context menu's "Play externally" runs it (#560: the key path
 * split on spaces, breaking quoted arguments).
 */

#include <gsurf.h>
#include <gdk/gdk.h>
#include <glib/gstdio.h>
#include <string.h>

#include "test-util.h"

/* A view that answers only its URI. */
typedef struct { GsurfView parent; } UriView;
typedef struct { GsurfViewClass parent; } UriViewClass;

GType uri_view_get_type(void);
G_DEFINE_TYPE(UriView, uri_view, GSURF_TYPE_VIEW)

static const gchar *
uri_view_get_uri(GsurfView *view)
{
	(void)view;
	return "https://video.example/watch?v=1";
}

static void
uri_view_class_init(UriViewClass *klass)
{
	GSURF_VIEW_CLASS(klass)->get_uri = uri_view_get_uri;
}

static void uri_view_init(UriView *self) { (void)self; }

static void
test_key_quoting(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *bin = g_path_get_dirname(exe);
	g_autofree gchar *so = g_build_filename(bin, "modules", "playexternal.so", NULL);
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-playexternal-XXXXXX", NULL);
	g_autofree gchar *out = g_build_filename(dir, "out", NULL);
	g_autofree gchar *command = NULL;
	g_autofree gchar *text = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfView) view = g_object_new(uri_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	guint i;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("playexternal.so not built");
		return;
	}
	/* one quoted argument with spaces: the script; the URI follows ($0) */
	command = g_strdup_printf("sh -c 'printf \"got %%s\" \"$0\" > \"%s\"'", out);
	config->modules.playexternal.enabled = TRUE;
	g_free(config->modules.playexternal.command);
	config->modules.playexternal.command = g_strdup(command);
	g_free(config->modules.playexternal.key);
	config->modules.playexternal.key = g_strdup("Ctrl+m");
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);

	g_assert_true(gsurf_module_manager_dispatch_key_event(mgr, view, GDK_KEY_m, 0,
		GSURF_MOD_CTRL, GSURF_MODE_NORMAL));
	for (i = 0; i < 500 && !g_file_get_contents(out, &text, NULL, NULL); i++)
		g_usleep(10000);
	g_assert_nonnull(text);
	g_assert_cmpstr(text, ==, "got https://video.example/watch?v=1");
	g_unlink(out);
	g_rmdir(dir);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
	g_test_add_func("/gsurf/playexternal/key-quoting", test_key_quoting);
	return g_test_run();
}
