/*
 * test-history.c - The history module: records, reading, commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Headless (no window, no display, no network): the real history.so
 * loaded into a module manager, temporary XDG storage, a model-only view
 * and an embedder prompt provider that keeps the requests it is shown.
 *
 *   - records: "URI TAB TITLE TAB EPOCH", sanitising, a sane epoch,
 *     private storage, every storage failure reported;
 *   - the shared reader (gsurf_commands_parse_history_line(),
 *     gsurf_commands_read_history()): legacy 1- and 2-field lines,
 *     corrupt and partial lines skipped;
 *   - options: exclude, max_entries, reconfigure, logging off;
 *   - the commands: registered on activate, gone on deactivate; the
 *     history prompt's candidates (newest first, one per URI, relative
 *     times); RET loading here or in a new tab; history-list deleting
 *     the marked pages with an atomic, 0600 rewrite.
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "core/gsurf-commands.h"

/* ================================================================== */
/* A model-only view                                                   */
/* ================================================================== */

/* A model-only view supplies hostile page titles without a web process
 * and records what it is asked to load. */
typedef struct { GsurfView parent; } TestHistoryView;
typedef struct { GsurfViewClass parent; } TestHistoryViewClass;
G_DEFINE_TYPE(TestHistoryView, test_history_view, GSURF_TYPE_VIEW)

static gchar *last_loaded = NULL;   /* the last URI a test view loaded */
static gchar *last_new_tab = NULL;  /* the last URI opened in a "new tab" */

/* What a test view reports as its title: hostile by default; a test may
 * point it elsewhere (the title a page gets after its commit). */
#define HOSTILE_TITLE "café\nforged\rrecord\tfield\033[31m"
static const gchar *view_title = HOSTILE_TITLE;

static const gchar *
test_history_title(GsurfView *view)
{
	(void)view;
	return view_title;
}

static void
test_history_load_uri(GsurfView *view, const gchar *uri)
{
	(void)view;
	g_free(last_loaded);
	last_loaded = g_strdup(uri);
}

static void
test_history_view_class_init(TestHistoryViewClass *klass)
{
	GSURF_VIEW_CLASS(klass)->get_title = test_history_title;
	GSURF_VIEW_CLASS(klass)->load_uri = test_history_load_uri;
}

static void
test_history_view_init(TestHistoryView *self)
{
	(void)self;
}

/* A host's new-view handler: records the URI and says it opened it. */
static gboolean
on_new_view_requested(GsurfView *view, const gchar *uri, gboolean background, gpointer data)
{
	(void)view;
	(void)background;
	(void)data;
	g_free(last_new_tab);
	last_new_tab = g_strdup(uri);
	return TRUE;
}

/* ================================================================== */
/* An embedder prompt provider that keeps what it is shown             */
/* ================================================================== */

#define TEST_TYPE_HISTORY_PROVIDER (test_history_provider_get_type())
G_DECLARE_FINAL_TYPE(TestHistoryProvider, test_history_provider, TEST, HISTORY_PROVIDER, GObject)

struct _TestHistoryProvider {
	GObject             parent_instance;
	GsurfPromptRequest *request;   /* the last request read */
	gchar              *message;   /* the last message */
};

static void test_history_provider_iface_init(GsurfPromptProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestHistoryProvider, test_history_provider, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_history_provider_iface_init))

static gboolean
provider_read(GsurfPromptProvider *p, GsurfWindow *window, GsurfPromptRequest *request)
{
	TestHistoryProvider *self = TEST_HISTORY_PROVIDER(p);

	(void)window;
	g_set_object(&self->request, request);
	return TRUE;
}

static gboolean
provider_message(GsurfPromptProvider *p, GsurfWindow *window, const gchar *text)
{
	TestHistoryProvider *self = TEST_HISTORY_PROVIDER(p);

	(void)window;
	g_free(self->message);
	self->message = g_strdup(text);
	return TRUE;
}

static void
test_history_provider_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->read = provider_read;
	iface->message = provider_message;
}

static void
test_history_provider_finalize(GObject *object)
{
	TestHistoryProvider *self = TEST_HISTORY_PROVIDER(object);

	g_clear_object(&self->request);
	g_free(self->message);
	G_OBJECT_CLASS(test_history_provider_parent_class)->finalize(object);
}

static void
test_history_provider_class_init(TestHistoryProviderClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_history_provider_finalize;
}

static void
test_history_provider_init(TestHistoryProvider *self)
{
	(void)self;
}

/* ================================================================== */
/* The fixture                                                         */
/* ================================================================== */

typedef struct {
	GsurfModuleManager *manager;
	GsurfModule *module; /* borrowed from manager */
	gchar *dir;
	gchar *file;
	gchar *custom;
	TestHistoryProvider *provider;
} HistoryFixture;

/* Every test starts with an absent XDG history directory. Configure must
 * remain side-effect free, and navigation must create storage on demand. */
static void
history_setup(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", &error);
	g_autofree gchar *exe_dir = NULL;
	g_autofree gchar *so = NULL;

	(void)data;
	g_assert_no_error(error);
	exe_dir = g_path_get_dirname(exe);
	so = g_build_filename(exe_dir, "modules", "history.so", NULL);
	fixture->dir = g_build_filename(g_get_user_data_dir(), "gsurf", NULL);
	fixture->file = g_build_filename(fixture->dir, "history", NULL);
	fixture->custom = g_build_filename(g_get_user_data_dir(), "custom-history", NULL);
	g_assert_false(g_file_test(fixture->dir, G_FILE_TEST_EXISTS));
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  history: {enabled: true}\n", -1, &error));
	g_assert_no_error(error);
	fixture->manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(fixture->manager, config);
	fixture->module = gsurf_module_manager_load_module(fixture->manager, so, &error);
	g_assert_no_error(error);
	g_assert_nonnull(fixture->module);
	gsurf_module_manager_activate_all(fixture->manager);
	fixture->provider = g_object_new(TEST_TYPE_HISTORY_PROVIDER, NULL);
	gsurf_prompt_set_provider(G_OBJECT(fixture->provider));
	g_clear_pointer(&last_loaded, g_free);
	g_clear_pointer(&last_new_tab, g_free);
}

