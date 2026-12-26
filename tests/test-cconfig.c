/*
 * test-cconfig.c - C-config compiler (crispy)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Exercises the real compile-and-load pipeline: a config.c is compiled to a
 * cached .so and its gsurf_config_init() runs against the default config.
 * Skips cleanly when no compiler is available (e.g. no gcc in the env).
 */

#include <gsurf.h>
#include <glib.h>
#include <glib/gstdio.h>
#include <string.h>
#include <time.h>
#include <utime.h>

static char *
write_tmp(const char *name, const char *contents)
{
	char *path = g_build_filename(g_get_tmp_dir(), name, NULL);
	g_assert_true(g_file_set_contents(path, contents, -1, NULL));
	return path;
}

/* A config that sets homepage, and — crucially — carries a *commented*
 * CRISPY_PARAMS referencing a nonexistent lib. The extractor must ignore it;
 * if it were honored, the link would fail with -lnonexistent_xyz. */
static const char *CONFIG_C =
	"/* #define CRISPY_PARAMS \"-lnonexistent_xyz\" */\n"
	"#include <gsurf/gsurf.h>\n"
	"G_MODULE_EXPORT gboolean\n"
	"gsurf_config_init(void)\n"
	"{\n"
	"    GsurfConfig *c = gsurf_config_get_default();\n"
	"    if (c == NULL) return FALSE;\n"
	"    g_free(c->homepage);\n"
	"    c->homepage = g_strdup(\"https://from-c-config\");\n"
	"    return TRUE;\n"
	"}\n";

static void
test_compile_and_load(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfConfigCompiler *cc;
	g_autofree char *path = NULL;
	gboolean ok;

	cc = gsurf_config_compiler_new(&error);
	if (cc == NULL) {
		g_test_skip("C-config compiler unavailable (no gcc?)");
		return;
	}

	gsurf_config_set_default(config);
	path = write_tmp("gsurf-test-config.c", CONFIG_C);

	ok = gsurf_config_compiler_compile_and_load(cc, path, &error);
	/* With the extractor fix, the commented CRISPY_PARAMS is ignored, so this
	 * compiles, links, loads, and runs gsurf_config_init(). */
	g_assert_no_error(error);
	g_assert_true(ok);
	g_assert_cmpstr(config->homepage, ==, "https://from-c-config");

	g_unlink(path);
	gsurf_config_set_default(NULL);
	g_object_unref(cc);
}

/* A stale object must never be loaded for another gsurf: the cache key
 * covers the gsurf version, not only the source. Plant garbage where a
 * source-only key would put the .so; loading must ignore it. */
static void
test_cache_key_not_source_only(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfConfigCompiler *cc;
	g_autofree char *path = NULL;
	g_autofree char *cache_dir = NULL;
	g_autofree char *source_hash = NULL;
	g_autofree char *stale = NULL;

	cc = gsurf_config_compiler_new(&error);
	if (cc == NULL) {
		g_test_skip("C-config compiler unavailable (no gcc?)");
		return;
	}

	gsurf_config_set_default(config);
	path = write_tmp("gsurf-test-config-key.c", CONFIG_C);

	/* G_TEST_OPTION_ISOLATE_DIRS gives this test its own cache dir. */
	cache_dir = g_build_filename(g_get_user_cache_dir(), "gsurf", "cconfig", NULL);
	g_assert_cmpint(g_mkdir_with_parents(cache_dir, 0755), ==, 0);
	source_hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, CONFIG_C, -1);
	stale = g_strdup_printf("%s/%s.so", cache_dir, source_hash);
	g_assert_true(g_file_set_contents(stale, "not an ELF object", -1, NULL));

	g_assert_true(gsurf_config_compiler_compile_and_load(cc, path, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->homepage, ==, "https://from-c-config");

	g_unlink(path);
	gsurf_config_set_default(NULL);
	g_object_unref(cc);
}

/* A broken object at the real cache path -- what a gsurf killed while
 * linking used to leave, since it compiled in place -- is built again
 * instead of failing every start (#513); the compile leaves no
 * temporary files behind. */
