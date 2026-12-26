/*
 * gsurf-history-module.c - Visited-URI history log and searchable history
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfNavigationHook: appends each committed URI, the page
 * title and the visit time to a history file, one "URI TAB TITLE TAB
 * EPOCH" record per line (docs/history.org). Ports surf's history patch;
 * the file stays plain text for dmenu/grep/awk, the URI first.
 *
 * Since 0.9.0 it also registers three commands (M-x, keymap profiles):
 *
 *   history           search the history in the minibuffer, open in place
 *   history-new-tab   the same, open in a new tab
 *   history-list      list the history; d marks, x deletes the marked
 *                     pages from the file (rewritten atomically)
 *
 * Options (config->modules.history, #GsurfHistoryConfig): file,
 * log_titles, max_entries (records the prompts read) and exclude (URI
 * regexes never logged).
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "core/gsurf-commands.h"

#define GSURF_TYPE_HISTORY_MODULE (gsurf_history_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfHistoryModule, gsurf_history_module,
                     GSURF, HISTORY_MODULE, GsurfModule)

struct _GsurfHistoryModule
{
	GsurfModule parent_instance;

	gchar     *file;         /* the log; "" when logging is off */
	gboolean   log_titles;
	gboolean   ephemeral;    /* the config's: a private browser logs nothing */
	gint       max_entries;  /* records the prompts read; <= 0: all */
	GPtrArray *exclude;      /* (element-type GRegex): URIs never logged */
	GHashTable *pending;     /* GsurfView* (weak) -> Pending: visits awaiting a title */
};

/*
 * A visit waiting for its title. At commit (after_navigate) the page has
 * no title yet -- the view may even still report the previous page's --
 * so the record is written once the page has one: when the load
 * finishes, when the view navigates again or goes away, or after
 * PENDING_TIMEOUT_S, with the newest title the page announced.
 */
typedef struct {
	GsurfHistoryModule *self;      /* the module (outlives every entry) */
	GsurfView          *view;      /* weak: cleared when the view goes */
	gchar              *uri;
	gchar              *title;     /* newest title-changed, NULL until one */
	gint64              epoch;     /* the visit time: at commit */
	gboolean            loaded;    /* the load finished; waiting only for the title */
	gulong              title_id;
	gulong              load_id;
	guint               timeout_id;
} Pending;

static void gsurf_history_nav_hook_init(GsurfNavigationHookInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfHistoryModule, gsurf_history_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_NAVIGATION_HOOK,
		gsurf_history_nav_hook_init))

#define DEFAULT_MAX_ENTRIES 10000

/* The longest a visit waits for its title before it is written anyway. */
#define PENDING_TIMEOUT_S 10
/* After the load finished without a title, how long the title may still
 * take: WebKit announces it after the load-finished event. */
#define PENDING_AFTER_LOAD_MS 2000

/* Expand a leading "~/" to the user's home directory. */
static gchar *
expand_path(const gchar *path)
{
	/* "~/" and relative paths (against the launch directory). */
	return gsurf_resolve_path(path);
}

/* Whether logging is on: a file is set and it is not "". */
static gboolean
logging_on(GsurfHistoryModule *self)
{
	return self->file != NULL && *self->file != '\0';
}

/* Whether this browser is private: the configuration given to the
 * module, or the running one (`ephemeral` may be switched at runtime). */
static gboolean
is_ephemeral(GsurfHistoryModule *self)
{
	GsurfConfig *config = gsurf_config_get_default();

	return self->ephemeral || (config != NULL && config->ephemeral);
}

/* Whether @uri matches one of the `exclude` patterns. */
static gboolean
is_excluded(GsurfHistoryModule *self, const gchar *uri)
{
	guint i;

	for (i = 0; self->exclude != NULL && i < self->exclude->len; i++)
		if (g_regex_match(g_ptr_array_index(self->exclude, i), uri, 0, NULL))
			return TRUE;
	return FALSE;
}

/* ================================================================== */
/* Writing records                                                     */
/* ================================================================== */

/* An exclusive lock on the directory of @file, across processes, or -1.
 * Appends take it for their write and the delete for its whole
 * read-filter-replace: two gsurf sharing a history (session slots) used
 * to lose a visit appended while the other replaced the file. */