/* Remove only this test's known files; unexpected contents fail cleanup. */
static void
history_teardown(HistoryFixture *fixture, gconstpointer data)
{
	(void)data;
	gsurf_prompt_set_provider(NULL);
	g_clear_object(&fixture->provider);
	g_clear_object(&fixture->manager);
	if (g_file_test(fixture->file, G_FILE_TEST_EXISTS))
		g_assert_cmpint(g_unlink(fixture->file), ==, 0);
	if (g_file_test(fixture->custom, G_FILE_TEST_EXISTS))
		g_assert_cmpint(g_unlink(fixture->custom), ==, 0);
	if (g_file_test(fixture->dir, G_FILE_TEST_EXISTS))
		g_assert_cmpint(g_rmdir(fixture->dir), ==, 0);
	g_free(fixture->dir);
	g_free(fixture->file);
	g_free(fixture->custom);
}

/* Compare the complete log, including separators and the final newline,
 * after checking that every line ends in a third field, the visit time,
 * between @before and @after (seconds since the epoch), and removing it
 * (the time is not known in advance). */
static void
assert_history(const gchar *file, const gchar *expected, gint64 before, gint64 after)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GString) stripped = g_string_new(NULL);
	g_autofree gchar *contents = NULL;
	g_auto(GStrv) lines = NULL;
	guint i;

	g_assert_true(g_file_get_contents(file, &contents, NULL, &error));
	g_assert_no_error(error);
	g_assert_true(g_str_has_suffix(contents, "\n"));
	lines = g_strsplit(contents, "\n", -1);
	for (i = 0; lines[i] != NULL && *lines[i] != '\0'; i++) {
		gchar *tab = strrchr(lines[i], '\t');
		guint64 epoch = 0;

		g_assert_nonnull(tab);
		g_assert_true(g_ascii_string_to_unsigned(tab + 1, 10, 0, G_MAXINT64, &epoch, NULL));
		g_assert_cmpint((gint64)epoch, >=, before);
		g_assert_cmpint((gint64)epoch, <=, after);
		/* Field 2 (maybe empty) is always there: two tabs per record. */
		*tab = '\0';
		g_assert_nonnull(strchr(lines[i], '\t'));
		g_string_append_printf(stripped, "%s\n", lines[i]);
	}
	g_assert_cmpstr(stripped->str, ==, expected);
}

/* Compare a file's bytes exactly. */
static void
assert_file(const gchar *file, const gchar *expected)
{
	g_autofree gchar *contents = NULL;

	g_assert_true(g_file_get_contents(file, &contents, NULL, NULL));
	g_assert_cmpstr(contents, ==, expected);
}

/* Seconds since the epoch, now. */
static gint64
now_s(void)
{
	return g_get_real_time() / G_USEC_PER_SEC;
}

/* Point the loaded module at the fixture's custom file with @yaml_extra
 * (more `modules.history:` keys, in flow style, or "") on top. */
static void
use_custom(HistoryFixture *fixture, const gchar *yaml_extra)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autofree gchar *yaml = g_strdup_printf(
		"modules:\n  history: {file: '%s'%s%s}\n", fixture->custom,
		*yaml_extra != '\0' ? ", " : "", yaml_extra);

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(fixture->module, config);
}

/* Run @command on the default module manager (where the module registers
 * its commands) for @view. */
static gboolean
run(GsurfView *view, const gchar *command, GError **error)
{
	return gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		NULL, view, command, error);
}

/* The candidate at @index of the request's fixed list. */
static const GsurfPromptCandidate *
nth_candidate(GPtrArray *candidates, guint index)
{
	g_assert_cmpuint(index, <, candidates->len);
	return g_ptr_array_index(candidates, index);
}

static void
history_records(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	GStatBuf st;

	gint64 before = now_s();

	(void)data;
	g_assert_false(g_file_test(fixture->dir, G_FILE_TEST_EXISTS));
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view,
		"https://example.test/a\n\r\t\001\177?q=café%20");
	/* Written once the page has loaded (and has its title). */
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://second.test");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "ABOUT:blank");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "DaTa:text/plain,secret");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, NULL);
	assert_history(fixture->file,
		"https://example.test/a%0A%0D%09%01%7F?q=café%20\tcafé forged record field [31m\n"
		"https://second.test\t\n", before, now_s());
	g_assert_cmpint(g_stat(fixture->dir, &st), ==, 0);
	g_assert_cmpuint(st.st_mode & 0077, ==, 0);
	g_assert_cmpint(g_stat(fixture->file, &st), ==, 0);
	g_assert_cmpuint(st.st_mode & 0077, ==, 0);
}

/* Updating one option must not send subsequent visits to another file. */
static void
history_reconfigure(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfConfig) update = gsurf_config_new();
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autofree gchar *yaml = g_strdup_printf(
		"modules:\n  history:\n    file: '%s'\n", fixture->custom);

	(void)data;
	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(fixture->module, config);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://first.test");
	/* The update is a later document of the same configuration: the
	 * documents merge key by key, so `file` stays. */
	g_assert_true(gsurf_config_load_from_data(update, yaml, -1, &error));
	g_assert_no_error(error);
	g_assert_true(gsurf_config_load_from_data(update,
		"modules:\n  history: {log_titles: false}\n", -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(fixture->module, update);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://second.test");
	assert_history(fixture->custom, "https://first.test\t\nhttps://second.test\t\n",
		0, now_s());
	g_assert_false(g_file_test(fixture->file, G_FILE_TEST_EXISTS));
}

/* A failed directory creation is observable and a later visit can recover. */
static void
history_directory_failure(HistoryFixture *fixture, gconstpointer data)
{
	(void)data;
	g_assert_true(g_file_set_contents(fixture->dir, "blocker", -1, NULL));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*history: cannot create*");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://lost.test");
	g_test_assert_expected_messages();
	g_assert_cmpint(g_unlink(fixture->dir), ==, 0);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://recovered.test");
	assert_history(fixture->file, "https://recovered.test\t\n", 0, now_s());
}

