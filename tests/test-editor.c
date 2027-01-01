/*
 * test-editor.c - editor.command: the external editor helper
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A fake editor (a shell script written by the test) stands in for the
 * real one: it records the modes of the draft and its directory, the
 * draft's path and text, leaves a swap file behind and then does what its
 * mode says. Ported from lattice's tests/test-editor.c.
 *
 *   - /gsurf/editor/argv: editor.command, then $VISUAL, then $EDITOR,
 *     split as a shell would quote (never run through one); none set or
 *     an unparsable command are errors
 *   - /gsurf/editor/edit: the draft reaches the editor in a 0600 file
 *     named after the page's host inside a 0700 directory under
 *     $XDG_RUNTIME_DIR, the edited text comes back (without the editor's
 *     final newline), the editor's stdin is /dev/null, and the directory
 *     with every file the editor left (swap file, backup directory) is
 *     gone afterwards; without $XDG_RUNTIME_DIR the temporary directory
 *   - /gsurf/editor/failures: a failing editor, one that leaves binary,
 *     an oversized file, no file or a link in its place: errors, nothing
 *     left on disk, and the link's target is never written
 *   - /gsurf/editor/no-editor: nothing set: an error, no draft written
 *   - /gsurf/editor/terminal-argv: editor.terminal, then $TERMINAL -e,
 *     then a known terminal on PATH; none is an error
 *   - /gsurf/editor/terminal-fallback: an editor that fails at once
 *     without a terminal runs again inside one and the edit comes back;
 *     one that fails in the terminal too is an error; no terminal at all
 *     is an error that says so
 *   - /gsurf/editor/draft-name: the host with ".txt", unsafe characters
 *     replaced, "draft.txt" without a host
 *   - /gsurf/editor/newline: exactly one final newline ("\n" or "\r\n")
 *     is dropped
 *   - /gsurf/editor/config: editor.command / editor.terminal from YAML,
 *     empty values, a reload
 *   - /gsurf/editor/open-file: a file edited in place (0.11.0, the
 *     userscripts module): the editor gets the path itself, the file is
 *     changed and kept; a failing editor is an error; a terminal editor
 *     runs again in a terminal
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test-util.h"

static gchar *scratch;
static gchar *runtime;

/* A fake editor: `fake editor.sh MODE PATH`. */
static gchar *
fake_editor(void)
{
	g_autofree gchar *path = g_build_filename(scratch, "fake editor.sh", NULL);
	const gchar *script =
		"#!/bin/sh\n"
		"mode=\"$1\"; draft=\"$2\"; dir=$(dirname \"$draft\")\n"
		"stat -c '%a' \"$draft\" > \"$FAKE_EDITOR_LOG\"\n"
		"stat -c '%a' \"$dir\" >> \"$FAKE_EDITOR_LOG\"\n"
		"echo \"$dir\" >> \"$FAKE_EDITOR_LOG\"\n"
		"basename \"$draft\" >> \"$FAKE_EDITOR_LOG\"\n"
		"cat \"$draft\" >> \"$FAKE_EDITOR_LOG\"\n"
		"echo swap > \"$dir/.$(basename \"$draft\").swp\"\n"
		"case \"$mode\" in\n"
		"  ok) printf 'edited: %s\\n' \"$(cat \"$draft\")\" > \"$draft\" ;;\n"
		"  blank) printf 'lines\\n\\n\\n' > \"$draft\" ;;\n"
		"  crlf) printf 'dos\\r\\n' > \"$draft\" ;;\n"
		"  backup) mkdir \"$dir/backup\" && echo old > \"$dir/backup/x~\"\n"
		"          printf 'with backup\\n' > \"$draft\" ;;\n"
		"  stdin) readlink /proc/$$/fd/0 > \"$draft\" ;;\n"
		"  fail) exit 3 ;;\n"
		"  binary) printf 'bad\\377\\376' > \"$draft\" ;;\n"
		"  nul) printf 'a\\000b' > \"$draft\" ;;\n"
		"  huge) head -c 1048577 /dev/zero | tr '\\0' a > \"$draft\" ;;\n"
		"  gone) rm -f \"$draft\" ;;\n"
		"  link) rm -f \"$draft\" && ln -s \"$FAKE_VICTIM\" \"$draft\" ;;\n"
		"  tty) [ -n \"$FAKE_IN_TERMINAL\" ] || exit 1\n"
		"       printf 'edited in a terminal: %s\\n' \"$(cat \"$draft\")\" > \"$draft\" ;;\n"
		"esac\n";

	g_assert_true(g_file_set_contents(path, script, -1, NULL));
	g_assert_cmpint(g_chmod(path, 0700), ==, 0);
	return g_steal_pointer(&path);
}

