/*
 * test-downloads.c - The downloads registry, list, persist file and methods
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless (no display, no WebKit): loads the real downloads.so into the
 * default module manager and drives it with fake #GsurfDownload objects
 * announced through gsurf_module_manager_add_download(), the way the
 * WebKit backends announce theirs. Covers:
 *   - #GsurfDownload's properties and notifications (what the module and
 *     the backends rely on), and cancel only touching a running one;
 *   - the options (defaults, YAML, a bad max_entries);
 *   - the registry: ids, state transitions, the list's labels and detail
 *     text (percentages, sizes in B/kB/MB, unknown totals, ~ for home);
 *   - echo-area messages with notify on and off (a test prompt provider);
 *   - the persist file: appended lines, 0600 / 0700, reload, max_entries
 *     trimming, malformed lines, persist off;
 *   - the list's x (cancel the running, forget the rest, the file
 *     rewritten) and RET (still downloading, file gone);
 *   - live refresh of an open list (at once on a state change, throttled
 *     to once a second on progress);
 *   - the commands registered and unregistered;
 *   - downloads.list and download.cancel on an in-process control server.
 */

#include <gsurf.h>
#include <control/gsurf-control.h>

#include <fcntl.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "test-util.h"

static gchar *tmp_root;
static gchar *home_dir;
static gchar *persist_path;
static GsurfModule *module;

/* ------------------------------------------------------------------ */
/* A prompt provider that keeps what it is shown                       */
/* ------------------------------------------------------------------ */

#define TEST_TYPE_PROMPT (test_prompt_get_type())
G_DECLARE_FINAL_TYPE(TestPrompt, test_prompt, TEST, PROMPT, GObject)

struct _TestPrompt
{
	GObject             parent_instance;
	GsurfPromptRequest *request;    /* the last read, left open */
	GPtrArray          *messages;   /* gchar* */
};

static void test_prompt_iface_init(GsurfPromptProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestPrompt, test_prompt, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_prompt_iface_init))

static gboolean
prompt_read(GsurfPromptProvider *p, GsurfWindow *window, GsurfPromptRequest *request)
{
	(void)window;
	g_set_object(&TEST_PROMPT(p)->request, request);
	return TRUE;
}

static gboolean
prompt_echo(GsurfPromptProvider *p, GsurfWindow *window, const gchar *sequence,
            GPtrArray *continuations)
{
	(void)p;
	(void)window;
	(void)sequence;
	(void)continuations;
	return TRUE;
}

static gboolean
prompt_message(GsurfPromptProvider *p, GsurfWindow *window, const gchar *text)
{
	(void)window;
	g_ptr_array_add(TEST_PROMPT(p)->messages, g_strdup(text));
	return TRUE;
}

static void
test_prompt_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->read = prompt_read;
	iface->echo = prompt_echo;
	iface->message = prompt_message;
}

static void
test_prompt_finalize(GObject *object)
{
	TestPrompt *self = TEST_PROMPT(object);

	g_clear_object(&self->request);
	g_ptr_array_unref(self->messages);
	G_OBJECT_CLASS(test_prompt_parent_class)->finalize(object);
}

static void
test_prompt_class_init(TestPromptClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_prompt_finalize;
}

static void
test_prompt_init(TestPrompt *self)
{
	self->messages = g_ptr_array_new_with_free_func(g_free);
}

static TestPrompt *prompt;

/* Whether the provider was told exactly @text. */
static gboolean
said(const gchar *text)
{
	guint i;

	for (i = 0; i < prompt->messages->len; i++)
		if (g_strcmp0(g_ptr_array_index(prompt->messages, i), text) == 0)
			return TRUE;
	return FALSE;
}

#define ASSERT_SAID(text) \
	G_STMT_START { \
		if (!said(text)) { \
			guint _i; \
			for (_i = 0; _i < prompt->messages->len; _i++) \
				g_printerr("  said: %s\n", (gchar *)g_ptr_array_index(prompt->messages, _i)); \
			g_error("never said '%s'", (text)); \
		} \
	} G_STMT_END

/* ------------------------------------------------------------------ */
/* Setup                                                               */
/* ------------------------------------------------------------------ */

static gchar *
module_so_path(const gchar *name)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = NULL;
	g_autofree gchar *base = g_strconcat(name, ".so", NULL);

	g_assert_nonnull(exe);
	dir = g_path_get_dirname(exe);
	return g_build_filename(dir, "modules", base, NULL);
}

/*
 * restart:
 * @yaml: the `modules.downloads` options (indented under it), or NULL
 * @keep_file: keep the persist file (a restart); else start empty
 *
 * Deactivates the module, configures it from @yaml, clears the echo
 * messages and the provider's request, and activates it again, as a
 * fresh gsurf would.
 */
