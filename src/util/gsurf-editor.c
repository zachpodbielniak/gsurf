/*
 * gsurf-editor.c - Edit text in an external editor
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Ported from lattice's composer editor (lattice-editor.c). The draft is
 * written into a fresh private directory (mkdtemp(), mode 0700, under
 * $XDG_RUNTIME_DIR, else the temporary directory) as a file created
 * exclusively with mode 0600 and O_NOFOLLOW. The editor runs on that path
 * as a GSubprocess and is waited for asynchronously, so the browser keeps
 * running. Afterwards the text is read back on a worker thread (UTF-8, at
 * most GSURF_EDITOR_MAX_TEXT bytes) and every file in the directory (the
 * draft and whatever the editor left: swap and backup files) is
 * overwritten with zeros, synced and removed, then the directory. This
 * happens on every path, success or failure, before the caller hears of
 * the result.
 *
 * The editor's stdin is /dev/null: a terminal editor never takes over the
 * terminal gsurf was started from. Without a terminal it fails at once
 * (nano, vi, `emacsclient -t`), and an editor that fails within
 * GSURF_EDITOR_TERMINAL_RETRY_US is run again inside a terminal. Only a
 * quick failure is retried: an editor the user worked in and then quit
 * with an error has had its turn.
 */

#include "util/gsurf-editor.h"

#include "config/gsurf-config.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <glib/gstdio.h>

/* The draft's name when the caller gives none (or an unsafe one). */
#define DRAFT_DEFAULT_NAME "draft.txt"
/* The private directory's name, before mkdtemp()'s six characters. */
#define DRAFT_DIR_PREFIX "gsurf-edit-"
/* The longest host kept in a draft name (file names stop at 255). */
#define DRAFT_HOST_MAX (200)

G_DEFINE_QUARK(gsurf-editor-error-quark, gsurf_editor_error)

/* ================================================================== */
/* The commands                                                        */
/* ================================================================== */

/* A copy of @value with surrounding blanks removed, or NULL when that
 * leaves nothing. */
static gchar *
trimmed_or_null(
	const gchar *value
){
	g_autofree gchar *copy = NULL;

	if (value == NULL)
		return NULL;
	copy = g_strstrip(g_strdup(value));
	if (*copy == '\0')
		return NULL;
	return (gchar *)g_steal_pointer(&copy);
}

gchar **
gsurf_editor_get_argv(
	GsurfConfig  *config,
	GError      **error
){
	g_autofree gchar *command = NULL;
	gchar **argv;
	gint argc;

	/* 1. editor.command, then $VISUAL, then $EDITOR: the first that is
	 *    set and not blank wins. */
	command = trimmed_or_null(config != NULL ? config->editor_command : NULL);
	if (command == NULL)
		command = trimmed_or_null(g_getenv("VISUAL"));
	if (command == NULL)
		command = trimmed_or_null(g_getenv("EDITOR"));
	if (command == NULL) {
		g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND,
			"no editor: set editor.command, $VISUAL or $EDITOR");
		return NULL;
	}

	/* 2. Split like a shell would quote it, but never run a shell: the
	 *    command can start nothing but the program it names. */
	argv = NULL;
	if (!g_utf8_validate(command, -1, NULL) ||
	    !g_shell_parse_argv(command, &argc, &argv, NULL)) {
		g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_CONFIG,
			"the editor command cannot be read");
		return NULL;
	}
	return argv;
}

/*
 * Terminals that wait for the program they run, with the arguments that
 * come before it. gnome-terminal returns at once unless told to wait;
 * xdg-terminal-exec is last because whether it waits depends on the
 * terminal it picks.
 */
static const struct {
	const gchar *program;
	const gchar *args[3];
} known_terminals[] = {
	{ "gst",               { "-e", NULL, NULL } },
	{ "foot",              { NULL, NULL, NULL } },
	{ "kitty",             { NULL, NULL, NULL } },
	{ "alacritty",         { "-e", NULL, NULL } },
	{ "wezterm",           { "start", "--", NULL } },
	{ "gnome-terminal",    { "--wait", "--", NULL } },
	{ "xterm",             { "-e", NULL, NULL } },
	{ "xdg-terminal-exec", { NULL, NULL, NULL } },
};

