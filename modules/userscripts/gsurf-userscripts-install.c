/*
 * gsurf-userscripts-install.c - Installing and updating user scripts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * An install (a *.user.js link, `userscript-install`, or the control
 * method) and an update (`userscripts-update`, `u` in the list) are the
 * same job:
 *   1. download the script (http, https or a local file, capped) and read
 *      its metadata block: no block with a @name, no install;
 *   2. download every @require and @resource ONCE, now (never at page
 *      load), each resolved against the script's URL: https always, http
 *      only with an integrity fragment, file: only for a script that is
 *      itself local; an SRI fragment (#sha256=...) must match;
 *   3. ask in the minibuffer (name, version or its change, matches,
 *      grants, connects, requires, then y/n) -- an update asks only when
 *      it wants a grant or a host the installed version did not have; a
 *      control call does not ask;
 *   4. write the script into the scripts directory and the downloads into
 *      $XDG_DATA_HOME/gsurf/userscripts/<id>/{require,resource}/ (0600),
 *      then read every script again.
 * See docs/userscripts.org, "Install and update".
 */

#include "gsurf-userscripts-private.h"

#include <control/gsurf-control.h>
#include <util/gsurf-private-file.h>
#include <glib/gstdio.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

typedef void (*UsJobDone) (GsurfUserscriptsModule *self, gboolean ok, gpointer user_data);

/* One @require or @resource to download. */
typedef struct {
	gchar  *kind;      /* "require" | "resource" */
	gchar  *written;   /* as in the metadata (the key it is stored under) */
	gchar  *url;       /* resolved against the script's URL */
	GBytes *data;
} Dep;

struct _UsInstallJob {
	GsurfUserscriptsModule *self;
	GsurfWindow            *window;      /* nullable; the prompt's window */
	gchar                  *source;      /* the URL (a path becomes file://) */
	gboolean                confirm;     /* ask (FALSE: the control socket) */
	gboolean                update;      /* an update of an installed script */
	gchar                  *expect_id;   /* an update must keep its identity */
	GsurfControlInvocation *invocation;  /* answered when done */
	GCancellable           *cancellable;
	gchar                  *text;        /* the script */
	GsurfUserscriptMeta    *meta;
	gchar                  *id;
	gchar                  *old_version; /* the installed version, if any */
	gchar                  *old_path;
	GPtrArray              *news;        /* GsurfUserscriptNews*: what it asks for
	                                      * beyond the installed one (an update) */
	gboolean                missing;     /* the installed one lacks a download */
	GPtrArray              *deps;        /* Dep* */
	guint                   next;
	gsize                   total;
	GsurfPromptRequest     *request;
	UsJobDone               done;
	gpointer                done_data;
};

static void
dep_free(gpointer data)
{
	Dep *d = data;

	g_free(d->kind);
	g_free(d->written);
	g_free(d->url);
	g_clear_pointer(&d->data, g_bytes_unref);
	g_free(d);
}

static void
job_free(UsInstallJob *job)
{
	if (job->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(job->window), (gpointer *)&job->window);
	g_free(job->source);
	g_free(job->expect_id);
	g_clear_object(&job->invocation);
	g_clear_object(&job->cancellable);
	g_free(job->text);
	gsurf_userscript_meta_free(job->meta);
	g_free(job->id);
	g_free(job->old_version);
	g_free(job->old_path);
	g_clear_pointer(&job->news, g_ptr_array_unref);
	g_ptr_array_unref(job->deps);
	g_clear_object(&job->request);
	g_object_unref(job->self);
	g_free(job);
}

/* The job is over: tell whoever started it, then forget it. */
static void
job_end(UsInstallJob *job, gboolean ok)
{
	GsurfUserscriptsModule *self = job->self;

	if (self->install == job)
		self->install = NULL;
	if (job->done != NULL)
		job->done(self, ok, job->done_data);
	job_free(job);
}

/* A message in the echo area of the job's window. */
G_GNUC_PRINTF(2, 3)
static void
show(GsurfWindow *window, const gchar *format, ...)
{
	g_autofree gchar *text = NULL;
	va_list args;

	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	gsurf_prompt_message(window, text);
}

G_GNUC_PRINTF(2, 3)
static void
job_fail(UsInstallJob *job, const gchar *format, ...)
{
	g_autofree gchar *text = NULL;
	va_list args;

	va_start(args, format);
	text = g_strdup_vprintf(format, args);
	va_end(args);
	/* Cancelled (replaced by another install, or the module stopped):
	 * nothing to show. */
	if (g_cancellable_is_cancelled(job->cancellable) && job->invocation == NULL) {
		job_end(job, FALSE);
		return;
	}
	g_message("userscripts: %s: %s", job->source, text);
	if (job->invocation != NULL)
		gsurf_control_invocation_return_error(job->invocation, GSURF_CONTROL_ERROR_FAILED,
			"%s", text);
	else
		gsurf_prompt_message(job->window, text);
	job_end(job, FALSE);
}