static void
restart(const gchar *yaml, gboolean keep_file)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *text = g_strdup_printf("modules:\n  downloads:\n    enabled: true\n%s",
		yaml != NULL ? yaml : "");

	gsurf_module_deactivate(module);
	if (!keep_file)
		g_unlink(persist_path);
	g_assert_true(gsurf_config_load_from_data(config, text, -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(module, config);
	g_ptr_array_set_size(prompt->messages, 0);
	g_clear_object(&prompt->request);
	g_assert_true(gsurf_module_activate(module));
}

/* A fake download announced the way the backends announce theirs. */
static GsurfDownload *
announce(const gchar *uri, const gchar *name)
{
	GsurfDownload *d = gsurf_download_new(uri);
	g_autofree gchar *dest = g_build_filename(home_dir, "Downloads", name, NULL);

	gsurf_download_set_suggested_filename(d, name);
	gsurf_download_set_destination(d, dest);
	gsurf_module_manager_add_download(gsurf_module_manager_get_default(), d);
	return d;
}

/* The candidates the open list holds right now. */
static GPtrArray *
list_now(void)
{
	g_assert_nonnull(prompt->request);
	return gsurf_prompt_request_get_candidates(prompt->request, "");
}

static GsurfPromptCandidate *
candidate(GPtrArray *list, guint i)
{
	g_assert_cmpuint(i, <, list->len);
	return g_ptr_array_index(list, i);
}

/* The id (a candidate value) of the listed download named @label. */
static gchar *
id_of(const gchar *label)
{
	g_autoptr(GPtrArray) list = list_now();
	guint i;

	for (i = 0; i < list->len; i++)
		if (g_strcmp0(candidate(list, i)->label, label) == 0)
			return g_strdup(candidate(list, i)->value);
	g_error("'%s' is not listed", label);
	return NULL;
}

/* Open the downloads list through the command, as a key would. */
static void
open_list(void)
{
	g_autoptr(GError) error = NULL;

	g_clear_object(&prompt->request);
	g_assert_true(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		NULL, NULL, "downloads", &error));
	g_assert_no_error(error);
}

static gchar *
read_persist(void)
{
	gchar *text = NULL;

	if (!g_file_get_contents(persist_path, &text, NULL, NULL))
		return NULL;
	return text;
}

static guint
count_lines(const gchar *text)
{
	guint n = 0;
	const gchar *p;

	for (p = text; p != NULL && *p != '\0'; p++)
		if (*p == '\n')
			n++;
	return n;
}

/* ------------------------------------------------------------------ */
/* Control helpers                                                     */
/* ------------------------------------------------------------------ */

typedef struct {
	gboolean done;
	gchar   *line;
} Answer;

static void
on_dispatched(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Answer *a = user_data;

	a->line = gsurf_control_server_dispatch_finish(GSURF_CONTROL_SERVER(source), result);
	a->done = TRUE;
}

/* The parsed response of @method(@params) on @server. */
static JsonNode *
call(GsurfControlServer *server, const gchar *method, const gchar *params)
{
	g_autofree gchar *request = g_strdup_printf(
		"{\"jsonrpc\":\"2.0\",\"id\":1,\"method\":\"%s\"%s%s}", method,
		params != NULL ? ",\"params\":" : "", params != NULL ? params : "");
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autoptr(GError) error = NULL;
	Answer a = { FALSE, NULL };
	guint i;

	gsurf_control_server_dispatch(server, request, on_dispatched, &a);
	for (i = 0; i < 2000 && !a.done; i++)
		g_main_context_iteration(NULL, i > 10);
	g_assert_true(a.done);
	g_assert_true(json_parser_load_from_data(parser, a.line, -1, &error));
	g_assert_no_error(error);
	g_free(a.line);
	return json_node_copy(json_parser_get_root(parser));
}

/* The error code of a response, or 0. */
static gint64
error_code(JsonNode *response)
{
	JsonObject *o = json_node_get_object(response);

	if (!json_object_has_member(o, "error"))
		return 0;
	return json_object_get_int_member(json_object_get_object_member(o, "error"), "code");
}

/* ------------------------------------------------------------------ */
/* GsurfDownload                                                       */
/* ------------------------------------------------------------------ */

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	GHashTable *seen = user_data;
	const gchar *name = g_param_spec_get_name(pspec);

	(void)object;
	g_hash_table_insert(seen, g_strdup(name),
		GUINT_TO_POINTER(GPOINTER_TO_UINT(g_hash_table_lookup(seen, name)) + 1));
}

#define SEEN(name) GPOINTER_TO_UINT(g_hash_table_lookup(seen, (name)))

static void
test_object_notify(void)
{
	g_autoptr(GsurfDownload) d = gsurf_download_new("https://example.org/a.bin");
	g_autoptr(GHashTable) seen = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	GsurfDownloadState state = GSURF_DOWNLOAD_FINISHED;
	g_autofree gchar *uri = NULL;

	g_signal_connect(d, "notify", G_CALLBACK(count_notify), seen);

	/* 1. Every setter notifies its property, once per real change. */
	gsurf_download_set_destination(d, "/tmp/a.bin");
	gsurf_download_set_destination(d, "/tmp/a.bin");
	gsurf_download_set_suggested_filename(d, "a.bin");
	gsurf_download_set_total_bytes(d, 100);
	gsurf_download_set_received_bytes(d, 50);
	gsurf_download_set_received_bytes(d, 50);
	gsurf_download_set_progress(d, 0.5);
	gsurf_download_set_uri(d, "https://example.org/b.bin");
	g_assert_cmpuint(SEEN("destination"), ==, 1);
	g_assert_cmpuint(SEEN("suggested-filename"), ==, 1);
	g_assert_cmpuint(SEEN("total-bytes"), ==, 1);
	g_assert_cmpuint(SEEN("received-bytes"), ==, 1);
	g_assert_cmpuint(SEEN("progress"), ==, 1);
	g_assert_cmpuint(SEEN("uri"), ==, 1);

	/* 2. Properties read back; the state is a registered enum. */
	g_object_get(d, "uri", &uri, "state", &state, NULL);
	g_assert_cmpstr(uri, ==, "https://example.org/b.bin");
	g_assert_cmpint(state, ==, GSURF_DOWNLOAD_ACTIVE);
	g_assert_true(G_TYPE_IS_ENUM(GSURF_TYPE_DOWNLOAD_STATE));

	/* 3. cancel: a running download turns cancelled (notified); one
	 * that is over stays as it is. */
	gsurf_download_cancel(d);
	g_assert_cmpint(gsurf_download_get_state(d), ==, GSURF_DOWNLOAD_CANCELLED);
	g_assert_cmpuint(SEEN("state"), ==, 1);
	gsurf_download_set_state(d, GSURF_DOWNLOAD_FINISHED);
	gsurf_download_cancel(d);
	g_assert_cmpint(gsurf_download_get_state(d), ==, GSURF_DOWNLOAD_FINISHED);
	g_assert_cmpuint(SEEN("state"), ==, 2);
}