/* A directory at the log path must produce an append error, not success. */
static void
history_open_failure(HistoryFixture *fixture, gconstpointer data)
{
	(void)data;
	g_assert_cmpint(g_mkdir_with_parents(fixture->file, 0700), ==, 0);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*history: cannot append*");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://lost.test");
	g_test_assert_expected_messages();
	g_assert_cmpint(g_rmdir(fixture->file), ==, 0);
}

/* /dev/full accepts opens but fails writes, exercising the error path
 * after stream creation. Only the private test path is a new symlink. */
static void
history_write_failure(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GFile) file = g_file_new_for_path(fixture->file);

	(void)data;
	if (!g_file_test("/dev/full", G_FILE_TEST_EXISTS)) {
		g_test_skip("/dev/full unavailable");
		return;
	}
	g_assert_cmpint(g_mkdir(fixture->dir, 0700), ==, 0);
	g_assert_true(g_file_make_symbolic_link(file, "/dev/full", NULL, &error));
	g_assert_no_error(error);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*history: cannot save*");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://lost.test");
	g_test_assert_expected_messages();
	g_assert_cmpint(g_unlink(fixture->file), ==, 0);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://recovered.test");
	assert_history(fixture->file, "https://recovered.test\t\n", 0, now_s());
}

/* An empty destination disables writes without creating a directory. */
static void
history_disabled_file(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) config = gsurf_config_new();

	(void)data;
	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  history: {file: ''}\n", -1, &error));
	g_assert_no_error(error);
	gsurf_module_configure(fixture->module, config);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://private.test");
	g_assert_false(g_file_test(fixture->dir, G_FILE_TEST_EXISTS));
}

/* ================================================================== */
/* Reading records                                                     */
/* ================================================================== */

/* Every record the writer makes parses back: URI, title and epoch, with
 * an empty title kept as a field so the epoch stays field 3. */
static void
history_epoch_roundtrip(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autofree gchar *contents = NULL;
	g_auto(GStrv) lines = NULL;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *title = NULL;
	gint64 epoch = -1;
	gint64 before = now_s();

	(void)data;
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://titled.test/");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://untitled.test/");
	g_assert_true(g_file_get_contents(fixture->file, &contents, NULL, NULL));
	lines = g_strsplit(contents, "\n", -1);
	g_assert_cmpuint(g_strv_length(lines), ==, 3);

	g_assert_true(gsurf_commands_parse_history_line(lines[0], -1, &uri, &title, &epoch));
	g_assert_cmpstr(uri, ==, "https://titled.test/");
	g_assert_cmpstr(title, ==, "café forged record field [31m");
	g_assert_cmpint(epoch, >=, before);
	g_assert_cmpint(epoch, <=, now_s());
	g_clear_pointer(&uri, g_free);
	g_clear_pointer(&title, g_free);

	g_assert_true(gsurf_commands_parse_history_line(lines[1], -1, &uri, &title, &epoch));
	g_assert_cmpstr(uri, ==, "https://untitled.test/");
	g_assert_null(title);
	g_assert_cmpint(epoch, >=, before);
}

/* The parser: the formats before 0.9.0 still read; corrupt and partial
 * lines are refused without output. */
static void
history_parse_lines(void)
{
	static const struct {
		const gchar *line;
		gssize       length;
		gboolean     ok;
		const gchar *uri;
		const gchar *title;
		gint64       epoch;
	} cases[] = {
		/* Legacy: URI only, URI and title. */
		{ "https://a.test/",                    -1, TRUE,  "https://a.test/", NULL,      0 },
		{ "https://a.test/\tA title",           -1, TRUE,  "https://a.test/", "A title", 0 },
		{ "https://a.test/\t",                  -1, TRUE,  "https://a.test/", NULL,      0 },
		/* Since 0.9.0: three fields, the title maybe empty. */
		{ "https://a.test/\tA\t1700000000",     -1, TRUE,  "https://a.test/", "A",       1700000000 },
		{ "https://a.test/\t\t1700000000",      -1, TRUE,  "https://a.test/", NULL,      1700000000 },
		{ "https://a.test/\tA\t0",              -1, TRUE,  "https://a.test/", "A",       0 },
		/* A CRLF file's carriage return is not part of the record. */
		{ "https://a.test/\tA\t17\r",           -1, TRUE,  "https://a.test/", "A",       17 },
		/* Corrupt: blank, no URI, too many fields, a bad or cut epoch. */
		{ "",                                   -1, FALSE, NULL, NULL, 0 },
		{ "\r",                                 -1, FALSE, NULL, NULL, 0 },
		{ "\tA\t1700000000",                    -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\tA\t17\textra",      -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\tA\t",               -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\tA\tsoon",           -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\tA\t-5",             -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\tA\t+5",             -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\tA\t99999999999999999999", -1, FALSE, NULL, NULL, 0 },
		/* Not UTF-8, or a nul byte inside the record. */
		{ "https://a.test/\t\xff\xfe\t17",      -1, FALSE, NULL, NULL, 0 },
		{ "https://a.test/\0\tA\t17", sizeof "https://a.test/\0\tA\t17" - 1, FALSE, NULL, NULL, 0 },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *uri = NULL;
		g_autofree gchar *title = NULL;
		gint64 epoch = -1;  /* cleared to 0 even when the line is refused */
		gboolean ok;

		g_test_message("case %u: %s", i, cases[i].line);
		ok = gsurf_commands_parse_history_line(cases[i].line, cases[i].length,
			&uri, &title, &epoch);
		g_assert_cmpint(ok, ==, cases[i].ok);
		g_assert_cmpstr(uri, ==, cases[i].uri);
		g_assert_cmpstr(title, ==, cases[i].title);
		g_assert_cmpint(epoch, ==, cases[i].epoch);
	}
	/* Every output is optional. */
	g_assert_true(gsurf_commands_parse_history_line("https://a.test/\tA\t1", -1,
		NULL, NULL, NULL));
	g_assert_false(gsurf_commands_parse_history_line(NULL, -1, NULL, NULL, NULL));
}