gboolean
gsurf_us_install_is_user_js(const gchar *uri)
{
	g_autoptr(GUri) parsed = NULL;
	const gchar *scheme, *path;

	if (uri == NULL)
		return FALSE;
	parsed = g_uri_parse(uri, G_URI_FLAGS_ENCODED, NULL);
	if (parsed == NULL)
		return FALSE;
	scheme = g_uri_get_scheme(parsed);
	path = g_uri_get_path(parsed);
	if (g_ascii_strcasecmp(scheme, "http") != 0 && g_ascii_strcasecmp(scheme, "https") != 0 &&
	    g_ascii_strcasecmp(scheme, "file") != 0)
		return FALSE;
	return path != NULL && g_str_has_suffix(path, ".user.js");
}

/* ================================================================== */
/* Writing                                                             */
/* ================================================================== */

/* Removes the files of @dir not named in @keep. */
static void
prune_dir(const gchar *dir, GHashTable *keep)
{
	g_autoptr(GDir) d = g_dir_open(dir, 0, NULL);
	const gchar *name;

	while (d != NULL && (name = g_dir_read_name(d)) != NULL) {
		g_autofree gchar *path = NULL;

		if (g_hash_table_contains(keep, name))
			continue;
		path = g_build_filename(dir, name, NULL);
		(void)g_unlink(path);
	}
}

/*
 * job_commit:
 *
 * Writes the script and its downloads, then reloads every script.
 */
static void
job_commit(UsInstallJob *job)
{
	GsurfUserscriptsModule *self = job->self;
	g_autofree gchar *data_dir = gsurf_us_script_data_dir(self, job->id);
	g_autofree gchar *require_dir = g_build_filename(data_dir, "require", NULL);
	g_autofree gchar *resource_dir = g_build_filename(data_dir, "resource", NULL);
	g_autoptr(GHashTable) keep_require = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		NULL);
	g_autoptr(GHashTable) keep_resource = g_hash_table_new_full(g_str_hash, g_str_equal,
		g_free, NULL);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *path = NULL;
	UsScript *s;
	guint i;

	/* 1. The downloads first: a script never lands without them. */
	for (i = 0; i < job->deps->len; i++) {
		Dep *d = g_ptr_array_index(job->deps, i);
		g_autofree gchar *name = gsurf_us_stored_name(d->written);
		gboolean require = strcmp(d->kind, "require") == 0;
		g_autofree gchar *file = g_build_filename(require ? require_dir : resource_dir, name,
			NULL);
		gsize size = 0;
		const gchar *bytes = g_bytes_get_data(d->data, &size);

		if (!gsurf_private_write(file, bytes != NULL ? bytes : "", (gssize)size, &error)) {
			job_fail(job, "cannot store %s: %s", d->url, error->message);
			return;
		}
		g_hash_table_add(require ? keep_require : keep_resource, g_steal_pointer(&name));
	}

	/* 2. The script: over the installed one, else <dir>/<id>.user.js. */
	if (g_mkdir_with_parents(self->dir, 0700) != 0) {
		job_fail(job, "cannot create %s: %s", self->dir, g_strerror(errno));
		return;
	}
	path = job->old_path != NULL ? g_strdup(job->old_path)
	                             : g_strdup_printf("%s/%s.user.js", self->dir, job->id);
	if (!g_file_set_contents_full(path, job->text, -1, G_FILE_SET_CONTENTS_CONSISTENT, 0644,
			&error)) {
		job_fail(job, "cannot write %s: %s", path, error->message);
		return;
	}

	/* 3. The older version's downloads go last: until the new script is
	 *    in place the installed one still needs them. */
	prune_dir(require_dir, keep_require);
	prune_dir(resource_dir, keep_resource);

	/* 4. Read again; report. */
	gsurf_us_reload(self);
	s = gsurf_us_find_script(self, job->id);
	if (job->old_path != NULL && job->old_version != NULL &&
	    g_strcmp0(job->old_version, job->meta->version) != 0)
		show(job->window, "Updated %s %s -> %s", job->meta->name, job->old_version,
			job->meta->version != NULL ? job->meta->version : "?");
	else if (job->old_path != NULL)
		show(job->window, "Updated %s", job->meta->name);
	else
		show(job->window, "Installed %s %s", job->meta->name,
			job->meta->version != NULL ? job->meta->version : "");
	if (job->invocation != NULL) {
		if (s != NULL)
			gsurf_control_invocation_return_value(job->invocation,
				gsurf_us_script_json(self, s, NULL));
		else
			gsurf_control_invocation_return_error_literal(job->invocation,
				GSURF_CONTROL_ERROR_FAILED, "written but not loaded (see the log)");
	}
	job_end(job, TRUE);
}