static void
test_broken_cache_rebuilt(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfConfigCompiler *cc;
	g_autofree char *path = NULL;
	g_autofree char *cache_dir = NULL;
	g_autofree char *key = NULL;
	g_autofree char *hash = NULL;
	g_autofree char *cached = NULL;
	g_autofree char *contents = NULL;
	g_autoptr(GDir) dir = NULL;
	const gchar *name;
	gsize length = 0;

	cc = gsurf_config_compiler_new(&error);
	if (cc == NULL) {
		g_test_skip("C-config compiler unavailable (no gcc?)");
		return;
	}
	gsurf_config_set_default(config);
	path = write_tmp("gsurf-test-config-broken.c", CONFIG_C);

	/* the cache path gsurf uses (see gsurf-config-compiler.c) */
	cache_dir = g_build_filename(g_get_user_cache_dir(), "gsurf", "cconfig", NULL);
	g_assert_cmpint(g_mkdir_with_parents(cache_dir, 0755), ==, 0);
	key = g_strdup_printf("gsurf %s\n%s\n%s", GSURF_VERSION_STRING, GSURF_DEV_INCLUDE_DIR,
		CONFIG_C);
	hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
	cached = g_strdup_printf("%s/%s.so", cache_dir, hash);
	g_assert_true(g_file_set_contents(cached, "\177ELF truncated", -1, NULL));

	g_assert_true(gsurf_config_compiler_compile_and_load(cc, path, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->homepage, ==, "https://from-c-config");
	/* replaced by a real object, nothing else left in the cache */
	g_assert_true(g_file_get_contents(cached, &contents, &length, NULL));
	g_assert_cmpuint(length, >, 1000);
	dir = g_dir_open(cache_dir, 0, NULL);
	g_assert_nonnull(dir);
	while ((name = g_dir_read_name(dir)) != NULL) {
		/* objects and their header lists, none of an attempt's own files */
		g_assert_false(g_str_has_suffix(name, ".tmp"));
		g_assert_null(strstr(name, ".so."));
	}

	g_unlink(path);
	gsurf_config_set_default(NULL);
	g_object_unref(cc);
}

/* A config.c whose path (and cache path) has a space and a quote in it
 * compiles (#527): the paths reach gcc as single arguments. */
static void
test_path_with_space(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfConfigCompiler *cc;
	g_autofree char *dir = NULL;
	g_autofree char *path = NULL;
	g_autofree char *cache = NULL;

	cc = gsurf_config_compiler_new(&error);
	if (cc == NULL) {
		g_test_skip("C-config compiler unavailable (no gcc?)");
		return;
	}
	gsurf_config_set_default(config);
	dir = g_build_filename(g_get_tmp_dir(), "gsurf cfg 'x'", NULL);
	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	path = g_build_filename(dir, "my config.c", NULL);
	g_assert_true(g_file_set_contents(path, CONFIG_C, -1, NULL));
	/* the cache under a directory with a space too */
	cache = g_build_filename(g_get_tmp_dir(), "cache dir", NULL);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_assert_true(gsurf_config_compiler_compile_and_load(cc, path, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->homepage, ==, "https://from-c-config");

	g_unlink(path);
	g_rmdir(dir);
	gsurf_config_set_default(NULL);
	g_object_unref(cc);
}

/* A changed header that config.c includes makes the cached object stale: the
 * cache key covers the text of config.c only. */
static void
test_changed_header(void)
{
	static const gchar source[] =
		"#include <gsurf/gsurf.h>\n"
		"#include \"mine.h\"\n"
		"G_MODULE_EXPORT gboolean gsurf_config_init(void)\n"
		"{\n"
		"    GsurfConfig *c = gsurf_config_get_default();\n"
		"    g_free(c->homepage);\n"
		"    c->homepage = g_strdup(MY_PAGE);\n"
		"    return TRUE;\n"
		"}\n";
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	GsurfConfigCompiler *cc;
	g_autofree char *path = NULL;
	g_autofree char *header = NULL;
	struct utimbuf later;

	cc = gsurf_config_compiler_new(&error);
	if (cc == NULL) {
		g_test_skip("C-config compiler unavailable (no gcc?)");
		return;
	}
	gsurf_config_set_default(config);
	header = write_tmp("mine.h", "#define MY_PAGE \"https://one\"\n");
	path = write_tmp("gsurf-test-config-header.c", source);
	g_assert_true(gsurf_config_compiler_compile_and_load(cc, path, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->homepage, ==, "https://one");

	/* modification times are compared in whole seconds */
	g_assert_true(g_file_set_contents(header, "#define MY_PAGE \"https://two\"\n", -1, NULL));
	later.actime = later.modtime = time(NULL) + 5;
	g_assert_cmpint(g_utime(header, &later), ==, 0);
	g_assert_true(gsurf_config_compiler_compile_and_load(cc, path, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->homepage, ==, "https://two");

	g_unlink(path);
	g_unlink(header);
	gsurf_config_set_default(NULL);
	g_object_unref(cc);
}

static void
test_compile_bad_source(void)
{
	g_autoptr(GError) error = NULL;
	GsurfConfigCompiler *cc;
	g_autofree char *path = NULL;

	cc = gsurf_config_compiler_new(&error);
	if (cc == NULL) {
		g_test_skip("C-config compiler unavailable (no gcc?)");
		return;
	}

	/* Source that does not compile must fail gracefully (FALSE + error), not
	 * crash the host. */
	path = write_tmp("gsurf-test-badconfig.c",
		"#include <gsurf/gsurf.h>\nthis is not valid C;\n");
	g_assert_false(gsurf_config_compiler_compile_and_load(cc, path, &error));

	g_unlink(path);
	g_object_unref(cc);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
	g_test_add_func("/gsurf/cconfig/compile-and-load", test_compile_and_load);
	g_test_add_func("/gsurf/cconfig/cache-key-not-source-only",
		test_cache_key_not_source_only);
	g_test_add_func("/gsurf/cconfig/broken-cache-rebuilt", test_broken_cache_rebuilt);
	g_test_add_func("/gsurf/cconfig/changed-header", test_changed_header);
	g_test_add_func("/gsurf/cconfig/path-with-space", test_path_with_space);
	g_test_add_func("/gsurf/cconfig/bad-source", test_compile_bad_source);
	return g_test_run();
}