/* ------------------------------------------------------------------ */
/* Options                                                             */
/* ------------------------------------------------------------------ */

static void
test_options(void)
{
	g_autoptr(GsurfConfig) defaults = gsurf_config_new();
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	/* 1. The defaults. */
	g_assert_true(defaults->modules.downloads.persist);
	g_assert_true(defaults->modules.downloads.notify);
	g_assert_cmpint(defaults->modules.downloads.max_entries, ==, 200);
	g_assert_cmpstr(defaults->modules.downloads.dir, ==, "~/Downloads");

	/* 2. YAML. */
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  downloads:\n    persist: false\n    notify: false\n"
		"    max_entries: 7\n    dir: /tmp/dl\n", -1, &error));
	g_assert_no_error(error);
	g_assert_false(config->modules.downloads.persist);
	g_assert_false(config->modules.downloads.notify);
	g_assert_cmpint(config->modules.downloads.max_entries, ==, 7);
	g_assert_cmpstr(config->modules.downloads.dir, ==, "/tmp/dl");

	/* 3. A max_entries below 1 warns and keeps the default (the module
	 * still works: 3 downloads all stay). */
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*max_entries must be at least 1*");
	restart("    max_entries: 0\n    notify: false\n", FALSE);
	g_test_assert_expected_messages();
	g_object_unref(announce("https://example.org/1", "1.bin"));
	g_object_unref(announce("https://example.org/2", "2.bin"));
	g_object_unref(announce("https://example.org/3", "3.bin"));
	open_list();
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpuint(list->len, ==, 3);
	}
	restart(NULL, FALSE);
}

/* ------------------------------------------------------------------ */
/* The registry and the list's text                                    */
/* ------------------------------------------------------------------ */

static void
test_registry_text(void)
{
	g_autoptr(GsurfDownload) big = NULL;
	g_autoptr(GsurfDownload) small = NULL;
	g_autoptr(GsurfDownload) unknown = NULL;
	g_autoptr(GsurfDownload) other = NULL;

	restart(NULL, FALSE);

	/* 1. Three downloads: ids 1..3, the list newest first. */
	big = announce("https://example.org/big.iso", "big.iso");
	small = announce("https://example.org/small.txt", "small.txt");
	unknown = announce("https://example.org/stream", "stream.bin");
	gsurf_download_set_total_bytes(big, 7400000);
	gsurf_download_set_received_bytes(big, 3108000);
	gsurf_download_set_progress(big, 0.42);
	gsurf_download_set_total_bytes(small, 900);
	gsurf_download_set_received_bytes(small, 512);
	gsurf_download_set_received_bytes(unknown, 3100000);
	open_list();
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(prompt->request), ==, "Downloads");
	g_assert_true(gsurf_prompt_request_get_list_mode(prompt->request));
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpuint(list->len, ==, 3);
		g_assert_cmpstr(candidate(list, 0)->label, ==, "stream.bin");
		/* Ids count up for the whole process (never reused). */
		g_assert_cmpuint(g_ascii_strtoull(candidate(list, 0)->value, NULL, 10), ==,
			g_ascii_strtoull(candidate(list, 2)->value, NULL, 10) + 2);
		g_assert_cmpstr(candidate(list, 0)->detail, ==, "3.1 MB");
		g_assert_cmpstr(candidate(list, 1)->label, ==, "small.txt");
		g_assert_cmpstr(candidate(list, 1)->detail, ==, "56%  512/900 B");
		g_assert_cmpstr(candidate(list, 2)->label, ==, "big.iso");
		g_assert_cmpstr(candidate(list, 2)->detail, ==, "42%  3.1/7.4 MB");
	}

	/* 2. Over: done with the size and the home-abbreviated path; failed
	 * and cancelled say so. */
	gsurf_download_set_received_bytes(big, 7400000);
	gsurf_download_set_state(big, GSURF_DOWNLOAD_FINISHED);
	gsurf_download_set_state(small, GSURF_DOWNLOAD_FAILED);
	gsurf_download_cancel(unknown);
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpstr(candidate(list, 2)->detail, ==, "done  7.4 MB  ~/Downloads/big.iso");
		g_assert_cmpstr(candidate(list, 1)->detail, ==, "failed  512 B  ~/Downloads/small.txt");
		g_assert_cmpstr(candidate(list, 0)->detail, ==,
			"cancelled  3.1 MB  ~/Downloads/stream.bin");
	}

	/* 3. kB, and a name from the URI when nothing else is known. */
	/* (bytes set before it is announced: progress alone refreshes an
	 * open list at most once a second, see live-refresh) */
	other = gsurf_download_new("https://example.org/files/report%20v2.pdf");
	gsurf_download_set_total_bytes(other, 2048);
	gsurf_download_set_received_bytes(other, 1024);
	gsurf_module_manager_add_download(gsurf_module_manager_get_default(), other);
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpstr(candidate(list, 0)->label, ==, "report v2.pdf");
		g_assert_cmpstr(candidate(list, 0)->detail, ==, "50%  1.0/2.0 kB");
	}

	/* 4. The same object announced twice is one entry. */
	gsurf_module_manager_add_download(gsurf_module_manager_get_default(), other);
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpuint(list->len, ==, 4);
	}
	gsurf_download_cancel(other);
}