gchar **
gsurf_editor_get_terminal_argv(
	GsurfConfig  *config,
	GError      **error
){
	g_autofree gchar *configured = NULL;
	g_autofree gchar *env = NULL;
	GPtrArray *out;
	gchar **argv;
	gint argc;
	guint i;
	guint j;

	/* 1. editor.terminal, taken whole (it carries its own -e). */
	configured = trimmed_or_null(config != NULL ? config->editor_terminal : NULL);
	if (configured != NULL) {
		argv = NULL;
		if (!g_utf8_validate(configured, -1, NULL) ||
		    !g_shell_parse_argv(configured, &argc, &argv, NULL)) {
			g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_CONFIG,
				"editor.terminal cannot be read");
			return NULL;
		}
		return argv;
	}

	/* 2. $TERMINAL followed by -e (an unparsable value is skipped). */
	env = trimmed_or_null(g_getenv("TERMINAL"));
	argv = NULL;
	if (env != NULL && g_utf8_validate(env, -1, NULL) &&
	    g_shell_parse_argv(env, &argc, &argv, NULL)) {
		out = g_ptr_array_new();
		for (i = 0; argv[i] != NULL; i++)
			g_ptr_array_add(out, argv[i]);
		g_free(argv);   /* the strings moved into @out */
		g_ptr_array_add(out, g_strdup("-e"));
		g_ptr_array_add(out, NULL);
		return (gchar **)g_ptr_array_free(out, FALSE);
	}

	/* 3. The first known terminal on PATH, with what it needs to run a
	 *    command and wait for it. */
	for (i = 0; i < G_N_ELEMENTS(known_terminals); i++) {
		gchar *found = g_find_program_in_path(known_terminals[i].program);

		if (found == NULL)
			continue;
		out = g_ptr_array_new();
		g_ptr_array_add(out, found);
		for (j = 0; known_terminals[i].args[j] != NULL; j++)
			g_ptr_array_add(out, g_strdup(known_terminals[i].args[j]));
		g_ptr_array_add(out, NULL);
		return (gchar **)g_ptr_array_free(out, FALSE);
	}
	g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND,
		"no terminal to run the editor in: set editor.terminal or $TERMINAL");
	return NULL;
}

gchar *
gsurf_editor_draft_name(
	const gchar *uri
){
	g_autoptr(GUri) parsed = NULL;
	const gchar *host;
	GString *name;
	const gchar *p;

	/* The page's host, as the editor's buffer name; nothing else of the
	 * URI (paths and queries may hold tokens). */
	parsed = uri != NULL ? g_uri_parse(uri, G_URI_FLAGS_NONE, NULL) : NULL;
	host = parsed != NULL ? g_uri_get_host(parsed) : NULL;
	if (host == NULL || *host == '\0')
		return g_strdup(DRAFT_DEFAULT_NAME);

	/* Keep a safe file name: ASCII letters, digits, '.', '-', '_' (an
	 * IPv6 literal's ':' and anything else become '_'), never a leading
	 * dot (a hidden file, or "..") and never longer than a file name. */
	name = g_string_new(NULL);
	for (p = host; *p != '\0' && name->len < DRAFT_HOST_MAX; p++) {
		gchar c = *p;

		g_string_append_c(name, (g_ascii_isalnum(c) || c == '.' || c == '-' || c == '_') ? c : '_');
	}
	if (name->str[0] == '.')
		name->str[0] = '_';
	g_string_append(name, ".txt");
	return g_string_free(name, FALSE);
}

void
gsurf_editor_strip_final_newline(
	gchar *text
){
	gsize len;

	if (text == NULL)
		return;
	len = strlen(text);
	if (len > 0 && text[len - 1] == '\n') {
		text[--len] = '\0';
		if (len > 0 && text[len - 1] == '\r')
			text[--len] = '\0';
	}
}

/* ================================================================== */
/* The private draft                                                   */
/* ================================================================== */

typedef struct {
	gchar *dir;    /* the private 0700 directory */
	gchar *path;   /* the draft inside it */
} Draft;

