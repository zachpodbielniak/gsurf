/*
 * gsurf-downloads-module.c - Download destinations, the downloads list
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfDownloadHandler: saves downloads into a configured
 * directory using the suggested filename.
 *
 * Since 0.9.0 it also keeps a registry of downloads:
 *   - fed by the module manager's #GsurfModuleManager::download-added
 *     signal (the live #GsurfDownload a WebKit backend mirrors), each one
 *     followed through its notify:: signals;
 *   - finished, failed and cancelled ones appended to a persist file
 *     ($XDG_DATA_HOME/gsurf/downloads, `EPOCH\tSTATE\tDEST\tURI` lines,
 *     0600 in a 0700 directory) and reloaded at activation;
 *   - shown by the `downloads` command as a list-mode minibuffer prompt
 *     (RET opens the file, d marks, x cancels or forgets the marked ones),
 *     whose candidates are refreshed (at most once a second) while it is
 *     open;
 *   - echoed in the echo area (Downloading / Downloaded / failed /
 *     cancelled) when `notify` is on;
 *   - served on the control socket as `downloads.list` and
 *     `download.cancel` (a #GsurfControlProvider).
 */

#include <gsurf/gsurf.h>
#include <control/gsurf-control.h>
#include <gmodule.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>

/* Where downloads go when `dir` is not set. */
#define DEFAULT_DIR "~/Downloads"

/* How many downloads the list keeps when `max_entries` is unset. */
#define DEFAULT_MAX_ENTRIES (200)

/* The minimum time between two refreshes of an open list, in µs. */
#define REFRESH_INTERVAL_US (G_USEC_PER_SEC)

#define GSURF_TYPE_DOWNLOADS_MODULE (gsurf_downloads_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfDownloadsModule, gsurf_downloads_module,
                     GSURF, DOWNLOADS_MODULE, GsurfModule)

/* One download the module knows about: a live one (from download-added)
 * or one reloaded from the persist file. */
typedef struct {
	GsurfDownloadsModule *module;      /* borrowed: the owner */
	guint64               id;          /* stable, from the module's counter */
	gint64                started;     /* epoch seconds */
	GsurfDownload        *download;    /* owned */
	GsurfDownloadState    last_state;  /* to see transitions in notify::state */
	gulong                notify_id;   /* notify handler on @download, or 0 */
	gchar                *line;        /* its line in the persist file, or NULL */
} Entry;

struct _GsurfDownloadsModule
{
	GsurfModule parent_instance;

	/* Options (configure()). */
	gchar    *dir;
	gboolean  persist;
	guint     max_entries;
	gboolean  notify;
	gchar    *persist_file;

	/* The registry (activate() .. deactivate()). */
	GPtrArray *entries;       /* Entry*, oldest first */
	guint64    next_id;
	GsurfModuleManager *mgr;  /* weak: the manager the signal is on */
	gulong     added_id;      /* download-added on @mgr */

	/* The open downloads list, if any. */
	GsurfPromptRequest *request;
	gint64              last_refresh;   /* monotonic µs */
	guint               refresh_source;
};

static void gsurf_downloads_handler_init(GsurfDownloadHandlerInterface *iface);
static void gsurf_downloads_control_init(GsurfControlProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfDownloadsModule, gsurf_downloads_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_DOWNLOAD_HANDLER, gsurf_downloads_handler_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_CONTROL_PROVIDER, gsurf_downloads_control_init))

/* ------------------------------------------------------------------ */
/* Destinations                                                        */
/* ------------------------------------------------------------------ */

static gchar *
gsurf_downloads_decide_destination(GsurfDownloadHandler *handler,
                                   const gchar *uri, const gchar *suggested)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(handler);
	g_autofree gchar *name = NULL;
	g_autofree gchar *directory = NULL;

	if (self->dir == NULL)
		return NULL;
	/* The remote name is a filename, never a path relative to our directory.
	 * Dot components and roots also need a usable fallback after basename. */
	name = g_path_get_basename((suggested && *suggested) ? suggested : "download");
	if (g_str_equal(name, ".") || g_str_equal(name, "..") ||
	    g_str_equal(name, G_DIR_SEPARATOR_S)) {
		g_free(name);
		name = g_strdup("download");
	}
	/* WebKit's destination conversion requires an absolute, canonical
	 * filename; a relative directory is relative to the launch dir. */
	{
		g_autofree gchar *launch = gsurf_get_launch_dir();

		directory = g_canonicalize_filename(self->dir, launch);
	}
	if (g_mkdir_with_parents(directory, 0755) != 0) {
		g_warning("gsurf downloads: cannot create '%s': %s",
			directory, g_strerror(errno));
		return NULL;
	}
	return g_build_filename(directory, name, NULL);
}

static void
gsurf_downloads_handler_init(GsurfDownloadHandlerInterface *iface)
{
	iface->decide_destination = gsurf_downloads_decide_destination;
}

/* ------------------------------------------------------------------ */
/* Formatting                                                          */
/* ------------------------------------------------------------------ */

static const gchar *const size_units[] = { "B", "kB", "MB", "GB", "TB" };

/* The SI unit (as g_format_size()) @bytes reads best in. */
static guint
unit_for(guint64 bytes)
{
	gdouble value = (gdouble)bytes;
	guint unit = 0;

	while (value >= 1000.0 && unit + 1 < G_N_ELEMENTS(size_units)) {
		value /= 1000.0;
		unit++;
	}
	return unit;
}

/* @bytes as a number in @unit: whole bytes, else one decimal (always a
 * '.', whatever the locale, so the text is stable). */
