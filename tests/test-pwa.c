/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include <gsurf.h>
#include <gio/gdesktopappinfo.h>
#include <glib/gstdio.h>
#include <string.h>
#include <unistd.h>

#include "pwa-test-server.h"

/* The width and height of the PNG at @path. */
static void
assert_png_size(const gchar *path, gint size)
{
	g_autoptr(GError) error = NULL;
	gint w = 0, h = 0;

	g_assert_nonnull(gdk_pixbuf_get_file_info(path, &w, &h));
	g_assert_cmpint(w, ==, size);
	g_assert_cmpint(h, ==, size);
}

static void
test_install_and_launch(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GKeyFile) desktop = g_key_file_new();
	g_autoptr(GDesktopAppInfo) app = NULL;
	g_autoptr(GAppLaunchContext) context = g_app_launch_context_new();
	g_autofree gchar *directory = g_dir_make_tmp("gsurf-pwa-XXXXXX", &error);
	g_autofree gchar *executable = NULL;
	g_autofree gchar *output = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *replacement = NULL;
	g_autofree gchar *other = NULL;
	g_autofree gchar *victim = NULL;
	g_autofree gchar *name = NULL;
	g_autofree gchar *contents = NULL;
	g_autofree gchar *expected = NULL;
	gint64 deadline;
	const gchar *uri = "https://example.org/app%20one?q=$test&quote=\"x\"&tick=`id`#hash";

	g_assert_no_error(error);
	executable = g_build_filename(directory, "gsurf space $ ` \" \\", NULL);
	output = g_build_filename(directory, "arguments", NULL);
	/* The recorder receives launch arguments directly; nothing evaluates URI
	 * text as code. Its path also stresses desktop Exec escaping. */
	g_assert_true(g_file_set_contents(executable,
		"#!/bin/bash\nprintf '%s\\n' \"$@\" > \"$GSURF_TEST_OUTPUT\"\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpint(g_chmod(executable, 0700), ==, 0);
	path = gsurf_pwa_install(uri, NULL, executable, directory, &error);
	g_assert_no_error(error);
	g_assert_nonnull(path);
	g_assert_true(g_key_file_load_from_file(desktop, path, G_KEY_FILE_NONE, &error));
	g_assert_no_error(error);
	name = g_key_file_get_string(desktop, "Desktop Entry", "Name", &error);
	g_assert_no_error(error);
	g_assert_cmpstr(name, ==, "example.org");

	/* Parse AND execute through the same GLib API desktop launchers use. */
	app = g_desktop_app_info_new_from_filename(path);
	g_assert_nonnull(app);
	g_app_launch_context_setenv(context, "GSURF_TEST_OUTPUT", output);
	g_assert_true(g_app_info_launch(G_APP_INFO(app), NULL, context, &error));
	g_assert_no_error(error);
	expected = g_strdup_printf("--kiosk\n--\n%s\n", uri);
	deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
	do {
		g_clear_pointer(&contents, g_free);
		if (g_file_get_contents(output, &contents, NULL, NULL) &&
		    g_strcmp0(contents, expected) == 0)
			break;
		g_usleep(10000);
	} while (g_get_monotonic_time() < deadline);
	g_assert_cmpstr(contents, ==, expected);

	/* Replacement must replace a symlink, preserving its unrelated target. */
	victim = g_build_filename(directory, "untouched", NULL);
	g_assert_true(g_file_set_contents(victim, "preserved", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpint(g_unlink(path), ==, 0);
	g_assert_cmpint(symlink(victim, path), ==, 0);

	/* Names cannot escape the destination; rename replaces the same app. */
	replacement = gsurf_pwa_install(uri, "../Mail ü", executable, directory, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(replacement, ==, path);
	g_assert_false(g_file_test(path, G_FILE_TEST_IS_SYMLINK));
	g_clear_pointer(&contents, g_free);
	g_assert_true(g_file_get_contents(victim, &contents, NULL, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(contents, ==, "preserved");
	g_assert_true(g_key_file_load_from_file(desktop, path, G_KEY_FILE_NONE, &error));
	g_assert_no_error(error);
	g_clear_pointer(&name, g_free);
	name = g_key_file_get_string(desktop, "Desktop Entry", "Name", &error);
	g_assert_cmpstr(name, ==, "../Mail ü");
	other = gsurf_pwa_install("https://example.org/other", NULL,
		executable, directory, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(path, !=, other);
	g_assert_cmpint(g_unlink(victim), ==, 0);
	g_assert_cmpint(g_unlink(other), ==, 0);
	g_assert_cmpint(g_unlink(path), ==, 0);
	g_assert_cmpint(g_unlink(executable), ==, 0);
	g_assert_cmpint(g_unlink(output), ==, 0);
	g_assert_cmpint(g_rmdir(directory), ==, 0);
}

static void
test_invalid_input(void)
{
	const gchar *invalid[] = { "", "example.org", "file:///tmp/x", "javascript:alert(1)",
		"https://", "https://user:password@example.org", "https://example.org/a b",
		"https://example.org/\nExec=bad", NULL };
	g_autoptr(GError) error = NULL;
	g_autofree gchar *directory = g_dir_make_tmp("gsurf-pwa-invalid-XXXXXX", &error);
	g_autofree gchar *destination = NULL;
	guint i;

	g_assert_no_error(error);
	destination = g_build_filename(directory, "applications", NULL);
	for (i = 0; invalid[i] != NULL; i++) {
		g_assert_null(gsurf_pwa_install(invalid[i], NULL, "/bin/true", destination, &error));
		g_assert_nonnull(error);
		g_clear_error(&error);
	}
	g_assert_null(gsurf_pwa_install("https://example.org", "", "/bin/true", destination, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_null(gsurf_pwa_install("https://example.org", NULL, "/tmp/gsurf%", destination, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(g_file_test(destination, G_FILE_TEST_EXISTS));

	/* A file in place of the directory gives a useful propagated I/O error. */
	g_assert_true(g_file_set_contents(destination, "occupied", -1, &error));
	g_assert_no_error(error);
	g_assert_null(gsurf_pwa_install("https://example.org", NULL, "/bin/true", destination, &error));
	g_assert_nonnull(error);
	g_assert_cmpint(g_unlink(destination), ==, 0);
	g_assert_cmpint(g_rmdir(directory), ==, 0);
}

/* Find the entry with @id in a listing. */
static GsurfPwaEntry *
entry_by_id(GPtrArray *entries, const gchar *id)
{
	guint i;

	for (i = 0; i < entries->len; i++) {
		GsurfPwaEntry *e = g_ptr_array_index(entries, i);

		if (g_strcmp0(e->id, id) == 0)
			return e;
	}
	return NULL;
}

static void
test_list_find_uninstall(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = g_dir_make_tmp("gsurf-pwa-list-XXXXXX", &error);
	g_autofree gchar *user = NULL;
	g_autofree gchar *system = NULL;
	g_autofree gchar *mail_user = NULL;
	g_autofree gchar *mail_system = NULL;
	g_autofree gchar *dash_a = NULL;
	g_autofree gchar *dash_b = NULL;
	g_autofree gchar *legacy = NULL;
	g_autofree gchar *intl = NULL;
	g_autofree gchar *stray = NULL;
	g_autofree gchar *mail_hash = NULL;
	g_autofree gchar *id = NULL;
	g_autofree gchar *data = NULL;
	g_autoptr(GKeyFile) desktop = g_key_file_new();
	g_autoptr(GPtrArray) entries = NULL;
	GsurfPwaEntry *e;
	gboolean trashed = TRUE;
	const gchar *nasty = "https://example.org/app%20one?q=$test&quote=\"x\"&tick=`id`#hash";
	guint i;

	g_assert_no_error(error);
	user = g_build_filename(root, "user", NULL);
	system = g_build_filename(root, "system", NULL);

	/* An empty (missing) pair of directories lists nothing. */
	entries = gsurf_pwa_list(user, system);
	g_assert_cmpuint(entries->len, ==, 0);
	g_clear_pointer(&entries, g_ptr_array_unref);

	/* The same URL per user and system-wide, two apps sharing a name, a
	 * launcher written before X-Gsurf-PWA-URI, and a non-Latin name. */
	mail_user = gsurf_pwa_install("https://mail.example.org", "My Mail", "/bin/true",
		user, &error);
	g_assert_no_error(error);
	mail_system = gsurf_pwa_install("https://mail.example.org", "My Mail", "/bin/true",
		system, &error);
	g_assert_no_error(error);
	dash_a = gsurf_pwa_install("https://dash.example.org/a", "Dash", "/bin/true", user,
		&error);
	g_assert_no_error(error);
	dash_b = gsurf_pwa_install("https://dash.example.org/b", "Dash", "/bin/true", user,
		&error);
	g_assert_no_error(error);
	legacy = gsurf_pwa_install(nasty, NULL, "/bin/true", user, &error);
	g_assert_no_error(error);
	g_assert_true(g_key_file_load_from_file(desktop, legacy, G_KEY_FILE_NONE, &error));
	g_assert_true(g_key_file_remove_key(desktop, "Desktop Entry", "X-Gsurf-PWA-URI",
		&error));
	data = g_key_file_to_data(desktop, NULL, NULL);
	g_assert_true(g_file_set_contents(legacy, data, -1, &error));
	g_assert_no_error(error);
	intl = gsurf_pwa_install("https://example.jp", "日本", "/bin/true", user, &error);
	g_assert_no_error(error);
	/* Other desktop files are not ours. */
	stray = g_build_filename(user, "gsurf-pwa-short.desktop", NULL);
	g_assert_true(g_file_set_contents(stray, "[Desktop Entry]\nName=x\n", -1, &error));
	g_assert_no_error(error);

	entries = gsurf_pwa_list(user, system);
	g_assert_cmpuint(entries->len, ==, 6);

	/* Ids: unique, sorted, slugged; hash suffix for a shared slug, plus the
	 * scope for one URL installed twice. */
	for (i = 1; i < entries->len; i++)
		g_assert_cmpint(g_strcmp0(
			((GsurfPwaEntry *)g_ptr_array_index(entries, i - 1))->id,
			((GsurfPwaEntry *)g_ptr_array_index(entries, i))->id), <, 0);
	mail_hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256,
		"https://mail.example.org", -1);
	id = g_strdup_printf("my-mail-%.8s-user", mail_hash);
	e = entry_by_id(entries, id);
	g_assert_nonnull(e);
	g_assert_false(e->system);
	g_assert_cmpstr(e->path, ==, mail_user);
	g_clear_pointer(&id, g_free);
	id = g_strdup_printf("my-mail-%.8s-system", mail_hash);
	e = entry_by_id(entries, id);
	g_assert_nonnull(e);
	g_assert_true(e->system);
	g_assert_cmpstr(e->uri, ==, "https://mail.example.org");

	/* The legacy launcher's URL comes back intact from its Exec line. */
	e = entry_by_id(entries, "example-org");
	g_assert_nonnull(e);
	g_assert_cmpstr(e->name, ==, "example.org");
	g_assert_cmpstr(e->uri, ==, nasty);
	g_assert_cmpstr(e->path, ==, legacy);
	g_assert_nonnull(entry_by_id(entries, "pwa"));

	/* Find: id, name in any case, URL; ambiguous and unknown queries fail. */
	g_assert_true(gsurf_pwa_find(entries, "example-org", &error) == e);
	g_assert_true(gsurf_pwa_find(entries, "EXAMPLE.ORG", &error) == e);
	g_assert_true(gsurf_pwa_find(entries, nasty, &error) == e);
	g_assert_no_error(error);
	g_assert_null(gsurf_pwa_find(entries, "dash", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
	g_assert_nonnull(strstr(error->message, "dash-"));
	g_clear_error(&error);
	g_assert_null(gsurf_pwa_find(entries, "https://mail.example.org", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_EXISTS);
	g_clear_error(&error);
	g_assert_null(gsurf_pwa_find(entries, "nope", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(gsurf_pwa_find(entries, "", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	/* Uninstall: the launcher is gone and the listing shrinks. */
	g_assert_true(gsurf_pwa_uninstall(e, &trashed, &error));
	g_assert_no_error(error);
	g_assert_false(g_file_test(legacy, G_FILE_TEST_EXISTS));
	g_clear_pointer(&entries, g_ptr_array_unref);
	entries = gsurf_pwa_list(user, system);
	g_assert_cmpuint(entries->len, ==, 5);
	g_assert_null(entry_by_id(entries, "example-org"));
	/* With one Dash left... */
	e = gsurf_pwa_find(entries, "https://dash.example.org/a", &error);
	g_assert_nonnull(e);
	g_assert_true(gsurf_pwa_uninstall(e, NULL, &error));
	g_clear_pointer(&entries, g_ptr_array_unref);
	entries = gsurf_pwa_list(user, system);
	/* ...its slug no longer clashes and loses the hash. */
	e = entry_by_id(entries, "dash");
	g_assert_nonnull(e);
	g_assert_cmpstr(e->path, ==, dash_b);

	/* Tidy up (whatever went to a trash is already out of the tree). */
	for (i = 0; i < entries->len; i++)
		g_unlink(((GsurfPwaEntry *)g_ptr_array_index(entries, i))->path);
	g_unlink(stray);
	g_rmdir(user);
	g_rmdir(system);
	g_assert_cmpint(g_rmdir(root), ==, 0);
}

/* A pinned container reaches gsurf as `--container NAME` before `--`, through
 * the same GLib launcher desktop environments use, and lists back. */
static void
test_container(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GDesktopAppInfo) app = NULL;
	g_autoptr(GAppLaunchContext) context = g_app_launch_context_new();
	g_autoptr(GKeyFile) desktop = g_key_file_new();
	g_autoptr(GPtrArray) entries = NULL;
	g_autofree gchar *directory = g_dir_make_tmp("gsurf-pwa-container-XXXXXX", &error);
	g_autofree gchar *executable = NULL;
	g_autofree gchar *output = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *contents = NULL;
	g_autofree gchar *expected = NULL;
	g_autofree gchar *data = NULL;
	const gchar *container = "Work $tuff \"x\" 50%";
	const gchar *uri = "https://mail.example.org/";
	GsurfPwaEntry *e;
	gint64 deadline;

	g_assert_no_error(error);
	executable = g_build_filename(directory, "gsurf", NULL);
	output = g_build_filename(directory, "arguments", NULL);
	g_assert_true(g_file_set_contents(executable,
		"#!/bin/bash\nprintf '%s\\n' \"$@\" > \"$GSURF_TEST_OUTPUT\"\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpint(g_chmod(executable, 0700), ==, 0);

	/* An empty container is refused like an empty name. */
	g_assert_null(gsurf_pwa_install_full(uri, NULL, "", executable, directory, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	path = gsurf_pwa_install_full(uri, "Mail", container, executable, directory, &error);
	g_assert_no_error(error);
	app = g_desktop_app_info_new_from_filename(path);
	g_assert_nonnull(app);
	g_app_launch_context_setenv(context, "GSURF_TEST_OUTPUT", output);
	g_assert_true(g_app_info_launch(G_APP_INFO(app), NULL, context, &error));
	g_assert_no_error(error);
	expected = g_strdup_printf("--kiosk\n--container\n%s\n--\n%s\n", container, uri);
	deadline = g_get_monotonic_time() + 5 * G_TIME_SPAN_SECOND;
	do {
		g_clear_pointer(&contents, g_free);
		if (g_file_get_contents(output, &contents, NULL, NULL) &&
		    g_strcmp0(contents, expected) == 0)
			break;
		g_usleep(10000);
	} while (g_get_monotonic_time() < deadline);
	g_assert_cmpstr(contents, ==, expected);

	/* Listed with its container; without the key it comes from Exec. */
	entries = gsurf_pwa_list(directory, NULL);
	g_assert_cmpuint(entries->len, ==, 1);
	e = g_ptr_array_index(entries, 0);
	g_assert_cmpstr(e->container, ==, container);
	g_assert_cmpstr(e->uri, ==, uri);
	g_clear_pointer(&entries, g_ptr_array_unref);
	g_assert_true(g_key_file_load_from_file(desktop, path, G_KEY_FILE_NONE, &error));
	g_assert_true(g_key_file_remove_key(desktop, "Desktop Entry", "X-Gsurf-PWA-Container",
		&error));
	g_assert_true(g_key_file_remove_key(desktop, "Desktop Entry", "X-Gsurf-PWA-URI",
		&error));
	data = g_key_file_to_data(desktop, NULL, NULL);
	g_assert_true(g_file_set_contents(path, data, -1, &error));
	g_assert_no_error(error);
	entries = gsurf_pwa_list(directory, NULL);
	e = g_ptr_array_index(entries, 0);
	g_assert_cmpstr(e->container, ==, container);
	g_assert_cmpstr(e->uri, ==, uri);
	g_clear_pointer(&entries, g_ptr_array_unref);

	/* Reinstalling the URL without a container unpins it. */
	g_free(gsurf_pwa_install_full(uri, "Mail", NULL, executable, directory, &error));
	g_assert_no_error(error);
	entries = gsurf_pwa_list(directory, NULL);
	g_assert_cmpuint(entries->len, ==, 1);
	g_assert_null(((GsurfPwaEntry *)g_ptr_array_index(entries, 0))->container);

	g_assert_cmpint(g_unlink(path), ==, 0);
	g_assert_cmpint(g_unlink(executable), ==, 0);
	g_assert_cmpint(g_unlink(output), ==, 0);
	g_assert_cmpint(g_rmdir(directory), ==, 0);
}

/* Favicon discovery: the largest icon offered wins (the manifest's 512,
 * scaled to 256), then the apple-touch-icon (raster icons are never scaled
 * up), then /favicon.ico past an undecodable link; nothing usable fails
 * with NOT_FOUND and writes nothing. */
static void
test_fetch_favicon(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = g_dir_make_tmp("gsurf-pwa-icon-XXXXXX", &error);
	g_autofree gchar *icon = NULL;
	g_autofree gchar *url = NULL;
	PwaTestServer *server = pwa_test_server_start();

	g_assert_no_error(error);
	icon = g_build_filename(root, "icons", "a.png", NULL);

	/* 1. Manifest icon, largest. */
	g_assert_true(gsurf_pwa_fetch_favicon(server->base, icon, &error));
	g_assert_no_error(error);
	assert_png_size(icon, 256);

	/* 2. apple-touch-icon (no sizes: counts as 180), &amp; decoded. */
	url = pwa_test_server_url(server, "touch/");
	g_assert_true(gsurf_pwa_fetch_favicon(url, icon, &error));
	g_assert_no_error(error);
	assert_png_size(icon, 180);
	g_clear_pointer(&url, g_free);

	/* 3. An undecodable link is skipped for /favicon.ico. */
	url = pwa_test_server_url(server, "plain/");
	g_assert_true(gsurf_pwa_fetch_favicon(url, icon, &error));
	g_assert_no_error(error);
	assert_png_size(icon, 48);

	/* 4. Nothing usable (favicon.ico redirects to a login page): an error
	 *    that says so, and the stored icon is left alone. */
	pwa_test_server_set_favicon(server, FALSE);
	g_assert_false(gsurf_pwa_fetch_favicon(url, icon, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_assert_nonnull(strstr(error->message, "served an HTML page"));
	g_clear_error(&error);
	assert_png_size(icon, 48);
	pwa_test_server_set_favicon(server, TRUE);
	g_clear_pointer(&url, g_free);

	/* 5. An empty page and an empty manifest have no links and crash
	 *    nothing: /favicon.ico. */
	url = pwa_test_server_url(server, "empty/");
	g_assert_true(gsurf_pwa_fetch_favicon(url, icon, &error));
	g_assert_no_error(error);
	assert_png_size(icon, 48);
	g_clear_pointer(&url, g_free);
	url = pwa_test_server_url(server, "hollow/");
	g_assert_true(gsurf_pwa_fetch_favicon(url, icon, &error));
	g_assert_no_error(error);
	assert_png_size(icon, 48);

	g_assert_cmpint(g_unlink(icon), ==, 0);
	g_clear_pointer(&icon, g_free);
	icon = g_build_filename(root, "icons", NULL);
	g_assert_cmpint(g_rmdir(icon), ==, 0);
	g_assert_cmpint(g_rmdir(root), ==, 0);
	pwa_test_server_stop(server);
}

/* gsurf_pwa_set_favicon() stores the icon next to the applications
 * directory and points Icon at it; a reinstall keeps it; a failed refresh
 * changes nothing; uninstalling removes it with the launcher. */
static void
test_set_favicon(void)
{
	g_autoptr(GError) error = NULL;
	g_autofree gchar *root = g_dir_make_tmp("gsurf-pwa-seticon-XXXXXX", &error);
	g_autofree gchar *apps = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *again = NULL;
	g_autofree gchar *icon = NULL;
	g_autofree gchar *expected = NULL;
	g_autofree gchar *value = NULL;
	g_autofree gchar *plain = NULL;
	g_autoptr(GKeyFile) desktop = g_key_file_new();
	g_autoptr(GPtrArray) entries = NULL;
	PwaTestServer *server = pwa_test_server_start();
	gboolean trashed = FALSE;

	g_assert_no_error(error);
	apps = g_build_filename(root, "applications", NULL);
	plain = pwa_test_server_url(server, "plain/");
	path = gsurf_pwa_install(plain, "Plain", "/bin/true", apps, &error);
	g_assert_no_error(error);

	/* Installed alone: the gsurf icon. */
	g_assert_true(g_key_file_load_from_file(desktop, path, G_KEY_FILE_NONE, &error));
	value = g_key_file_get_string(desktop, "Desktop Entry", "Icon", NULL);
	g_assert_cmpstr(value, ==, "gsurf");
	g_clear_pointer(&value, g_free);

	/* <share>/gsurf/pwa-icons/<launcher>.png */
	icon = gsurf_pwa_icon_path(path);
	{
		g_autofree gchar *base = g_path_get_basename(path);
		g_autofree gchar *stem = g_strndup(base, strlen(base) - strlen(".desktop"));

		expected = g_strdup_printf("%s/gsurf/pwa-icons/%s.png", root, stem);
	}
	g_assert_cmpstr(icon, ==, expected);

	g_assert_true(gsurf_pwa_set_favicon(path, plain, &error));
	g_assert_no_error(error);
	assert_png_size(icon, 48);
	g_assert_true(g_key_file_load_from_file(desktop, path, G_KEY_FILE_NONE, &error));
	value = g_key_file_get_string(desktop, "Desktop Entry", "Icon", NULL);
	g_assert_cmpstr(value, ==, icon);
	g_clear_pointer(&value, g_free);
	/* The rest of the launcher is untouched. */
	value = g_key_file_get_string(desktop, "Desktop Entry", "X-Gsurf-PWA-URI", NULL);
	g_assert_cmpstr(value, ==, plain);
	g_clear_pointer(&value, g_free);

	/* A reinstall (same URI) keeps the stored favicon. */
	again = gsurf_pwa_install(plain, "Plain Again", "/bin/true", apps, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(again, ==, path);
	g_assert_true(g_key_file_load_from_file(desktop, path, G_KEY_FILE_NONE, &error));
	value = g_key_file_get_string(desktop, "Desktop Entry", "Icon", NULL);
	g_assert_cmpstr(value, ==, icon);
	g_clear_pointer(&value, g_free);

	/* A failed refresh leaves launcher and icon as they were. */
	pwa_test_server_set_favicon(server, FALSE);
	g_assert_false(gsurf_pwa_set_favicon(path, plain, &error));
	g_assert_nonnull(error);
	g_clear_error(&error);
	pwa_test_server_set_favicon(server, TRUE);
	assert_png_size(icon, 48);
	g_assert_false(gsurf_pwa_set_favicon(path, NULL, &error));
	g_clear_error(&error);

	/* Uninstalling removes the icon too. */
	entries = gsurf_pwa_list(apps, NULL);
	g_assert_cmpuint(entries->len, ==, 1);
	g_assert_true(gsurf_pwa_uninstall(g_ptr_array_index(entries, 0), &trashed,
		&error));
	g_assert_no_error(error);
	g_assert_false(g_file_test(path, G_FILE_TEST_EXISTS));
	g_assert_false(g_file_test(icon, G_FILE_TEST_EXISTS));

	{
		g_autofree gchar *icons = g_path_get_dirname(icon);
		g_autofree gchar *gsurf_dir = g_path_get_dirname(icons);

		g_assert_cmpint(g_rmdir(icons), ==, 0);
		g_assert_cmpint(g_rmdir(gsurf_dir), ==, 0);
	}
	g_assert_cmpint(g_rmdir(apps), ==, 0);
	g_assert_cmpint(g_rmdir(root), ==, 0);
	pwa_test_server_stop(server);
}

/* Delete a directory tree (the test's private data dir and trash). */
static void
remove_tree(const gchar *path)
{
	g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
	const gchar *name;

	if (dir != NULL) {
		while ((name = g_dir_read_name(dir)) != NULL) {
			g_autofree gchar *child = g_build_filename(path, name, NULL);

			if (g_file_test(child, G_FILE_TEST_IS_DIR) &&
			    !g_file_test(child, G_FILE_TEST_IS_SYMLINK))
				remove_tree(child);
			else
				g_unlink(child);
		}
	}
	g_rmdir(path);
}

int
main(int argc, char **argv)
{
	g_autofree gchar *data_home = g_dir_make_tmp("gsurf-pwa-data-XXXXXX", NULL);
	int status;

	/* A private XDG_DATA_HOME: uninstalling trashes into the test's own
	 * trash, not the user's.  (G_TEST_OPTION_ISOLATE_DIRS would also hide
	 * the GSettings schemas libsoup's proxy resolver reads.) */
	g_assert_nonnull(data_home);
	g_setenv("XDG_DATA_HOME", data_home, TRUE);
	g_setenv("GIO_USE_VFS", "local", TRUE);
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/pwa/fetch-favicon", test_fetch_favicon);
	g_test_add_func("/pwa/set-favicon", test_set_favicon);
	g_test_add_func("/pwa/install-launch", test_install_and_launch);
	g_test_add_func("/pwa/invalid-input", test_invalid_input);
	g_test_add_func("/pwa/list-find-uninstall", test_list_find_uninstall);
	g_test_add_func("/pwa/container", test_container);
	status = g_test_run();
	remove_tree(data_home);
	return status;
}