/* ------------------------------------------------------------------ */
/* Echo messages                                                       */
/* ------------------------------------------------------------------ */

static void
test_notify(void)
{
	g_autoptr(GsurfDownload) a = NULL;
	g_autoptr(GsurfDownload) b = NULL;
	g_autoptr(GsurfDownload) c = NULL;

	/* 1. On: start, finish, fail, cancel. */
	restart(NULL, FALSE);
	a = announce("https://example.org/a.zip", "a.zip");
	ASSERT_SAID("Downloading a.zip");
	gsurf_download_set_state(a, GSURF_DOWNLOAD_FINISHED);
	ASSERT_SAID("Downloaded a.zip → ~/Downloads/a.zip");
	b = announce("https://example.org/b.zip", "b.zip");
	gsurf_download_set_state(b, GSURF_DOWNLOAD_FAILED);
	ASSERT_SAID("Download failed: b.zip");
	c = announce("https://example.org/c.zip", "c.zip");
	gsurf_download_cancel(c);
	ASSERT_SAID("Download cancelled: c.zip");
	g_assert_cmpuint(prompt->messages->len, ==, 6);

	/* 2. Off: nothing. */
	restart("    notify: false\n", FALSE);
	g_clear_object(&a);
	a = announce("https://example.org/quiet.zip", "quiet.zip");
	gsurf_download_set_state(a, GSURF_DOWNLOAD_FINISHED);
	g_assert_cmpuint(prompt->messages->len, ==, 0);
}

/* ------------------------------------------------------------------ */
/* The persist file                                                    */
/* ------------------------------------------------------------------ */

