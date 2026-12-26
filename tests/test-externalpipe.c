/*
 * test-externalpipe.c - the externalpipe module, headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real externalpipe.so and runs one command on a key: the
 * page's text reaches the command through a temporary file that is
 * private (0600) while the command reads it and gone afterwards (#558:
 * it was rewritten with the default mode, and left behind on failure).
 * A pipeline gets it at its first command, and a config reload while the
 * page answers does not free the command that is about to run.
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <gdk/gdk.h>

#include "test-util.h"

/* A view that answers its URI, and scripts with "page text"; before that
 * answer it runs @on_script, as a config reload in the wait would. */
typedef struct {
	GsurfView parent;
	void    (*on_script)(gpointer data);
	gpointer  data;
} UriView;
typedef struct { GsurfViewClass parent; } UriViewClass;

GType uri_view_get_type(void);
G_DEFINE_TYPE(UriView, uri_view, GSURF_TYPE_VIEW)

static const gchar *
uri_view_get_uri(GsurfView *view)
{
	(void)view;
	return "https://piped.example/page";
}

static void
uri_view_run_javascript_async(GsurfView *view, const gchar *script, GCancellable *cancellable,
                              GAsyncReadyCallback callback, gpointer user_data)
{
	UriView *self = (UriView *)view;
	g_autoptr(GTask) task = g_task_new(view, cancellable, callback, user_data);

	(void)script;
	if (self->on_script != NULL)
		self->on_script(self->data);
	g_task_return_pointer(task, g_strdup("page text"), g_free);
}

static gchar *
uri_view_run_javascript_finish(GsurfView *view, GAsyncResult *result, GError **error)
{
	(void)view;
	return g_task_propagate_pointer(G_TASK(result), error);
}

static void
uri_view_class_init(UriViewClass *klass)
{
	GSURF_VIEW_CLASS(klass)->run_javascript_async = uri_view_run_javascript_async;
	GSURF_VIEW_CLASS(klass)->run_javascript_finish = uri_view_run_javascript_finish;
	GSURF_VIEW_CLASS(klass)->get_uri = uri_view_get_uri;
}

static void uri_view_init(UriView *self) { (void)self; }

/* The module next to this test binary. */
static gchar *
module_so_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);

	return g_build_filename(dir, "modules", "externalpipe.so", NULL);
}

/* Waits (spinning the main context) until @path exists and has text. */
static gboolean
wait_for_file(const gchar *path)
{
	guint i;

	for (i = 0; i < 500; i++) {
		g_autofree gchar *text = NULL;

		if (g_file_get_contents(path, &text, NULL, NULL) && *text != '\0')
			return TRUE;
		g_main_context_iteration(NULL, FALSE);
		g_usleep(10000);
	}
	return FALSE;
}

static void
test_private_temp_file(void)
{
	g_autofree gchar *so = module_so_path();
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-externalpipe-XXXXXX", NULL);
	g_autofree gchar *out = g_build_filename(dir, "out", NULL);
	g_autofree gchar *mode = g_build_filename(dir, "mode", NULL);
	g_autofree gchar *name = g_build_filename(dir, "name", NULL);
	g_autofree gchar *command = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *temp = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfView) view = g_object_new(uri_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	guint i;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("externalpipe.so not built");
		return;
	}
	/* the command records the text, the file's mode and its name (stdin
	 * is the temporary file) */
	command = g_strdup_printf("{ cat > '%s'; stat -L -c %%a /proc/self/fd/0 > '%s'; "
		"readlink /proc/self/fd/0 > '%s'; }", out, mode, name);
	config->modules.externalpipe.enabled = TRUE;
	g_ptr_array_add(config->modules.externalpipe.commands,
		gsurf_externalpipe_config_command_new("Ctrl+e", command, "uri"));
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);

	g_assert_true(gsurf_module_manager_dispatch_key_event(mgr, view, GDK_KEY_e, 0,
		GSURF_MOD_CTRL, GSURF_MODE_NORMAL));
	g_assert_true(wait_for_file(name));
	g_assert_true(wait_for_file(mode));
	g_assert_true(g_file_get_contents(out, &text, NULL, NULL));
	g_assert_cmpstr(text, ==, "https://piped.example/page");
	g_clear_pointer(&text, g_free);
	g_assert_true(g_file_get_contents(mode, &text, NULL, NULL));
	g_assert_cmpstr(g_strstrip(text), ==, "600");
	g_assert_true(g_file_get_contents(name, &temp, NULL, NULL));
	g_strstrip(temp);
	/* removed once read */
	for (i = 0; i < 200 && g_file_test(temp, G_FILE_TEST_EXISTS); i++)
		g_usleep(10000);
	g_assert_false(g_file_test(temp, G_FILE_TEST_EXISTS));

	g_unlink(out);
	g_unlink(mode);
	g_unlink(name);
	g_rmdir(dir);
}

