/*
 * test-site-zoom.c - Per-site zoom levels (GsurfSiteZoom)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>

#include "test-util.h"

/* A fresh temporary directory and the zoom file inside it. */
typedef struct {
	gchar *dir;
	gchar *path;
} Fixture;

static void
fixture_setup(Fixture *f, gconstpointer data)
{
	g_autoptr(GError) error = NULL;

	(void) data;
	f->dir = g_dir_make_tmp("gsurf-site-zoom-XXXXXX", &error);
	g_assert_no_error(error);
	/* A directory that does not exist yet: the first write creates it. */
	f->path = g_build_filename(f->dir, "data", GSURF_SITE_ZOOM_FILE_NAME, NULL);
}

static void
fixture_teardown(Fixture *f, gconstpointer data)
{
	(void) data;
	g_assert_true(gsurf_test_rmtree(f->dir));
	g_free(f->dir);
	g_free(f->path);
}

/* The site is the lowercased host, without the port; no host, no site. */
static void
test_site_for_uri(void)
{
	g_autofree gchar *a = gsurf_site_zoom_site_for_uri("https://Www.Example.COM:8443/a?b#c");
	g_autofree gchar *b = gsurf_site_zoom_site_for_uri("http://example.com/");
	g_autofree gchar *c = gsurf_site_zoom_site_for_uri("gemini://gemini.example/x");

	g_assert_cmpstr(a, ==, "www.example.com");
	g_assert_cmpstr(b, ==, "example.com");
	g_assert_cmpstr(c, ==, "gemini.example");
	g_assert_null(gsurf_site_zoom_site_for_uri("about:blank"));
	g_assert_null(gsurf_site_zoom_site_for_uri("file:///etc/hosts"));
	g_assert_null(gsurf_site_zoom_site_for_uri("data:text/html,hi"));
	g_assert_null(gsurf_site_zoom_site_for_uri(""));
	g_assert_null(gsurf_site_zoom_site_for_uri(NULL));
	g_assert_null(gsurf_site_zoom_site_for_uri("not a uri"));
}

/* A level is kept per site and shared by every page of it; the default
 * level forgets the site. */