/* A fake terminal: logs its arguments, drops -e, runs the rest inside
 * "a terminal" (FAKE_IN_TERMINAL=1). */
static gchar *
fake_terminal(void)
{
	g_autofree gchar *path = g_build_filename(scratch, "fake terminal.sh", NULL);
	const gchar *script =
		"#!/bin/sh\n"
		"echo \"$@\" >> \"$FAKE_TERMINAL_LOG\"\n"
		"[ \"$1\" = \"-e\" ] && shift\n"
		"FAKE_IN_TERMINAL=1 exec \"$@\"\n";

	g_assert_true(g_file_set_contents(path, script, -1, NULL));
	g_assert_cmpint(g_chmod(path, 0700), ==, 0);
	return g_steal_pointer(&path);
}

/* A configuration whose editor.command is the fake editor in @mode (its
 * path quoted: it has a space). */
static GsurfConfig *
config_with(const gchar *mode)
{
	g_autofree gchar *editor = fake_editor();
	g_autofree gchar *quoted = g_shell_quote(editor);
	GsurfConfig *config = gsurf_config_new();

	config->editor_command = g_strdup_printf("%s %s", quoted, mode);
	return config;
}

static gchar *
read_log(void)
{
	gchar *text = NULL;

	g_assert_true(g_file_get_contents(g_getenv("FAKE_EDITOR_LOG"), &text, NULL, NULL));
	return text;
}

/* The private directory (third log line) must be gone; it was made under
 * @base. */
static void
assert_cleaned_under(const gchar *base)
{
	g_autofree gchar *log = read_log();
	g_auto(GStrv) lines = g_strsplit(log, "\n", -1);
	g_autofree gchar *name = NULL;
	g_autofree gchar *parent = NULL;

	g_assert_cmpuint(g_strv_length(lines), >=, 3);
	name = g_path_get_basename(lines[2]);
	parent = g_path_get_dirname(lines[2]);
	g_assert_true(g_str_has_prefix(name, "gsurf-edit-"));
	g_assert_cmpstr(parent, ==, base);
	g_assert_false(g_file_test(lines[2], G_FILE_TEST_EXISTS));
}

static void
assert_cleaned(void)
{
	assert_cleaned_under(runtime);
}

static void
on_edited(GObject *source, GAsyncResult *result, gpointer user_data)
{
	(void)source;
	*(GAsyncResult **)user_data = g_object_ref(result);
}

/* Runs one edit to its end (the browser's loop: the main context). */
static gchar *
edit(GsurfConfig *config, const gchar *text, const gchar *name, GError **error)
{
	GAsyncResult *result = NULL;
	gchar *out;

	gsurf_editor_edit_async(config, text, name, NULL, on_edited, &result);
	while (result == NULL)
		g_main_context_iteration(NULL, TRUE);
	out = gsurf_editor_edit_finish(result, error);
	g_object_unref(result);
	return out;
}

/* Unset the editor variables of the environment the test runs in. */
static void
clear_env(void)
{
	g_unsetenv("VISUAL");
	g_unsetenv("EDITOR");
	g_unsetenv("TERMINAL");
}