static gchar *
number_in(guint64 bytes, guint unit)
{
	gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
	gdouble value = (gdouble)bytes;
	guint i;

	if (unit == 0)
		return g_strdup_printf("%" G_GUINT64_FORMAT, bytes);
	for (i = 0; i < unit; i++)
		value /= 1000.0;
	return g_strdup(g_ascii_formatd(buf, sizeof(buf), "%.1f", value));
}

/* "7.4 MB", "512 B". */
static gchar *
size_text(guint64 bytes)
{
	guint unit = unit_for(bytes);
	g_autofree gchar *number = number_in(bytes, unit);

	return g_strdup_printf("%s %s", number, size_units[unit]);
}

/* @path with the home directory spelled "~". */
static gchar *
abbreviate_home(const gchar *path)
{
	const gchar *home = g_get_home_dir();
	gsize len = home != NULL ? strlen(home) : 0;

	if (path == NULL)
		return NULL;
	if (len > 1 && strncmp(path, home, len) == 0 && path[len] == G_DIR_SEPARATOR)
		return g_strconcat("~", path + len, NULL);
	return g_strdup(path);
}

/* The name a download goes by: its file's name, else the server's
 * suggestion, else the last segment of its URI, else "download". */
static gchar *
entry_name(Entry *e)
{
	const gchar *destination = gsurf_download_get_destination(e->download);
	const gchar *suggested = gsurf_download_get_suggested_filename(e->download);
	const gchar *uri = gsurf_download_get_uri(e->download);

	if (destination != NULL && *destination != '\0')
		return g_path_get_basename(destination);
	if (suggested != NULL && *suggested != '\0')
		return g_path_get_basename(suggested);
	if (uri != NULL) {
		g_autoptr(GUri) parsed = g_uri_parse(uri, G_URI_FLAGS_NONE, NULL);
		const gchar *path = parsed != NULL ? g_uri_get_path(parsed) : NULL;

		if (path != NULL && *path != '\0' && !g_str_has_suffix(path, "/")) {
			g_autofree gchar *base = g_path_get_basename(path);
			gchar *unescaped = g_uri_unescape_string(base, NULL);

			return unescaped != NULL ? unescaped : g_steal_pointer(&base);
		}
	}
	return g_strdup("download");
}

/* The state's word: "active", "done", "failed", "cancelled". */
static const gchar *
state_word(GsurfDownloadState state)
{
	switch (state) {
	case GSURF_DOWNLOAD_FINISHED:
		return "done";
	case GSURF_DOWNLOAD_FAILED:
		return "failed";
	case GSURF_DOWNLOAD_CANCELLED:
		return "cancelled";
	case GSURF_DOWNLOAD_ACTIVE:
	default:
		return "active";
	}
}

/* The state's nick (the persist file, downloads.list). */
static const gchar *
state_nick(GsurfDownloadState state)
{
	GEnumClass *klass = g_type_class_ref(GSURF_TYPE_DOWNLOAD_STATE);
	GEnumValue *value = g_enum_get_value(klass, (gint)state);
	const gchar *nick = value != NULL ? value->value_nick : "active";

	g_type_class_unref(klass);
	return nick;
}

/*
 * entry_detail:
 * @e: an entry
 *
 * The detail column of the downloads list:
 *   active, known total:   "42%  3.1/7.4 MB"
 *   active, unknown total: "3.1 MB"
 *   finished:              "done  7.4 MB  ~/Downloads/x"
 *   failed / cancelled:    "failed  3.1 MB  ~/Downloads/x" (no size when
 *                          nothing arrived, no path when none was chosen)
 */
static gchar *
entry_detail(Entry *e)
{
	GsurfDownloadState state = gsurf_download_get_state(e->download);
	guint64 received = gsurf_download_get_received_bytes(e->download);
	guint64 total = gsurf_download_get_total_bytes(e->download);
	g_autofree gchar *where = abbreviate_home(gsurf_download_get_destination(e->download));
	GString *out;

	/* 1. Running: a percentage over a known total, else what arrived. */
	if (state == GSURF_DOWNLOAD_ACTIVE) {
		guint unit;
		guint percent;
		g_autofree gchar *got = NULL;
		g_autofree gchar *all = NULL;

		if (total == 0)
			return size_text(received);
		unit = unit_for(total);
		got = number_in(MIN(received, total), unit);
		all = number_in(total, unit);
		percent = (guint)(MIN(received, total) * 100 / total);
		return g_strdup_printf("%u%%  %s/%s %s", percent, got, all, size_units[unit]);
	}

	/* 2. Over: the state, the size, the place. */
	out = g_string_new(state_word(state));
	if (received > 0 || state == GSURF_DOWNLOAD_FINISHED) {
		/* A finished file's size; what arrived of one that did not. */
		g_autofree gchar *size = size_text(state == GSURF_DOWNLOAD_FINISHED
			? MAX(received, total) : received);

		g_string_append_printf(out, "  %s", size);
	}
	if (where != NULL && *where != '\0')
		g_string_append_printf(out, "  %s", where);
	return g_string_free(out, FALSE);
}

/* ------------------------------------------------------------------ */
/* The persist file                                                    */
/* ------------------------------------------------------------------ */

/* A field of a persist line: tabs, newlines and backslashes escaped,
 * everything else (UTF-8 paths) left readable. */