static void
test_persist(void)
{
	g_autoptr(GsurfDownload) a = NULL;
	g_autoptr(GsurfDownload) b = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *dir = g_path_get_dirname(persist_path);
	g_autofree gchar *file_a = g_build_filename(home_dir, "Downloads", "kept.txt", NULL);
	GStatBuf st;
	guint i;

	restart("    notify: false\n", FALSE);

	/* 1. A running download is not written; an ended one is appended as
	 * EPOCH \t STATE \t DEST \t URI, the file 0600 in a 0700 dir. */
	a = announce("https://example.org/kept.txt", "kept.txt");
	g_assert_false(g_file_test(persist_path, G_FILE_TEST_EXISTS));
	gsurf_download_set_state(a, GSURF_DOWNLOAD_FINISHED);
	b = announce("https://example.org/tab\there", "broken.bin");
	gsurf_download_set_state(b, GSURF_DOWNLOAD_FAILED);
	text = read_persist();
	g_assert_nonnull(text);
	g_assert_cmpuint(count_lines(text), ==, 2);
	{
		g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
		g_auto(GStrv) f0 = g_strsplit(lines[0], "\t", -1);
		g_auto(GStrv) f1 = g_strsplit(lines[1], "\t", -1);
		gint64 epoch = 0;

		g_assert_cmpuint(g_strv_length(f0), ==, 4);
		g_assert_true(g_ascii_string_to_signed(f0[0], 10, 1, G_MAXINT64, &epoch, NULL));
		g_assert_cmpint(ABS(epoch - g_get_real_time() / G_USEC_PER_SEC), <, 60);
		g_assert_cmpstr(f0[1], ==, "finished");
		g_assert_cmpstr(f0[2], ==, file_a);
		g_assert_cmpstr(f0[3], ==, "https://example.org/kept.txt");
		/* A tab in a field is escaped, so the line keeps 4 fields. */
		g_assert_cmpuint(g_strv_length(f1), ==, 4);
		g_assert_cmpstr(f1[1], ==, "failed");
		g_assert_cmpstr(f1[3], ==, "https://example.org/tab\\there");
	}
	g_assert_cmpint(g_stat(persist_path, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0600);
	g_assert_cmpint(g_stat(dir, &st), ==, 0);
	g_assert_cmpint(st.st_mode & 0777, ==, 0700);

	/* 2. A restart reloads them (the file still on disk gives its size). */
	{
		g_autofree gchar *downloads = g_path_get_dirname(file_a);

		g_assert_cmpint(g_mkdir_with_parents(downloads, 0700), ==, 0);
	}
	g_assert_true(g_file_set_contents(file_a, "hello world", -1, NULL));
	restart("    notify: false\n", TRUE);
	open_list();
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpuint(list->len, ==, 2);
		g_assert_cmpstr(candidate(list, 0)->label, ==, "broken.bin");
		g_assert_true(g_str_has_prefix(candidate(list, 0)->detail, "failed"));
		g_assert_cmpstr(candidate(list, 1)->label, ==, "kept.txt");
		g_assert_cmpstr(candidate(list, 1)->detail, ==, "done  11 B  ~/Downloads/kept.txt");
	}

	/* 3. max_entries: the oldest go, from the list and the file. */
	restart("    notify: false\n    max_entries: 3\n", FALSE);
	for (i = 0; i < 5; i++) {
		g_autofree gchar *name = g_strdup_printf("n%u.bin", i);
		g_autofree gchar *uri = g_strdup_printf("https://example.org/%s", name);
		g_autoptr(GsurfDownload) d = announce(uri, name);

		gsurf_download_set_state(d, GSURF_DOWNLOAD_FINISHED);
	}
	g_clear_pointer(&text, g_free);
	text = read_persist();
	g_assert_cmpuint(count_lines(text), ==, 3);
	g_assert_null(strstr(text, "n1.bin"));
	g_assert_nonnull(strstr(text, "n2.bin"));
	g_assert_nonnull(strstr(text, "n4.bin"));
	open_list();
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpuint(list->len, ==, 3);
		g_assert_cmpstr(candidate(list, 0)->label, ==, "n4.bin");
		g_assert_cmpstr(candidate(list, 2)->label, ==, "n2.bin");
	}

	/* 4. Reloading more lines than max_entries trims and rewrites; a
	 * malformed line is skipped with a warning. */
	g_assert_true(g_file_set_contents(persist_path,
		"1\tfinished\t/x/1\thttps://e/1\n"
		"garbage\n"
		"2\tactive\t/x/2\thttps://e/2\n"
		"3\tcancelled\t/x/3\thttps://e/3\n"
		"4\tfailed\t\thttps://e/4\n"
		"5\tfinished\t/x/5\thttps://e/5\n", -1, NULL));
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*skipped 2 malformed lines*");
	restart("    notify: false\n    max_entries: 2\n", TRUE);
	g_test_assert_expected_messages();
	g_clear_pointer(&text, g_free);
	text = read_persist();
	g_assert_cmpstr(text, ==, "4\tfailed\t\thttps://e/4\n5\tfinished\t/x/5\thttps://e/5\n");

	/* 5. persist off: nothing written, nothing read. */
	restart("    notify: false\n    persist: false\n", FALSE);
	g_clear_object(&a);
	a = announce("https://example.org/off.bin", "off.bin");
	gsurf_download_set_state(a, GSURF_DOWNLOAD_FINISHED);
	g_assert_false(g_file_test(persist_path, G_FILE_TEST_EXISTS));
}

/* Another gsurf shares the persist file: what it appended stays when this
 * one forgets or trims downloads of its own. */
static void
test_persist_shared(void)
{
	static const gchar *theirs = "7\tfinished\t/x/theirs\thttps://e/theirs\n";
	g_autofree gchar *text = NULL;
	guint i;
	gint fd;

	/* 1. Reloaded lines plus one the other appends afterwards. */
	restart(NULL, FALSE);
	g_assert_true(gsurf_private_write(persist_path,
		"5\tfinished\t/x/mine\thttps://e/mine\n"
		"6\tfinished\t/x/kept\thttps://e/kept\n", -1, NULL));
	restart("    notify: false\n    max_entries: 3\n", TRUE);
	fd = g_open(persist_path, O_WRONLY | O_APPEND, 0600);
	g_assert_cmpint(fd, >=, 0);
	g_assert_cmpint(write(fd, theirs, strlen(theirs)), ==, (gssize)strlen(theirs));
	close(fd);

	/* 2. x on one: its line goes, no other. */
	open_list();
	{
		g_autofree gchar *id = id_of("mine");
		const gchar *const marked[] = { id, NULL };

		gsurf_prompt_request_act(prompt->request, "kill", marked);
	}
	gsurf_prompt_request_cancel(prompt->request);
	text = read_persist();
	g_assert_cmpstr(text, ==, "6\tfinished\t/x/kept\thttps://e/kept\n"
		"7\tfinished\t/x/theirs\thttps://e/theirs\n");

	/* 3. Trimming: "kept" goes after three more, "theirs" stays. */
	for (i = 0; i < 3; i++) {
		g_autofree gchar *name = g_strdup_printf("n%u.bin", i);
		g_autofree gchar *uri = g_strdup_printf("https://example.org/%s", name);
		g_autoptr(GsurfDownload) d = announce(uri, name);

		gsurf_download_set_state(d, GSURF_DOWNLOAD_FINISHED);
	}
	g_free(text);
	text = read_persist();
	g_assert_null(strstr(text, "/x/kept"));
	g_assert_nonnull(strstr(text, theirs));
	g_assert_cmpuint(count_lines(text), ==, 4);
}

/* ------------------------------------------------------------------ */
/* The list's keys: x and RET                                          */
/* ------------------------------------------------------------------ */