/* The core reader find-file uses: the epoch never leaks into the title
 * (before 0.9.0 the title was "everything after the first tab"), legacy
 * lines still read, corrupt ones (a nul byte included) are skipped and
 * hide nothing after them. */
static void
history_core_reader(HistoryFixture *fixture, gconstpointer data)
{
	static const gchar log[] =
		"https://legacy.test/\n"
		"https://titled.test/\tOld title\n"
		"https://new.test/\tNew\t1700000000\n"
		"garbage\twith\ttoo\tmany\n"
		"https://cut.test/\tCut\t17000\0\n"
		"https://titled.test/\tNew title\t1700000100\n"
		"https://untitled.test/\t\t1700000200\n";
	g_autoptr(GPtrArray) all = NULL;
	const GsurfPromptCandidate *c;

	(void)data;
	g_assert_true(g_file_set_contents(fixture->custom, log, sizeof log - 1, NULL));
	all = gsurf_commands_read_history(fixture->custom, 100);
	g_assert_cmpuint(all->len, ==, 4);
	c = nth_candidate(all, 0);
	g_assert_cmpstr(c->label, ==, "https://untitled.test/");
	g_assert_cmpstr(c->value, ==, "https://untitled.test/");
	c = nth_candidate(all, 1);
	g_assert_cmpstr(c->label, ==, "New title");
	g_assert_cmpstr(c->detail, ==, "https://titled.test/");
	c = nth_candidate(all, 2);
	g_assert_cmpstr(c->label, ==, "New");
	c = nth_candidate(all, 3);
	g_assert_cmpstr(c->label, ==, "https://legacy.test/");
}

/* ================================================================== */
/* Options                                                             */
/* ================================================================== */

/* exclude: a matching URI is never logged (no storage is created for
 * it); a pattern that does not compile is reported and skipped, the
 * good ones still apply; a reconfigure without exclude logs again. */
static void
history_exclude(HistoryFixture *fixture, gconstpointer data)
{
	(void)data;
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*history: invalid exclude pattern '(unclosed'*");
	use_custom(fixture, "exclude: ['^https://bank\\.test/', '[?&]token=', '(unclosed']");
	g_test_assert_expected_messages();

	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://bank.test/login");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL,
		"https://shop.test/reset?user=a&token=s3cret");
	g_assert_false(g_file_test(fixture->custom, G_FILE_TEST_EXISTS));

	/* Unanchored: only the patterns decide. */
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL,
		"https://notbank.test/?q=https://bank.test/");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL,
		"https://shop.test/?tokens=1");
	assert_history(fixture->custom,
		"https://notbank.test/?q=https://bank.test/\t\nhttps://shop.test/?tokens=1\t\n",
		0, now_s());

	use_custom(fixture, "");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://bank.test/login");
	assert_history(fixture->custom,
		"https://notbank.test/?q=https://bank.test/\t\nhttps://shop.test/?tokens=1\t\n"
		"https://bank.test/login\t\n", 0, now_s());
}

/* config->ephemeral: a private browser logs no visit and creates no
 * storage, with the default file or one of its own, whether the module was
 * configured with it or the running config was switched; an earlier log is
 * left as it is, and a visit made before the switch is still written. */
static void
history_ephemeral(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	gint64 before = now_s();

	(void)data;
	/* 1. Configured private. */
	config->modules.history.enabled = TRUE;
	config->ephemeral = TRUE;
	gsurf_module_configure(fixture->module, config);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://private.test/");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://private.test/2");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_false(g_file_test(fixture->dir, G_FILE_TEST_EXISTS));
	GSURF_CONFIG_SET_STRING(config->modules.history.file, fixture->custom);
	gsurf_module_configure(fixture->module, config);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://private.test/");
	g_assert_false(g_file_test(fixture->custom, G_FILE_TEST_EXISTS));

	/* 2. Not private: logged; then the running config is switched while
	 *    a visit waits for its title. */
	config->ephemeral = FALSE;
	gsurf_module_configure(fixture->module, config);
	gsurf_config_set_default(config);
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://a.test/");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://waiting.test/");
	config->ephemeral = TRUE;
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, NULL, "https://private.test/");
	gsurf_module_deactivate(fixture->module);
	gsurf_config_set_default(NULL);
	assert_history(fixture->custom, "https://a.test/\t\nhttps://waiting.test/\t\n",
		before, now_s());
}

/* Five pages visited in order a..e, then a again (the newest). */
static const gchar five_pages[] =
	"https://a.test/\tA\t1700000001\n"
	"https://b.test/\tB\t1700000002\n"
	"https://c.test/\tC\t1700000003\n"
	"https://d.test/\tD\t1700000004\n"
	"https://e.test/\tE\t1700000005\n"
	"https://a.test/\tA again\t1700000006\n";

/* The labels of the open history prompt, comma separated. */
static gchar *
prompt_labels(HistoryFixture *fixture)
{
	g_autoptr(GPtrArray) candidates = NULL;
	g_autoptr(GString) out = g_string_new(NULL);
	guint i;

	g_assert_nonnull(fixture->provider->request);
	candidates = gsurf_prompt_request_get_candidates(fixture->provider->request, NULL);
	for (i = 0; i < candidates->len; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? "," : "",
			nth_candidate(candidates, i)->label);
	return g_string_free(g_steal_pointer(&out), FALSE);
}