static gchar *
field_escape(const gchar *text)
{
	GString *out = g_string_new(NULL);
	const gchar *p;

	for (p = text != NULL ? text : ""; *p != '\0'; p++) {
		switch (*p) {
		case '\\': g_string_append(out, "\\\\"); break;
		case '\t': g_string_append(out, "\\t"); break;
		case '\n': g_string_append(out, "\\n"); break;
		case '\r': g_string_append(out, "\\r"); break;
		default:   g_string_append_c(out, *p); break;
		}
	}
	return g_string_free(out, FALSE);
}

/* The inverse of field_escape(); an unknown escape keeps its character. */
static gchar *
field_unescape(const gchar *text)
{
	GString *out = g_string_new(NULL);
	const gchar *p;

	for (p = text; *p != '\0'; p++) {
		if (*p != '\\' || p[1] == '\0') {
			g_string_append_c(out, *p);
			continue;
		}
		p++;
		switch (*p) {
		case 't': g_string_append_c(out, '\t'); break;
		case 'n': g_string_append_c(out, '\n'); break;
		case 'r': g_string_append_c(out, '\r'); break;
		default:  g_string_append_c(out, *p); break;
		}
	}
	return g_string_free(out, FALSE);
}

/* "EPOCH\tSTATE\tDEST\tURI\n" for @e. */
static gchar *
entry_line(Entry *e)
{
	g_autofree gchar *dest = field_escape(gsurf_download_get_destination(e->download));
	g_autofree gchar *uri = field_escape(gsurf_download_get_uri(e->download));

	return g_strdup_printf("%" G_GINT64_FORMAT "\t%s\t%s\t%s\n", e->started,
		state_nick(gsurf_download_get_state(e->download)), dest, uri);
}

/* The fields of the persist line @line (EPOCH \t STATE \t DEST \t URI,
 * the last two still escaped) and its state, one that is over; NULL when
 * it is no such line. */
static gchar **
line_fields(const gchar *line, gint64 *epoch, GsurfDownloadState *state)
{
	g_auto(GStrv) fields = g_strsplit(line, "\t", 4);
	GEnumClass *klass;
	GEnumValue *value;

	if (g_strv_length(fields) != 4 ||
	    !g_ascii_string_to_signed(fields[0], 10, 0, G_MAXINT64, epoch, NULL))
		return NULL;
	klass = g_type_class_ref(GSURF_TYPE_DOWNLOAD_STATE);
	value = g_enum_get_value_by_nick(klass, fields[1]);
	g_type_class_unref(klass);
	if (value == NULL || value->value == GSURF_DOWNLOAD_ACTIVE)
		return NULL;
	*state = (GsurfDownloadState)value->value;
	return g_steal_pointer(&fields);
}

/* An exclusive lock on the persist file's directory, or -1: a rewrite
 * replaces the file, so an append of another gsurf must not fall between
 * its read and its rename. (The history module locks the same way; the
 * two share the directory and never hold the lock for long.) */
static gint
lock_persist_dir(const gchar *dir)
{
	gint fd = g_open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);

	while (fd >= 0 && flock(fd, LOCK_EX) != 0) {
		if (errno != EINTR) {
			close(fd);
			return -1;
		}
	}
	return fd;
}

static void
unlock_persist_dir(gint fd)
{
	if (fd >= 0)
		close(fd);   /* releases the lock */
}

/* Append @e's line to the persist file (created 0600 in a 0700
 * directory). */
static void
persist_append(GsurfDownloadsModule *self, Entry *e)
{
	g_autofree gchar *line = NULL;
	g_autofree gchar *dir = NULL;
	g_autoptr(GError) error = NULL;
	gsize len;
	gssize n;
	gint lock;
	gint fd;

	if (!self->persist || self->persist_file == NULL)
		return;
	dir = g_path_get_dirname(self->persist_file);
	if (!gsurf_private_mkdir(dir, &error)) {
		g_warning("gsurf downloads: cannot create '%s': %s", dir, error->message);
		return;
	}
	lock = lock_persist_dir(dir);
	fd = g_open(self->persist_file, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, 0600);
	if (fd < 0) {
		g_warning("gsurf downloads: cannot open '%s' for appending: %s",
			self->persist_file, g_strerror(errno));
		unlock_persist_dir(lock);
		return;
	}
	/* An older file with looser permissions is tightened. */
	if (fchmod(fd, 0600) != 0)
		g_warning("gsurf downloads: cannot make '%s' private: %s",
			self->persist_file, g_strerror(errno));
	line = entry_line(e);
	len = strlen(line);
	n = write(fd, line, len);
	if (n < 0 || (gsize)n != len) {
		g_warning("gsurf downloads: cannot append to '%s': %s", self->persist_file,
			n < 0 ? g_strerror(errno) : "short write");
	} else {
		line[len - 1] = '\0';   /* kept without its newline */
		g_free(e->line);
		e->line = g_steal_pointer(&line);
	}
	close(fd);
	unlock_persist_dir(lock);
}

/* Take the lines @gone (forgotten or trimmed downloads) out of the
 * persist file. The file is read again under the lock, so the lines other
 * gsurf processes appended stay; malformed ones go. */