/* Overwrites the regular file @path with zeros, syncs it and removes it.
 * Anything else (a link, a directory) is only unlinked or removed. */
static void
wipe_file(
	const gchar *path
){
	struct stat st;
	gchar zeros[4096];
	off_t done;
	gint fd;

	/* 1. Never follow a link the editor (or anyone) left: lstat() first. */
	if (lstat(path, &st) != 0)
		return;
	if (S_ISDIR(st.st_mode)) {
		g_autoptr(GDir) dir = g_dir_open(path, 0, NULL);
		const gchar *name;

		/* An editor's backup subdirectory: wipe what is in it. */
		while (dir != NULL && (name = g_dir_read_name(dir)) != NULL) {
			g_autofree gchar *child = g_build_filename(path, name, NULL);

			wipe_file(child);
		}
		(void)g_rmdir(path);
		return;
	}

	/* 2. A regular file: zeros over its whole length, then fsync. */
	if (S_ISREG(st.st_mode)) {
		fd = open(path, O_WRONLY | O_NOFOLLOW | O_CLOEXEC);
		if (fd >= 0) {
			if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode)) {
				memset(zeros, 0, sizeof zeros);
				for (done = 0; done < st.st_size;) {
					ssize_t n = write(fd, zeros,
						(size_t)MIN((off_t)sizeof zeros, st.st_size - done));

					if (n <= 0)
						break;
					done += n;
				}
				(void)fsync(fd);
			}
			close(fd);
		}
	}

	/* 3. Gone from the directory. */
	(void)unlink(path);
}

/* Wipes every file in @dir (see wipe_file()), then removes @dir. Errors
 * are ignored: this is cleanup, on every path. */
static void
wipe_dir(
	const gchar *dir
){
	g_autoptr(GDir) handle = NULL;
	const gchar *name;

	if (dir == NULL)
		return;
	handle = g_dir_open(dir, 0, NULL);
	while (handle != NULL && (name = g_dir_read_name(handle)) != NULL) {
		g_autofree gchar *path = g_build_filename(dir, name, NULL);

		wipe_file(path);
	}
	(void)g_rmdir(dir);
}

static void
draft_free(
	Draft *draft
){
	if (draft == NULL)
		return;
	wipe_dir(draft->dir);
	g_free(draft->dir);
	g_free(draft->path);
	g_free(draft);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(Draft, draft_free)

/* A fresh private directory: $XDG_RUNTIME_DIR (memory-backed on most
 * systems) when it is set and a directory, else the temporary one. */
static gchar *
make_private_dir(
	GError **error
){
	const gchar *base;
	gchar *template;

	base = g_getenv("XDG_RUNTIME_DIR");
	if (base == NULL || *base == '\0' || !g_file_test(base, G_FILE_TEST_IS_DIR))
		base = g_get_tmp_dir();
	template = g_build_filename(base, DRAFT_DIR_PREFIX "XXXXXX", NULL);
	if (g_mkdtemp_full(template, 0700) == NULL) {
		g_set_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_IO,
			"cannot make a private directory: %s", g_strerror(errno));
		g_free(template);
		return NULL;
	}
	/* mkdtemp() honours the umask; make sure it is exactly 0700. */
	(void)g_chmod(template, 0700);
	return template;
}

/* Whether @name is a plain file name: not empty, no '/', no leading '.'. */
static gboolean
draft_name_is_safe(
	const gchar *name
){
	return name != NULL && *name != '\0' && name[0] != '.' && strchr(name, '/') == NULL &&
	       strlen(name) < 250;
}