static gint
lock_history_dir(const gchar *file)
{
	g_autofree gchar *dir = g_path_get_dirname(file);
	gint fd = g_open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);

	if (fd < 0)
		return -1;
	while (flock(fd, LOCK_EX) != 0) {
		if (errno != EINTR) {
			close(fd);
			return -1;
		}
	}
	return fd;
}

static void
unlock_history_dir(gint fd)
{
	if (fd >= 0)
		close(fd);   /* releases the lock */
}

/* Append one record, "URI\tTITLE\tEPOCH\n", creating the storage when
 * needed. Failures are reported (with the path) and not retried. */
static void
write_record(GsurfHistoryModule *self, const gchar *uri, const gchar *title, gint64 epoch)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GFile) file = NULL;
	g_autoptr(GFileOutputStream) stream = NULL;
	g_autoptr(GString) record = NULL;
	g_autofree gchar *dir = NULL;
	const guchar *p;
	gint lock;

	/* Logging may have been turned off while the visit waited. */
	if (!logging_on(self))
		return;

	/* Create storage lazily, including after an external directory removal.
	 * New directories and logs are private; existing permissions are kept. */
	dir = g_path_get_dirname(self->file);
	if (g_mkdir_with_parents(dir, 0700) != 0) {
		g_warning("gsurf history: cannot create '%s': %s", dir, g_strerror(errno));
		return;
	}
	file = g_file_new_for_path(self->file);

	/* Keep exactly one tab-separated record per navigation. URI controls
	 * are percent-encoded so reopening preserves their meaning; title
	 * controls become spaces so page content cannot inject log records. */
	record = g_string_new(NULL);
	for (p = (const guchar *)uri; *p != '\0'; p++) {
		if (*p < 0x20 || *p == 0x7f)
			g_string_append_printf(record, "%%%02X", (guint)*p);
		else
			g_string_append_c(record, (gchar)*p);
	}

	/* Field 2, the title, is always there (maybe empty) so the visit
	 * time stays field 3 for awk/cut users and the reader. */
	g_string_append_c(record, '\t');
	if (!self->log_titles)
		title = NULL;
	for (p = (const guchar *)(title != NULL ? title : ""); *p != '\0'; p++)
		g_string_append_c(record, (*p < 0x20 || *p == 0x7f) ? ' ' : (gchar)*p);

	/* Field 3: the visit time, whole seconds since the Unix epoch. */
	g_string_append_printf(record, "\t%" G_GINT64_FORMAT "\n", epoch);

	/* Under the lock (see lock_history_dir()); the file is opened only
	 * now, so an append never goes to a log the delete has replaced.
	 * Report both write and close failures. The automatic stream cleanup
	 * also closes the descriptor when writing fails before explicit close. */
	lock = lock_history_dir(self->file);
	stream = g_file_append_to(file, G_FILE_CREATE_PRIVATE, NULL, &error);
	if (stream == NULL) {
		g_warning("gsurf history: cannot append to '%s': %s", self->file, error->message);
	} else if (!g_output_stream_write_all(G_OUTPUT_STREAM(stream), record->str,
	                                     record->len, NULL, NULL, &error) ||
	           !g_output_stream_close(G_OUTPUT_STREAM(stream), NULL, &error)) {
		g_warning("gsurf history: cannot save '%s': %s", self->file, error->message);
	}
	unlock_history_dir(lock);
}

/* --- Visits waiting for their title --- */

static void pending_flush(Pending *pending);
static gboolean on_pending_timeout(gpointer user_data);
static void on_view_gone(gpointer data, GObject *where_the_view_was);

/* The page announced a title: keep the newest one. */
static void
on_pending_title(GsurfView *view, const gchar *title, gpointer user_data)
{
	Pending *pending = user_data;

	(void)view;
	if (title == NULL || *title == '\0')
		return;
	g_free(pending->title);
	pending->title = g_strdup(title);
	/* The page finished loading and this was all it still needed. */
	if (pending->loaded)
		pending_flush(pending);
}