static void
persist_remove(GsurfDownloadsModule *self, GPtrArray *gone)
{
	g_autoptr(GString) kept = g_string_new(NULL);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *dir = NULL;
	g_autofree gchar *text = NULL;
	g_auto(GStrv) lines = NULL;
	gint lock;
	guint i;

	if (gone->len == 0 || !self->persist || self->persist_file == NULL)
		return;
	dir = g_path_get_dirname(self->persist_file);
	lock = lock_persist_dir(dir);
	if (!g_file_get_contents(self->persist_file, &text, NULL, &error)) {
		if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			g_warning("gsurf downloads: cannot read '%s': %s", self->persist_file,
				error->message);
		unlock_persist_dir(lock);
		return;
	}
	lines = g_strsplit(text, "\n", -1);
	for (i = 0; lines[i] != NULL; i++) {
		g_auto(GStrv) fields = NULL;
		GsurfDownloadState state;
		gint64 epoch;
		guint at;

		/* each of @gone takes one line, should two be the same */
		if (g_ptr_array_find_with_equal_func(gone, lines[i], g_str_equal, &at)) {
			g_ptr_array_remove_index(gone, at);
			continue;
		}
		fields = line_fields(lines[i], &epoch, &state);
		if (fields != NULL)
			g_string_append_printf(kept, "%s\n", lines[i]);
	}
	if (!gsurf_private_write(self->persist_file, kept->str, (gssize)kept->len, &error))
		g_warning("gsurf downloads: cannot rewrite '%s': %s", self->persist_file,
			error->message);
	unlock_persist_dir(lock);
}

/* ------------------------------------------------------------------ */
/* The registry                                                        */
/* ------------------------------------------------------------------ */

static void on_entry_notify(GObject *object, GParamSpec *pspec, gpointer user_data);
static void refresh_list(GsurfDownloadsModule *self, gboolean now);

static void
entry_free(gpointer data)
{
	Entry *e = data;

	if (e->notify_id != 0)
		g_signal_handler_disconnect(e->download, e->notify_id);
	g_object_unref(e->download);
	g_free(e->line);
	g_free(e);
}

/* Register @download (taking a reference); @follow connects its notify. */
static Entry *
entry_add(GsurfDownloadsModule *self, GsurfDownload *download, gint64 started,
          gboolean follow)
{
	Entry *e = g_new0(Entry, 1);

	e->module = self;
	e->id = ++self->next_id;
	e->started = started;
	e->download = g_object_ref(download);
	e->last_state = gsurf_download_get_state(download);
	if (follow)
		e->notify_id = g_signal_connect(download, "notify", G_CALLBACK(on_entry_notify), e);
	g_ptr_array_add(self->entries, e);
	return e;
}

static Entry *
entry_lookup(GsurfDownloadsModule *self, guint64 id)
{
	guint i;

	for (i = 0; self->entries != NULL && i < self->entries->len; i++) {
		Entry *e = g_ptr_array_index(self->entries, i);

		if (e->id == id)
			return e;
	}
	return NULL;
}

/* Drop the oldest downloads that are over (never an active one) until
 * at most max_entries remain, from the persist file, too. */
static void
trim(GsurfDownloadsModule *self)
{
	g_autoptr(GPtrArray) gone = g_ptr_array_new_with_free_func(g_free);
	guint i = 0;

	while (self->entries->len > self->max_entries && i < self->entries->len) {
		Entry *e = g_ptr_array_index(self->entries, i);

		if (gsurf_download_get_state(e->download) == GSURF_DOWNLOAD_ACTIVE) {
			i++;
			continue;
		}
		if (e->line != NULL)
			g_ptr_array_add(gone, g_steal_pointer(&e->line));
		g_ptr_array_remove_index(self->entries, i);
	}
	persist_remove(self, gone);
}

/* Say @text in the echo area, when `notify` is on. */
static void
say(GsurfDownloadsModule *self, const gchar *text)
{
	if (self->notify)
		gsurf_prompt_message(NULL, text);
}

/* A download just ended (finished, failed, cancelled): say so, keep it
 * in the persist file, trim the list. */
static void
entry_ended(GsurfDownloadsModule *self, Entry *e)
{
	GsurfDownloadState state = gsurf_download_get_state(e->download);
	g_autofree gchar *name = entry_name(e);
	g_autofree gchar *text = NULL;

	/* 1. The echo area. */
	if (state == GSURF_DOWNLOAD_FINISHED) {
		g_autofree gchar *where = abbreviate_home(gsurf_download_get_destination(e->download));

		text = g_strdup_printf("Downloaded %s → %s", name, where != NULL ? where : "?");
	} else if (state == GSURF_DOWNLOAD_FAILED) {
		text = g_strdup_printf("Download failed: %s", name);
	} else {
		text = g_strdup_printf("Download cancelled: %s", name);
	}
	say(self, text);

	/* 2. The persist file: appended, then rewritten when trimming drops
	 * a stored line. */
	persist_append(self, e);
	trim(self);
}

/* Any property of a followed download changed: a state transition ends
 * it (and refreshes an open list at once); progress refreshes the list
 * at most once a second. */
static void
on_entry_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	Entry *e = user_data;
	GsurfDownloadsModule *self = e->module;
	GsurfDownloadState state = gsurf_download_get_state(GSURF_DOWNLOAD(object));

	if (g_strcmp0(g_param_spec_get_name(pspec), "state") == 0 && state != e->last_state) {
		e->last_state = state;
		if (state != GSURF_DOWNLOAD_ACTIVE)
			entry_ended(self, e);   /* may free @e (trim) */
		refresh_list(self, TRUE);
		return;
	}
	refresh_list(self, FALSE);
}