/* ================================================================== */
/* The confirmation                                                    */
/* ================================================================== */

/* How many of a list a row shows. */
#define JOINED_MAX (12)

/* @list joined with ", ", or @none when empty. A long one is cut; the
 * count of what is left out says how many of @news (nullable) are in it. */
static gchar *
joined(GPtrArray *list, const gchar *none, GPtrArray *news)
{
	GString *out;
	guint hidden_news = 0;
	guint i, j;

	if (list->len == 0)
		return g_strdup(none);
	out = g_string_new(NULL);
	for (i = 0; i < list->len && i < JOINED_MAX; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? ", " : "",
			(const gchar *)g_ptr_array_index(list, i));
	for (i = JOINED_MAX; news != NULL && i < list->len; i++) {
		for (j = 0; j < news->len; j++)
			if (strcmp(((GsurfUserscriptNews *)g_ptr_array_index(news, j))->value,
					g_ptr_array_index(list, i)) == 0)
				break;
		hidden_news += j < news->len;
	}
	if (hidden_news > 0)
		g_string_append_printf(out, ", ... (%u more, %u of them NEW: see above)",
			list->len - JOINED_MAX, hidden_news);
	else if (list->len > JOINED_MAX)
		g_string_append_printf(out, ", ... (%u more)", list->len - JOINED_MAX);
	return g_string_free(out, FALSE);
}

/* The metadata list @from added to @to: with @broad the broad entries
 * only, without it the others, so a cut row shows the broad ones. */
static void
add_by_reach(GPtrArray *to, GPtrArray *from, gboolean glob, gboolean broad)
{
	guint i;

	for (i = 0; i < from->len; i++)
		if (gsurf_userscript_rule_is_broad(g_ptr_array_index(from, i), glob) == broad)
			g_ptr_array_add(to, g_ptr_array_index(from, i));
}

static void
add_row(GsurfPromptRequest *req, const gchar *label, const gchar *detail)
{
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(label, detail, "no",
		NULL));
}

/* A row for each local file the script takes along: a script may name any
 * file the user can read, so each is shown whole (never cut short as a
 * long list is), with the file a symlink leads to. */
static void
add_local_file_rows(UsInstallJob *job, GsurfPromptRequest *req)
{
	guint i;

	for (i = 0; i < job->deps->len; i++) {
		Dep *d = g_ptr_array_index(job->deps, i);
		g_autofree gchar *path = g_str_has_prefix(d->url, "file:")
			? g_filename_from_uri(d->url, NULL, NULL) : NULL;
		g_autofree gchar *real = NULL;
		g_autofree gchar *detail = NULL;

		if (path == NULL)
			continue;
		real = realpath(path, NULL);
		detail = real != NULL && strcmp(real, path) != 0
			? g_strdup_printf("@%s %s -> %s", d->kind, d->url, real)
			: g_strdup_printf("@%s %s", d->kind, d->url);
		add_row(req, "Local file", detail);
	}
}

/*
 * add_news_rows:
 *
 * What an update asks for beyond the installed version: a row with the
 * counts, then one row for each, the farthest reaching first. Nothing is
 * left out; the list scrolls, and the counts above say how much there is
 * (a script may add hundreds of rules to bury one).
 */