static void
test_remember_and_forget(Fixture *f, gconstpointer data)
{
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(f->path);
	g_autoptr(GError) error = NULL;
	gdouble level = 0.0;

	(void) data;
	g_assert_cmpstr(gsurf_site_zoom_get_path(zoom), ==, f->path);
	g_assert_true(gsurf_site_zoom_load(zoom, &error));   /* no file yet */
	g_assert_no_error(error);
	g_assert_cmpuint(gsurf_site_zoom_get_size(zoom), ==, 0);
	g_assert_false(gsurf_site_zoom_lookup(zoom, "https://example.com/", &level));

	g_assert_true(gsurf_site_zoom_remember(zoom, "https://example.com/a", 1.2, 1.0, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://EXAMPLE.com/other/page", &level));
	g_assert_cmpfloat_with_epsilon(level, 1.2, 1e-9);
	g_assert_false(gsurf_site_zoom_lookup(zoom, "https://www.example.com/", NULL));
	g_assert_true(g_file_test(f->path, G_FILE_TEST_IS_REGULAR));

	/* Back to the default (with floating-point noise): forgotten. */
	g_assert_true(gsurf_site_zoom_remember(zoom, "https://example.com/", 1.0 + 0.1 - 0.1, 1.0, &error));
	g_assert_no_error(error);
	g_assert_false(gsurf_site_zoom_lookup(zoom, "https://example.com/", NULL));
	g_assert_cmpuint(gsurf_site_zoom_get_size(zoom), ==, 0);

	/* A page without a host is ignored, and is not an error. */
	g_assert_true(gsurf_site_zoom_remember(zoom, "about:blank", 2.0, 1.0, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(gsurf_site_zoom_get_size(zoom), ==, 0);

	/* The default is the caller's: with 1.25, 1.0 is a level to keep. */
	g_assert_true(gsurf_site_zoom_remember(zoom, "https://example.com/", 1.0, 1.25, &error));
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://example.com/", &level));
	g_assert_cmpfloat_with_epsilon(level, 1.0, 1e-9);
}

/* What one store writes, a new one (the next run) reads back; the file
 * is owner-only and lists the sites sorted. */
static void
test_persists(Fixture *f, gconstpointer data)
{
	g_autoptr(GsurfSiteZoom) first = gsurf_site_zoom_new(f->path);
	g_autoptr(GsurfSiteZoom) second = gsurf_site_zoom_new(f->path);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *contents = NULL;
	GStatBuf st;
	gdouble level = 0.0;

	(void) data;
	g_assert_true(gsurf_site_zoom_remember(first, "https://zeta.example/", 0.8, 1.0, &error));
	g_assert_true(gsurf_site_zoom_remember(first, "https://alpha.example/", 1.5, 1.0, &error));
	g_assert_true(gsurf_site_zoom_remember(first, "https://alpha.example/", 1.3, 1.0, &error));
	g_assert_no_error(error);

	g_assert_cmpint(g_stat(f->path, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
	g_assert_true(g_file_get_contents(f->path, &contents, NULL, &error));
	g_assert_nonnull(strstr(contents, "sites:"));
	g_assert_nonnull(strstr(contents, "alpha.example: 1.30"));
	g_assert_nonnull(strstr(contents, "zeta.example: 0.80"));
	g_assert_true(strstr(contents, "alpha.example") < strstr(contents, "zeta.example"));

	g_assert_true(gsurf_site_zoom_load(second, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(gsurf_site_zoom_get_size(second), ==, 2);
	g_assert_true(gsurf_site_zoom_lookup(second, "https://alpha.example/x", &level));
	g_assert_cmpfloat_with_epsilon(level, 1.3, 1e-9);
	g_assert_true(gsurf_site_zoom_lookup(second, "https://zeta.example/", &level));
	g_assert_cmpfloat_with_epsilon(level, 0.8, 1e-9);
}

/* Levels outside the kept range are clamped when remembered. */
static void
test_clamp(Fixture *f, gconstpointer data)
{
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(f->path);
	g_autoptr(GError) error = NULL;
	gdouble level = 0.0;

	(void) data;
	g_assert_true(gsurf_site_zoom_remember(zoom, "https://big.example/", 50.0, 1.0, &error));
	g_assert_true(gsurf_site_zoom_remember(zoom, "https://small.example/", 0.01, 1.0, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://big.example/", &level));
	g_assert_cmpfloat(level, ==, GSURF_SITE_ZOOM_MAX);
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://small.example/", &level));
	g_assert_cmpfloat(level, ==, GSURF_SITE_ZOOM_MIN);
}

/* A hand-edited file: bad entries are skipped with a warning, good ones
 * load, keys are lowercased; other top-level keys are ignored. */
static void
test_load_bad_entries(Fixture *f, gconstpointer data)
{
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(f->path);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *parent = g_path_get_dirname(f->path);
	gdouble level = 0.0;

	(void) data;
	g_assert_cmpint(g_mkdir_with_parents(parent, 0700), ==, 0);
	g_assert_true(g_file_set_contents(f->path,
		"version: 7\n"
		"sites:\n"
		"  Good.Example: 1.1\n"
		"  words.example: big\n"
		"  huge.example: 99\n"
		"  list.example: [1, 2]\n",
		-1, &error));

	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*words.example*");
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*huge.example*");
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*list.example*");
	g_assert_true(gsurf_site_zoom_load(zoom, &error));
	g_test_assert_expected_messages();
	g_assert_no_error(error);

	g_assert_cmpuint(gsurf_site_zoom_get_size(zoom), ==, 1);
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://good.example/", &level));
	g_assert_cmpfloat_with_epsilon(level, 1.1, 1e-9);
}

/* A file that is not a mapping is an error, and the store stays usable
 * (empty); an empty file is an empty store. */
static void
test_load_malformed(Fixture *f, gconstpointer data)
{
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(f->path);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *parent = g_path_get_dirname(f->path);

	(void) data;
	g_assert_cmpint(g_mkdir_with_parents(parent, 0700), ==, 0);

	g_assert_true(g_file_set_contents(f->path, "- a\n- b\n", -1, NULL));
	g_assert_false(gsurf_site_zoom_load(zoom, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_clear_error(&error);

	g_assert_true(g_file_set_contents(f->path, "sites: [a, b]\n", -1, NULL));
	g_assert_false(gsurf_site_zoom_load(zoom, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_clear_error(&error);

	g_assert_true(g_file_set_contents(f->path, "sites: 1.5\n", -1, NULL));
	g_assert_false(gsurf_site_zoom_load(zoom, &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	g_clear_error(&error);
	g_assert_cmpuint(gsurf_site_zoom_get_size(zoom), ==, 0);

	g_assert_true(g_file_set_contents(f->path, "", -1, NULL));
	g_assert_true(gsurf_site_zoom_load(zoom, &error));
	g_assert_no_error(error);

	g_assert_true(g_file_set_contents(f->path, "# nothing yet\n", -1, NULL));
	g_assert_true(gsurf_site_zoom_load(zoom, &error));
	g_assert_no_error(error);

	g_assert_true(g_file_set_contents(f->path, "sites:\n", -1, NULL));
	g_assert_true(gsurf_site_zoom_load(zoom, &error));
	g_assert_no_error(error);
	g_assert_cmpuint(gsurf_site_zoom_get_size(zoom), ==, 0);
}

/* Without a path (an ephemeral session) levels live in memory only. */
static void
test_memory_only(void)
{
	g_autoptr(GsurfSiteZoom) zoom = gsurf_site_zoom_new(NULL);
	g_autoptr(GError) error = NULL;
	gdouble level = 0.0;

	g_assert_null(gsurf_site_zoom_get_path(zoom));
	g_assert_true(gsurf_site_zoom_load(zoom, &error));
	g_assert_true(gsurf_site_zoom_remember(zoom, "https://example.com/", 1.4, 1.0, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_site_zoom_lookup(zoom, "https://example.com/", &level));
	g_assert_cmpfloat_with_epsilon(level, 1.4, 1e-9);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/site-zoom/site-for-uri", test_site_for_uri);
	g_test_add("/gsurf/site-zoom/remember-and-forget", Fixture, NULL,
		fixture_setup, test_remember_and_forget, fixture_teardown);
	g_test_add("/gsurf/site-zoom/persists", Fixture, NULL,
		fixture_setup, test_persists, fixture_teardown);
	g_test_add("/gsurf/site-zoom/clamp", Fixture, NULL,
		fixture_setup, test_clamp, fixture_teardown);
	g_test_add("/gsurf/site-zoom/load-bad-entries", Fixture, NULL,
		fixture_setup, test_load_bad_entries, fixture_teardown);
	g_test_add("/gsurf/site-zoom/load-malformed", Fixture, NULL,
		fixture_setup, test_load_malformed, fixture_teardown);
	g_test_add_func("/gsurf/site-zoom/memory-only", test_memory_only);

	return g_test_run();
}