/* The module manager's download-added: register and announce it. */
static void
on_download_added(GsurfModuleManager *mgr, GsurfDownload *download, gpointer user_data)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	Entry *e;
	guint i;

	(void)mgr;
	for (i = 0; i < self->entries->len; i++)
		if (((Entry *)g_ptr_array_index(self->entries, i))->download == download)
			return;
	e = entry_add(self, download, g_get_real_time() / G_USEC_PER_SEC, TRUE);
	if (gsurf_download_get_state(download) == GSURF_DOWNLOAD_ACTIVE) {
		g_autofree gchar *name = entry_name(e);
		g_autofree gchar *text = g_strdup_printf("Downloading %s", name);

		say(self, text);
	} else {
		/* Announced already over (a failure before the first byte). */
		entry_ended(self, e);
	}
	refresh_list(self, TRUE);
}

/* Reload the persist file: one finished/failed/cancelled entry per valid
 * line; a missing file is no error. Too many lines are trimmed (and the
 * file rewritten). */
static void
persist_load(GsurfDownloadsModule *self)
{
	g_autofree gchar *text = NULL;
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) lines = NULL;
	guint i;
	guint bad = 0;

	if (!self->persist || self->persist_file == NULL)
		return;
	if (!g_file_get_contents(self->persist_file, &text, NULL, &error)) {
		if (!g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			g_warning("gsurf downloads: cannot read '%s': %s", self->persist_file,
				error->message);
		return;
	}
	lines = g_strsplit(text, "\n", -1);
	for (i = 0; lines[i] != NULL; i++) {
		g_auto(GStrv) fields = NULL;
		g_autoptr(GsurfDownload) download = NULL;
		g_autofree gchar *dest = NULL;
		g_autofree gchar *uri = NULL;
		GsurfDownloadState state = GSURF_DOWNLOAD_ACTIVE;
		gint64 epoch = 0;
		GStatBuf st;
		Entry *e;

		/* 1. EPOCH \t STATE \t DEST \t URI, the state one that is over. */
		if (*lines[i] == '\0')
			continue;
		fields = line_fields(lines[i], &epoch, &state);
		if (fields == NULL) {
			bad++;
			continue;
		}

		/* 2. A download object that is over; a file still on disk gives
		 * its size. */
		dest = field_unescape(fields[2]);
		uri = field_unescape(fields[3]);
		download = gsurf_download_new(*uri != '\0' ? uri : NULL);
		if (*dest != '\0') {
			g_autofree gchar *base = g_path_get_basename(dest);

			gsurf_download_set_destination(download, dest);
			gsurf_download_set_suggested_filename(download, base);
			if (g_stat(dest, &st) == 0 && S_ISREG(st.st_mode)) {
				gsurf_download_set_total_bytes(download, (guint64)st.st_size);
				gsurf_download_set_received_bytes(download, (guint64)st.st_size);
			}
		}
		if (state == GSURF_DOWNLOAD_FINISHED)
			gsurf_download_set_progress(download, 1.0);
		gsurf_download_set_state(download, state);
		e = entry_add(self, download, epoch, FALSE);
		e->line = g_strdup(lines[i]);
	}
	if (bad > 0)
		g_warning("gsurf downloads: skipped %u malformed line%s of '%s'", bad,
			bad == 1 ? "" : "s", self->persist_file);
	trim(self);
}

/* ------------------------------------------------------------------ */
/* The downloads list                                                  */
/* ------------------------------------------------------------------ */

/* The list's candidates, newest first: label the name, detail the
 * progress or outcome, value the id. */
static GPtrArray *
list_candidates(GsurfDownloadsModule *self)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	guint i;

	for (i = self->entries->len; i > 0; i--) {
		Entry *e = g_ptr_array_index(self->entries, i - 1);
		g_autofree gchar *name = entry_name(e);
		g_autofree gchar *detail = entry_detail(e);
		g_autofree gchar *value = g_strdup_printf("%" G_GUINT64_FORMAT, e->id);

		g_ptr_array_add(out, gsurf_prompt_candidate_new(name, detail, value, NULL));
	}
	return out;
}

/* Give the open list fresh candidates. The prompt shows them once it
 * re-filters (the candidates-changed signal, or the next key). */
static void
refresh_now(GsurfDownloadsModule *self)
{
	g_autoptr(GPtrArray) candidates = NULL;

	if (self->request == NULL)
		return;
	candidates = list_candidates(self);
	gsurf_prompt_request_set_candidates(self->request, candidates);
	self->last_refresh = g_get_monotonic_time();
}

static gboolean
on_refresh_timeout(gpointer user_data)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);

	self->refresh_source = 0;
	refresh_now(self);
	return G_SOURCE_REMOVE;
}

/*
 * refresh_list:
 * @self: the module
 * @now: refresh at once (a download came, went or ended) instead of
 *   throttled to once a second (progress)
 *
 * Refreshes the open downloads list, if there is one.
 */
static void
refresh_list(GsurfDownloadsModule *self, gboolean now)
{
	gint64 since;

	if (self->request == NULL)
		return;
	since = g_get_monotonic_time() - self->last_refresh;
	if (now || since >= REFRESH_INTERVAL_US) {
		g_clear_handle_id(&self->refresh_source, g_source_remove);
		refresh_now(self);
		return;
	}
	if (self->refresh_source == 0)
		self->refresh_source = g_timeout_add(
			(guint)((REFRESH_INTERVAL_US - since) / 1000) + 1, on_refresh_timeout, self);
}

/* The entry a candidate value names, or NULL. */
static Entry *
entry_of(GsurfDownloadsModule *self, const gchar *value)
{
	guint64 id = 0;

	if (value == NULL || !g_ascii_string_to_unsigned(value, 10, 1, G_MAXUINT64, &id, NULL))
		return NULL;
	return entry_lookup(self, id);
}