static void
test_list_actions(void)
{
	g_autoptr(GsurfDownload) done = NULL;
	g_autoptr(GsurfDownload) running = NULL;
	g_autoptr(GsurfDownload) kept = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *id_done = NULL;
	g_autofree gchar *id_kept = NULL;
	g_autofree gchar *id_running = NULL;

	restart(NULL, FALSE);
	done = announce("https://example.org/done.bin", "done.bin");        /* id 1 */
	gsurf_download_set_state(done, GSURF_DOWNLOAD_FINISHED);
	kept = announce("https://example.org/kept.bin", "kept.bin");        /* id 2 */
	gsurf_download_set_state(kept, GSURF_DOWNLOAD_FINISHED);
	running = announce("https://example.org/running.bin", "running.bin"); /* id 3 */
	text = read_persist();
	g_assert_cmpuint(count_lines(text), ==, 2);
	open_list();
	id_done = id_of("done.bin");
	id_kept = id_of("kept.bin");
	id_running = id_of("running.bin");

	/* 1. RET on a running one: still downloading (the list closes). */
	g_ptr_array_set_size(prompt->messages, 0);
	gsurf_prompt_request_finish(prompt->request, id_running);
	ASSERT_SAID("running.bin is still downloading");

	/* 2. RET on a finished one whose file is gone. */
	open_list();
	gsurf_prompt_request_finish(prompt->request, id_done);
	{
		g_autofree gchar *path = g_build_filename(home_dir, "Downloads", "done.bin", NULL);
		g_autofree gchar *expect = g_strdup_printf("File is gone: %s", path);

		ASSERT_SAID(expect);
	}

	/* 3. x on 3 (running) and 1 (finished): 3 is cancelled, 1 forgotten
	 * and dropped from the file; the list shows what is left. */
	open_list();
	{
		const gchar *const marked[] = { id_running, id_done, NULL };
		g_autoptr(GPtrArray) list = NULL;

		gsurf_prompt_request_act(prompt->request, "kill", marked);
		g_assert_cmpint(gsurf_download_get_state(running), ==, GSURF_DOWNLOAD_CANCELLED);
		ASSERT_SAID("Cancelled 1, forgot 1");
		list = list_now();
		g_assert_cmpuint(list->len, ==, 2);
		g_assert_cmpstr(candidate(list, 0)->label, ==, "running.bin");
		g_assert_true(g_str_has_prefix(candidate(list, 0)->detail, "cancelled"));
		g_assert_cmpstr(candidate(list, 1)->label, ==, "kept.bin");
	}
	g_clear_pointer(&text, g_free);
	text = read_persist();
	g_assert_null(strstr(text, "done.bin"));
	g_assert_nonnull(strstr(text, "kept.bin"));
	g_assert_nonnull(strstr(text, "running.bin"));   /* cancelled: appended */
	g_assert_cmpuint(count_lines(text), ==, 2);

	/* 4. Other actions are not ours. */
	{
		const gchar *const marked[] = { id_kept, NULL };
		g_autoptr(GPtrArray) list = NULL;

		gsurf_prompt_request_act(prompt->request, "frobnicate", marked);
		list = list_now();
		g_assert_cmpuint(list->len, ==, 2);
	}
	gsurf_prompt_request_cancel(prompt->request);
}

/* ------------------------------------------------------------------ */
/* Live refresh                                                        */
/* ------------------------------------------------------------------ */

static gboolean
detail_is(const gchar *expect)
{
	g_autoptr(GPtrArray) list = list_now();

	return g_strcmp0(candidate(list, 0)->detail, expect) == 0;
}

static void
test_live_refresh(void)
{
	g_autoptr(GsurfDownload) d = NULL;
	gint64 start;

	restart("    notify: false\n", FALSE);
	d = announce("https://example.org/live.bin", "live.bin");
	gsurf_download_set_total_bytes(d, 1000);
	open_list();
	g_assert_true(detail_is("0%  0.0/1.0 kB"));

	/* 1. Progress right after opening: throttled, then shown within a
	 * second or so. */
	gsurf_download_set_received_bytes(d, 500);
	g_assert_true(detail_is("0%  0.0/1.0 kB"));
	start = g_get_monotonic_time();
	while (!detail_is("50%  0.5/1.0 kB") && g_get_monotonic_time() - start < 3 * G_USEC_PER_SEC)
		g_main_context_iteration(NULL, TRUE);
	g_assert_true(detail_is("50%  0.5/1.0 kB"));
	g_assert_cmpint(g_get_monotonic_time() - start, >, G_USEC_PER_SEC / 2);

	/* 2. A state change shows at once. */
	gsurf_download_set_received_bytes(d, 1000);
	gsurf_download_set_state(d, GSURF_DOWNLOAD_FINISHED);
	g_assert_true(detail_is("done  1.0 kB  ~/Downloads/live.bin"));

	/* 3. A new download shows at once too. */
	g_clear_object(&d);
	d = announce("https://example.org/new.bin", "new.bin");
	{
		g_autoptr(GPtrArray) list = list_now();

		g_assert_cmpstr(candidate(list, 0)->label, ==, "new.bin");
	}

	/* 4. A closed list is no longer refreshed (nor kept). */
	gsurf_prompt_request_cancel(prompt->request);
	gsurf_download_cancel(d);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

static void
test_commands(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GPtrArray) commands = NULL;
	gboolean described = FALSE;
	guint i;

	/* 1. Registered while active, with descriptions. */
	restart(NULL, FALSE);
	g_assert_true(gsurf_module_manager_has_command(mgr, "downloads"));
	g_assert_true(gsurf_module_manager_has_command(mgr, "downloads-open-dir"));
	commands = gsurf_module_manager_list_commands(mgr);
	for (i = 0; i < commands->len; i++) {
		GsurfKeybindHelp *h = g_ptr_array_index(commands, i);

		if (g_strcmp0(gsurf_keybind_help_get_key(h), "downloads") == 0)
			described = g_str_has_prefix(gsurf_keybind_help_get_description(h),
				"List the downloads");
	}
	g_assert_true(described);

	/* 2. An empty registry says so instead of an empty list. */
	open_list();
	g_assert_null(prompt->request);
	ASSERT_SAID("No downloads");

	/* 3. Gone while inactive; back after. */
	gsurf_module_deactivate(module);
	g_assert_false(gsurf_module_manager_has_command(mgr, "downloads"));
	g_assert_false(gsurf_module_manager_has_command(mgr, "downloads-open-dir"));
	g_assert_true(gsurf_module_activate(module));
	g_assert_true(gsurf_module_manager_has_command(mgr, "downloads"));
}

