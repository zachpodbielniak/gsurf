/*
 * gsurf-config-compiler.c - C configuration compiler (via crispy)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-config-compiler.h"
#include "gsurf-version.h"

#include <crispy.h>

#include <gio/gio.h>
#include <gmodule.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <glib/gstdio.h>

typedef gboolean (*GsurfConfigInitFunc)(void);

struct _GsurfConfigCompiler
{
	GObject parent_instance;

	CrispyGccCompiler *compiler;
};

G_DEFINE_FINAL_TYPE(GsurfConfigCompiler, gsurf_config_compiler, G_TYPE_OBJECT)

/* Extract the optional `#define CRISPY_PARAMS "..."` value, if present.
 *
 * Only an actual preprocessor define is honored — a commented-out example
 * (e.g. the commented CRISPY_PARAMS line in the shipped config
 * templates) is ignored. The line, after leading whitespace, must begin
 * with `#define`; that excludes lines that open with a comment. */
static gchar *
extract_crispy_params(const gchar *source)
{
	g_auto(GStrv) lines = g_strsplit(source, "\n", -1);
	guint i;

	for (i = 0; lines[i] != NULL; i++) {
		const gchar *line = lines[i];
		const gchar *p, *start, *end;

		while (*line == ' ' || *line == '\t')
			line++;
		if (!g_str_has_prefix(line, "#define"))
			continue;
		p = strstr(line, "CRISPY_PARAMS");
		if (p == NULL)
			continue;
		start = strchr(p, '"');
		if (start == NULL)
			continue;
		start++;
		end = strchr(start, '"');
		if (end == NULL)
			continue;
		return g_strndup(start, end - start);
	}
	return NULL;
}

gchar *
gsurf_config_compiler_find_default_path(void)
{
	const gchar *env;
	gchar *path;

	env = g_getenv("GSURF_CONFIG_C");
	if (env != NULL && g_file_test(env, G_FILE_TEST_EXISTS))
		return g_strdup(env);

	path = g_build_filename(g_get_user_config_dir(), "gsurf", "config.c", NULL);
	if (g_file_test(path, G_FILE_TEST_EXISTS))
		return path;
	g_free(path);

	path = g_build_filename(GSURF_SYSCONFDIR, "gsurf", "config.c", NULL);
	if (g_file_test(path, G_FILE_TEST_EXISTS))
		return path;
	g_free(path);

	return NULL;
}

/* @path with its last extension replaced by @extension. */
static gchar *
with_extension(const gchar *path, const gchar *extension)
{
	const gchar *dot = strrchr(path, '.');
	g_autofree gchar *stem = g_strndup(path, dot != NULL ? (gsize)(dot - path) : strlen(path));

	return g_strconcat(stem, extension, NULL);
}

/* Whether the object of @hash in @cache_dir is there, whole, and newer than
 * every header it was compiled against: the hash covers the text of the
 * config, not the files it includes. */
static gboolean
cached_object_is_fresh(const gchar *cache_dir, const gchar *hash)
{
	g_autoptr(CrispyFileCache) cache = crispy_file_cache_new_with_dir(cache_dir);

	return crispy_cache_provider_has_valid(CRISPY_CACHE_PROVIDER(cache), hash, NULL);
}

/*
 * Compiles @source_path into @out_so through a private temporary file
 * beside it, renamed into place only once the compiler succeeded: a
 * gsurf killed mid-link, or two instances compiling the same config,
 * never leave a truncated object at @out_so for the next start to trust.
 */
static gboolean
compile_to_cache(GsurfConfigCompiler *self, const gchar *source, const gchar *source_path,
                 const gchar *out_so, GError **error)
{
	g_autofree gchar *params = NULL;
	g_autofree gchar *extra_flags = NULL;
	g_autofree gchar *tmp = NULL;
	g_autofree gchar *include_dir = NULL;
	g_autofree gchar *include_sub = NULL;
	g_autofree gchar *gsurf_dir = NULL;
	g_autofree gchar *tmp_dep = NULL;
	g_autofree gchar *out_dep = NULL;

	params = extract_crispy_params(source);
	/* Crispy quotes the source and output paths itself (since 0.2.2), so
	 * it is given them as they are. The extra flags are pasted into its
	 * command line as text: a path in them is shell-quoted here, or one
	 * with a space or a quote in it breaks the compile. CRISPY_PARAMS is
	 * the config's own command line text and is passed as written. */
	include_dir = g_shell_quote("-I" GSURF_DEV_INCLUDE_DIR);
	gsurf_dir = g_build_filename(GSURF_DEV_INCLUDE_DIR, "gsurf", NULL);
	{
		g_autofree gchar *flag = g_strconcat("-I", gsurf_dir, NULL);

		include_sub = g_shell_quote(flag);
	}
	/* Resolve <gsurf/gsurf.h> and the headers' internal quote includes
	 * against the in-tree development headers. */
	extra_flags = g_strdup_printf("%s %s%s%s", include_dir, include_sub,
		params ? " " : "", params ? params : "");
	/* unique per process and attempt; same directory, so rename() is
	 * atomic */
	tmp = g_strdup_printf("%s.%d.%08x.tmp", out_so, (gint)getpid(), g_random_int());
	/* crispy leaves the list of headers gcc read beside its output, with
	 * the extension replaced; it goes along with the object, for
	 * cached_object_is_fresh(). */
	tmp_dep = with_extension(tmp, ".d");
	out_dep = with_extension(out_so, ".d");
	if (!crispy_compiler_compile_shared(CRISPY_COMPILER(self->compiler),
			source_path, tmp, extra_flags, error)) {
		g_unlink(tmp);
		g_unlink(tmp_dep);
		return FALSE;
	}
	if (g_rename(tmp_dep, out_dep) != 0)
		g_unlink(tmp_dep);
	if (g_rename(tmp, out_so) != 0) {
		gint saved = errno;

		g_unlink(tmp);
		g_set_error(error, G_IO_ERROR, g_io_error_from_errno(saved),
			"failed to store compiled config %s: %s", out_so, g_strerror(saved));
		return FALSE;
	}
	return TRUE;
}