/* The private directory with @text in a 0600 file named @name. */
static Draft *
draft_new(
	const gchar  *text,
	const gchar  *name,
	GError      **error
){
	g_autoptr(Draft) draft = NULL;
	gsize len;
	gsize done;
	gint fd;

	/* 1. The directory, then the file in it: exclusive, owner-only, no
	 *    link followed. */
	draft = g_new0(Draft, 1);
	draft->dir = make_private_dir(error);
	if (draft->dir == NULL)
		return NULL;
	draft->path = g_build_filename(draft->dir, draft_name_is_safe(name) ? name : DRAFT_DEFAULT_NAME,
		NULL);
	fd = open(draft->path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0) {
		g_set_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_IO,
			"cannot write the draft: %s", g_strerror(errno));
		return NULL;
	}

	/* 2. The text, all of it, synced. */
	len = text != NULL ? strlen(text) : 0;
	for (done = 0; done < len;) {
		ssize_t n = write(fd, text + done, len - done);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			close(fd);
			g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_IO,
				"cannot write the draft");
			return NULL;
		}
		done += (gsize)n;
	}
	/* Both, always: a failed fsync() must not leave the descriptor open. */
	{
		gboolean synced = fsync(fd) == 0;
		gboolean closed = close(fd) == 0;

		if (!synced || !closed) {
			g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_IO,
				"cannot write the draft");
			return NULL;
		}
	}
	return (Draft *)g_steal_pointer(&draft);
}

/* Reads the edited draft back: a regular file, size-capped, UTF-8
 * without NUL bytes, its final newline dropped. */
static gchar *
draft_read(
	Draft   *draft,
	GError **error
){
	g_autofree gchar *text = NULL;
	struct stat st;
	gsize done;
	gint fd;

	/* 1. Editors may replace the file (write a new one, rename): open it
	 *    by name again, without following a link. */
	fd = open(draft->path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0) {
		g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_NOT_FOUND,
			"the editor left no draft");
		return NULL;
	}
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_INVALID,
			"the draft is not a regular file");
		return NULL;
	}
	if (st.st_size > GSURF_EDITOR_MAX_TEXT) {
		close(fd);
		g_set_error(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_TOO_LARGE,
			"the draft is larger than %d KiB", GSURF_EDITOR_MAX_TEXT / 1024);
		return NULL;
	}

	/* 2. The bytes (at most what fstat() said: a file that grows now is
	 *    cut there). */
	text = g_malloc((gsize)st.st_size + 1);
	for (done = 0; done < (gsize)st.st_size;) {
		ssize_t n = read(fd, text + done, (gsize)st.st_size - done);

		if (n <= 0)
			break;
		done += (gsize)n;
	}
	close(fd);
	text[done] = '\0';

	/* 3. Text only: valid UTF-8 and no NUL byte. */
	if (!g_utf8_validate(text, (gssize)done, NULL) || memchr(text, '\0', done) != NULL) {
		g_set_error_literal(error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_INVALID,
			"the draft is not UTF-8 text");
		return NULL;
	}
	gsurf_editor_strip_final_newline(text);
	return (gchar *)g_steal_pointer(&text);
}

/* ================================================================== */
/* Running the editor                                                  */
/* ================================================================== */

/* One edit: the draft, the command and where it stands. */
typedef struct {
	Draft        *draft;
	gchar       **argv;          /* the editor and the draft's path */
	GsurfConfig  *config;        /* (nullable) for editor.terminal */
	gboolean      in_terminal;   /* the second run, inside a terminal */
	gint64        started;       /* monotonic, when this run started */
	GError       *error;         /* why the edit failed, before the wipe */
} EditJob;

static void
edit_job_free(
	EditJob *job
){
	/* The draft is normally wiped on the worker thread already; this
	 * catches the paths that never got there. */
	draft_free(job->draft);
	g_strfreev(job->argv);
	g_clear_object(&job->config);
	g_clear_error(&job->error);
	g_free(job);
}

/*
 * finish_thread:
 *
 * The last step of every edit, on a worker thread: read the draft back
 * (unless the edit already failed), then wipe the private directory, then
 * complete the task. The caller hears of the result only after the wipe.
 */