/* The load finished: the title is as good as it gets; write it. */
static void
on_pending_load(GsurfView *view, GsurfLoadEvent event, gpointer user_data)
{
	Pending *pending = user_data;

	if (event != GSURF_LOAD_FINISHED)
		return;
	/* The finished load is this visit's (a newer navigation would have
	 * written it already), so the view's title is the page's: the one it
	 * announced, or one set without an announcement. */
	if (gsurf_view_get_title(view) != NULL && *gsurf_view_get_title(view) != '\0') {
		g_free(pending->title);
		pending->title = g_strdup(gsurf_view_get_title(view));
	}
	if (pending->title != NULL) {
		pending_flush(pending);
		return;
	}
	/* No title yet: WebKit announces it just after load-finished. Wait a
	 * little longer for it (on_pending_title writes it), then give up. */
	pending->loaded = TRUE;
	g_clear_handle_id(&pending->timeout_id, g_source_remove);
	pending->timeout_id = g_timeout_add(PENDING_AFTER_LOAD_MS, on_pending_timeout, pending);
}

/* Waited long enough (a page that never finishes loading). */
static gboolean
on_pending_timeout(gpointer user_data)
{
	Pending *pending = user_data;

	pending->timeout_id = 0;
	pending_flush(pending);
	return G_SOURCE_REMOVE;
}

/* Disconnect @pending from its view and drop it (no write). */
static void
pending_free(gpointer data)
{
	Pending *pending = data;

	if (pending->view != NULL) {
		g_clear_signal_handler(&pending->title_id, pending->view);
		g_clear_signal_handler(&pending->load_id, pending->view);
		g_object_remove_weak_pointer(G_OBJECT(pending->view), (gpointer *)&pending->view);
	}
	g_clear_handle_id(&pending->timeout_id, g_source_remove);
	g_free(pending->uri);
	g_free(pending->title);
	g_free(pending);
}

/* Write @pending's record and forget it (removing it from the table
 * frees it). */
static void
pending_flush(Pending *pending)
{
	GsurfHistoryModule *self = pending->self;
	GsurfView *view = pending->view;

	/* Only live views are in the table here: a dead one went through
	 * on_view_gone(), which removed its entry. */
	g_return_if_fail(view != NULL);
	write_record(self, pending->uri, pending->title, pending->epoch);
	g_object_weak_unref(G_OBJECT(view), on_view_gone, self);
	g_hash_table_remove(self->pending, view);
}

/* The view went away with a visit waiting: write it with what it has.
 * The table's key (the view's address) is dead now, so look the entry
 * up by value. */
static void
on_view_gone(gpointer data, GObject *where_the_view_was)
{
	GsurfHistoryModule *self = data;
	Pending *pending = g_hash_table_lookup(self->pending, where_the_view_was);

	if (pending == NULL)
		return;
	/* The signals died with the view; nothing to disconnect. */
	pending->title_id = pending->load_id = 0;
	g_hash_table_steal(self->pending, where_the_view_was);
	pending->view = NULL;
	write_record(self, pending->uri, pending->title, pending->epoch);
	pending_free(pending);
}

/* Write every waiting visit now (deactivate, reconfigure, finalize). */
static void
flush_all_pending(GsurfHistoryModule *self)
{
	GHashTableIter iter;
	gpointer key, value;

	if (self->pending == NULL)
		return;
	g_hash_table_iter_init(&iter, self->pending);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		Pending *pending = value;

		write_record(self, pending->uri, pending->title, pending->epoch);
		g_object_weak_unref(G_OBJECT(pending->view), on_view_gone, self);
		g_hash_table_iter_remove(&iter);
	}
}

/*
 * A committed navigation: decide whether it is logged, then wait for its
 * title (see Pending). A view's earlier visit still waiting is written
 * first, with the title it got. Without a view (a test, an embedder that
 * reports navigations only) there is no title to wait for: written now.
 */