/*
 * The name to open @out_so by. A config's object stays in the process, and
 * dlopen() hands the same one back for a name it knows, whatever the file
 * holds by now; an object compiled again in this process (a header of the
 * config changed, then config-reload) therefore gets another name for the
 * same file: one more "/." in its directory each time.
 */
static const gchar *
load_name(const gchar *out_so, gboolean rebuilt)
{
	static GHashTable *names = NULL; /* out_so -> name it was last opened by */
	const gchar *name;

	if (names == NULL)
		names = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	name = g_hash_table_lookup(names, out_so);
	if (name == NULL || rebuilt) {
		g_autofree gchar *dir = g_path_get_dirname(name != NULL ? name : out_so);
		g_autofree gchar *base = g_path_get_basename(out_so);

		g_hash_table_replace(names, g_strdup(out_so), name == NULL ? g_strdup(out_so)
			: g_strconcat(dir, "/./", base, NULL));
		name = g_hash_table_lookup(names, out_so);
	}
	return name;
}

gboolean
gsurf_config_compiler_compile_and_load(GsurfConfigCompiler *self,
                                       const gchar *source_path,
                                       GError **error)
{
	g_autofree gchar *source = NULL;
	g_autofree gchar *key = NULL;
	g_autofree gchar *hash = NULL;
	g_autofree gchar *cache_dir = NULL;
	g_autofree gchar *out_so = NULL;
	gboolean fresh = FALSE;
	GModule *gmod;
	gpointer sym = NULL;
	GsurfConfigInitFunc init_fn;

	g_return_val_if_fail(GSURF_IS_CONFIG_COMPILER(self), FALSE);
	g_return_val_if_fail(source_path != NULL, FALSE);

	if (!g_file_get_contents(source_path, &source, NULL, error))
		return FALSE;

	/*
	 * Cache key: the gsurf version and the header directory the config
	 * compiles against, then the source. A config.c guarded by
	 * GSURF_CHECK_VERSION() compiles to different code (and a different
	 * GsurfConfig layout) under each gsurf, so a source-only key let one
	 * gsurf load an object built for another: a 0.8 dev build's .so run by
	 * the installed 0.7.5 freed pointers its struct does not have.
	 */
	key = g_strdup_printf("gsurf %s\n%s\n%s",
		GSURF_VERSION_STRING, GSURF_DEV_INCLUDE_DIR, source);
	hash = g_compute_checksum_for_string(G_CHECKSUM_SHA256, key, -1);
	cache_dir = g_build_filename(g_get_user_cache_dir(), "gsurf", "cconfig", NULL);
	g_mkdir_with_parents(cache_dir, 0755);
	out_so = g_build_filename(cache_dir, hash, NULL);
	{
		gchar *tmp = g_strconcat(out_so, ".so", NULL);
		g_free(out_so);
		out_so = tmp;
	}

	if (!cached_object_is_fresh(cache_dir, hash)) {
		if (!compile_to_cache(self, source, source_path, out_so, error))
			return FALSE;
		fresh = TRUE;
	}

	/* Open globally so the config can resolve gsurf_* from the running
	 * process; keep it resident so its symbols stay valid. A cached
	 * object that does not load (left broken by an older gsurf that
	 * wrote it in place) is built again, once. */
	gmod = g_module_open(load_name(out_so, fresh), G_MODULE_BIND_LAZY);
	if (gmod == NULL && !fresh) {
		g_message("gsurf: cached config %s does not load (%s); compiling it again",
			out_so, g_module_error());
		g_unlink(out_so);
		if (!compile_to_cache(self, source, source_path, out_so, error))
			return FALSE;
		gmod = g_module_open(load_name(out_so, TRUE), G_MODULE_BIND_LAZY);
	}
	if (gmod == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"failed to load compiled config: %s", g_module_error());
		return FALSE;
	}

	if (!g_module_symbol(gmod, "gsurf_config_init", &sym) || sym == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"compiled config has no gsurf_config_init symbol");
		g_module_close(gmod);
		return FALSE;
	}

	g_module_make_resident(gmod);
	init_fn = (GsurfConfigInitFunc)sym;
	return init_fn();
}

static void
gsurf_config_compiler_finalize(GObject *object)
{
	GsurfConfigCompiler *self = GSURF_CONFIG_COMPILER(object);

	g_clear_object(&self->compiler);

	G_OBJECT_CLASS(gsurf_config_compiler_parent_class)->finalize(object);
}

static void
gsurf_config_compiler_class_init(GsurfConfigCompilerClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gsurf_config_compiler_finalize;
}

static void
gsurf_config_compiler_init(GsurfConfigCompiler *self)
{
}

GsurfConfigCompiler *
gsurf_config_compiler_new(GError **error)
{
	GsurfConfigCompiler *self;
	CrispyGccCompiler *compiler;

	compiler = crispy_gcc_compiler_new(error);
	if (compiler == NULL)
		return NULL;

	self = g_object_new(GSURF_TYPE_CONFIG_COMPILER, NULL);
	self->compiler = compiler;
	return self;
}