static void
test_argv(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_auto(GStrv) argv = NULL;

	/* 1. Nothing anywhere: an error, with or without a config. */
	clear_env();
	g_assert_null(gsurf_editor_get_argv(config, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_null(gsurf_editor_get_argv(NULL, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* 2. $EDITOR, split. */
	g_setenv("EDITOR", "nano -w", TRUE);
	argv = gsurf_editor_get_argv(config, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(argv[0], ==, "nano");
	g_assert_cmpstr(argv[1], ==, "-w");
	g_assert_null(argv[2]);
	g_clear_pointer(&argv, g_strfreev);

	/* 3. $VISUAL wins over $EDITOR; a blank one does not count. */
	g_setenv("VISUAL", "   ", TRUE);
	argv = gsurf_editor_get_argv(config, &error);
	g_assert_cmpstr(argv[0], ==, "nano");
	g_clear_pointer(&argv, g_strfreev);
	g_setenv("VISUAL", "emacsclient_tty", TRUE);
	argv = gsurf_editor_get_argv(config, &error);
	g_assert_cmpstr(argv[0], ==, "emacsclient_tty");
	g_assert_null(argv[1]);
	g_clear_pointer(&argv, g_strfreev);

	/* 4. editor.command wins; quotes are honoured, shell syntax is plain
	 *    text (no shell ever runs it). */
	config->editor_command = g_strdup("'my editor' --wait ';rm' '$(x)' a|b");
	argv = gsurf_editor_get_argv(config, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(argv[0], ==, "my editor");
	g_assert_cmpstr(argv[1], ==, "--wait");
	g_assert_cmpstr(argv[2], ==, ";rm");
	g_assert_cmpstr(argv[3], ==, "$(x)");
	g_assert_cmpstr(argv[4], ==, "a|b");
	g_assert_null(argv[5]);
	g_clear_pointer(&argv, g_strfreev);

	/* 5. An empty or blank option falls through to the environment. */
	g_free(config->editor_command);
	config->editor_command = g_strdup("  ");
	argv = gsurf_editor_get_argv(config, &error);
	g_assert_cmpstr(argv[0], ==, "emacsclient_tty");
	g_clear_pointer(&argv, g_strfreev);

	/* 6. Unparsable: a config error (and so is a bad $EDITOR). */
	g_free(config->editor_command);
	config->editor_command = g_strdup("vim 'unterminated");
	g_assert_null(gsurf_editor_get_argv(config, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_CONFIG);
	g_clear_error(&error);
	g_unsetenv("VISUAL");
	g_setenv("EDITOR", "\"vi", TRUE);
	g_assert_null(gsurf_editor_get_argv(NULL, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_CONFIG);
	clear_env();
}

static void
test_edit(void)
{
	g_autofree gchar *tmp_runtime = NULL;

	/* 1. The text round trip, the modes, the host name, the cleanup. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("ok");
		g_autofree gchar *text = NULL;
		g_autofree gchar *log = NULL;
		g_auto(GStrv) lines = NULL;

		text = edit(config, "a field with \xc3\xa9", "example.org.txt", &error);
		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "edited: a field with \xc3\xa9");
		log = read_log();
		lines = g_strsplit(log, "\n", -1);
		g_assert_cmpstr(lines[0], ==, "600");
		g_assert_cmpstr(lines[1], ==, "700");
		g_assert_cmpstr(lines[3], ==, "example.org.txt");
		g_assert_cmpstr(lines[4], ==, "a field with \xc3\xa9");
		assert_cleaned();
	}

	/* 2. Empty text and no name: draft.txt, and "" comes back edited. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("ok");
		g_autofree gchar *text = NULL;
		g_autofree gchar *log = NULL;

		text = edit(config, NULL, NULL, &error);
		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "edited: ");
		log = read_log();
		g_assert_nonnull(strstr(log, "\ndraft.txt\n"));
		assert_cleaned();
	}

	/* 3. An unsafe name is not used. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("ok");
		g_autofree gchar *text = NULL;
		g_autofree gchar *log = NULL;

		text = edit(config, "x", "../escape.txt", &error);
		g_assert_no_error(error);
		log = read_log();
		g_assert_nonnull(strstr(log, "\ndraft.txt\n"));
		assert_cleaned();
	}

	/* 4. Only the editor's newline goes; deliberate blank lines stay. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("blank");
		g_autofree gchar *text = edit(config, "x", NULL, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "lines\n\n");
		assert_cleaned();
	}
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("crlf");
		g_autofree gchar *text = edit(config, "x", NULL, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "dos");
		assert_cleaned();
	}

	/* 5. What the editor leaves (a swap file, a backup directory) goes
	 *    too. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("backup");
		g_autofree gchar *text = edit(config, "x", NULL, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "with backup");
		assert_cleaned();
	}

	/* 6. The editor's stdin is /dev/null, never gsurf's terminal. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("stdin");
		g_autofree gchar *text = edit(config, "x", NULL, &error);

		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "/dev/null");
		assert_cleaned();
	}

	/* 7. Without $XDG_RUNTIME_DIR: the temporary directory. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("ok");
		g_autofree gchar *text = NULL;

		tmp_runtime = g_strdup(g_get_tmp_dir());
		g_unsetenv("XDG_RUNTIME_DIR");
		text = edit(config, "t", NULL, &error);
		g_setenv("XDG_RUNTIME_DIR", runtime, TRUE);
		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "edited: t");
		assert_cleaned_under(tmp_runtime);
	}
}

static void
test_failures(void)
{
	static const struct {
		const gchar *mode;
		gint code;
	} cases[] = {
		{ "fail",   GSURF_EDITOR_ERROR_FAILED },
		{ "binary", GSURF_EDITOR_ERROR_INVALID },
		{ "nul",    GSURF_EDITOR_ERROR_INVALID },
		{ "huge",   GSURF_EDITOR_ERROR_TOO_LARGE },
		{ "gone",   GSURF_EDITOR_ERROR_NOT_FOUND },
		{ "link",   GSURF_EDITOR_ERROR_NOT_FOUND },
	};
	g_autofree gchar *victim = g_build_filename(scratch, "victim", NULL);
	g_autofree gchar *kept = NULL;
	guint i;

	/* A file a malicious link points at: never read, never zeroed. */
	g_assert_true(g_file_set_contents(victim, "do not touch", -1, NULL));
	g_setenv("FAKE_VICTIM", victim, TRUE);

	/* 1. Each failing editor: its error, and nothing on disk. The "fail"
	 *    editor fails at once, so it is retried in a terminal; with an
	 *    editor.terminal that runs it unchanged it fails there too. */
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with(cases[i].mode);

		config->editor_terminal = g_strdup("env");
		g_test_message("mode %s", cases[i].mode);
		g_assert_null(edit(config, "secret field", NULL, &error));
		g_assert_error(error, GSURF_EDITOR_ERROR, cases[i].code);
		assert_cleaned();
	}
	g_assert_true(g_file_get_contents(victim, &kept, NULL, NULL));
	g_assert_cmpstr(kept, ==, "do not touch");

	/* 2. A program that does not exist: cannot start. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = gsurf_config_new();

		config->editor_command = g_strdup("/nonexistent/editor");
		g_assert_null(edit(config, "x", NULL, &error));
		g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED);
	}
}

/* No editor anywhere: an error before any draft is written. */
static void
test_no_editor(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GDir) dir = NULL;
	const gchar *name;

	clear_env();
	g_assert_null(edit(NULL, "x", NULL, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND);
	dir = g_dir_open(runtime, 0, NULL);
	g_assert_nonnull(dir);
	while ((name = g_dir_read_name(dir)) != NULL)
		g_assert_false(g_str_has_prefix(name, "gsurf-edit-"));
}

static void
test_terminal_argv(void)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autofree gchar *saved_path = g_strdup(g_getenv("PATH"));
	g_autofree gchar *bin = g_build_filename(scratch, "bin", NULL);
	g_autofree gchar *xterm = g_build_filename(bin, "xterm", NULL);
	g_autofree gchar *gnome = g_build_filename(bin, "gnome-terminal", NULL);
	g_autofree gchar *foot = g_build_filename(bin, "foot", NULL);
	g_auto(GStrv) argv = NULL;

	/* 1. Nothing on PATH, nothing set. */
	g_assert_cmpint(g_mkdir_with_parents(bin, 0700), ==, 0);
	g_setenv("PATH", bin, TRUE);
	clear_env();
	g_assert_null(gsurf_editor_get_terminal_argv(config, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND);
	g_clear_error(&error);

	/* 2. The first known terminal on PATH, with what it needs to wait:
	 *    gnome-terminal comes before xterm. */
	g_assert_true(g_file_set_contents(xterm, "#!/bin/sh\n", -1, NULL));
	g_assert_cmpint(g_chmod(xterm, 0700), ==, 0);
	g_assert_true(g_file_set_contents(gnome, "#!/bin/sh\n", -1, NULL));
	g_assert_cmpint(g_chmod(gnome, 0700), ==, 0);
	argv = gsurf_editor_get_terminal_argv(config, &error);
	g_assert_no_error(error);
	g_assert_cmpstr(argv[0], ==, gnome);
	g_assert_cmpstr(argv[1], ==, "--wait");
	g_assert_cmpstr(argv[2], ==, "--");
	g_assert_null(argv[3]);
	g_clear_pointer(&argv, g_strfreev);

	/* foot (earlier still) needs no flag at all. */
	g_assert_true(g_file_set_contents(foot, "#!/bin/sh\n", -1, NULL));
	g_assert_cmpint(g_chmod(foot, 0700), ==, 0);
	argv = gsurf_editor_get_terminal_argv(NULL, &error);
	g_assert_cmpstr(argv[0], ==, foot);
	g_assert_null(argv[1]);
	g_clear_pointer(&argv, g_strfreev);

	/* 3. $TERMINAL wins, with -e. */
	g_setenv("TERMINAL", "'my term' --class x", TRUE);
	argv = gsurf_editor_get_terminal_argv(config, &error);
	g_assert_cmpstr(argv[0], ==, "my term");
	g_assert_cmpstr(argv[1], ==, "--class");
	g_assert_cmpstr(argv[2], ==, "x");
	g_assert_cmpstr(argv[3], ==, "-e");
	g_assert_null(argv[4]);
	g_clear_pointer(&argv, g_strfreev);

	/* 4. editor.terminal wins, taken whole; unparsable is an error. */
	config->editor_terminal = g_strdup("gst -e");
	argv = gsurf_editor_get_terminal_argv(config, &error);
	g_assert_cmpstr(argv[0], ==, "gst");
	g_assert_cmpstr(argv[1], ==, "-e");
	g_assert_null(argv[2]);
	g_clear_pointer(&argv, g_strfreev);
	g_free(config->editor_terminal);
	config->editor_terminal = g_strdup("gst 'unterminated");
	g_assert_null(gsurf_editor_get_terminal_argv(config, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_CONFIG);

	clear_env();
	g_setenv("PATH", saved_path, TRUE);
}

static void
test_terminal_fallback(void)
{
	g_autofree gchar *terminal = fake_terminal();
	g_autofree gchar *quoted = g_shell_quote(terminal);
	g_autofree gchar *terminal_log = g_build_filename(scratch, "terminal-log", NULL);
	g_autofree gchar *saved_path = g_strdup(g_getenv("PATH"));
	g_autofree gchar *empty = g_build_filename(scratch, "empty", NULL);
	g_autofree gchar *logged = NULL;

	g_setenv("FAKE_TERMINAL_LOG", terminal_log, TRUE);
	clear_env();

	/* 1. A terminal editor: fails bare, works in the terminal, which got
	 *    the editor's whole command line. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("tty");
		g_autofree gchar *text = NULL;

		config->editor_terminal = g_strdup(quoted);
		text = edit(config, "field", NULL, &error);
		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "edited in a terminal: field");
		g_assert_true(g_file_get_contents(terminal_log, &logged, NULL, NULL));
		g_assert_nonnull(strstr(logged, "fake editor.sh tty "));
		g_assert_nonnull(strstr(logged, "draft.txt"));
		assert_cleaned();
	}

	/* 2. $TERMINAL, with -e. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("tty");
		g_autofree gchar *text = NULL;

		g_setenv("TERMINAL", quoted, TRUE);
		text = edit(config, "two", NULL, &error);
		g_assert_no_error(error);
		g_assert_cmpstr(text, ==, "edited in a terminal: two");
		g_unsetenv("TERMINAL");
		assert_cleaned();
	}

	/* 3. Fails in the terminal too: an error, the draft gone from disk. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("fail");

		config->editor_terminal = g_strdup(quoted);
		g_assert_null(edit(config, "secret", NULL, &error));
		g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED);
		assert_cleaned();
	}

	/* 4. No terminal anywhere: an error that says so. */
	{
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfConfig) config = config_with("tty");
		const gchar *tools[] = { "stat", "dirname", "basename", "cat", NULL };
		guint i;

		/* a PATH with the fake editor's tools and no terminal */
		g_assert_cmpint(g_mkdir_with_parents(empty, 0700), ==, 0);
		for (i = 0; tools[i] != NULL; i++) {
			g_autofree gchar *found = g_find_program_in_path(tools[i]);
			g_autofree gchar *link = g_build_filename(empty, tools[i], NULL);

			g_assert_nonnull(found);
			if (!g_file_test(link, G_FILE_TEST_EXISTS))
				g_assert_cmpint(symlink(found, link), ==, 0);
		}
		g_setenv("PATH", empty, TRUE);
		g_assert_null(edit(config, "x", NULL, &error));
		g_setenv("PATH", saved_path, TRUE);
		g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED);
		g_assert_nonnull(strstr(error->message, "terminal"));
		assert_cleaned();
	}
}

static void
test_draft_name(void)
{
	static const struct {
		const gchar *uri;
		const gchar *name;
	} cases[] = {
		{ "https://github.com/x/y/issues/new?token=secret", "github.com.txt" },
		{ "http://localhost:8080/form", "localhost.txt" },
		{ "https://[::1]:9/", "__1.txt" },
		{ "https://b\xc3\xbc" "cher.example/", "xn--bcher-kva.example.txt" },
		{ "about:blank", "draft.txt" },
		{ "file:///home/user/page.html", "draft.txt" },
		{ "not a uri", "draft.txt" },
		{ NULL, "draft.txt" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *name = gsurf_editor_draft_name(cases[i].uri);

		g_assert_cmpstr(name, ==, cases[i].name);
	}
}

static void
test_newline(void)
{
	static const struct {
		const gchar *in;
		const gchar *out;
	} cases[] = {
		{ "text\n", "text" },
		{ "text\r\n", "text" },
		{ "text\n\n", "text\n" },
		{ "text", "text" },
		{ "\n", "" },
		{ "", "" },
		{ "a\nb\n", "a\nb" },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *text = g_strdup(cases[i].in);

		gsurf_editor_strip_final_newline(text);
		g_assert_cmpstr(text, ==, cases[i].out);
	}
	gsurf_editor_strip_final_newline(NULL);
}

static void
test_config(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfConfig) next = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	/* 1. The defaults: the environment decides. */
	g_assert_null(config->editor_command);
	g_assert_null(config->editor_terminal);

	/* 2. Both keys. */
	g_assert_true(gsurf_config_load_from_data(config,
		"editor:\n  command: \"emacsclient -c\"\n  terminal: \"foot\"\n", -1, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->editor_command, ==, "emacsclient -c");
	g_assert_cmpstr(config->editor_terminal, ==, "foot");

	/* 3. A later document overrides key by key; "" goes back to NULL. */
	g_assert_true(gsurf_config_load_from_data(config, "editor:\n  command: \"\"\n", -1, &error));
	g_assert_null(config->editor_command);
	g_assert_cmpstr(config->editor_terminal, ==, "foot");

	/* 4. A reload takes the new values. */
	g_assert_true(gsurf_config_load_from_data(next, "editor:\n  command: nvim\n", -1, &error));
	gsurf_config_reload_from(config, next);
	g_assert_cmpstr(config->editor_command, ==, "nvim");
	g_assert_null(config->editor_terminal);
}

/* Runs one in-place edit to its end. */
static gboolean
open_file(GsurfConfig *config, const gchar *path, GError **error)
{
	GAsyncResult *result = NULL;
	gboolean ok;

	gsurf_editor_open_file_async(config, path, NULL, on_edited, &result);
	while (result == NULL)
		g_main_context_iteration(NULL, TRUE);
	ok = gsurf_editor_open_file_finish(result, error);
	g_object_unref(result);
	return ok;
}

static void
test_open_file(void)
{
	g_autoptr(GsurfConfig) ok = config_with("ok");
	g_autoptr(GsurfConfig) fail = config_with("fail");
	g_autoptr(GsurfConfig) tty = config_with("tty");
	g_autofree gchar *path = g_build_filename(scratch, "script.user.js", NULL);
	g_autofree gchar *terminal = fake_terminal();
	g_autofree gchar *terminal_log = g_build_filename(scratch, "terminal-open.log", NULL);
	g_autofree gchar *text = NULL;
	g_autofree gchar *log = NULL;
	g_autoptr(GError) error = NULL;

	clear_env();
	g_assert_true(g_file_set_contents(path, "alert(1)", -1, NULL));

	/* 1. The editor gets the file itself and changes it; it stays. */
	g_assert_true(open_file(ok, path, &error));
	g_assert_no_error(error);
	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_cmpstr(text, ==, "edited: alert(1)\n");
	log = read_log();
	g_assert_nonnull(strstr(log, "script.user.js"));

	/* 2. A failing editor is an error; the file is as it was. The second try
	 * in a terminal fails too: not in one that this machine happens to have. */
	fail->editor_terminal = g_strdup("false");
	g_assert_false(open_file(fail, path, &error));
	g_assert_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED);
	g_clear_error(&error);
	g_free(text);
	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_cmpstr(text, ==, "edited: alert(1)\n");

	/* 3. A terminal editor: once more, inside the terminal. */
	g_setenv("FAKE_TERMINAL_LOG", terminal_log, TRUE);
	tty->editor_terminal = g_shell_quote(terminal);
	g_assert_true(open_file(tty, path, &error));
	g_assert_no_error(error);
	g_free(text);
	g_assert_true(g_file_get_contents(path, &text, NULL, NULL));
	g_assert_cmpstr(text, ==, "edited in a terminal: edited: alert(1)\n");
	g_assert_true(g_file_test(path, G_FILE_TEST_IS_REGULAR));
}

int
main(int argc, char **argv)
{
	g_autofree gchar *log = NULL;
	gint status;

	g_test_init(&argc, &argv, NULL);

	/* Everything under one scratch directory, $XDG_RUNTIME_DIR too. */
	scratch = g_dir_make_tmp("gsurf-editor-test-XXXXXX", NULL);
	g_assert_nonnull(scratch);
	runtime = g_build_filename(scratch, "runtime", NULL);
	g_assert_cmpint(g_mkdir(runtime, 0700), ==, 0);
	g_setenv("XDG_RUNTIME_DIR", runtime, TRUE);
	log = g_build_filename(scratch, "log", NULL);
	g_setenv("FAKE_EDITOR_LOG", log, TRUE);

	g_test_add_func("/gsurf/editor/argv", test_argv);
	g_test_add_func("/gsurf/editor/edit", test_edit);
	g_test_add_func("/gsurf/editor/failures", test_failures);
	g_test_add_func("/gsurf/editor/no-editor", test_no_editor);
	g_test_add_func("/gsurf/editor/terminal-argv", test_terminal_argv);
	g_test_add_func("/gsurf/editor/terminal-fallback", test_terminal_fallback);
	g_test_add_func("/gsurf/editor/draft-name", test_draft_name);
	g_test_add_func("/gsurf/editor/newline", test_newline);
	g_test_add_func("/gsurf/editor/config", test_config);
	g_test_add_func("/gsurf/editor/open-file", test_open_file);
	status = g_test_run();

	gsurf_test_rmtree(scratch);
	g_free(scratch);
	g_free(runtime);
	return status;
}