static void
gsurf_history_after_navigate(GsurfNavigationHook *hook, GsurfView *view, const gchar *uri)
{
	GsurfHistoryModule *self = GSURF_HISTORY_MODULE(hook);
	gint64 epoch = g_get_real_time() / G_USEC_PER_SEC;
	Pending *pending;

	if (!logging_on(self) || uri == NULL || *uri == '\0')
		return;
	/* A private browser logs no visit. The visits of before a switch at
	 * runtime that still wait for their title are written as usual. */
	if (is_ephemeral(self))
		return;
	/* Skip internal/non-web schemes, then whatever the user excluded;
	 * both before any storage is touched, so an excluded visit leaves no
	 * trace (not even an empty file). */
	if (g_ascii_strncasecmp(uri, "about:", 6) == 0 ||
	    g_ascii_strncasecmp(uri, "data:", 5) == 0)
		return;
	if (is_excluded(self, uri))
		return;

	if (view == NULL || !self->log_titles) {
		write_record(self, uri, NULL, epoch);
		return;
	}

	/* The previous visit of this view, if it still waits. */
	pending = g_hash_table_lookup(self->pending, view);
	if (pending != NULL)
		pending_flush(pending);

	/* Wait for this one's title. */
	pending = g_new0(Pending, 1);
	pending->self = self;
	pending->view = view;
	g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&pending->view);
	g_object_weak_ref(G_OBJECT(view), on_view_gone, self);
	pending->uri = g_strdup(uri);
	pending->epoch = epoch;
	pending->title_id = g_signal_connect(view, "title-changed",
		G_CALLBACK(on_pending_title), pending);
	pending->load_id = g_signal_connect(view, "load-changed",
		G_CALLBACK(on_pending_load), pending);
	pending->timeout_id = g_timeout_add_seconds(PENDING_TIMEOUT_S, on_pending_timeout, pending);
	g_hash_table_insert(self->pending, view, pending);
}

static void
gsurf_history_nav_hook_init(GsurfNavigationHookInterface *iface)
{
	iface->after_navigate = gsurf_history_after_navigate;
}

/* ================================================================== */
/* Reading records                                                     */
/* ================================================================== */

/* One page of the history: its newest visit. */
typedef struct {
	gchar  *uri;
	gchar  *title;  /* nullable */
	gint64  epoch;  /* 0: a record from before 0.9.0, no time */
} HistoryEntry;

static void
history_entry_free(gpointer data)
{
	HistoryEntry *entry = data;

	g_free(entry->uri);
	g_free(entry->title);
	g_free(entry);
}

/* The history, newest first, one entry per URI (its newest visit):
 * reads at most max_entries of the newest valid records; corrupt or
 * partial lines are skipped. A missing file is an empty history; any
 * other read error is reported (path and error) and gives NULL. */
static GPtrArray *
read_entries(GsurfHistoryModule *self, GError **error)
{
	g_autoptr(GPtrArray) out = g_ptr_array_new_with_free_func(history_entry_free);
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	g_autoptr(GError) local = NULL;
	g_autofree gchar *data = NULL;
	const gchar *start, *end;
	gsize length = 0;
	gint records = 0;

	/* 1. The whole file; a log not written yet is no error. */
	if (!g_file_get_contents(self->file, &data, &length, &local)) {
		if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			return g_steal_pointer(&out);
		g_propagate_prefixed_error(error, g_steal_pointer(&local),
			"cannot read '%s': ", self->file);
		return NULL;
	}

	/* 2. Walk the lines from the end (the newest record is the last), by
	 *    hand so a nul byte in a corrupt line hides nothing after it. */
	end = data + length;
	while (end > data && (self->max_entries <= 0 || records < self->max_entries)) {
		g_autofree gchar *uri = NULL;
		g_autofree gchar *title = NULL;
		gint64 epoch = 0;
		HistoryEntry *entry;

		start = end;
		while (start > data && start[-1] != '\n')
			start--;
		if (gsurf_commands_parse_history_line(start, end - start, &uri, &title, &epoch)) {
			records++;
			/* 3. The first (newest) visit of a URI wins. */
			if (!g_hash_table_contains(seen, uri)) {
				entry = g_new0(HistoryEntry, 1);
				entry->uri = g_steal_pointer(&uri);
				entry->title = g_steal_pointer(&title);
				entry->epoch = epoch;
				g_ptr_array_add(out, entry);
				g_hash_table_add(seen, entry->uri);
			}
		}
		/* Step over the newline that ends the previous line. */
		end = start > data ? start - 1 : data;
	}
	return g_steal_pointer(&out);
}