static void
add_news_rows(UsInstallJob *job, GsurfPromptRequest *req)
{
	static const struct { const gchar *label; const gchar *one; const gchar *many; } kinds[] = {
		[GSURF_USERSCRIPT_NEWS_GRANT] = { "New grant", "grant", "grants" },
		[GSURF_USERSCRIPT_NEWS_SITE] = { "New site", "site rule", "site rules" },
		[GSURF_USERSCRIPT_NEWS_EXCLUSION_GONE] =
			{ "No longer excluded", "exclusion removed", "exclusions removed" },
		[GSURF_USERSCRIPT_NEWS_CONNECT] = { "New connect", "connect host", "connect hosts" },
	};
	guint counts[G_N_ELEMENTS(kinds)] = { 0 };
	g_autoptr(GString) sum = NULL;
	guint broad = 0;
	guint i;

	if (job->news == NULL || job->news->len == 0)
		return;
	for (i = 0; i < job->news->len; i++) {
		GsurfUserscriptNews *n = g_ptr_array_index(job->news, i);

		counts[n->kind]++;
		broad += n->broad;
	}
	sum = g_string_new(NULL);
	if (broad > 0)
		g_string_append_printf(sum, "%u for ALL SITES; ", broad);
	for (i = 0; i < G_N_ELEMENTS(kinds); i++)
		if (counts[i] > 0)
			g_string_append_printf(sum, "%u %s, ", counts[i],
				counts[i] == 1 ? kinds[i].one : kinds[i].many);
	g_string_truncate(sum, sum->len - 2);
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("New in this version",
		sum->str, "no", broad > 0 ? "#f38ba8" : "#f9e2af"));

	for (i = 0; i < job->news->len; i++) {
		GsurfUserscriptNews *n = g_ptr_array_index(job->news, i);

		gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(
			kinds[n->kind].label, n->value, "no", n->broad ? "#f38ba8" : "#f9e2af"));
	}
}

static void
on_confirm_action(GsurfPromptRequest *request, const gchar *action, gchar **values,
                  gpointer user_data)
{
	(void)values;
	(void)user_data;
	/* y / n answer the whole prompt. */
	gsurf_prompt_request_finish(request, strcmp(action, "yes") == 0 ? "yes" : "no");
}

static void
on_confirm_finished(GsurfPromptRequest *request, const gchar *value, gpointer user_data)
{
	UsInstallJob *job = user_data;

	(void)request;
	if (job->self->install != job)
		return;
	g_clear_object(&job->request);
	if (g_strcmp0(value, "yes") == 0) {
		job_commit(job);
		return;
	}
	gsurf_prompt_message(job->window, job->old_path != NULL ? "Not updated" : "Not installed");
	job_end(job, FALSE);
}

/*
 * job_ask:
 *
 * The minibuffer prompt: an Install (Update) row, a Cancel row (selected:
 * RET by reflex is a no), then what the script asks for. y and n answer.
 */