/* RET on a download: open its file with the default handler. */
static void
open_entry(GsurfDownloadsModule *self, Entry *e)
{
	GsurfDownloadState state = gsurf_download_get_state(e->download);
	const gchar *path = gsurf_download_get_destination(e->download);
	g_autofree gchar *name = entry_name(e);
	g_autofree gchar *text = NULL;
	g_autofree gchar *file_uri = NULL;
	g_autoptr(GError) error = NULL;

	(void)self;
	if (state == GSURF_DOWNLOAD_ACTIVE)
		text = g_strdup_printf("%s is still downloading", name);
	else if (state != GSURF_DOWNLOAD_FINISHED)
		text = g_strdup_printf("Not downloaded (%s): %s", state_nick(state), name);
	else if (path == NULL || !g_file_test(path, G_FILE_TEST_EXISTS))
		text = g_strdup_printf("File is gone: %s", path != NULL ? path : name);
	if (text != NULL) {
		gsurf_prompt_message(NULL, text);
		return;
	}
	file_uri = g_filename_to_uri(path, NULL, &error);
	if (file_uri == NULL ||
	    !g_app_info_launch_default_for_uri(file_uri, NULL, &error)) {
		g_warning("gsurf downloads: cannot open '%s': %s", path, error->message);
		text = g_strdup_printf("Cannot open %s: %s", name, error->message);
		gsurf_prompt_message(NULL, text);
	}
}

/* Cancel @e when running, else forget it. Returns TRUE when it was
 * forgotten (@e is freed then), its persist line added to @gone. */
static gboolean
cancel_or_forget(GsurfDownloadsModule *self, Entry *e, GPtrArray *gone)
{
	if (gsurf_download_get_state(e->download) == GSURF_DOWNLOAD_ACTIVE) {
		gsurf_download_cancel(e->download);
		return FALSE;
	}
	if (e->line != NULL)
		g_ptr_array_add(gone, g_steal_pointer(&e->line));
	g_ptr_array_remove(self->entries, e);
	return TRUE;
}

static void
on_list_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	Entry *e = entry_of(self, value);

	/* The list is closed either way (RET, q, C-g). */
	if (self->request == request) {
		g_clear_handle_id(&self->refresh_source, g_source_remove);
		g_clear_object(&self->request);
	}
	if (e != NULL)
		open_entry(self, e);
}

/* x on the marked downloads: cancel the running ones, forget the rest
 * (and drop them from the persist file). */
static void
on_list_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
               gpointer user_data)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	g_autoptr(GPtrArray) left = NULL;
	g_autoptr(GPtrArray) gone = g_ptr_array_new_with_free_func(g_free);
	guint cancelled = 0, forgotten = 0;
	guint i;

	if (g_strcmp0(action, "kill") != 0)
		return;
	for (i = 0; values != NULL && values[i] != NULL; i++) {
		Entry *e = entry_of(self, values[i]);

		if (e == NULL)
			continue;
		if (cancel_or_forget(self, e, gone))
			forgotten++;
		else
			cancelled++;
	}
	persist_remove(self, gone);
	left = list_candidates(self);
	gsurf_prompt_request_set_candidates(request, left);
	if (cancelled + forgotten > 0) {
		g_autofree gchar *text = g_strdup_printf("Cancelled %u, forgot %u", cancelled,
			forgotten);

		gsurf_prompt_message(NULL, text);
	}
}

/* The `downloads` command: the list, newest first. */
static gboolean
cmd_downloads(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
              GError **error)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) candidates = NULL;
	guint i;

	(void)view;
	(void)args;
	(void)error;
	if (self->entries->len == 0) {
		gsurf_prompt_message(window, "No downloads");
		return TRUE;
	}

	/* 1. One list at a time: a new one replaces an open one. */
	if (self->request != NULL) {
		GsurfPromptRequest *old = g_steal_pointer(&self->request);

		gsurf_prompt_request_cancel(old);
		g_object_unref(old);
	}

	/* 2. A list-mode prompt; its value is the download's id. */
	req = gsurf_prompt_request_new("Downloads", GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_set_require_match(req, TRUE);
	candidates = list_candidates(self);
	for (i = 0; i < candidates->len; i++)
		gsurf_prompt_request_add_candidate(req,
			gsurf_prompt_candidate_copy(g_ptr_array_index(candidates, i)));
	g_signal_connect(req, "finished", G_CALLBACK(on_list_finished), self);
	g_signal_connect(req, "action", G_CALLBACK(on_list_action), self);

	/* 3. Kept while open, for live refreshes. */
	self->request = g_object_ref(req);
	self->last_refresh = g_get_monotonic_time();
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* The download directory, made absolute. */
static gchar *
download_dir(GsurfDownloadsModule *self)
{
	g_autofree gchar *launch = gsurf_get_launch_dir();

	return g_canonicalize_filename(self->dir != NULL ? self->dir : DEFAULT_DIR, launch);
}

/* The `downloads-open-dir` command. */
static gboolean
cmd_downloads_open_dir(GsurfWindow *window, GsurfView *view, const gchar *args,
                       gpointer user_data, GError **error)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	g_autofree gchar *dir = download_dir(self);
	g_autofree gchar *uri = NULL;
	g_autoptr(GError) local = NULL;

	(void)view;
	(void)args;
	if (g_mkdir_with_parents(dir, 0755) != 0) {
		g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
			"downloads: cannot create '%s': %s", dir, g_strerror(errno));
		g_warning("gsurf downloads: cannot create '%s': %s", dir, g_strerror(errno));
		return FALSE;
	}
	uri = g_filename_to_uri(dir, NULL, &local);
	if (uri == NULL || !g_app_info_launch_default_for_uri(uri, NULL, &local)) {
		g_autofree gchar *text = g_strdup_printf("Cannot open %s: %s", dir, local->message);

		g_warning("gsurf downloads: cannot open '%s': %s", dir, local->message);
		gsurf_prompt_message(window, text);
		g_propagate_error(error, g_steal_pointer(&local));
		return FALSE;
	}
	return TRUE;
}