/* When @epoch was, as seen at @now (both seconds since the epoch):
 * "just now", "5m ago", "3h ago", "2d ago", else the local date; NULL
 * for a record without a time. */
static gchar *
relative_time(gint64 now, gint64 epoch)
{
	g_autoptr(GDateTime) when = NULL;
	gint64 delta;

	if (epoch <= 0)
		return NULL;
	delta = now - epoch;
	if (delta < 60)
		return g_strdup("just now");  /* also a clock that went back */
	if (delta < 60 * 60)
		return g_strdup_printf("%" G_GINT64_FORMAT "m ago", delta / 60);
	if (delta < 24 * 60 * 60)
		return g_strdup_printf("%" G_GINT64_FORMAT "h ago", delta / (60 * 60));
	if (delta < 7 * 24 * 60 * 60)
		return g_strdup_printf("%" G_GINT64_FORMAT "d ago", delta / (24 * 60 * 60));
	when = g_date_time_new_from_unix_local(epoch);
	return when != NULL ? g_date_time_format(when, "%Y-%m-%d") : NULL;
}

/* The prompt candidates of @entries: the label is the title (else the
 * URI), the detail the URI and how long ago, the value the URI. */
static GPtrArray *
build_candidates(GPtrArray *entries, gint64 now)
{
	GPtrArray *out = g_ptr_array_new_with_free_func((GDestroyNotify)gsurf_prompt_candidate_free);
	guint i;

	for (i = 0; i < entries->len; i++) {
		HistoryEntry *entry = g_ptr_array_index(entries, i);
		g_autofree gchar *when = relative_time(now, entry->epoch);
		g_autofree gchar *detail = when != NULL
			? g_strdup_printf("%s  %s", entry->uri, when) : g_strdup(entry->uri);

		g_ptr_array_add(out, gsurf_prompt_candidate_new(
			entry->title != NULL ? entry->title : entry->uri, detail, entry->uri, NULL));
	}
	return out;
}

/* ================================================================== */
/* Deleting records                                                    */
/* ================================================================== */

/* Removes every record whose URI is in @uris (a set) from the file,
 * keeping all other lines byte for byte (corrupt ones included: they are
 * not ours to drop). The new file is written next to the old one and
 * renamed over it (g_file_set_contents_full(), consistent mode), mode
 * 0600, so a crash leaves either the old or the new log, never half of
 * one. Returns the number of records removed, or -1 with @error set. */
static gint
delete_uris(GsurfHistoryModule *self, GHashTable *uris, GError **error)
{
	g_autoptr(GError) local = NULL;
	g_autoptr(GString) kept = NULL;
	g_autofree gchar *data = NULL;
	const gchar *start, *end, *limit;
	gsize length = 0;
	gint removed = 0;
	gint lock;

	/* 1. Read the log; nothing to delete from a missing one. The lock
	 *    stays until the new file is in place (lock_history_dir()). */
	lock = lock_history_dir(self->file);
	if (!g_file_get_contents(self->file, &data, &length, &local)) {
		unlock_history_dir(lock);
		if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			return 0;
		g_propagate_prefixed_error(error, g_steal_pointer(&local),
			"cannot read '%s': ", self->file);
		return -1;
	}

	/* 2. Keep each line (with its newline) unless it is a record of a
	 *    deleted URI. */
	kept = g_string_sized_new(length);
	limit = data + length;
	for (start = data; start < limit; start = end + 1) {
		g_autofree gchar *uri = NULL;

		end = memchr(start, '\n', (gsize)(limit - start));
		if (end == NULL)
			end = limit;
		if (gsurf_commands_parse_history_line(start, end - start, &uri, NULL, NULL) &&
		    g_hash_table_contains(uris, uri)) {
			removed++;
			continue;
		}
		g_string_append_len(kept, start, end - start);
		if (end < limit)
			g_string_append_c(kept, '\n');
	}
	if (removed == 0) {
		unlock_history_dir(lock);
		return 0;
	}

	/* 3. Replace the file atomically: a temporary file next to it,
	 *    renamed over it. GLib keeps an existing log's mode on the new
	 *    file, so make it private explicitly: whoever prunes the history
	 *    wants it to be theirs alone. */
	if (!g_file_set_contents_full(self->file, kept->str, (gssize)kept->len,
	                              G_FILE_SET_CONTENTS_CONSISTENT, 0600, &local)) {
		unlock_history_dir(lock);
		g_propagate_prefixed_error(error, g_steal_pointer(&local),
			"cannot rewrite '%s': ", self->file);
		return -1;
	}
	unlock_history_dir(lock);
	if (g_chmod(self->file, 0600) != 0)
		g_warning("gsurf history: cannot make '%s' private: %s", self->file,
			g_strerror(errno));
	return removed;
}