/* A manager with the module and one command on Ctrl+e; NULL (the test is
 * skipped) without the module. */
static GsurfModuleManager *
manager_with(const gchar *command, const gchar *input)
{
	g_autofree gchar *so = module_so_path();
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("externalpipe.so not built");
		return NULL;
	}
	config->modules.externalpipe.enabled = TRUE;
	g_ptr_array_add(config->modules.externalpipe.commands,
		gsurf_externalpipe_config_command_new("Ctrl+e", command, input));
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);
	return mgr;
}

/* "a | b": the page's text is the input of a, not of b. */
static void
test_pipeline(void)
{
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-externalpipe-XXXXXX", NULL);
	g_autofree gchar *out = g_build_filename(dir, "out", NULL);
	g_autofree gchar *command = g_strdup_printf("tr a-z A-Z | sed 's/^/got: /' > '%s'", out);
	g_autofree gchar *text = NULL;
	g_autoptr(GsurfModuleManager) mgr = manager_with(command, "uri");
	g_autoptr(GsurfView) view = g_object_new(uri_view_get_type(), NULL);

	if (mgr != NULL) {
		g_assert_true(gsurf_module_manager_dispatch_key_event(mgr, view, GDK_KEY_e, 0,
			GSURF_MOD_CTRL, GSURF_MODE_NORMAL));
		g_assert_true(wait_for_file(out));
		g_assert_true(g_file_get_contents(out, &text, NULL, NULL));
		g_assert_cmpstr(g_strstrip(text), ==, "got: HTTPS://PIPED.EXAMPLE/PAGE");
		g_unlink(out);
	}
	g_rmdir(dir);
}

/* The module gets a configuration without commands. */
static void
drop_commands(gpointer data)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();

	gsurf_module_configure(GSURF_MODULE(data), config);
}

static void
test_reload_during_answer(void)
{
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-externalpipe-XXXXXX", NULL);
	g_autofree gchar *out = g_build_filename(dir, "out", NULL);
	g_autofree gchar *command = g_strdup_printf("cat > '%s'", out);
	g_autofree gchar *text = NULL;
	g_autoptr(GsurfModuleManager) mgr = manager_with(command, "text");
	g_autoptr(GsurfView) view = g_object_new(uri_view_get_type(), NULL);

	if (mgr != NULL) {
		((UriView *)view)->on_script = drop_commands;
		((UriView *)view)->data = gsurf_module_manager_get_module(mgr, "externalpipe");
		g_assert_true(gsurf_module_manager_dispatch_key_event(mgr, view, GDK_KEY_e, 0,
			GSURF_MOD_CTRL, GSURF_MODE_NORMAL));
		g_assert_true(wait_for_file(out));
		g_assert_true(g_file_get_contents(out, &text, NULL, NULL));
		g_assert_cmpstr(text, ==, "page text");
		g_unlink(out);
	}
	g_rmdir(dir);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
	g_test_add_func("/gsurf/externalpipe/private-temp-file", test_private_temp_file);
	g_test_add_func("/gsurf/externalpipe/pipeline", test_pipeline);
	g_test_add_func("/gsurf/externalpipe/reload-during-answer", test_reload_during_answer);
	return g_test_run();
}