/* max_entries caps the newest records read (before de-duplication);
 * 0 reads every one. */
static void
history_max_entries(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *labels = NULL;

	(void)data;
	g_assert_true(g_file_set_contents(fixture->custom, five_pages, -1, NULL));

	/* The default (10000) reads all six records: five pages. */
	use_custom(fixture, "");
	g_assert_true(run(view, "history", &error));
	g_assert_no_error(error);
	labels = prompt_labels(fixture);
	g_assert_cmpstr(labels, ==, "A again,E,D,C,B");
	g_clear_pointer(&labels, g_free);

	/* 3: the newest three records (a, e, d). */
	use_custom(fixture, "max_entries: 3");
	g_assert_true(run(view, "history", &error));
	labels = prompt_labels(fixture);
	g_assert_cmpstr(labels, ==, "A again,E,D");
	g_clear_pointer(&labels, g_free);

	/* 0: no cap. */
	use_custom(fixture, "max_entries: 0");
	g_assert_true(run(view, "history", &error));
	labels = prompt_labels(fixture);
	g_assert_cmpstr(labels, ==, "A again,E,D,C,B");
}

/* ================================================================== */
/* The commands                                                        */
/* ================================================================== */

/* activate registers history, history-new-tab and history-list with
 * descriptions; deactivate removes them; activating again restores them. */
static void
history_commands_registered(HistoryFixture *fixture, gconstpointer data)
{
	static const gchar *const names[] = { "history", "history-new-tab", "history-list", NULL };
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GPtrArray) listed = NULL;
	guint i, j, found = 0;

	(void)data;
	for (i = 0; names[i] != NULL; i++) {
		g_assert_true(gsurf_module_manager_has_command(mgr, names[i]));
		g_assert_nonnull(gsurf_module_manager_get_command_description(mgr, names[i]));
	}
	/* M-x lists them, as commands that take no arguments. */
	listed = gsurf_module_manager_list_commands(mgr);
	for (i = 0; i < listed->len; i++) {
		const GsurfKeybindHelp *row = g_ptr_array_index(listed, i);

		for (j = 0; names[j] != NULL; j++) {
			if (g_strcmp0(row->key, names[j]) == 0) {
				g_assert_cmpstr(row->action, ==, "command");
				g_assert_cmpstr(row->source, !=, "takes-args");
				found++;
			}
		}
	}
	g_assert_cmpuint(found, ==, 3);

	gsurf_module_deactivate(fixture->module);
	for (i = 0; names[i] != NULL; i++)
		g_assert_false(gsurf_module_manager_has_command(mgr, names[i]));
	g_assert_true(gsurf_module_activate(fixture->module));
	for (i = 0; names[i] != NULL; i++)
		g_assert_true(gsurf_module_manager_has_command(mgr, names[i]));
}

/* The history prompt: "History: ", newest first, one candidate per URI
 * (its newest visit), the title (else the URI) as label, the URI and how
 * long ago as detail; corrupt lines skipped. RET loads the page here. */
static void
history_prompt_candidates(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) candidates = NULL;
	g_autoptr(GDateTime) old = g_date_time_new_from_unix_local(1000000000);
	g_autofree gchar *old_date = g_date_time_format(old, "%Y-%m-%d");
	g_autofree gchar *log = NULL;
	g_autofree gchar *want = NULL;
	gint64 now = now_s();
	GsurfPromptRequest *req;
	const GsurfPromptCandidate *c;

	(void)data;
	log = g_strdup_printf(
		"https://legacy.test/\n"                                  /* 1 field */
		"https://old.test/\tOld\t1000000000\n"                    /* a date */
		"https://days.test/\tDays\t%" G_GINT64_FORMAT "\n"
		"https://dup.test/\tDup (first visit)\t%" G_GINT64_FORMAT "\n"
		"https://hours.test/\tHours\t%" G_GINT64_FORMAT "\n"
		"not\ta\tvalid\trecord\n"                                 /* corrupt */
		"https://cut.test/\tCut\t\n"                              /* partial */
		"https://minutes.test/\t\t%" G_GINT64_FORMAT "\n"         /* no title */
		"https://dup.test/\tDup (newest visit)\t%" G_GINT64_FORMAT "\n"
		"https://titled.test/\tLegacy title\n",                   /* 2 fields */
		now - 2 * 86400 - 30, now - 30 * 86400, now - 3 * 3600 - 30, now - 5 * 60 - 10,
		now - 5);
	use_custom(fixture, "");
	g_assert_true(g_file_set_contents(fixture->custom, log, -1, NULL));

	g_assert_true(run(view, "history", &error));
	g_assert_no_error(error);
	req = fixture->provider->request;
	g_assert_nonnull(req);
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(req), ==, "History: ");
	g_assert_false(gsurf_prompt_request_get_list_mode(req));
	g_assert_true(gsurf_prompt_request_get_require_match(req));
	g_assert_false(gsurf_prompt_request_has_completer(req));

	candidates = gsurf_prompt_request_get_candidates(req, NULL);
	g_assert_cmpuint(candidates->len, ==, 7);
	c = nth_candidate(candidates, 0);
	g_assert_cmpstr(c->label, ==, "Legacy title");
	g_assert_cmpstr(c->detail, ==, "https://titled.test/");
	g_assert_cmpstr(c->value, ==, "https://titled.test/");
	c = nth_candidate(candidates, 1);
	g_assert_cmpstr(c->label, ==, "Dup (newest visit)");
	g_assert_cmpstr(c->detail, ==, "https://dup.test/  just now");
	c = nth_candidate(candidates, 2);
	g_assert_cmpstr(c->label, ==, "https://minutes.test/");
	g_assert_cmpstr(c->detail, ==, "https://minutes.test/  5m ago");
	c = nth_candidate(candidates, 3);
	g_assert_cmpstr(c->label, ==, "Hours");
	g_assert_cmpstr(c->detail, ==, "https://hours.test/  3h ago");
	c = nth_candidate(candidates, 4);
	g_assert_cmpstr(c->label, ==, "Days");
	g_assert_cmpstr(c->detail, ==, "https://days.test/  2d ago");
	c = nth_candidate(candidates, 5);
	want = g_strdup_printf("https://old.test/  %s", old_date);
	g_assert_cmpstr(c->label, ==, "Old");
	g_assert_cmpstr(c->detail, ==, want);
	c = nth_candidate(candidates, 6);
	g_assert_cmpstr(c->label, ==, "https://legacy.test/");
	g_assert_cmpstr(c->detail, ==, "https://legacy.test/");

	/* Search goes through the label and the detail (the URI). */
	{
		g_autoptr(GArray) hits = gsurf_prompt_filter(candidates, "hours");

		g_assert_cmpuint(hits->len, ==, 1);
		g_assert_cmpuint(g_array_index(hits, guint, 0), ==, 3);
	}

	/* RET: load in this view, no new tab. */
	gsurf_prompt_request_finish(req, "https://hours.test/");
	g_assert_cmpstr(last_loaded, ==, "https://hours.test/");
	g_assert_null(last_new_tab);
}