/* ================================================================== */
/* The commands                                                        */
/* ================================================================== */

/* What a pending prompt acts on: the module and view (refs, so a closed
 * tab or an unloaded module stay valid), the window (weak), and whether
 * the choice opens a new tab. */
typedef struct {
	GsurfHistoryModule *self;
	GsurfWindow        *window;
	GsurfView          *view;
	gboolean            new_tab;
} Ctx;

static Ctx *
ctx_new(GsurfHistoryModule *self, GsurfWindow *window, GsurfView *view, gboolean new_tab)
{
	Ctx *ctx = g_new0(Ctx, 1);

	ctx->self = g_object_ref(self);
	ctx->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&ctx->window);
	ctx->view = view != NULL ? g_object_ref(view) : NULL;
	ctx->new_tab = new_tab;
	return ctx;
}

/* Frees a Ctx as a signal handler's data destroy. */
static void
ctx_closure_free(gpointer data, GClosure *closure)
{
	Ctx *ctx = data;

	(void)closure;
	if (ctx->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(ctx->window), (gpointer *)&ctx->window);
	g_clear_object(&ctx->view);
	g_clear_object(&ctx->self);
	g_free(ctx);
}

/* RET: open the chosen page here, or in a new tab. */
static void
on_history_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	Ctx *ctx = user_data;

	(void)request;
	if (value == NULL || *value == '\0' || ctx->view == NULL)
		return;
	if (ctx->new_tab) {
		if (!gsurf_view_request_new_view(ctx->view, value, FALSE))
			gsurf_prompt_message(ctx->window, "history-new-tab: this host opens no new tabs");
		return;
	}
	gsurf_view_load_uri(ctx->view, value);
}

/* The list's x: delete the marked pages from the file, then show what is
 * left. */
static void
on_history_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
                  gpointer user_data)
{
	Ctx *ctx = user_data;
	g_autoptr(GHashTable) uris = g_hash_table_new(g_str_hash, g_str_equal);
	g_autoptr(GPtrArray) entries = NULL;
	g_autoptr(GPtrArray) candidates = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = NULL;
	gint removed;
	guint i;

	if (g_strcmp0(action, "kill") != 0 || values == NULL || values[0] == NULL)
		return;
	for (i = 0; values[i] != NULL; i++)
		g_hash_table_add(uris, values[i]);

	/* 1. Rewrite the file without them. */
	removed = delete_uris(ctx->self, uris, &error);
	if (removed < 0) {
		g_warning("gsurf history: %s", error->message);
		text = g_strdup_printf("history-list: %s", error->message);
		gsurf_prompt_message(ctx->window, text);
		return;
	}

	/* 2. Refresh the list from the file as it is now. */
	entries = read_entries(ctx->self, &error);
	if (entries == NULL) {
		g_warning("gsurf history: %s", error->message);
		return;
	}
	candidates = build_candidates(entries, g_get_real_time() / G_USEC_PER_SEC);
	gsurf_prompt_request_set_candidates(request, candidates);
	text = g_strdup_printf("Deleted %u page%s (%d record%s) from the history",
		g_strv_length(values), g_strv_length(values) == 1 ? "" : "s",
		removed, removed == 1 ? "" : "s");
	gsurf_prompt_message(ctx->window, text);
}