/* ------------------------------------------------------------------ */
/* The control socket                                                  */
/* ------------------------------------------------------------------ */

/* One download as JSON: {id, uri, destination, filename, state,
 * progress, received, total, started}. */
static JsonNode *
entry_json(Entry *e)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autofree gchar *name = entry_name(e);
	const gchar *uri = gsurf_download_get_uri(e->download);
	const gchar *dest = gsurf_download_get_destination(e->download);

	json_builder_begin_object(b);
	json_builder_set_member_name(b, "id");
	json_builder_add_int_value(b, (gint64)e->id);
	json_builder_set_member_name(b, "uri");
	if (uri != NULL)
		json_builder_add_string_value(b, uri);
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "destination");
	if (dest != NULL)
		json_builder_add_string_value(b, dest);
	else
		json_builder_add_null_value(b);
	json_builder_set_member_name(b, "filename");
	json_builder_add_string_value(b, name);
	json_builder_set_member_name(b, "state");
	json_builder_add_string_value(b, state_nick(gsurf_download_get_state(e->download)));
	json_builder_set_member_name(b, "progress");
	json_builder_add_double_value(b, gsurf_download_get_progress(e->download));
	json_builder_set_member_name(b, "received");
	json_builder_add_int_value(b, (gint64)gsurf_download_get_received_bytes(e->download));
	json_builder_set_member_name(b, "total");
	json_builder_add_int_value(b, (gint64)gsurf_download_get_total_bytes(e->download));
	json_builder_set_member_name(b, "started");
	json_builder_add_int_value(b, e->started);
	json_builder_end_object(b);
	return json_builder_get_root(b);
}

/* downloads.list: every download, oldest first (ascending id). */
static void
method_downloads_list(GsurfControlServer *server, GsurfControlInvocation *inv,
                      gpointer user_data)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	JsonArray *array = json_array_new();
	JsonNode *node = json_node_new(JSON_NODE_ARRAY);
	guint i;

	(void)server;
	for (i = 0; self->entries != NULL && i < self->entries->len; i++)
		json_array_add_element(array, entry_json(g_ptr_array_index(self->entries, i)));
	json_node_take_array(node, array);
	gsurf_control_invocation_return_value(inv, node);
}

/* download.cancel {id}: cancel a running download; returns it. */
static void
method_download_cancel(GsurfControlServer *server, GsurfControlInvocation *inv,
                       gpointer user_data)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(user_data);
	JsonObject *params = gsurf_control_invocation_get_params(inv);
	JsonNode *member = params != NULL ? json_object_get_member(params, "id") : NULL;
	gint64 id;
	Entry *e;

	(void)server;
	/* 1. A positive integer id. */
	if (member == NULL || !JSON_NODE_HOLDS_VALUE(member) ||
	    json_node_get_value_type(member) != G_TYPE_INT64 ||
	    (id = json_node_get_int(member)) < 1) {
		gsurf_control_invocation_return_error_literal(inv,
			GSURF_CONTROL_ERROR_INVALID_PARAMS, "'id' must be a positive integer");
		return;
	}

	/* 2. A known download that is still running. */
	e = entry_lookup(self, (guint64)id);
	if (e == NULL) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_NOT_FOUND,
			"no download %" G_GINT64_FORMAT, id);
		return;
	}
	if (gsurf_download_get_state(e->download) != GSURF_DOWNLOAD_ACTIVE) {
		gsurf_control_invocation_return_error(inv, GSURF_CONTROL_ERROR_FAILED,
			"download %" G_GINT64_FORMAT " is not active (%s)", id,
			state_nick(gsurf_download_get_state(e->download)));
		return;
	}
	/* Cancelling notifies, and the notify may trim the entry away (a
	 * finished one beyond max_entries): look it up again afterwards. */
	{
		g_autoptr(GsurfDownload) download = g_object_ref(e->download);
		JsonNode *answer;

		gsurf_download_cancel(download);
		e = entry_lookup(self, (guint64)id);
		if (e != NULL) {
			answer = entry_json(e);
		} else {
			g_autoptr(JsonBuilder) b = json_builder_new();

			json_builder_begin_object(b);
			json_builder_set_member_name(b, "id");
			json_builder_add_int_value(b, id);
			json_builder_set_member_name(b, "state");
			json_builder_add_string_value(b, state_nick(gsurf_download_get_state(download)));
			json_builder_end_object(b);
			answer = json_builder_get_root(b);
		}
		gsurf_control_invocation_return_value(inv, answer);
	}
}

static void
gsurf_downloads_register_methods(GsurfControlProvider *provider, GsurfControlServer *server)
{
	gsurf_control_server_add_method(server, "downloads.list",
		"The downloads (this session's and the remembered ones), oldest first: id, uri, "
		"destination, filename, state (active, finished, failed, cancelled), progress, "
		"received, total, started (epoch seconds)", "{}",
		method_downloads_list, provider, NULL);
	gsurf_control_server_add_method(server, "download.cancel",
		"Cancel a running download; returns it (now cancelled)", "{id: int}",
		method_download_cancel, provider, NULL);
}