static void
job_ask(UsInstallJob *job)
{
	GsurfUserscriptMeta *m = job->meta;
	g_autoptr(GsurfPromptRequest) req = NULL;
	g_autoptr(GPtrArray) includes = g_ptr_array_new();
	g_autoptr(GPtrArray) excludes = g_ptr_array_new();
	g_autoptr(GPtrArray) requires = g_ptr_array_new();
	g_autoptr(GPtrArray) connects = g_ptr_array_new();
	g_autofree gchar *prompt = NULL;
	g_autofree gchar *first = NULL;
	g_autofree gchar *version = NULL;
	g_autofree gchar *text = NULL;
	gboolean update = job->old_path != NULL;
	guint i;

	prompt = update ? g_strdup_printf("Update user script %s%s? (y/n)", m->name,
		job->news->len == 0 ? "" :
		((GsurfUserscriptNews *)g_ptr_array_index(job->news, 0))->broad
			? " (it asks for more, on ALL SITES)" : " (it asks for more)")
		: g_strdup_printf("Install user script %s? (y/n)", m->name);
	req = gsurf_prompt_request_new(prompt, GSURF_PROMPT_CATEGORY_TEXT);
	gsurf_prompt_request_set_list_mode(req, TRUE);
	gsurf_prompt_request_set_require_match(req, TRUE);

	/* 1. The answers. */
	first = g_strdup_printf("%s %s", update ? "Update" : "Install", m->name);
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new(first, "y", "yes",
		"#a6e3a1"));
	gsurf_prompt_request_add_candidate(req, gsurf_prompt_candidate_new("Cancel", "n", "no",
		"#f38ba8"));
	gsurf_prompt_request_set_selected(req, 1);

	/* 2. What is new, before anything else; what it is and what it asks
	 *    for. */
	add_news_rows(job, req);
	version = update && g_strcmp0(job->old_version, m->version) != 0
		? g_strdup_printf("%s -> %s", job->old_version != NULL ? job->old_version : "?",
			m->version != NULL ? m->version : "?")
		: g_strdup(m->version != NULL ? m->version : "(none)");
	add_row(req, "Version", version);
	if (m->namespace_ != NULL)
		add_row(req, "Namespace", m->namespace_);
	if (m->author != NULL)
		add_row(req, "Author", m->author);
	if (m->description != NULL)
		add_row(req, "Description", m->description);
	add_by_reach(includes, m->match, FALSE, TRUE);
	add_by_reach(includes, m->include, TRUE, TRUE);
	add_by_reach(includes, m->match, FALSE, FALSE);
	add_by_reach(includes, m->include, TRUE, FALSE);
	for (i = 0; i < m->connect->len; i++)
		if (gsurf_userscript_connect_is_broad(g_ptr_array_index(m->connect, i)))
			g_ptr_array_add(connects, g_ptr_array_index(m->connect, i));
	for (i = 0; i < m->connect->len; i++)
		if (!gsurf_userscript_connect_is_broad(g_ptr_array_index(m->connect, i)))
			g_ptr_array_add(connects, g_ptr_array_index(m->connect, i));
	for (i = 0; i < m->exclude_match->len; i++)
		g_ptr_array_add(excludes, g_ptr_array_index(m->exclude_match, i));
	for (i = 0; i < m->exclude->len; i++)
		g_ptr_array_add(excludes, g_ptr_array_index(m->exclude, i));
	text = joined(includes, "every page", job->news);
	add_row(req, "Matches", text);
	if (excludes->len > 0) {
		g_free(text);
		text = joined(excludes, "", NULL);
		add_row(req, "Excludes", text);
	}
	g_free(text);
	text = gsurf_userscript_meta_is_granted(m) ? joined(m->grant, "", job->news)
		: g_strdup("none (runs in the page's world)");
	add_row(req, "Grants", text);
	g_free(text);
	text = joined(connects, "none (only the page's own host)", job->news);
	add_row(req, "Connects", text);
	for (i = 0; i < job->deps->len; i++)
		if (strcmp(((Dep *)g_ptr_array_index(job->deps, i))->kind, "require") == 0)
			g_ptr_array_add(requires, ((Dep *)g_ptr_array_index(job->deps, i))->url);
	g_free(text);
	text = joined(requires, "none", NULL);
	add_row(req, "Requires", text);
	if (m->resource->len > 0) {
		g_autoptr(GPtrArray) names = g_ptr_array_new_with_free_func(g_free);
		guint n = 0;

		/* name = URL; the resources of job->deps are in @m's order */
		for (i = 0; i < job->deps->len; i++) {
			Dep *d = g_ptr_array_index(job->deps, i);

			if (strcmp(d->kind, "resource") != 0 || n >= m->resource->len)
				continue;
			g_ptr_array_add(names, g_strdup_printf("%s = %s",
				((GsurfUserscriptResource *)g_ptr_array_index(m->resource, n++))->name,
				d->url));
		}
		g_free(text);
		text = joined(names, "", NULL);
		add_row(req, "Resources", text);
	}
	add_local_file_rows(job, req);
	add_row(req, "Runs at", m->run_at == GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START
		? "document-start" : m->run_at == GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE
		? "document-idle" : m->run_at == GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU
		? "context-menu (userscript-menu)" : "document-end");
	add_row(req, "From", job->source);

	/* 3. Keys, and waiting for the answer. A confirmation marks no rows,
	 * so the hint line names y, n, RET and q only. */
	gsurf_prompt_request_set_list_marks(req, FALSE);
	gsurf_prompt_request_add_list_key(req, "y", "yes", "install");
	gsurf_prompt_request_add_list_key(req, "n", "no", "cancel");
	g_signal_connect(req, "action", G_CALLBACK(on_confirm_action), job);
	g_signal_connect(req, "finished", G_CALLBACK(on_confirm_finished), job);
	job->request = g_object_ref(req);
	gsurf_prompt_read(job->window, req);
}

/* An update that brings nothing: no newer version, nothing missing. */
static gboolean
job_up_to_date(UsInstallJob *job)
{
	return job->update && job->old_path != NULL && !job->missing &&
		gsurf_userscript_version_compare(job->meta->version, job->old_version) <= 0;
}

/* Everything is downloaded: ask, or not. */
static void
job_ready(UsInstallJob *job)
{
	if (job_up_to_date(job)) {
		show(job->window, "%s is up to date (%s)", job->meta->name,
			job->old_version != NULL ? job->old_version : "?");
		job_end(job, TRUE);
		return;
	}
	if (!job->confirm || (job->update && job->old_path != NULL && job->news->len == 0)) {
		job_commit(job);
		return;
	}
	job_ask(job);
}

/* ================================================================== */
/* Downloading                                                         */
/* ================================================================== */

static void fetch_next(UsInstallJob *job);