/* The three prompt shapes. */
typedef enum {
	PROMPT_HISTORY,
	PROMPT_NEW_TAB,
	PROMPT_LIST
} PromptKind;

/* Shows the history prompt @kind names for @view. */
static gboolean
open_prompt(GsurfHistoryModule *self, GsurfWindow *window, GsurfView *view,
            PromptKind kind, const gchar *command, GError **error)
{
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) entries = NULL;
	g_autoptr(GPtrArray) candidates = NULL;
	g_autoptr(GError) local = NULL;
	guint i;

	/* 1. Preconditions: a view to open in, a log to read, a host that
	 *    opens tabs for history-new-tab. */
	if (view == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND, "%s: there is no view", command);
		return FALSE;
	}
	if (!logging_on(self)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"%s: history is off (modules.history.file is \"\")", command);
		return FALSE;
	}
	if (kind == PROMPT_NEW_TAB && !gsurf_view_has_new_view_handler(view)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"%s: this host opens no new tabs", command);
		return FALSE;
	}

	/* 2. The entries, newest first. */
	entries = read_entries(self, &local);
	if (entries == NULL) {
		g_warning("gsurf history: %s", local->message);
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED, "%s: %s", command, local->message);
		return FALSE;
	}
	if (entries->len == 0) {
		gsurf_prompt_message(window, "No history yet");
		return TRUE;
	}
	candidates = build_candidates(entries, g_get_real_time() / G_USEC_PER_SEC);

	/* 3. The request: a completing read, or the list (d marks, x deletes). */
	switch (kind) {
	case PROMPT_LIST:
		req = gsurf_prompt_request_new("History", GSURF_PROMPT_CATEGORY_URL);
		gsurf_prompt_request_set_list_mode(req, TRUE);
		g_signal_connect_data(req, "action", G_CALLBACK(on_history_action),
			ctx_new(self, window, view, FALSE), ctx_closure_free, 0);
		break;
	case PROMPT_NEW_TAB:
		req = gsurf_prompt_request_new("History (new tab): ", GSURF_PROMPT_CATEGORY_URL);
		break;
	case PROMPT_HISTORY:
	default:
		req = gsurf_prompt_request_new("History: ", GSURF_PROMPT_CATEGORY_URL);
		break;
	}
	gsurf_prompt_request_set_require_match(req, TRUE);
	for (i = 0; i < candidates->len; i++)
		gsurf_prompt_request_add_candidate(req,
			gsurf_prompt_candidate_copy(g_ptr_array_index(candidates, i)));
	gsurf_prompt_request_set_selected(req, 0);
	g_signal_connect_data(req, "finished", G_CALLBACK(on_history_finished),
		ctx_new(self, window, view, kind == PROMPT_NEW_TAB), ctx_closure_free, 0);
	gsurf_prompt_read(window, req);
	return TRUE;
}

/* history: search the history, open the page in this view. */
static gboolean
cmd_history(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
            GError **error)
{
	(void)args;
	return open_prompt(GSURF_HISTORY_MODULE(data), window, view, PROMPT_HISTORY,
		"history", error);
}

/* history-new-tab: search the history, open the page in a new tab. */
static gboolean
cmd_history_new_tab(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                    GError **error)
{
	(void)args;
	return open_prompt(GSURF_HISTORY_MODULE(data), window, view, PROMPT_NEW_TAB,
		"history-new-tab", error);
}

/* history-list: the history as a list; d marks, x deletes, RET opens. */
static gboolean
cmd_history_list(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
                 GError **error)
{
	(void)args;
	return open_prompt(GSURF_HISTORY_MODULE(data), window, view, PROMPT_LIST,
		"history-list", error);
}

/* ================================================================== */
/* The module                                                          */
/* ================================================================== */

static const gchar *
gsurf_history_get_name(GsurfModule *module)
{
	return "history";
}

static const gchar *
gsurf_history_get_description(GsurfModule *module)
{
	return "Log visited URIs to a history file and search it";
}

/* The history file when `file` is not set: $XDG_DATA_HOME/gsurf/history. */
static gchar *
default_file(void)
{
	return g_build_filename(g_get_user_data_dir(), "gsurf", "history", NULL);
}