/* history-new-tab opens the choice through the host's new-view handler;
 * a host without one refuses the command up front. */
static void
history_prompt_new_tab(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	GsurfPromptRequest *req;

	(void)data;
	g_assert_true(g_file_set_contents(fixture->custom, five_pages, -1, NULL));
	use_custom(fixture, "");

	g_assert_false(run(view, "history-new-tab", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_assert_null(fixture->provider->request);
	g_clear_error(&error);

	g_signal_connect(view, "new-view-requested", G_CALLBACK(on_new_view_requested), NULL);
	g_assert_true(run(view, "history-new-tab", &error));
	g_assert_no_error(error);
	req = fixture->provider->request;
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(req), ==, "History (new tab): ");
	gsurf_prompt_request_finish(req, "https://c.test/");
	g_assert_cmpstr(last_new_tab, ==, "https://c.test/");
	g_assert_null(last_loaded);
}

/* No view, logging off, or nothing logged yet. */
static void
history_prompt_edges(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfConfig) off = gsurf_config_new();

	(void)data;
	/* A missing file is an empty history: a message, no prompt. */
	use_custom(fixture, "");
	g_assert_true(run(view, "history", &error));
	g_assert_no_error(error);
	g_assert_null(fixture->provider->request);
	g_assert_cmpstr(fixture->provider->message, ==, "No history yet");

	/* A history file that is a directory: reported with its path. */
	g_assert_cmpint(g_mkdir(fixture->custom, 0700), ==, 0);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*history: cannot read*custom-history*");
	g_assert_false(run(view, "history-list", &error));
	g_test_assert_expected_messages();
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_FAILED);
	g_clear_error(&error);
	g_assert_cmpint(g_rmdir(fixture->custom), ==, 0);

	/* No view to open in. */
	g_assert_false(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		NULL, NULL, "history", &error));
	g_assert_nonnull(error);
	g_clear_error(&error);

	/* file: "" — logging is off, so is searching. */
	g_assert_true(gsurf_config_load_from_data(off, "modules:\n  history: {file: ''}\n", -1, NULL));
	gsurf_module_configure(fixture->module, off);
	g_assert_false(run(view, "history", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED);
	g_assert_null(fixture->provider->request);
}

/* history-list: a list-mode request; x on the marked pages deletes every
 * record of them, keeps every other line byte for byte (corrupt ones
 * too), replaces the file by rename (a new inode) with mode 0600 even
 * when it was readable by others, and refreshes the list. */
static void
history_list_delete(HistoryFixture *fixture, gconstpointer data)
{
	static const gchar log[] =
		"https://a.test/\tA\t1700000001\n"
		"https://keep.test/\n"
		"broken\tline\twith\tfour\n"
		"https://b.test/\tB\t1700000002\n"
		"https://a.test/\tA again\t1700000003\n"
		"https://c.test/\tC\t1700000004\n";
	static const gchar want[] =
		"https://keep.test/\n"
		"broken\tline\twith\tfour\n"
		"https://c.test/\tC\t1700000004\n";
	static const gchar *const marked[] = { "https://a.test/", "https://b.test/", NULL };
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) left = NULL;
	g_autofree gchar *labels = NULL;
	GsurfPromptRequest *req;
	GStatBuf before, after;

	(void)data;
	use_custom(fixture, "");
	g_assert_true(g_file_set_contents(fixture->custom, log, -1, NULL));
	g_assert_cmpint(g_chmod(fixture->custom, 0644), ==, 0);
	g_assert_cmpint(g_stat(fixture->custom, &before), ==, 0);

	g_assert_true(run(view, "history-list", &error));
	g_assert_no_error(error);
	req = fixture->provider->request;
	g_assert_true(gsurf_prompt_request_get_list_mode(req));
	labels = prompt_labels(fixture);
	g_assert_cmpstr(labels, ==, "C,A again,B,https://keep.test/");
	g_clear_pointer(&labels, g_free);

	/* Some other action is not ours; nothing changes. */
	gsurf_prompt_request_act(req, "frobnicate", marked);
	assert_file(fixture->custom, log);

	/* x: delete a and b (both of a's records). */
	gsurf_prompt_request_act(req, "kill", marked);
	assert_file(fixture->custom, want);
	g_assert_cmpint(g_stat(fixture->custom, &after), ==, 0);
	g_assert_cmpuint(after.st_mode & 0777, ==, 0600);
	g_assert_true(after.st_ino != before.st_ino);
	g_assert_cmpstr(fixture->provider->message, ==, "Deleted 2 pages (3 records) from the history");

	/* The list shows what is left; the request stays open for more. */
	labels = prompt_labels(fixture);
	g_assert_cmpstr(labels, ==, "C,https://keep.test/");
	g_assert_false(gsurf_prompt_request_is_finished(req));

	/* Deleting a page no longer there leaves the file alone. */
	g_assert_cmpint(g_stat(fixture->custom, &before), ==, 0);
	gsurf_prompt_request_act(req, "kill", marked);
	g_assert_cmpint(g_stat(fixture->custom, &after), ==, 0);
	g_assert_true(after.st_ino == before.st_ino);
	assert_file(fixture->custom, want);

	/* RET in the list opens the page here. */
	gsurf_prompt_request_finish(req, "https://c.test/");
	g_assert_cmpstr(last_loaded, ==, "https://c.test/");
	left = gsurf_commands_read_history(fixture->custom, 10);
	g_assert_cmpuint(left->len, ==, 2);
}