/* ------------------------------------------------------------------ */
/* The control methods                                                 */
/* ------------------------------------------------------------------ */

static void
test_control(void)
{
	g_autoptr(GsurfControlServer) server = gsurf_control_server_new(NULL);
	g_autoptr(GsurfDownload) a = NULL;
	g_autoptr(GsurfDownload) b = NULL;
	g_autoptr(JsonNode) response = NULL;
	g_autofree gchar *cancel_a = NULL;
	g_autofree gchar *cancel_b = NULL;
	gint64 id_a, id_b;
	JsonArray *array;
	JsonObject *o;

	restart("    notify: false\n", FALSE);
	gsurf_control_server_refresh_providers(server);
	g_assert_true(gsurf_control_server_has_method(server, "downloads.list"));
	g_assert_true(gsurf_control_server_has_method(server, "download.cancel"));

	a = announce("https://example.org/a.tar", "a.tar");
	gsurf_download_set_total_bytes(a, 4000);
	gsurf_download_set_received_bytes(a, 1000);
	gsurf_download_set_progress(a, 0.25);
	b = gsurf_download_new("https://example.org/b");
	gsurf_module_manager_add_download(gsurf_module_manager_get_default(), b);

	/* 1. downloads.list: oldest first, every member typed. */
	response = call(server, "downloads.list", NULL);
	g_assert_cmpint(error_code(response), ==, 0);
	array = json_object_get_array_member(json_node_get_object(response), "result");
	g_assert_cmpuint(json_array_get_length(array), ==, 2);
	o = json_array_get_object_element(array, 0);
	id_a = json_object_get_int_member(o, "id");
	g_assert_cmpint(id_a, >=, 1);
	g_assert_cmpstr(json_object_get_string_member(o, "uri"), ==, "https://example.org/a.tar");
	g_assert_true(g_str_has_suffix(json_object_get_string_member(o, "destination"),
		"/Downloads/a.tar"));
	g_assert_cmpstr(json_object_get_string_member(o, "filename"), ==, "a.tar");
	g_assert_cmpstr(json_object_get_string_member(o, "state"), ==, "active");
	g_assert_cmpfloat_with_epsilon(json_object_get_double_member(o, "progress"), 0.25, 1e-9);
	g_assert_cmpint(json_object_get_int_member(o, "received"), ==, 1000);
	g_assert_cmpint(json_object_get_int_member(o, "total"), ==, 4000);
	g_assert_cmpint(ABS(json_object_get_int_member(o, "started") -
		g_get_real_time() / G_USEC_PER_SEC), <, 60);
	o = json_array_get_object_element(array, 1);
	id_b = json_object_get_int_member(o, "id");
	g_assert_cmpint(id_b, ==, id_a + 1);
	cancel_a = g_strdup_printf("{\"id\":%" G_GINT64_FORMAT "}", id_a);
	cancel_b = g_strdup_printf("{\"id\":%" G_GINT64_FORMAT "}", id_b);
	g_assert_true(json_node_is_null(json_object_get_member(o, "destination")));
	g_assert_cmpstr(json_object_get_string_member(o, "filename"), ==, "b");
	g_clear_pointer(&response, json_node_unref);

	/* 2. download.cancel: the running one is cancelled and returned. */
	response = call(server, "download.cancel", cancel_a);
	g_assert_cmpint(error_code(response), ==, 0);
	o = json_object_get_object_member(json_node_get_object(response), "result");
	g_assert_cmpstr(json_object_get_string_member(o, "state"), ==, "cancelled");
	g_assert_cmpint(gsurf_download_get_state(a), ==, GSURF_DOWNLOAD_CANCELLED);
	g_clear_pointer(&response, json_node_unref);

	/* 3. Errors: not active any more, unknown, bad params. */
	response = call(server, "download.cancel", cancel_a);
	g_assert_cmpint(error_code(response), !=, 0);
	g_assert_nonnull(strstr(json_object_get_string_member(json_object_get_object_member(
		json_node_get_object(response), "error"), "message"), "not active (cancelled)"));
	g_clear_pointer(&response, json_node_unref);
	response = call(server, "download.cancel", "{\"id\":99999}");
	g_assert_cmpint(gsurf_control_error_from_code((gint)error_code(response)), ==,
		GSURF_CONTROL_ERROR_NOT_FOUND);
	g_clear_pointer(&response, json_node_unref);
	response = call(server, "download.cancel", "{\"id\":\"1\"}");
	g_assert_cmpint(gsurf_control_error_from_code((gint)error_code(response)), ==,
		GSURF_CONTROL_ERROR_INVALID_PARAMS);
	g_clear_pointer(&response, json_node_unref);
	response = call(server, "download.cancel", NULL);
	g_assert_cmpint(error_code(response), !=, 0);
	g_clear_pointer(&response, json_node_unref);

	/* 4. Cancel is allowed in kiosk mode (it only stops a transfer). */
	gsurf_config_get_default()->kiosk = TRUE;
	response = call(server, "download.cancel", cancel_b);
	g_assert_cmpint(error_code(response), ==, 0);
	g_clear_pointer(&response, json_node_unref);
	gsurf_config_get_default()->kiosk = FALSE;

	/* 5. Gone with the module. */
	gsurf_module_deactivate(module);
	gsurf_control_server_refresh_providers(server);
	g_assert_false(gsurf_control_server_has_method(server, "downloads.list"));
	g_assert_true(gsurf_module_activate(module));

	/* 3b. max_entries: 1, a newer download running: cancelling the older
	 *     trims its entry away in the notify; the answer still describes
	 *     it (#544: it was built from the freed entry). */
	{
		g_autoptr(GsurfDownload) old = NULL;
		g_autoptr(GsurfDownload) newer = NULL;
		g_autoptr(JsonNode) trimmed = NULL;
		g_autofree gchar *cancel_old = NULL;
		gint64 id_old;

		restart("    notify: false\n    max_entries: 1\n", FALSE);
		gsurf_control_server_refresh_providers(server);
		old = announce("https://example.org/old.bin", "old.bin");
		newer = announce("https://example.org/newer.bin", "newer.bin");
		trimmed = call(server, "downloads.list", NULL);
		array = json_object_get_array_member(json_node_get_object(trimmed), "result");
		id_old = json_object_get_int_member(json_array_get_object_element(array, 0), "id");
		g_clear_pointer(&trimmed, json_node_unref);
		cancel_old = g_strdup_printf("{\"id\":%" G_GINT64_FORMAT "}", id_old);
		trimmed = call(server, "download.cancel", cancel_old);
		g_assert_cmpint(error_code(trimmed), ==, 0);
		o = json_object_get_object_member(json_node_get_object(trimmed), "result");
		g_assert_cmpint(json_object_get_int_member(o, "id"), ==, id_old);
		g_assert_cmpstr(json_object_get_string_member(o, "state"), ==, "cancelled");
		gsurf_download_cancel(newer);
	}
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *so = NULL;
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GError) error = NULL;
	GsurfModuleManager *mgr;
	int ret;

	/* Before anything asks GLib for them: a private home and data dir. */
	tmp_root = g_dir_make_tmp("gsurf-downloads-XXXXXX", NULL);
	g_assert_nonnull(tmp_root);
	home_dir = g_build_filename(tmp_root, "home", NULL);
	g_assert_cmpint(g_mkdir_with_parents(home_dir, 0700), ==, 0);
	g_setenv("HOME", home_dir, TRUE);
	{
		g_autofree gchar *data = g_build_filename(tmp_root, "data", NULL);

		g_setenv("XDG_DATA_HOME", data, TRUE);
		persist_path = g_build_filename(data, "gsurf", "downloads", NULL);
	}
	g_setenv("XDG_RUNTIME_DIR", tmp_root, TRUE);

	g_test_init(&argc, &argv, NULL);

	/* The real module, in the default manager the backends announce to;
	 * the test prompt provider sees every read and message. */
	so = module_so_path("downloads");
	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_printerr("downloads.so not built: %s\n", so);
		return 77;
	}
	config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  downloads:\n    enabled: true\n", -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(config);
	mgr = gsurf_module_manager_get_default();
	gsurf_module_manager_set_config(mgr, config);
	module = gsurf_module_manager_load_module(mgr, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(module);
	gsurf_module_manager_activate_all(mgr);
	g_assert_true(gsurf_module_is_active(module));
	prompt = g_object_new(TEST_TYPE_PROMPT, NULL);
	gsurf_prompt_set_provider(G_OBJECT(prompt));

	g_test_add_func("/gsurf/downloads/object-notify", test_object_notify);
	g_test_add_func("/gsurf/downloads/options", test_options);
	g_test_add_func("/gsurf/downloads/registry-text", test_registry_text);
	g_test_add_func("/gsurf/downloads/notify", test_notify);
	g_test_add_func("/gsurf/downloads/persist", test_persist);
	g_test_add_func("/gsurf/downloads/persist-shared", test_persist_shared);
	g_test_add_func("/gsurf/downloads/list-actions", test_list_actions);
	g_test_add_func("/gsurf/downloads/live-refresh", test_live_refresh);
	g_test_add_func("/gsurf/downloads/commands", test_commands);
	g_test_add_func("/gsurf/downloads/control", test_control);
	ret = g_test_run();

	gsurf_module_deactivate(module);
	gsurf_prompt_set_provider(NULL);
	g_clear_object(&prompt);
	gsurf_config_set_default(NULL);
	gsurf_test_rmtree(tmp_root);
	g_free(tmp_root);
	g_free(home_dir);
	g_free(persist_path);
	return ret;
}