static void
finish_thread(
	GTask        *task,
	gpointer      source,
	gpointer      data,
	GCancellable *cancellable
){
	EditJob *job = data;
	GError *error = NULL;
	gchar *text = NULL;

	(void)source;
	(void)cancellable;
	/* A file edited in place (gsurf_editor_open_file_async()): nothing to
	 * read back or wipe, only the outcome. */
	if (job->draft == NULL) {
		if (job->error != NULL)
			g_task_return_error(task, g_error_copy(job->error));
		else
			g_task_return_boolean(task, TRUE);
		return;
	}
	if (job->error == NULL)
		text = draft_read(job->draft, &error);
	else
		error = g_error_copy(job->error);
	g_clear_pointer(&job->draft, draft_free);
	if (text == NULL)
		g_task_return_error(task, error);
	else
		g_task_return_pointer(task, text, g_free);
}

/* Read back and wipe (worker thread), then complete @task. Takes @error
 * (nullable): when set, the edit failed and only the wipe happens. */
static void
edit_job_finish(
	GTask  *task,
	GError *error
){
	EditJob *job = g_task_get_task_data(task);

	if (error != NULL) {
		g_clear_error(&job->error);
		job->error = error;
	}
	g_task_run_in_thread(task, finish_thread);
}

static void on_editor_exited(GObject *source, GAsyncResult *result, gpointer user_data);

/*
 * edit_job_spawn:
 *
 * Starts the editor (inside the terminal on the second run) with stdin on
 * /dev/null and waits for it without blocking. Returns FALSE with @error
 * when it cannot start.
 */
static gboolean
edit_job_spawn(
	GTask   *task,
	GError **error
){
	g_autoptr(GSubprocessLauncher) launcher = NULL;
	g_autoptr(GSubprocess) process = NULL;
	g_autoptr(GPtrArray) argv = NULL;
	g_auto(GStrv) terminal = NULL;
	EditJob *job;
	guint i;

	/* 1. The command line: [terminal...] editor... draft */
	job = g_task_get_task_data(task);
	argv = g_ptr_array_new();
	if (job->in_terminal) {
		terminal = gsurf_editor_get_terminal_argv(job->config, error);
		if (terminal == NULL)
			return FALSE;
		for (i = 0; terminal[i] != NULL; i++)
			g_ptr_array_add(argv, terminal[i]);
	}
	for (i = 0; job->argv[i] != NULL; i++)
		g_ptr_array_add(argv, job->argv[i]);
	g_ptr_array_add(argv, NULL);

	/* 2. Spawn it (PATH searched, no shell) and wait asynchronously. */
	launcher = g_subprocess_launcher_new(G_SUBPROCESS_FLAGS_NONE);
	g_subprocess_launcher_set_stdin_file_path(launcher, "/dev/null");
	process = g_subprocess_launcher_spawnv(launcher, (const gchar * const *)argv->pdata, error);
	if (process == NULL)
		return FALSE;
	job->started = g_get_monotonic_time();
	g_subprocess_wait_check_async(process, g_task_get_cancellable(task), on_editor_exited,
		g_object_ref(task));
	return TRUE;
}

/*
 * on_editor_exited:
 *
 * Success: the draft is read back. A failure within
 * GSURF_EDITOR_TERMINAL_RETRY_US of a bare start: a terminal editor
 * without a terminal, so the same editor runs again inside one. Any other
 * failure leaves the text as it was. The draft is wiped in every case.
 */
static void
on_editor_exited(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = G_TASK(user_data);
	g_autoptr(GError) wait_error = NULL;
	EditJob *job = g_task_get_task_data(task);

	if (g_subprocess_wait_check_finish(G_SUBPROCESS(source), result, &wait_error)) {
		edit_job_finish(task, NULL);
		return;
	}

	/* Cancelled: stop here (the editor keeps running; its file goes). */
	if (g_error_matches(wait_error, G_IO_ERROR, G_IO_ERROR_CANCELLED)) {
		edit_job_finish(task, g_steal_pointer(&wait_error));
		return;
	}

	/* A quick failure of a bare start: once more, inside a terminal. */
	if (!job->in_terminal &&
	    g_get_monotonic_time() - job->started < GSURF_EDITOR_TERMINAL_RETRY_US) {
		g_autoptr(GError) terminal_error = NULL;

		job->in_terminal = TRUE;
		if (edit_job_spawn(task, &terminal_error))
			return;
		edit_job_finish(task, g_error_new(GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED,
			"the editor failed, and running it in a terminal did not work: %s",
			terminal_error->message));
		return;
	}
	edit_job_finish(task, g_error_new_literal(GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED,
		"the editor failed; the text is unchanged"));
}