/* A rewrite that cannot happen (the directory is read-only) is reported
 * with the path and leaves the log as it was. */
static void
history_list_delete_failure(HistoryFixture *fixture, gconstpointer data)
{
	static const gchar *const marked[] = { "https://a.test/", NULL };
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *sub = g_build_filename(fixture->dir, "ro", NULL);
	g_autofree gchar *file = g_build_filename(sub, "history", NULL);
	g_autofree gchar *yaml = g_strdup_printf("modules:\n  history: {file: '%s'}\n", file);
	g_autoptr(GsurfConfig) config = gsurf_config_new();

	(void)data;
	if (geteuid() == 0) {
		g_test_skip("root ignores directory permissions");
		return;
	}
	g_assert_cmpint(g_mkdir_with_parents(sub, 0700), ==, 0);
	g_assert_true(g_file_set_contents(file, five_pages, -1, NULL));
	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, NULL));
	gsurf_module_configure(fixture->module, config);
	g_assert_cmpint(g_chmod(sub, 0500), ==, 0);

	g_assert_true(run(view, "history-list", &error));
	g_assert_no_error(error);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*history: cannot rewrite*ro/history*");
	gsurf_prompt_request_act(fixture->provider->request, "kill", marked);
	g_test_assert_expected_messages();
	g_assert_true(g_str_has_prefix(fixture->provider->message, "history-list: cannot rewrite"));

	g_assert_cmpint(g_chmod(sub, 0700), ==, 0);
	assert_file(file, five_pages);
	g_assert_cmpint(g_unlink(file), ==, 0);
	g_assert_cmpint(g_rmdir(sub), ==, 0);
}



/* ================================================================== */
/* Titles arrive after the commit (0.9.0)                              */
/* ================================================================== */

/* The file's records parsed as "uri|title;" pairs, for compact checks. */
static gchar *
records_of(const gchar *path)
{
	g_autofree gchar *contents = NULL;
	g_auto(GStrv) lines = NULL;
	GString *out = g_string_new(NULL);
	guint i;

	if (!g_file_get_contents(path, &contents, NULL, NULL))
		return g_string_free(out, FALSE);
	lines = g_strsplit(contents, "\n", -1);
	for (i = 0; lines[i] != NULL; i++) {
		g_autofree gchar *uri = NULL;
		g_autofree gchar *title = NULL;
		gint64 epoch = 0;

		if (gsurf_commands_parse_history_line(lines[i], -1, &uri, &title, &epoch))
			g_string_append_printf(out, "%s|%s;", uri, title != NULL ? title : "");
	}
	return g_string_free(out, FALSE);
}

/* At commit a view still reports the previous page's title; the record
 * waits and takes the title the page has when it finishes loading. */
static void
history_title_after_commit(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autofree gchar *got = NULL;

	(void)data;
	view_title = "The previous page";
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://new.test/");
	/* Nothing written yet: no stale title in the log. */
	g_assert_false(g_file_test(fixture->file, G_FILE_TEST_EXISTS));
	view_title = "The new page";
	gsurf_view_emit_title_changed(view, "The new page");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_COMMITTED);
	g_assert_false(g_file_test(fixture->file, G_FILE_TEST_EXISTS));
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://new.test/|The new page;");
	/* Written once: a second FINISHED adds nothing. */
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_clear_pointer(&got, g_free);
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://new.test/|The new page;");
	view_title = HOSTILE_TITLE;
}

/* A GSourceFunc that ends @data's main loop run. */
static gboolean
quit_loop(gpointer data)
{
	g_main_loop_quit(data);
	return G_SOURCE_REMOVE;
}

/* WebKit's order: the load finishes, then the title is announced. The
 * record waits a moment past load-finished and takes that title; with
 * no title at all it is written after the short grace period. */
static void
history_title_after_finish(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GsurfView) untitled = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	g_autofree gchar *got = NULL;
	guint i;

	(void)data;
	view_title = "";
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://late.test/");
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_assert_false(g_file_test(fixture->file, G_FILE_TEST_EXISTS));
	view_title = "Late title";
	gsurf_view_emit_title_changed(view, "Late title");
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://late.test/|Late title;");

	/* No title ever: written after the grace period (2 s), untitled. */
	view_title = "";
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, untitled, "https://none.test/");
	gsurf_view_emit_load_changed(untitled, GSURF_LOAD_FINISHED);
	for (i = 0; i < 60; i++) {
		g_clear_pointer(&got, g_free);
		got = records_of(fixture->file);
		if (strstr(got, "none.test") != NULL)
			break;
		g_timeout_add(100, quit_loop, loop);
		g_main_loop_run(loop);
	}
	g_assert_cmpstr(got, ==, "https://late.test/|Late title;https://none.test/|;");
	view_title = HOSTILE_TITLE;
}