static void
gsurf_downloads_control_init(GsurfControlProviderInterface *iface)
{
	iface->register_methods = gsurf_downloads_register_methods;
}

/* ------------------------------------------------------------------ */
/* The module                                                          */
/* ------------------------------------------------------------------ */

static const gchar *gsurf_downloads_get_name(GsurfModule *m) { return "downloads"; }
static const gchar *gsurf_downloads_get_description(GsurfModule *m)
{
	return "Save downloads into a configured directory; list, open and cancel them";
}

/**
 * gsurf_downloads_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.downloads,
 * #GsurfDownloadsConfig), from YAML or a C config alike. A %NULL or empty
 * `dir` is the default, `~/Downloads`; so is a missing config. A
 * `max_entries` below 1 warns and keeps the default, 200.
 */
static void
gsurf_downloads_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfDownloadsConfig *opts = (config != NULL) ? &config->modules.downloads : NULL;
	const gchar *dir = (opts != NULL) ? opts->dir : NULL;

	/* 1. The directory: "~/" and relative ones (against the launch
	 * directory). */
	if (dir == NULL || *dir == '\0')
		dir = DEFAULT_DIR;
	g_free(self->dir);
	self->dir = gsurf_resolve_path(dir);

	/* 2. The registry's options. */
	self->persist = opts != NULL ? opts->persist : TRUE;
	self->notify = opts != NULL ? opts->notify : TRUE;
	self->max_entries = DEFAULT_MAX_ENTRIES;
	if (opts != NULL && opts->max_entries >= 1)
		self->max_entries = (guint)opts->max_entries;
	else if (opts != NULL)
		g_warning("gsurf downloads: max_entries must be at least 1 (got %d); using %d",
			opts->max_entries, DEFAULT_MAX_ENTRIES);

	/* 3. The persist file, under $XDG_DATA_HOME. */
	g_free(self->persist_file);
	self->persist_file = g_build_filename(g_get_user_data_dir(), "gsurf", "downloads", NULL);
}

/* Stop following the manager's download-added (if it is still alive). */
static void
disconnect_manager(GsurfDownloadsModule *self)
{
	if (self->mgr != NULL) {
		if (self->added_id != 0)
			g_signal_handler_disconnect(self->mgr, self->added_id);
		g_object_remove_weak_pointer(G_OBJECT(self->mgr), (gpointer *)&self->mgr);
		self->mgr = NULL;
	}
	self->added_id = 0;
}

static gboolean
gsurf_downloads_activate(GsurfModule *m)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(m);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	/* 1. The registry: what the persist file remembers, then every new
	 * download the backends announce. */
	g_ptr_array_set_size(self->entries, 0);
	persist_load(self);
	if (self->added_id == 0) {
		self->added_id = g_signal_connect(mgr, "download-added",
			G_CALLBACK(on_download_added), self);
		self->mgr = mgr;
		g_object_add_weak_pointer(G_OBJECT(mgr), (gpointer *)&self->mgr);
	}

	/* 2. The commands (keymap profiles bind them; M-x lists them). */
	gsurf_module_manager_register_command(mgr, "downloads",
		"List the downloads: RET opens, d marks, x cancels or forgets the marked",
		GSURF_COMMAND_NONE, cmd_downloads, self, NULL);
	gsurf_module_manager_register_command(mgr, "downloads-open-dir",
		"Open the download directory with the default file manager",
		GSURF_COMMAND_NONE, cmd_downloads_open_dir, self, NULL);
	return TRUE;
}

static void
gsurf_downloads_deactivate(GsurfModule *m)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(m);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_module_manager_unregister_command(mgr, "downloads");
	gsurf_module_manager_unregister_command(mgr, "downloads-open-dir");
	(void)mgr;
	disconnect_manager(self);
	/* An open list closes; the registry is rebuilt at the next activate. */
	g_clear_handle_id(&self->refresh_source, g_source_remove);
	if (self->request != NULL) {
		GsurfPromptRequest *old = g_steal_pointer(&self->request);

		gsurf_prompt_request_cancel(old);
		g_object_unref(old);
	}
	g_ptr_array_set_size(self->entries, 0);
}

static void
gsurf_downloads_module_finalize(GObject *object)
{
	GsurfDownloadsModule *self = GSURF_DOWNLOADS_MODULE(object);

	g_clear_handle_id(&self->refresh_source, g_source_remove);
	disconnect_manager(self);
	g_clear_object(&self->request);
	g_clear_pointer(&self->entries, g_ptr_array_unref);
	g_clear_pointer(&self->dir, g_free);
	g_clear_pointer(&self->persist_file, g_free);
	G_OBJECT_CLASS(gsurf_downloads_module_parent_class)->finalize(object);
}

static void
gsurf_downloads_module_class_init(GsurfDownloadsModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_downloads_module_finalize;
	module_class->activate = gsurf_downloads_activate;
	module_class->deactivate = gsurf_downloads_deactivate;
	module_class->get_name = gsurf_downloads_get_name;
	module_class->get_description = gsurf_downloads_get_description;
	module_class->configure = gsurf_downloads_configure;
}

static void
gsurf_downloads_module_init(GsurfDownloadsModule *self)
{
	self->dir = gsurf_resolve_path(DEFAULT_DIR);
	self->persist = TRUE;
	self->notify = TRUE;
	self->max_entries = DEFAULT_MAX_ENTRIES;
	self->persist_file = g_build_filename(g_get_user_data_dir(), "gsurf", "downloads", NULL);
	self->entries = g_ptr_array_new_with_free_func(entry_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_DOWNLOADS_MODULE;
}