static void
on_dep_fetched(GObject *source, GAsyncResult *result, gpointer user_data)
{
	UsInstallJob *job = user_data;
	Dep *d = g_ptr_array_index(job->deps, job->next);
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) data = gsurf_us_fetch_finish(result, NULL, &error);

	(void)source;
	if (data == NULL) {
		job_fail(job, "@%s %s: %s", d->kind, d->url, error->message);
		return;
	}
	/* Integrity (the fragment as written), and the overall cap. */
	if (!gsurf_userscript_sri_verify(d->written, data, &error)) {
		job_fail(job, "%s", error->message);
		return;
	}
	job->total += g_bytes_get_size(data);
	if (job->total > US_DOWNLOADS_MAX) {
		job_fail(job, "the downloads are larger than %d bytes together", US_DOWNLOADS_MAX);
		return;
	}
	d->data = g_bytes_ref(data);
	job->next++;
	fetch_next(job);
}

static void
fetch_next(UsInstallJob *job)
{
	Dep *d;

	if (job->next >= job->deps->len) {
		job_ready(job);
		return;
	}
	d = g_ptr_array_index(job->deps, job->next);
	gsurf_us_fetch_async(job->self, d->url, US_SCRIPT_MAX, job->cancellable, on_dep_fetched,
		job);
}

/* Whether the job's script is a file of the scripts directory (an update
 * from the file itself; `userscript-install` of one). */
static gboolean
in_scripts_dir(UsInstallJob *job)
{
	g_autofree gchar *path = g_filename_from_uri(job->source, NULL, NULL);
	g_autofree gchar *parent = path != NULL ? g_path_get_dirname(path) : NULL;
	g_autofree gchar *real = parent != NULL ? realpath(parent, NULL) : NULL;
	g_autofree gchar *dir = realpath(job->self->dir, NULL);

	return real != NULL && dir != NULL && strcmp(real, dir) == 0;
}

/* @written resolved against the script's URL, checked: https; http only
 * with an integrity fragment; file: only for a local script. A script of
 * the scripts directory (nothing is asked when it is updated) reaches the
 * files of that directory only, as when it is loaded; one that
 * `userscript-install FILE` takes from elsewhere may name any file, which
 * the prompt then shows. */
static gchar *
resolve_dep(UsInstallJob *job, const gchar *written, GError **error)
{
	g_autofree gchar *bare = NULL;
	g_autofree gchar *url = NULL;
	g_autoptr(GUri) parsed = NULL;
	const gchar *hash = strchr(written, '#');
	const gchar *scheme;
	gboolean local_script = g_str_has_prefix(job->source, "file:");

	bare = hash != NULL ? g_strndup(written, hash - written) : g_strdup(written);
	url = g_uri_resolve_relative(job->source, bare, G_URI_FLAGS_NONE, error);
	if (url == NULL)
		return NULL;
	parsed = g_uri_parse(url, G_URI_FLAGS_NONE, error);
	if (parsed == NULL)
		return NULL;
	scheme = g_uri_get_scheme(parsed);
	if (g_ascii_strcasecmp(scheme, "https") == 0)
		return g_steal_pointer(&url);
	/* http only with a hash the download will really be checked against
	 * (not any fragment containing "sha") */
	if (g_ascii_strcasecmp(scheme, "http") == 0 && hash != NULL &&
	    gsurf_userscript_sri_has_hash(written))
		return g_steal_pointer(&url);
	if (g_ascii_strcasecmp(scheme, "file") == 0 && local_script) {
		g_autofree gchar *real = NULL;

		if (!job->update && !in_scripts_dir(job))
			return g_steal_pointer(&url);
		real = gsurf_us_confined_path(job->self, url);
		if (real != NULL)
			return g_filename_to_uri(real, NULL, error);
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"%s: not a file in %s", url, job->self->dir);
		return NULL;
	}
	g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
		"%s: only https downloads (http with an integrity hash; file: for a local script)",
		url);
	return NULL;
}

static void
add_dep(UsInstallJob *job, const gchar *kind, const gchar *written, GError **error)
{
	gchar *url;
	Dep *d;

	if (error != NULL && *error != NULL)
		return;
	url = resolve_dep(job, written, error);
	if (url == NULL)
		return;
	d = g_new0(Dep, 1);
	d->kind = g_strdup(kind);
	d->written = g_strdup(written);
	d->url = url;
	g_ptr_array_add(job->deps, d);
}

