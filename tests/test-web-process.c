/*
 * test-web-process.c - web-process extension directories
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

static gchar *runtime_root = NULL;

/* $XDG_RUNTIME_DIR/gsurf */
static gchar *
gsurf_runtime(void)
{
	return g_build_filename(runtime_root, "gsurf", NULL);
}

/* An empty file at @path. */
static void
touch(const gchar *path)
{
	g_assert_true(g_file_set_contents(path, "", 0, NULL));
}

/* Opens @path and takes its flock, as a live gsurf holds its lock. */
static gint
hold(const gchar *path)
{
	gint fd = g_open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);

	g_assert_cmpint(fd, >=, 0);
	g_assert_cmpint(flock(fd, LOCK_EX | LOCK_NB), ==, 0);
	return fd;
}

/* The sweep of left-over extension directories judges a directory's
 * owner by the lock it holds, not by /proc/PID (#580): a live gsurf in
 * another PID namespace (flatpak, distrobox) has no /proc entry here,
 * and a dead one's PID may be reused here. */
static void
test_sweep_by_lock(void)
{
	g_autofree gchar *parent = gsurf_runtime();
	g_autofree gchar *so_dir = g_build_filename(runtime_root, "so", NULL);
	g_autofree gchar *so_a = g_build_filename(so_dir, "a.so", NULL);
	g_autofree gchar *so_b = g_build_filename(so_dir, "b.so", NULL);
	/* alive elsewhere: a PID with no /proc entry here, lock held */
	g_autofree gchar *elsewhere = g_build_filename(parent, "webext-999999", NULL);
	g_autofree gchar *elsewhere_lock = g_strconcat(elsewhere, ".lock", NULL);
	/* reused PID: /proc/1 exists, but nobody holds the lock */
	g_autofree gchar *reused = g_build_filename(parent, "webext-1", NULL);
	g_autofree gchar *reused_lock = g_strconcat(reused, ".lock", NULL);
	/* a new-style directory, dead and alive */
	g_autofree gchar *dead = g_build_filename(parent, "webext-999998-0badf00d", NULL);
	g_autofree gchar *dead_lock = g_strconcat(dead, ".lock", NULL);
	g_autofree gchar *live = g_build_filename(parent, "webext-999997-0c0ffee0", NULL);
	g_autofree gchar *live_lock = g_strconcat(live, ".lock", NULL);
	/* old style, no lock, PID gone: still swept */
	g_autofree gchar *legacy = g_build_filename(parent, "webext-999996", NULL);
	g_autofree gchar *own = NULL;
	g_autofree gchar *own_lock = NULL;
	gint fd_elsewhere, fd_live, fd;

	g_assert_cmpint(g_mkdir_with_parents(so_dir, 0700), ==, 0);
	touch(so_a);
	touch(so_b);
	g_assert_cmpint(g_mkdir_with_parents(elsewhere, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(reused, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(dead, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(live, 0700), ==, 0);
	g_assert_cmpint(g_mkdir_with_parents(legacy, 0700), ==, 0);
	fd_elsewhere = hold(elsewhere_lock);
	touch(reused_lock);
	touch(dead_lock);
	fd_live = hold(live_lock);

	/* two extensions: a directory of links, which sweeps */
	gsurf_web_process_extension_register("a", so_a, NULL);
	gsurf_web_process_extension_register("b", so_b, NULL);
	own = gsurf_web_process_extension_get_directory();
	g_assert_nonnull(own);

	g_assert_true(g_file_test(elsewhere, G_FILE_TEST_IS_DIR));
	g_assert_true(g_file_test(live, G_FILE_TEST_IS_DIR));
	g_assert_false(g_file_test(reused, G_FILE_TEST_EXISTS));
	g_assert_false(g_file_test(reused_lock, G_FILE_TEST_EXISTS));
	g_assert_false(g_file_test(dead, G_FILE_TEST_EXISTS));
	g_assert_false(g_file_test(legacy, G_FILE_TEST_EXISTS));
	g_assert_true(g_file_test(own, G_FILE_TEST_IS_DIR));

	/* our own directory's lock is held while we live */
	own_lock = g_strconcat(own, ".lock", NULL);
	fd = g_open(own_lock, O_RDWR | O_CLOEXEC, 0);
	g_assert_cmpint(fd, >=, 0);
	g_assert_cmpint(flock(fd, LOCK_EX | LOCK_NB), !=, 0);
	close(fd);

	close(fd_elsewhere);
	close(fd_live);
	gsurf_web_process_extension_unregister("a");
	gsurf_web_process_extension_unregister("b");
}

/* Whether the sandbox can start with @address as the session bus (NULL:
 * none). Asked once per process, so in a subprocess of its own. */
static void
check_sandbox(const gchar *address, gboolean expected)
{
	if (g_test_subprocess()) {
		if (address != NULL)
			g_setenv("DBUS_SESSION_BUS_ADDRESS", address, TRUE);
		else
			g_unsetenv("DBUS_SESSION_BUS_ADDRESS");
		g_assert_true(gsurf_web_process_sandbox_can_start() == expected);
		/* The answer stays. */
		g_setenv("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent", TRUE);
		g_assert_true(gsurf_web_process_sandbox_can_start() == expected);
		return;
	}
	g_test_trap_subprocess(NULL, 30 * G_USEC_PER_SEC, G_TEST_SUBPROCESS_DEFAULT);
	g_test_trap_assert_passed();
}

/* Skips where bubblewrap cannot work at all (a container, a build host
 * without it), where there is nothing to tell apart. */
static gboolean
bubblewrap_works(void)
{
	const gchar *argv[] = { "bwrap", "--ro-bind", "/", "/", "--dev", "/dev",
		"--proc", "/proc", "--unshare-pid", "--unshare-net", "true", NULL };
	g_autofree gchar *proxy = g_find_program_in_path("xdg-dbus-proxy");
	gint status = 0;

	if (proxy != NULL && geteuid() != 0 &&
	    !g_file_test("/.flatpak-info", G_FILE_TEST_EXISTS) &&
	    g_spawn_sync(NULL, (gchar **)argv, NULL, G_SPAWN_SEARCH_PATH |
			G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			NULL, NULL, NULL, NULL, &status, NULL) &&
	    g_spawn_check_wait_status(status, NULL))
		return TRUE;
	g_test_skip("bubblewrap or xdg-dbus-proxy does not work here");
	return FALSE;
}

static void
test_sandbox_no_bus(void)
{
	if (bubblewrap_works())
		check_sandbox(NULL, TRUE);
}

/* A socket in a directory of its own, as on a desktop: also on a system
 * with a read-only root (ostree), where the sandbox does start. */
static void
test_sandbox_bus(void)
{
	g_autofree gchar *address = g_strdup_printf("unix:path=%s/bus,guid=0", runtime_root);

	if (bubblewrap_works())
		check_sandbox(address, TRUE);
}

static void
test_sandbox_abstract_bus(void)
{
	if (bubblewrap_works())
		check_sandbox("unix:abstract=/tmp/dbus-gsurf-test", TRUE);
}

/* WebKit mounts the socket's directory: one that is missing, or the root
 * directory, which then covers the sandbox's own, is the end of it. */
static void
test_sandbox_bus_directory_missing(void)
{
	g_autofree gchar *address = g_strdup_printf("unix:path=%s/gone/bus", runtime_root);

	if (bubblewrap_works())
		check_sandbox(address, FALSE);
}

static void
test_sandbox_bus_in_root(void)
{
	if (bubblewrap_works())
		check_sandbox("unix:path=/nonexistent", FALSE);
}

int
main(
	int    argc,
	char **argv
){
	gint ret;

	/* before anything asks GLib for the runtime directory */
	runtime_root = g_dir_make_tmp("gsurf-web-process-XXXXXX", NULL);
	g_assert_nonnull(runtime_root);
	g_setenv("XDG_RUNTIME_DIR", runtime_root, TRUE);
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/web-process/sweep-by-lock", test_sweep_by_lock);
	g_test_add_func("/gsurf/web-process/sandbox/no-bus", test_sandbox_no_bus);
	g_test_add_func("/gsurf/web-process/sandbox/bus", test_sandbox_bus);
	g_test_add_func("/gsurf/web-process/sandbox/abstract-bus", test_sandbox_abstract_bus);
	g_test_add_func("/gsurf/web-process/sandbox/bus-directory-missing",
		test_sandbox_bus_directory_missing);
	g_test_add_func("/gsurf/web-process/sandbox/bus-in-root", test_sandbox_bus_in_root);
	ret = g_test_run();
	g_free(runtime_root);
	return ret;
}