/* A view navigating again before its load finished writes the waiting
 * visit first, with the title it announced, in visit order. */
static void
history_flush_on_next_navigation(HistoryFixture *fixture, gconstpointer data)
{
	g_autoptr(GsurfView) view = g_object_new(test_history_view_get_type(), NULL);
	g_autofree gchar *got = NULL;

	(void)data;
	view_title = "";
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://a.test/");
	gsurf_view_emit_title_changed(view, "Page A");
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, view, "https://b.test/");
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://a.test/|Page A;");
	view_title = "Page B";
	gsurf_view_emit_load_changed(view, GSURF_LOAD_FINISHED);
	g_clear_pointer(&got, g_free);
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://a.test/|Page A;https://b.test/|Page B;");
	view_title = HOSTILE_TITLE;
}

/* A view closed while its visit waits still gets the visit logged, with
 * whatever title was announced; so does a module that is deactivated. */
static void
history_flush_on_close_and_deactivate(HistoryFixture *fixture, gconstpointer data)
{
	GsurfView *closing = g_object_new(test_history_view_get_type(), NULL);
	g_autoptr(GsurfView) open = g_object_new(test_history_view_get_type(), NULL);
	g_autofree gchar *got = NULL;

	(void)data;
	view_title = "";
	gsurf_module_manager_dispatch_after_navigate(fixture->manager, closing, "https://closed.test/");
	gsurf_view_emit_title_changed(closing, "Closed early");
	g_object_unref(closing);
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://closed.test/|Closed early;");

	gsurf_module_manager_dispatch_after_navigate(fixture->manager, open, "https://open.test/");
	gsurf_module_deactivate(fixture->module);
	g_clear_pointer(&got, g_free);
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://closed.test/|Closed early;https://open.test/|;");
	/* Deactivated: the view's later signals reach nothing. */
	gsurf_view_emit_load_changed(open, GSURF_LOAD_FINISHED);
	g_clear_pointer(&got, g_free);
	got = records_of(fixture->file);
	g_assert_cmpstr(got, ==, "https://closed.test/|Closed early;https://open.test/|;");
	view_title = HOSTILE_TITLE;
}

int
main(int argc, char **argv)
{
	g_autofree gchar *root = g_dir_make_tmp("gsurf-history-XXXXXX", NULL);
	gint result;

	/* Set XDG before GLib caches it, keeping even default-path regressions
	 * entirely outside the user's actual browser data. */
	g_assert_nonnull(root);
	g_setenv("XDG_DATA_HOME", root, TRUE);
	g_setenv("HOME", root, TRUE);
	g_test_init(&argc, &argv, NULL);
	g_test_add("/gsurf/history/records", HistoryFixture, NULL,
		history_setup, history_records, history_teardown);
	g_test_add("/gsurf/history/title-after-commit", HistoryFixture, NULL,
		history_setup, history_title_after_commit, history_teardown);
	g_test_add("/gsurf/history/title-after-finish", HistoryFixture, NULL,
		history_setup, history_title_after_finish, history_teardown);
	g_test_add("/gsurf/history/flush-on-next-navigation", HistoryFixture, NULL,
		history_setup, history_flush_on_next_navigation, history_teardown);
	g_test_add("/gsurf/history/flush-on-close-and-deactivate", HistoryFixture, NULL,
		history_setup, history_flush_on_close_and_deactivate, history_teardown);
	g_test_add("/gsurf/history/reconfigure", HistoryFixture, NULL,
		history_setup, history_reconfigure, history_teardown);
	g_test_add("/gsurf/history/directory-failure", HistoryFixture, NULL,
		history_setup, history_directory_failure, history_teardown);
	g_test_add("/gsurf/history/open-failure", HistoryFixture, NULL,
		history_setup, history_open_failure, history_teardown);
	g_test_add("/gsurf/history/write-failure", HistoryFixture, NULL,
		history_setup, history_write_failure, history_teardown);
	g_test_add("/gsurf/history/disabled-file", HistoryFixture, NULL,
		history_setup, history_disabled_file, history_teardown);
	g_test_add("/gsurf/history/epoch-roundtrip", HistoryFixture, NULL,
		history_setup, history_epoch_roundtrip, history_teardown);
	g_test_add_func("/gsurf/history/parse-lines", history_parse_lines);
	g_test_add("/gsurf/history/core-reader", HistoryFixture, NULL,
		history_setup, history_core_reader, history_teardown);
	g_test_add("/gsurf/history/exclude", HistoryFixture, NULL,
		history_setup, history_exclude, history_teardown);
	g_test_add("/gsurf/history/ephemeral", HistoryFixture, NULL,
		history_setup, history_ephemeral, history_teardown);
	g_test_add("/gsurf/history/max-entries", HistoryFixture, NULL,
		history_setup, history_max_entries, history_teardown);
	g_test_add("/gsurf/history/commands-registered", HistoryFixture, NULL,
		history_setup, history_commands_registered, history_teardown);
	g_test_add("/gsurf/history/prompt-candidates", HistoryFixture, NULL,
		history_setup, history_prompt_candidates, history_teardown);
	g_test_add("/gsurf/history/prompt-new-tab", HistoryFixture, NULL,
		history_setup, history_prompt_new_tab, history_teardown);
	g_test_add("/gsurf/history/prompt-edges", HistoryFixture, NULL,
		history_setup, history_prompt_edges, history_teardown);
	g_test_add("/gsurf/history/list-delete", HistoryFixture, NULL,
		history_setup, history_list_delete, history_teardown);
	g_test_add("/gsurf/history/list-delete-failure", HistoryFixture, NULL,
		history_setup, history_list_delete_failure, history_teardown);
	result = g_test_run();
	g_assert_cmpint(g_rmdir(root), ==, 0);
	return result;
}