static void
on_script_fetched(GObject *source, GAsyncResult *result, gpointer user_data)
{
	UsInstallJob *job = user_data;
	GsurfUserscriptsModule *self = job->self;
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) data = gsurf_us_fetch_finish(result, NULL, &error);
	const gchar *bytes;
	gsize size = 0;
	UsScript *installed;
	guint i;

	(void)source;
	if (data == NULL) {
		job_fail(job, "cannot download %s: %s", job->source, error->message);
		return;
	}

	/* 1. Text with a metadata block that names the script. */
	bytes = g_bytes_get_data(data, &size);
	if (bytes == NULL || !g_utf8_validate(bytes, (gssize)size, NULL) ||
	    memchr(bytes, '\0', size) != NULL) {
		job_fail(job, "%s is not a user script (not UTF-8 text)", job->source);
		return;
	}
	job->text = g_strndup(bytes, size);
	job->meta = gsurf_userscript_meta_parse(job->text, -1);
	if (!job->meta->has_block || job->meta->name == NULL) {
		job_fail(job, "%s is not a user script (no // ==UserScript== block with @name)",
			job->source);
		return;
	}
	job->id = gsurf_userscript_id_for(job->meta->namespace_, job->meta->name);
	if (job->expect_id != NULL && strcmp(job->expect_id, job->id) != 0) {
		job_fail(job, "the update of %s is a different script (%s); not installed",
			job->expect_id, job->id);
		return;
	}

	/* 2. The installed version, if any: an update. */
	installed = gsurf_us_find_script(self, job->id);
	if (installed != NULL && installed->managed) {
		job->old_path = g_strdup(installed->path);
		job->old_version = g_strdup(installed->meta->version);
		job->news = gsurf_userscript_meta_news(installed->meta, job->meta);
		job->missing = installed->problem != NULL;
	}

	/* 3. What it needs downloaded: nothing for an update that brings
	 *    nothing. */
	if (job_up_to_date(job)) {
		job_ready(job);
		return;
	}
	for (i = 0; i < job->meta->require->len; i++)
		add_dep(job, "require", g_ptr_array_index(job->meta->require, i), &error);
	for (i = 0; i < job->meta->resource->len; i++)
		add_dep(job, "resource",
			((GsurfUserscriptResource *)g_ptr_array_index(job->meta->resource, i))->url,
			&error);
	if (error != NULL) {
		job_fail(job, "%s", error->message);
		return;
	}
	fetch_next(job);
}

/* ================================================================== */
/* Entry points                                                        */
/* ================================================================== */

void
gsurf_us_install_cancel(GsurfUserscriptsModule *self)
{
	UsInstallJob *job = self->install;

	if (job == NULL)
		return;
	self->install = NULL;
	g_cancellable_cancel(job->cancellable);
	/* A job waiting for its answer ends here; one still downloading ends
	 * in its callback (cancelled). */
	if (job->request != NULL) {
		g_autoptr(GsurfPromptRequest) req = g_steal_pointer(&job->request);

		g_signal_handlers_disconnect_by_data(req, job);
		gsurf_prompt_request_cancel(req);
		job_end(job, FALSE);
	}
}

/* A URL, or a path made a file: URL. */
static gchar *
source_url(const gchar *source)
{
	g_autofree gchar *path = NULL;

	if (strstr(source, "://") != NULL || g_str_has_prefix(source, "file:"))
		return g_strdup(source);
	path = gsurf_resolve_path(source);
	return path != NULL ? g_filename_to_uri(path, NULL, NULL) : NULL;
}

static UsInstallJob *
job_new(GsurfUserscriptsModule *self, GsurfWindow *window, const gchar *source,
        gboolean confirm, GsurfControlInvocation *invocation)
{
	UsInstallJob *job = g_new0(UsInstallJob, 1);

	job->self = g_object_ref(self);
	job->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&job->window);
	job->source = source_url(source);
	job->confirm = confirm;
	job->invocation = invocation != NULL ? g_object_ref(invocation) : NULL;
	job->cancellable = g_cancellable_new();
	job->deps = g_ptr_array_new_with_free_func(dep_free);
	return job;
}

static void
job_start(UsInstallJob *job)
{
	GsurfUserscriptsModule *self = job->self;

	/* One at a time: a new one replaces one that waits. An install the
	 * user started also ends an update run in progress -- otherwise the
	 * run's next update would cancel this install in turn. */
	if (!job->update)
		gsurf_us_update_stop(self);
	gsurf_us_install_cancel(self);
	if (job->source == NULL) {
		job_fail(job, "not a URL or a file");
		return;
	}
	self->install = job;
	gsurf_us_fetch_async(self, job->source, US_SCRIPT_MAX, job->cancellable, on_script_fetched,
		job);
}

/*
 * gsurf_us_install:
 * @self: the module
 * @window: (nullable): where to ask
 * @source: a URL (http, https, file) or a path
 * @confirm: ask first (the minibuffer); %FALSE installs at once
 * @invocation: (nullable): a control call to answer
 *
 * Installs (or updates, when the same namespace + name is installed) the
 * script at @source.
 */