/**
 * gsurf_history_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.history, #GsurfHistoryConfig),
 * from YAML or a C config alike: a %NULL `file` is the default
 * ($XDG_DATA_HOME/gsurf/history), "" turns logging off; `max_entries`
 * caps the records the prompts read; `exclude` patterns that do not
 * compile are reported and skipped. With the config's `ephemeral` no
 * visit is logged, whatever `file` says. Without a config every option is its
 * default.
 */
static void
gsurf_history_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfHistoryModule *self = GSURF_HISTORY_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfHistoryConfig *opts = (config != NULL) ? &config->modules.history : NULL;
	guint i;

	/* 0. Visits waiting for a title belong to the old settings' file. */
	flush_all_pending(self);

	/* 1. The file and the title switch. */
	g_free(self->file);
	self->file = (opts != NULL && opts->file != NULL) ? expand_path(opts->file) : default_file();
	self->log_titles = (opts != NULL) ? opts->log_titles : TRUE;
	self->ephemeral = (config != NULL && config->ephemeral);
	self->max_entries = (opts != NULL) ? opts->max_entries : DEFAULT_MAX_ENTRIES;

	/* 2. The exclusions, rebuilt from scratch so a reconfigure drops the
	 *    old ones. */
	g_ptr_array_set_size(self->exclude, 0);
	for (i = 0; opts != NULL && opts->exclude != NULL && opts->exclude[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		GRegex *regex = g_regex_new(opts->exclude[i], G_REGEX_OPTIMIZE, 0, &error);

		if (regex == NULL) {
			g_warning("gsurf history: invalid exclude pattern '%s': %s",
				opts->exclude[i], error->message);
			continue;
		}
		g_ptr_array_add(self->exclude, regex);
	}
}

/* Registers the commands on the default module manager (M-x lists them
 * with their descriptions; the keymap profiles bind them). */
static gboolean
gsurf_history_activate(GsurfModule *module)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	gsurf_module_manager_register_command(mgr, "history",
		"Search the history and open a page in this view",
		GSURF_COMMAND_NONE, cmd_history, module, NULL);
	gsurf_module_manager_register_command(mgr, "history-new-tab",
		"Search the history and open a page in a new tab",
		GSURF_COMMAND_NONE, cmd_history_new_tab, module, NULL);
	gsurf_module_manager_register_command(mgr, "history-list",
		"List the history: d marks pages, x deletes them from the history file",
		GSURF_COMMAND_NONE, cmd_history_list, module, NULL);
	return TRUE;
}

static void
gsurf_history_deactivate(GsurfModule *module)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	flush_all_pending(GSURF_HISTORY_MODULE(module));
	gsurf_module_manager_unregister_command(mgr, "history");
	gsurf_module_manager_unregister_command(mgr, "history-new-tab");
	gsurf_module_manager_unregister_command(mgr, "history-list");
}

static void
gsurf_history_module_finalize(GObject *object)
{
	GsurfHistoryModule *self = GSURF_HISTORY_MODULE(object);

	flush_all_pending(self);
	g_clear_pointer(&self->pending, g_hash_table_unref);
	g_clear_pointer(&self->file, g_free);
	g_clear_pointer(&self->exclude, g_ptr_array_unref);

	G_OBJECT_CLASS(gsurf_history_module_parent_class)->finalize(object);
}

static void
gsurf_history_module_class_init(GsurfHistoryModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_history_module_finalize;

	module_class->activate = gsurf_history_activate;
	module_class->deactivate = gsurf_history_deactivate;
	module_class->get_name = gsurf_history_get_name;
	module_class->get_description = gsurf_history_get_description;
	module_class->configure = gsurf_history_configure;
}

static void
gsurf_history_module_init(GsurfHistoryModule *self)
{
	self->file = default_file();
	self->log_titles = TRUE;
	self->max_entries = DEFAULT_MAX_ENTRIES;
	self->exclude = g_ptr_array_new_with_free_func((GDestroyNotify)g_regex_unref);
	self->pending = g_hash_table_new_full(g_direct_hash, g_direct_equal, NULL, pending_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_HISTORY_MODULE;
}