/* argv + the draft's path. */
static gchar **
command_for(
	gchar **editor,
	Draft  *draft
){
	GPtrArray *full;
	guint i;

	full = g_ptr_array_new();
	for (i = 0; editor[i] != NULL; i++)
		g_ptr_array_add(full, g_strdup(editor[i]));
	g_ptr_array_add(full, g_strdup(draft->path));
	g_ptr_array_add(full, NULL);
	return (gchar **)g_ptr_array_free(full, FALSE);
}

void
gsurf_editor_edit_async(
	GsurfConfig         *config,
	const gchar         *text,
	const gchar         *draft_name,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_auto(GStrv) editor = NULL;
	GError *error = NULL;
	EditJob *job;

	task = g_task_new(NULL, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_editor_edit_async);

	/* 1. The editor first: without one, no draft is ever written. */
	editor = gsurf_editor_get_argv(config, &error);
	if (editor == NULL) {
		g_task_return_error(task, error);
		return;
	}
	job = g_new0(EditJob, 1);
	job->config = config != NULL ? g_object_ref(config) : NULL;
	g_task_set_task_data(task, job, (GDestroyNotify)edit_job_free);

	/* 2. The private draft (small, in memory-backed storage: written
	 *    here, on the caller's thread). */
	job->draft = draft_new(text, draft_name, &error);
	if (job->draft == NULL) {
		edit_job_finish(task, error);
		return;
	}

	/* 3. The editor on it. */
	job->argv = command_for(editor, job->draft);
	if (!edit_job_spawn(task, &error)) {
		GError *failed = g_error_new(GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED,
			"cannot start the editor: %s", error->message);

		g_clear_error(&error);
		edit_job_finish(task, failed);
	}
}

gchar *
gsurf_editor_edit_finish(
	GAsyncResult  *result,
	GError       **error
){
	g_return_val_if_fail(g_task_is_valid(result, NULL), NULL);
	g_return_val_if_fail(g_task_get_source_tag(G_TASK(result)) == gsurf_editor_edit_async, NULL);

	return g_task_propagate_pointer(G_TASK(result), error);
}

void
gsurf_editor_open_file_async(
	GsurfConfig         *config,
	const gchar         *path,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GTask) task = NULL;
	g_auto(GStrv) editor = NULL;
	GError *error = NULL;
	GPtrArray *full;
	EditJob *job;
	guint i;

	g_return_if_fail(path != NULL);

	task = g_task_new(NULL, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_editor_open_file_async);

	/* 1. The editor, as for a draft. */
	editor = gsurf_editor_get_argv(config, &error);
	if (editor == NULL) {
		g_task_return_error(task, error);
		return;
	}
	job = g_new0(EditJob, 1);
	job->config = config != NULL ? g_object_ref(config) : NULL;
	g_task_set_task_data(task, job, (GDestroyNotify)edit_job_free);

	/* 2. The editor and @path (no draft: the file is edited in place). */
	full = g_ptr_array_new();
	for (i = 0; editor[i] != NULL; i++)
		g_ptr_array_add(full, g_strdup(editor[i]));
	g_ptr_array_add(full, g_strdup(path));
	g_ptr_array_add(full, NULL);
	job->argv = (gchar **)g_ptr_array_free(full, FALSE);

	/* 3. Started like a draft's editor (the terminal retry included). */
	if (!edit_job_spawn(task, &error)) {
		GError *failed = g_error_new(GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED,
			"cannot start the editor: %s", error->message);

		g_clear_error(&error);
		edit_job_finish(task, failed);
	}
}

gboolean
gsurf_editor_open_file_finish(
	GAsyncResult  *result,
	GError       **error
){
	g_return_val_if_fail(g_task_is_valid(result, NULL), FALSE);
	g_return_val_if_fail(
		g_task_get_source_tag(G_TASK(result)) == gsurf_editor_open_file_async, FALSE);

	return g_task_propagate_boolean(G_TASK(result), error);
}