void
gsurf_us_install(GsurfUserscriptsModule *self, GsurfWindow *window, const gchar *source,
                 gboolean confirm, GsurfControlInvocation *invocation)
{
	job_start(job_new(self, window, source, confirm, invocation));
}

/* ------------------------------------------------------------------ */
/* Updates: one script after another                                   */
/* ------------------------------------------------------------------ */

typedef struct {
	GsurfWindow *window;
	GPtrArray   *ids;
	guint        next;
	gboolean     confirm;
	guint        failed;
	gboolean     stopped;   /* gsurf_us_update_stop(): no next update */
} UpdateRun;

static void
update_run_free(UpdateRun *run)
{
	if (run->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(run->window), (gpointer *)&run->window);
	g_ptr_array_unref(run->ids);
	g_free(run);
}

/* Where an update comes from: gsurf_userscript_update_source() (http(s)
 * @downloadURL / @updateURL only, else the file itself). */
static gchar *
update_source(UsScript *s)
{
	return gsurf_userscript_update_source(s->meta, s->path);
}

static void update_next(GsurfUserscriptsModule *self, UpdateRun *run);

static void
on_update_done(GsurfUserscriptsModule *self, gboolean ok, gpointer user_data)
{
	UpdateRun *run = user_data;

	if (!ok)
		run->failed++;
	update_next(self, run);
}

static void
update_next(GsurfUserscriptsModule *self, UpdateRun *run)
{
	/* Stopped (an install, another run, the module switched off): the
	 * job that just ended was the last. */
	if (run->stopped) {
		update_run_free(run);
		return;
	}
	while (run->next < run->ids->len) {
		const gchar *id = g_ptr_array_index(run->ids, run->next++);
		UsScript *s = gsurf_us_find_script(self, id);
		g_autofree gchar *source = NULL;
		UsInstallJob *job;

		if (s == NULL || s->legacy || !s->managed)
			continue;
		source = update_source(s);
		job = job_new(self, run->window, source, run->confirm, NULL);
		job->update = TRUE;
		job->expect_id = g_strdup(id);
		job->done = on_update_done;
		job->done_data = run;
		job_start(job);
		return;
	}
	if (run->ids->len > 1 && run->failed > 0)
		show(run->window, "Updated the user scripts; %u failed (see the log)", run->failed);
	else if (run->ids->len > 1)
		show(run->window, "Checked %u user scripts for updates", run->ids->len);
	if (self->update_run == run)
		self->update_run = NULL;
	update_run_free(run);
}

/*
 * gsurf_us_update_stop:
 * @self: the module
 *
 * Ends the userscripts-update run in progress, if any: the update being
 * fetched is cancelled and no further one starts.
 */
void
gsurf_us_update_stop(GsurfUserscriptsModule *self)
{
	UpdateRun *run = self->update_run;
	UsInstallJob *job = self->install;

	if (run == NULL)
		return;
	self->update_run = NULL;
	run->stopped = TRUE;
	/* the run's current job: its end frees the run (update_next()) */
	if (job != NULL && job->update && job->done_data == run)
		gsurf_us_install_cancel(self);
}

/*
 * gsurf_us_update:
 * @self: the module
 * @window: (nullable): where to ask
 * @id: (nullable): one script, or %NULL for every installed one
 * @confirm: ask when an update widens the grants, hosts or sites
 *
 * Re-downloads scripts from their update URL, one after another; one
 * whose version did not grow (and lacks nothing) is left alone.
 */
void
gsurf_us_update(GsurfUserscriptsModule *self, GsurfWindow *window, const gchar *id,
                gboolean confirm)
{
	UpdateRun *run;
	guint i;

	/* one run at a time: a new one replaces the old */
	gsurf_us_update_stop(self);
	run = g_new0(UpdateRun, 1);
	run->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&run->window);
	run->ids = g_ptr_array_new_with_free_func(g_free);
	run->confirm = confirm;
	for (i = 0; i < self->scripts->len; i++) {
		UsScript *s = g_ptr_array_index(self->scripts, i);

		if (s->managed && !s->legacy && (id == NULL || strcmp(id, s->id) == 0))
			g_ptr_array_add(run->ids, g_strdup(s->id));
	}
	if (run->ids->len == 0) {
		gsurf_prompt_message(window, id != NULL ? "No such user script"
			: "No user scripts to update");
		update_run_free(run);
		return;
	}
	self->update_run = run;
	update_next(self, run);
}
