/*
 * test-keymap.c - Keymaps, keymap profiles and feeding keys through them
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Three parts:
 *   1. GsurfKeymap: the trie (bind, prefixes, unbinds, merge, labels);
 *   2. GsurfKeymapManager: layers, inheritance, states, leaders, sites,
 *      config and API layers, module overrides, feeding keys (pending
 *      prefix, which-key, C-g, undefined, typing);
 *   3. every profile: a table with one row per built-in profile plus a
 *      user profile that inherits one. Each row's whole keymap is typed
 *      key by key into the manager and every sequence must run exactly
 *      its command; the rows also fix each profile's which-key lists,
 *      module switches, typing behaviour and the isolation of user
 *      overrides. Adding a profile means adding a row.
 *
 * Commands run through a recorder: a test module that performs every
 * action, and stubs in place of the registered commands, both writing
 * "name args" to the same log.
 */

#include <gsurf.h>
#include <gdk/gdk.h>
#include <yaml-glib.h>
#include <string.h>

/* ================================================================== */
/* The recorder                                                        */
/* ================================================================== */

static GPtrArray *recorded = NULL;   /* "name[ args]" per command run */

static void
record(const gchar *text)
{
	if (recorded == NULL)
		recorded = g_ptr_array_new_with_free_func(g_free);
	g_ptr_array_add(recorded, g_strdup(text));
}

/* The last command run, or NULL; clears the log. */
static gchar *
take_recorded(void)
{
	gchar *last = NULL;

	if (recorded != NULL && recorded->len > 0)
		last = g_strdup(g_ptr_array_index(recorded, recorded->len - 1));
	if (recorded != NULL)
		g_ptr_array_set_size(recorded, 0);
	return last;
}

/* A module that performs every action by recording its name. */
#define TEST_TYPE_RECORDER (test_recorder_get_type())
G_DECLARE_FINAL_TYPE(TestRecorder, test_recorder, TEST, RECORDER, GsurfModule)

struct _TestRecorder { GsurfModule parent_instance; };

static void test_recorder_action_init(GsurfActionHandlerInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(TestRecorder, test_recorder, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_ACTION_HANDLER, test_recorder_action_init))

static gboolean
recorder_handle_action(GsurfActionHandler *handler, GsurfView *view, GsurfAction action)
{
	(void)handler;
	(void)view;
	record(gsurf_action_to_string(action));
	return TRUE;
}

static void
test_recorder_action_init(GsurfActionHandlerInterface *iface)
{
	iface->handle_action = recorder_handle_action;
}

static const gchar *recorder_name(GsurfModule *m) { (void)m; return "test-recorder"; }
static gboolean recorder_activate(GsurfModule *m) { (void)m; return TRUE; }

static void
test_recorder_class_init(TestRecorderClass *klass)
{
	GSURF_MODULE_CLASS(klass)->get_name = recorder_name;
	GSURF_MODULE_CLASS(klass)->activate = recorder_activate;
}

static void
test_recorder_init(TestRecorder *self)
{
	(void)self;
}

/* A registered command's stand-in: records "name args". */
static gboolean
stub_command(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
             GError **error)
{
	g_autofree gchar *line = NULL;

	(void)window;
	(void)view;
	(void)error;
	line = args != NULL ? g_strdup_printf("%s %s", (const gchar *)user_data, args)
	                    : g_strdup(user_data);
	record(line);
	return TRUE;
}

/* The commands the built-in profiles bind that modules register (their
 * registration is checked against the real modules in
 * test_module_commands()). */
static const gchar *const module_commands[] = { "bookmark-add", "bookmark-open", "play-external",
	"history", "history-new-tab", "history-list", "downloads", "downloads-open-dir",
	"reader-toggle", "reader-theme-next", "view-source", "tab-discard", "tab-discard-others",
	/* Since 0.11.0. */
	"userscripts", "userscript-menu", "userscript-new", "userscript-install",
	"userscripts-update", "userscripts-reload",
	NULL };

/* Install the recorder once: the recorder module on the default module
 * manager, and stubs for every registered command and the module ones. */
static void
install_recorder(void)
{
	static gboolean done = FALSE;
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GPtrArray) commands = NULL;
	TestRecorder *rec;
	guint i;

	if (done)
		return;
	done = TRUE;
	rec = g_object_new(TEST_TYPE_RECORDER, NULL);
	gsurf_module_set_enabled(GSURF_MODULE(rec), TRUE);
	gsurf_module_manager_add_module(mgr, GSURF_MODULE(rec));
	gsurf_module_activate(GSURF_MODULE(rec));
	g_object_unref(rec);

	commands = gsurf_module_manager_list_commands(mgr);
	for (i = 0; i < commands->len; i++) {
		GsurfKeybindHelp *row = g_ptr_array_index(commands, i);

		if (g_strcmp0(row->action, "command") == 0)
			gsurf_module_manager_register_command(mgr, row->key, row->description,
				g_strcmp0(row->source, "takes-args") == 0 ? GSURF_COMMAND_TAKES_ARGS
				                                         : GSURF_COMMAND_NONE,
				stub_command, g_strdup(row->key), g_free);
	}
	for (i = 0; module_commands[i] != NULL; i++)
		gsurf_module_manager_register_command(mgr, module_commands[i], "stub",
			GSURF_COMMAND_NONE, stub_command, g_strdup(module_commands[i]), g_free);
}

/* ================================================================== */
/* Typing a canonical key                                               */
/* ================================================================== */

/* Type @sequence; returns the result of the last key. Every key but the
 * last must leave the sequence pending. */
static GsurfKeymapFeed
type_sequence(GsurfKeymapManager *km, const gchar *sequence, gboolean typing)
{
	g_auto(GStrv) keys = gsurf_keyseq_parse(sequence, NULL);
	GsurfKeymapFeed result = GSURF_KEYMAP_FEED_NONE;
	guint i;

	g_assert_nonnull(keys);
	for (i = 0; keys[i] != NULL; i++) {
		guint keyval, mods;

		g_assert_true(gsurf_keyseq_key_to_event(keys[i], &keyval, &mods));
		result = gsurf_keymap_manager_feed_key(km, NULL, NULL, keyval, mods, typing);
		/* A passthrough prefix (C-c) is pending too. */
		if (keys[i + 1] != NULL && result != GSURF_KEYMAP_FEED_PENDING &&
		    result != GSURF_KEYMAP_FEED_PENDING_PASS)
			return result;
	}
	return result;
}

/* ================================================================== */
/* 1. GsurfKeymap                                                      */
/* ================================================================== */

static void
test_trie(void)
{
	g_autoptr(GsurfKeymap) map = gsurf_keymap_new();
	g_autoptr(GError) error = NULL;
	const gchar *command = NULL;

	g_assert_true(gsurf_keymap_bind(map, "C-x C-f", "find-file", &error));
	g_assert_true(gsurf_keymap_bind(map, "Ctrl+x b", "switch-buffer", &error));
	g_assert_true(gsurf_keymap_bind(map, "g", " reload ", &error));
	g_assert_no_error(error);

	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x", &command), ==,
		GSURF_KEYMAP_MATCH_PREFIX);
	g_assert_null(command);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x C-f", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "find-file");
	/* Commands are stored trimmed. */
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "g", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "reload");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x C-s", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x C-f C-g", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "not a key", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpuint(gsurf_keymap_get_n_bindings(map), ==, 3);

	/* A bad sequence binds nothing. */
	g_assert_false(gsurf_keymap_bind(map, "C-x nosuchkey", "x", &error));
	g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_UNKNOWN_KEY);
	g_assert_cmpuint(gsurf_keymap_get_n_bindings(map), ==, 3);
}

/* The last binding wins, as in Emacs: a prefix bound replaces its
 * sequences; a sequence through a bound key makes it a prefix. */
static void
test_trie_rebind(void)
{
	g_autoptr(GsurfKeymap) map = gsurf_keymap_new();

	gsurf_keymap_bind(map, "C-x C-f", "find-file", NULL);
	gsurf_keymap_bind(map, "C-x", "quit", NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x", NULL), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x C-f", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);

	gsurf_keymap_bind(map, "C-x k", "kill-buffer", NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x", NULL), ==,
		GSURF_KEYMAP_MATCH_PREFIX);
	g_assert_cmpuint(gsurf_keymap_get_n_bindings(map), ==, 1);
}

/* Unbinds hide a sequence and remove it when merged over another map;
 * bindings replace; labels copy; a map merges under a root. */
static void
test_trie_merge(void)
{
	g_autoptr(GsurfKeymap) base = gsurf_keymap_new();
	g_autoptr(GsurfKeymap) over = gsurf_keymap_new();
	g_autoptr(GsurfKeymap) leader = gsurf_keymap_new();
	g_auto(GStrv) root = gsurf_keyseq_parse("SPC", NULL);
	g_autoptr(GPtrArray) cont = NULL;
	const gchar *command = NULL;

	gsurf_keymap_bind(base, "C-x C-f", "find-file", NULL);
	gsurf_keymap_bind(base, "C-x k", "kill-buffer", NULL);
	gsurf_keymap_bind(over, "C-x k", "", NULL);
	gsurf_keymap_bind(over, "C-x C-f", "open https://example.com", NULL);
	gsurf_keymap_set_label(over, "C-x", "+C-x", NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(over, "C-x k", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);

	gsurf_keymap_merge(base, over, NULL, 0);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(base, "C-x k", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(base, "C-x C-f", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "open https://example.com");

	gsurf_keymap_bind(leader, "b b", "switch-buffer", NULL);
	gsurf_keymap_set_label(leader, "b", "+buffer", NULL);
	gsurf_keymap_merge(base, leader, (const gchar *const *)root, 1);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(base, "SPC b b", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "switch-buffer");

	cont = gsurf_keymap_list_continuations(base, (const gchar *const *)root, 1);
	g_assert_cmpuint(cont->len, ==, 1);
	g_assert_cmpstr(((GsurfKeymapEntry *)g_ptr_array_index(cont, 0))->label, ==, "+buffer");
	g_assert_true(((GsurfKeymapEntry *)g_ptr_array_index(cont, 0))->is_prefix);
}

/* Merging an overlay whose node under a bound sequence has only label
 * children keeps the binding (#538): it used to clear the inherited
 * command as soon as the overlay node had any children. */
static void
test_trie_merge_labels_only(void)
{
	g_autoptr(GsurfKeymap) base = gsurf_keymap_new();
	g_autoptr(GsurfKeymap) over = gsurf_keymap_new();
	const gchar *command = NULL;

	g_assert_true(gsurf_keymap_bind(base, "C-x k", "kill-buffer", NULL));
	/* a label on "C-x k z": a child of C-x k with nothing bound */
	g_assert_true(gsurf_keymap_set_label(over, "C-x k z", "+zap", NULL));
	gsurf_keymap_merge(base, over, NULL, 0);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(base, "C-x k", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "kill-buffer");
	/* a real binding under it still turns it into a prefix */
	g_assert_true(gsurf_keymap_bind(over, "C-x k y", "reload", NULL));
	gsurf_keymap_merge(base, over, NULL, 0);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(base, "C-x k y", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "reload");
}

/* Continuations come in bind order, carry labels and describe themselves
 * (label, +prefix, the action's description, the command line). */
static void
test_trie_continuations(void)
{
	g_autoptr(GsurfKeymap) map = gsurf_keymap_new();
	g_auto(GStrv) prefix = gsurf_keyseq_parse("C-x", NULL);
	g_autoptr(GPtrArray) cont = NULL;
	g_autoptr(GPtrArray) all = NULL;
	GsurfKeymapEntry *e;
	g_autofree gchar *d0 = NULL, *d1 = NULL, *d2 = NULL, *d3 = NULL;

	gsurf_keymap_bind(map, "C-x C-s", "save-page", NULL);
	gsurf_keymap_bind(map, "C-x b", "switch-buffer", NULL);
	gsurf_keymap_bind(map, "C-x 5 2", "layout-command new-window", NULL);
	gsurf_keymap_bind(map, "C-x C-p", "print-pdf", NULL);
	gsurf_keymap_set_label(map, "C-x C-p", "Print PDF", NULL);
	gsurf_keymap_bind(map, "C-x gone", "", NULL);

	cont = gsurf_keymap_list_continuations(map, (const gchar *const *)prefix, 1);
	g_assert_cmpuint(cont->len, ==, 4);
	e = g_ptr_array_index(cont, 0);
	g_assert_cmpstr(e->key, ==, "C-s");
	g_assert_cmpstr(e->sequence, ==, "C-x C-s");
	d0 = gsurf_keymap_entry_describe(e);
	g_assert_cmpstr(d0, ==, gsurf_action_get_description(GSURF_ACTION_SAVE_PAGE));
	e = g_ptr_array_index(cont, 2);
	g_assert_cmpstr(e->key, ==, "5");
	g_assert_true(e->is_prefix);
	d1 = gsurf_keymap_entry_describe(e);
	g_assert_cmpstr(d1, ==, "+prefix");
	e = g_ptr_array_index(cont, 3);
	d2 = gsurf_keymap_entry_describe(e);
	g_assert_cmpstr(d2, ==, "Print PDF");

	all = gsurf_keymap_list(map);
	g_assert_cmpuint(all->len, ==, 4);
	e = g_ptr_array_index(all, 2);
	g_assert_cmpstr(e->sequence, ==, "C-x 5 2");
	d3 = gsurf_keymap_entry_describe(e);
	g_assert_cmpstr(d3, ==, "layout-command new-window");

	/* Not a prefix: nothing follows. */
	g_clear_pointer(&cont, g_ptr_array_unref);
	cont = gsurf_keymap_list_continuations(map, NULL, 0);
	g_assert_cmpuint(cont->len, ==, 1);
}

/* ================================================================== */
/* 2. GsurfKeymapManager                                               */
/* ================================================================== */

/* The built-in profiles, in order, with default active. */
static void
test_manager_builtins(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_auto(GStrv) names = gsurf_keymap_manager_list_profiles(km);
	static const gchar *const expected[] = { "default", "vim", "doom", "emacs", NULL };
	g_autoptr(GError) error = NULL;

	g_assert_cmpstrv(names, expected);
	g_assert_cmpstr(gsurf_keymap_manager_get_profile(km), ==, GSURF_KEYMAP_DEFAULT_PROFILE);
	g_assert_nonnull(gsurf_keymap_manager_get_profile_description(km, "doom"));
	g_assert_null(gsurf_keymap_manager_get_profile_description(km, "nope"));
	g_assert_true(gsurf_keymap_manager_has_profile(km, "emacs"));
	g_assert_false(gsurf_keymap_manager_has_profile(km, "nope"));
	g_assert_nonnull(strstr(gsurf_keymap_manager_get_builtin_yaml(), "profiles:"));

	g_assert_false(gsurf_keymap_manager_set_profile(km, "nope", &error));
	g_assert_error(error, GSURF_KEYMAP_ERROR, GSURF_KEYMAP_ERROR_NO_PROFILE);
	g_assert_cmpstr(gsurf_keymap_manager_get_profile(km), ==, "default");

	/* Cycling visits each in order and wraps. */
	g_assert_cmpstr(gsurf_keymap_manager_cycle_profile(km), ==, "vim");
	g_assert_cmpstr(gsurf_keymap_manager_cycle_profile(km), ==, "doom");
	g_assert_cmpstr(gsurf_keymap_manager_cycle_profile(km), ==, "emacs");
	g_assert_cmpstr(gsurf_keymap_manager_cycle_profile(km), ==, "default");
}

static void
on_profile_changed(GsurfKeymapManager *km, const gchar *profile, gpointer user_data)
{
	(void)km;
	g_free(*(gchar **)user_data);
	*(gchar **)user_data = g_strdup(profile);
}

/* Inheritance, loops, the API layer over the built-in one, and
 * ::profile-changed. */
static void
test_manager_inherit(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GsurfKeymap) map = NULL;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *changed = NULL;
	const gchar *command = NULL;

	g_assert_true(gsurf_keymap_manager_load_profiles_from_data(km,
		"profiles:\n"
		"  mine:\n"
		"    inherit: doom\n"
		"    global: { \"C-x C-s\": \"open https://example.com\", \"C-x k\": \"\" }\n"
		"  loop-a: { inherit: loop-b }\n"
		"  loop-b: { inherit: loop-a }\n"
		"  orphan: { inherit: nowhere }\n", -1, &error));
	g_assert_no_error(error);

	g_signal_connect(km, "profile-changed", G_CALLBACK(on_profile_changed), &changed);
	g_assert_true(gsurf_keymap_manager_set_profile(km, "mine", &error));
	g_assert_cmpstr(changed, ==, "mine");

	map = gsurf_keymap_manager_build_keymap(km, NULL, TRUE, NULL, &error);
	g_assert_no_error(error);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x C-s", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "open https://example.com");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x k", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	/* Inherited from doom, untouched. */
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b b", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "switch-buffer");
	/* Doom Emacs's own: SPC b d kills the buffer (closes the tab), SPC
	 * h b b describes the bindings, SPC h r r reloads the config; SPC h
	 * b and SPC h r are prefixes. */
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b d", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "tab-close");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC h b b", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	/* Searchable since 0.9.0, as Doom's own SPC h b b. */
	g_assert_cmpstr(command, ==, "describe-bindings");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC h r r", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "config-reload");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC h b", NULL), ==,
		GSURF_KEYMAP_MATCH_PREFIX);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC h r", NULL), ==,
		GSURF_KEYMAP_MATCH_PREFIX);

	g_assert_false(gsurf_keymap_manager_set_profile(km, "loop-a", &error));
	g_assert_error(error, GSURF_KEYMAP_ERROR, GSURF_KEYMAP_ERROR_INHERIT_LOOP);
	g_clear_error(&error);
	g_assert_false(gsurf_keymap_manager_set_profile(km, "orphan", &error));
	g_assert_error(error, GSURF_KEYMAP_ERROR, GSURF_KEYMAP_ERROR_NO_PROFILE);
	g_clear_error(&error);
	g_assert_cmpstr(gsurf_keymap_manager_get_profile(km), ==, "mine");

	/* The built-in doom is unchanged by mine. */
	g_clear_object(&map);
	map = gsurf_keymap_manager_build_keymap(km, "doom", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "C-x C-s", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "save-page");
	g_signal_handlers_disconnect_by_data(km, &changed);
}

/* bind / bind_site / states; the leader keys root leader maps; sites
 * match by host; the typing keymap has only global and alt-leader keys. */
static void
test_manager_states(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GsurfKeymap) normal = NULL;
	g_autoptr(GsurfKeymap) typing = NULL;
	g_autoptr(GsurfKeymap) other = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *command = NULL;

	g_assert_true(gsurf_keymap_manager_bind(km, "doom", "leader", "o g",
		"open https://gitlab.com", &error));
	g_assert_true(gsurf_keymap_manager_bind_site(km, "doom", "(^|\\.)github\\.com$", "p",
		"open https://github.com/pulls", &error));
	g_assert_true(gsurf_keymap_manager_bind(km, "doom", "normal", "Z Q", "quit", &error));
	g_assert_no_error(error);
	g_assert_false(gsurf_keymap_manager_bind(km, "doom", "insert", "x", "quit", &error));
	g_assert_error(error, GSURF_KEYMAP_ERROR, GSURF_KEYMAP_ERROR_BAD_STATE);
	g_clear_error(&error);
	g_assert_false(gsurf_keymap_manager_bind_site(km, "doom", "(", "p", "quit", &error));
	g_assert_nonnull(error);
	g_clear_error(&error);

	normal = gsurf_keymap_manager_build_keymap(km, "doom", TRUE, "www.github.com", NULL);
	typing = gsurf_keymap_manager_build_keymap(km, "doom", FALSE, "www.github.com", NULL);
	other = gsurf_keymap_manager_build_keymap(km, "doom", TRUE, "example.org", NULL);

	g_assert_cmpint(gsurf_keymap_lookup_sequence(normal, "SPC o g", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "open https://gitlab.com");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(typing, "SPC o g", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(typing, "M-SPC o g", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);

	g_assert_cmpint(gsurf_keymap_lookup_sequence(normal, "SPC m p", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "open https://github.com/pulls");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(typing, "M-SPC m p", NULL), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	/* The site's key only on that site; the default localleader keeps its own. */
	g_assert_cmpint(gsurf_keymap_lookup_sequence(other, "SPC m p", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "play-external");

	g_assert_cmpint(gsurf_keymap_lookup_sequence(normal, "Z Q", NULL), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(typing, "Z Q", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(typing, "C-x C-f", NULL), ==,
		GSURF_KEYMAP_MATCH_COMMAND);

	/* Binding into a profile that does not exist creates it. */
	g_assert_true(gsurf_keymap_manager_bind(km, "fresh", "global", "C-c x", "quit", NULL));
	g_assert_true(gsurf_keymap_manager_has_profile(km, "fresh"));
}

/* A binding with a label and no command labels the sequence and keeps
 * what is bound under it (#523): {label: "+buffers"} on doom's leader
 * "b" used to unbind the whole SPC b prefix. */
static void
test_manager_label_only(void)
{
	static const gchar *yaml =
		"keymap:\n"
		"  profile: doom\n"
		"  profiles:\n"
		"    doom:\n"
		"      leader:\n"
		"        bindings:\n"
		"          \"b\": { label: \"+bufs\" }\n"
		"          \"b z\": { command: \"reload\", label: \"Reload\" }\n";
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GsurfKeymap) map = NULL;
	g_autoptr(GPtrArray) cont = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *const root[] = { "SPC", NULL };
	const gchar *command = NULL;
	gboolean found = FALSE;
	guint i;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_keymap_manager_load_config(km, config);
	map = gsurf_keymap_manager_build_keymap(km, NULL, TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b b", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "switch-buffer");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b z", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "reload");
	cont = gsurf_keymap_list_continuations(map, root, 1);
	for (i = 0; i < cont->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(cont, i);

		if (g_strcmp0(e->key, "b") == 0) {
			g_assert_cmpstr(e->label, ==, "+bufs");
			g_assert_true(e->is_prefix);
			found = TRUE;
		}
	}
	g_assert_true(found);
}

/* The user's config: profiles, the starting profile, which_key_delay;
 * set_use_user_config(FALSE) ignores all of it. */
static void
test_manager_config(void)
{
	static const gchar *yaml =
		"keymap:\n"
		"  profile: doom\n"
		"  which_key_delay: 250\n"
		"  profiles:\n"
		"    doom:\n"
		"      leader: { key: \",\" }\n"
		"      normal: { \"] b\": \"\" }\n";
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GsurfKeymapManager) embedded = gsurf_keymap_manager_new();
	g_autoptr(GsurfKeymap) map = NULL;
	g_autoptr(GError) error = NULL;
	const gchar *command = NULL;

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	g_assert_cmpstr(config->keymap_profile, ==, "doom");
	g_assert_cmpint(config->which_key_delay, ==, 250);

	gsurf_keymap_manager_load_config(km, config);
	g_assert_cmpstr(gsurf_keymap_manager_get_profile(km), ==, "doom");
	g_assert_cmpint(gsurf_keymap_manager_get_which_key_delay(km), ==, 250);
	map = gsurf_keymap_manager_build_keymap(km, NULL, TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, ", b b", &command), ==,
		GSURF_KEYMAP_MATCH_COMMAND);
	g_assert_cmpstr(command, ==, "switch-buffer");
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b b", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "] b", NULL), ==,
		GSURF_KEYMAP_MATCH_NONE);

	/* A reload replaces the config layer instead of stacking on it. */
	{
		g_autoptr(GsurfConfig) plain = gsurf_config_new();

		gsurf_keymap_manager_load_config(km, plain);
		g_clear_object(&map);
		map = gsurf_keymap_manager_build_keymap(km, NULL, TRUE, NULL, NULL);
		g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b b", NULL), ==,
			GSURF_KEYMAP_MATCH_COMMAND);
		g_assert_cmpstr(gsurf_keymap_manager_get_profile(km), ==, "doom");
	}

	/* An embedder that owns the keys: nothing of the config applies. */
	gsurf_keymap_manager_set_use_user_config(embedded, FALSE);
	g_assert_false(gsurf_keymap_manager_get_use_user_config(embedded));
	gsurf_keymap_manager_load_config(embedded, config);
	g_assert_cmpstr(gsurf_keymap_manager_get_profile(embedded), ==, "default");
	g_assert_cmpint(gsurf_keymap_manager_get_which_key_delay(embedded), ==, 0);
	g_clear_object(&map);
	map = gsurf_keymap_manager_build_keymap(embedded, "doom", TRUE, NULL, NULL);
	g_assert_cmpint(gsurf_keymap_lookup_sequence(map, "SPC b b", NULL), ==,
		GSURF_KEYMAP_MATCH_COMMAND);

	/* A C config sets the profile the same way. */
	gsurf_config_set_keymap_profile(config, "emacs");
	g_assert_cmpstr(config->keymap_profile, ==, "emacs");
	gsurf_config_set_keymap_profile(config, NULL);
	g_assert_null(config->keymap_profile);
}

/* A bad profile in the config warns and keeps the current profile. */
static void
test_manager_config_bad_profile(void)
{
	if (g_test_subprocess()) {
		g_autoptr(GsurfConfig) config = gsurf_config_new();
		g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();

		gsurf_config_load_from_data(config, "keymap: { profile: nope }\n", -1, NULL);
		gsurf_keymap_manager_load_config(km, config);
		return;
	}
	g_test_trap_subprocess(NULL, 0, G_TEST_SUBPROCESS_DEFAULT);
	g_test_trap_assert_failed();
	g_test_trap_assert_stderr("*keymap.profile*no keymap profile 'nope'*");
}

/* Module overrides merge over the inherited profile two levels deep. */
static void
test_manager_module_overrides(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	YamlMapping *ov;
	YamlMapping *root;

	gsurf_keymap_manager_load_profiles_from_data(km,
		"profiles:\n"
		"  mine:\n"
		"    inherit: emacs\n"
		"    modules: { wmux: { root_bindings: { \"C-h\": select-pane -L } } }\n", -1, NULL);
	g_assert_null(gsurf_keymap_manager_get_module_overrides(km, "wmux"));
	gsurf_keymap_manager_set_profile(km, "mine", NULL);
	ov = gsurf_keymap_manager_get_module_overrides(km, "wmux");
	g_assert_nonnull(ov);
	g_assert_cmpstr(yaml_mapping_get_string_member(ov, "prefix"), ==, "C-z");
	root = yaml_mapping_get_mapping_member(ov, "root_bindings");
	g_assert_cmpstr(yaml_mapping_get_string_member(root, "C-h"), ==, "select-pane -L");
	g_assert_true(yaml_mapping_has_member(root, "C-j"));
	/* Cached: the same mapping until the profile changes. */
	g_assert_true(gsurf_keymap_manager_get_module_overrides(km, "wmux") == ov);
	g_assert_null(gsurf_keymap_manager_get_module_overrides(km, "nosuchmodule"));
}

/* --- feeding keys --- */

typedef struct {
	guint     pending_calls;
	gchar    *last_sequence;
	GPtrArray *last_keys;   /* continuation keys */
	gchar    *message;
} Echo;

static void
on_pending(GsurfKeymapManager *km, GsurfWindow *window, const gchar *sequence,
           GPtrArray *continuations, gpointer user_data)
{
	Echo *echo = user_data;
	guint i;

	(void)km;
	(void)window;
	echo->pending_calls++;
	g_free(echo->last_sequence);
	echo->last_sequence = g_strdup(sequence);
	g_clear_pointer(&echo->last_keys, g_ptr_array_unref);
	if (continuations != NULL) {
		echo->last_keys = g_ptr_array_new_with_free_func(g_free);
		for (i = 0; i < continuations->len; i++)
			g_ptr_array_add(echo->last_keys, g_strdup(
				((GsurfKeymapEntry *)g_ptr_array_index(continuations, i))->key));
	}
}

static void
on_message(GsurfKeymapManager *km, GsurfWindow *window, const gchar *text, gpointer user_data)
{
	Echo *echo = user_data;

	(void)km;
	(void)window;
	g_free(echo->message);
	echo->message = g_strdup(text);
}

static void
echo_clear(Echo *echo)
{
	g_clear_pointer(&echo->last_sequence, g_free);
	g_clear_pointer(&echo->last_keys, g_ptr_array_unref);
	g_clear_pointer(&echo->message, g_free);
}

static gboolean
echo_has_key(Echo *echo, const gchar *key)
{
	guint i;

	for (i = 0; echo->last_keys != NULL && i < echo->last_keys->len; i++)
		if (g_strcmp0(g_ptr_array_index(echo->last_keys, i), key) == 0)
			return TRUE;
	return FALSE;
}

/* Ends a main loop run from a timeout. */
static gboolean
quit_loop_cb(gpointer data)
{
	g_main_loop_quit(data);
	return G_SOURCE_REMOVE;
}

/* Feed one canonical key ("C-c", "'", "a"), as typed outside a field. */
static GsurfKeymapFeed
feed_one(GsurfKeymapManager *km, const gchar *key)
{
	guint keyval, mods;

	g_assert_true(gsurf_keyseq_key_to_event(key, &keyval, &mods));
	return gsurf_keymap_manager_feed_key(km, NULL, NULL, keyval, mods, FALSE);
}

/*
 * Passthrough prefixes (0.10.0): in doom and emacs C-c is a prefix
 * (C-c ' edits a field in $EDITOR) whose first press still reaches the
 * page, so Ctrl+C copies. It reports PENDING_PASS (the host lets the key
 * through), completes C-c ', and stays quiet otherwise: a key that does
 * not continue it is the page's (NONE, no "undefined" message), ESC is
 * the page's, C-g just ends it without "Quit", and which-key waits
 * GSURF_KEYMAP_PASSTHROUGH_DELAY_MS before listing what may follow. A
 * profile without passthrough (default) leaves C-c alone, and a normal
 * prefix (C-x) is unchanged.
 */
static void
test_passthrough(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	Echo echo = { 0 };
	g_autofree gchar *ran = NULL;

	install_recorder();
	if (!gsurf_module_manager_has_command(mgr, "edit-in-editor"))
		gsurf_module_manager_register_command(mgr, "edit-in-editor", "stub",
			GSURF_COMMAND_NONE, stub_command, g_strdup("edit-in-editor"), g_free);
	g_signal_connect(km, "pending-changed", G_CALLBACK(on_pending), &echo);
	g_signal_connect(km, "message", G_CALLBACK(on_message), &echo);

	/* 1. default: no passthrough, C-c is nobody's. */
	gsurf_keymap_manager_set_profile(km, GSURF_KEYMAP_DEFAULT_PROFILE, NULL);
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_NONE);
	g_assert_false(gsurf_keymap_manager_is_pending(km));

	/* 2. doom: C-c passes through and waits; C-c ' runs the editor. */
	gsurf_keymap_manager_set_profile(km, "doom", NULL);
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING_PASS);
	g_assert_true(gsurf_keymap_manager_is_pending(km));
	/* which-key not yet: the sequence is echoed without what follows. */
	g_assert_cmpstr(echo.last_sequence, ==, "C-c");
	g_assert_false(echo_has_key(&echo, "'"));
	g_assert_cmpint(feed_one(km, "'"), ==, GSURF_KEYMAP_FEED_DONE);
	ran = take_recorded();
	g_assert_cmpstr(ran, ==, "edit-in-editor");
	g_clear_pointer(&ran, g_free);
	g_assert_false(gsurf_keymap_manager_is_pending(km));

	/* 3. Typing on after a copy: the key is the page's, nothing said. */
	echo_clear(&echo);
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING_PASS);
	g_assert_cmpint(feed_one(km, "a"), ==, GSURF_KEYMAP_FEED_NONE);
	g_assert_false(gsurf_keymap_manager_is_pending(km));
	g_assert_null(echo.message);
	ran = take_recorded();
	g_assert_null(ran);

	/* 4. ESC after it is the page's; C-g ends it quietly (no "Quit"). */
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING_PASS);
	g_assert_cmpint(feed_one(km, "ESC"), ==, GSURF_KEYMAP_FEED_NONE);
	g_assert_false(gsurf_keymap_manager_is_pending(km));
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING_PASS);
	g_assert_cmpint(feed_one(km, "C-g"), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_false(gsurf_keymap_manager_is_pending(km));
	g_assert_null(echo.message);

	/* 5. A pause after C-c lists what may follow (which-key, delayed). */
	echo_clear(&echo);
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING_PASS);
	g_timeout_add(GSURF_KEYMAP_PASSTHROUGH_DELAY_MS + 200, quit_loop_cb, loop);
	g_main_loop_run(loop);
	g_assert_true(echo_has_key(&echo, "'"));
	gsurf_keymap_manager_cancel(km);

	/* 6. An ordinary prefix is unchanged: C-x still consumes and errs. */
	g_assert_cmpint(feed_one(km, "C-x"), ==, GSURF_KEYMAP_FEED_PENDING);
	g_assert_cmpint(feed_one(km, "C-z"), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_cmpstr(echo.message, ==, "C-x C-z is undefined");

	/* 7. emacs has it too; vim has none (Ctrl+G edits there). */
	gsurf_keymap_manager_set_profile(km, "emacs", NULL);
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING_PASS);
	gsurf_keymap_manager_cancel(km);
	gsurf_keymap_manager_set_profile(km, "vim", NULL);
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_NONE);

	echo_clear(&echo);
	gsurf_keymap_manager_set_profile(km, GSURF_KEYMAP_DEFAULT_PROFILE, NULL);
}

/* A passthrough list outside global is refused with a warning; a user
 * profile can turn C-c's passthrough off with an empty list. */
static void
test_passthrough_config(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	install_recorder();
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*normal.passthrough belongs to global*");
	g_assert_true(gsurf_config_load_from_data(config,
		"keymap:\n  profiles:\n"
		"    mine:\n      inherit: doom\n"
		"      global: { passthrough: [] }\n"
		"      normal: { passthrough: [\"g\"], bindings: { \"g z\": reload } }\n", -1, &error));
	g_assert_no_error(error);
	gsurf_keymap_manager_load_config(km, config);
	g_test_assert_expected_messages();
	g_assert_true(gsurf_keymap_manager_set_profile(km, "mine", NULL));
	/* Inherits doom's C-c ' but not its passthrough: C-c is consumed. */
	g_assert_cmpint(feed_one(km, "C-c"), ==, GSURF_KEYMAP_FEED_PENDING);
	gsurf_keymap_manager_cancel(km);
}

/* Pending prefix, which-key at once, completion, undefined, C-g, ESC,
 * bare modifiers, typing. */
static void
test_feed(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	Echo echo = { 0 };
	g_autofree gchar *ran = NULL;
	g_autofree gchar *pending = NULL;

	install_recorder();
	gsurf_keymap_manager_set_profile(km, "doom", NULL);
	g_signal_connect(km, "pending-changed", G_CALLBACK(on_pending), &echo);
	g_signal_connect(km, "message", G_CALLBACK(on_message), &echo);

	/* C-x: pending, echoed with its continuations at once. */
	g_assert_cmpint(gsurf_keymap_manager_feed_key(km, NULL, NULL, GDK_KEY_x, GSURF_MOD_CTRL,
		FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
	g_assert_true(gsurf_keymap_manager_is_pending(km));
	pending = gsurf_keymap_manager_get_pending_sequence(km);
	g_assert_cmpstr(pending, ==, "C-x");
	g_assert_cmpstr(echo.last_sequence, ==, "C-x");
	g_assert_true(echo_has_key(&echo, "C-s"));
	g_assert_true(echo_has_key(&echo, "C-P"));
	/* A bare Shift on the way keeps waiting. */
	g_assert_cmpint(gsurf_keymap_manager_feed_key(km, NULL, NULL, GDK_KEY_Shift_L,
		GSURF_MOD_CTRL, FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
	/* C-P: print. */
	g_assert_cmpint(gsurf_keymap_manager_feed_key(km, NULL, NULL, GDK_KEY_P,
		GSURF_MOD_CTRL | GSURF_MOD_SHIFT, FALSE), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_false(gsurf_keymap_manager_is_pending(km));
	g_assert_null(echo.last_sequence);
	ran = take_recorded();
	g_assert_cmpstr(ran, ==, "print");
	g_clear_pointer(&ran, g_free);

	/* Undefined: consumed, reported, nothing runs. */
	g_assert_cmpint(type_sequence(km, "C-x C-z", FALSE), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_cmpstr(echo.message, ==, "C-x C-z is undefined");
	ran = take_recorded();
	g_assert_null(ran);

	/* C-g and ESC quit a prefix. */
	g_assert_cmpint(type_sequence(km, "C-x C-g", FALSE), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_cmpstr(echo.message, ==, "Quit");
	g_assert_cmpint(type_sequence(km, "SPC b ESC", FALSE), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_cmpstr(echo.message, ==, "Quit");
	ran = take_recorded();
	g_assert_null(ran);

	/* C-g alone is a binding (keyboard-quit), not a cancel. */
	g_assert_cmpint(type_sequence(km, "C-g", FALSE), ==, GSURF_KEYMAP_FEED_DONE);
	ran = take_recorded();
	g_assert_cmpstr(ran, ==, "keyboard-quit");
	g_clear_pointer(&ran, g_free);

	/* Typing: a bare key starts nothing; a modified one does. */
	g_assert_cmpint(type_sequence(km, "SPC", TRUE), ==, GSURF_KEYMAP_FEED_NONE);
	g_assert_cmpint(type_sequence(km, "M-SPC b b", TRUE), ==, GSURF_KEYMAP_FEED_DONE);
	ran = take_recorded();
	g_assert_cmpstr(ran, ==, "switch-buffer");
	g_clear_pointer(&ran, g_free);
	/* Unbound keys are not the keymap's. */
	g_assert_cmpint(type_sequence(km, "C-b", FALSE), ==, GSURF_KEYMAP_FEED_NONE);
	g_assert_cmpint(type_sequence(km, "j", FALSE), ==, GSURF_KEYMAP_FEED_NONE);

	/* A cancel drops a pending prefix and says so to the echo area. */
	g_assert_cmpint(type_sequence(km, "C-x", FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
	gsurf_keymap_manager_cancel(km);
	g_assert_false(gsurf_keymap_manager_is_pending(km));
	g_assert_null(echo.last_sequence);

	/* A command error goes to the echo area. */
	gsurf_keymap_manager_bind(km, "doom", "global", "C-c e", "no-such-command", NULL);
	g_assert_cmpint(type_sequence(km, "C-c e", FALSE), ==, GSURF_KEYMAP_FEED_DONE);
	g_assert_nonnull(strstr(echo.message, "no-such-command"));

	/* Switching profiles drops a pending prefix. */
	g_assert_cmpint(type_sequence(km, "C-x", FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
	gsurf_keymap_manager_set_profile(km, "emacs", NULL);
	g_assert_false(gsurf_keymap_manager_is_pending(km));

	g_signal_handlers_disconnect_by_data(km, &echo);
	echo_clear(&echo);
}

static gboolean
quit_loop(gpointer data)
{
	g_main_loop_quit(data);
	return G_SOURCE_REMOVE;
}

/* which_key_delay: >0 echoes the keys first and lists after the delay;
 * -1 never lists. */
static void
test_which_key_delay(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
	Echo echo = { 0 };

	gsurf_keymap_manager_set_profile(km, "emacs", NULL);
	g_signal_connect(km, "pending-changed", G_CALLBACK(on_pending), &echo);

	gsurf_keymap_manager_set_which_key_delay(km, 30);
	g_assert_cmpint(type_sequence(km, "C-x", FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
	g_assert_cmpstr(echo.last_sequence, ==, "C-x");
	g_assert_null(echo.last_keys);
	g_timeout_add(200, quit_loop, loop);
	g_main_loop_run(loop);
	g_assert_nonnull(echo.last_keys);
	g_assert_true(echo_has_key(&echo, "2"));
	gsurf_keymap_manager_cancel(km);

	gsurf_keymap_manager_set_which_key_delay(km, -1);
	echo.pending_calls = 0;
	g_assert_cmpint(type_sequence(km, "C-x 5", FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
	g_assert_cmpuint(echo.pending_calls, ==, 2);
	g_assert_cmpstr(echo.last_sequence, ==, "C-x 5");
	g_assert_null(echo.last_keys);
	g_timeout_add(100, quit_loop, loop);
	g_main_loop_run(loop);
	g_assert_null(echo.last_keys);
	gsurf_keymap_manager_cancel(km);

	g_signal_handlers_disconnect_by_data(km, &echo);
	echo_clear(&echo);
}

/* execute_command: registered commands get their arguments; actions take
 * none; unknown names fail. */
static void
test_execute_command(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GError) error = NULL;
	g_autofree gchar *ran = NULL;

	install_recorder();
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, NULL,
		"  layout-command   split-window -h  ", &error));
	g_assert_no_error(error);
	ran = take_recorded();
	g_assert_cmpstr(ran, ==, "layout-command split-window -h");
	g_clear_pointer(&ran, g_free);

	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, NULL, "reload", &error));
	ran = take_recorded();
	g_assert_cmpstr(ran, ==, "reload");

	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, NULL, "reload now", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, NULL, "open", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, NULL, "frobnicate", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
	g_clear_error(&error);
	g_assert_false(gsurf_module_manager_execute_command(mgr, NULL, NULL, "   ", &error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT);
	g_clear_error(&error);

	g_assert_true(gsurf_module_manager_has_command(mgr, "find-file"));
	g_assert_true(gsurf_module_manager_has_command(mgr, "open"));
	g_assert_false(gsurf_module_manager_has_command(mgr, "frobnicate"));
}

/* The real modules register the commands the profiles bind, on
 * activate(), and remove them on deactivate(). Each module is loaded
 * once (a module's GType cannot be registered twice). */
static void
test_module_commands(void)
{
	static const struct { const gchar *module; const gchar *commands[7]; } cases[] = {
		{ "bookmarks",    { "bookmark-add", "bookmark-open", NULL, NULL } },
		{ "playexternal", { "play-external", NULL, NULL, NULL } },
		/* Since 0.9.0. */
		{ "history",      { "history", "history-new-tab", "history-list", NULL } },
		{ "downloads",    { "downloads", "downloads-open-dir", NULL, NULL } },
		{ "reader",       { "reader-toggle", "reader-theme-next", NULL, NULL } },
		{ "view_source",  { "view-source", NULL, NULL, NULL } },
		{ "tab_discard",  { "tab-discard", "tab-discard-others", NULL, NULL } },
		/* Since 0.11.0. */
		{ "userscripts",  { "userscripts", "userscript-menu", "userscript-new",
		                    "userscript-install", "userscripts-update", "userscripts-reload",
		                    NULL } },
	};
	GsurfModuleManager *def = gsurf_module_manager_get_default();
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);
	guint i, c, n = 0;

	install_recorder();
	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *base = g_strdup_printf("%s.so", cases[i].module);
		g_autofree gchar *so = g_build_filename(dir, "modules", base, NULL);
		g_autoptr(GsurfModuleManager) mgr = NULL;
		g_autoptr(GError) error = NULL;
		GsurfModule *module;

		if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
			g_test_skip("modules not built");
			return;
		}
		/* The modules register on the default manager. */
		mgr = gsurf_module_manager_new();
		module = gsurf_module_manager_load_module(mgr, so, &error);
		g_assert_no_error(error);
		for (c = 0; cases[i].commands[c] != NULL; c++)
			gsurf_module_manager_unregister_command(def, cases[i].commands[c]);
		g_assert_true(gsurf_module_activate(module));
		for (c = 0; cases[i].commands[c] != NULL; c++, n++) {
			g_assert_true(gsurf_module_manager_has_command(def, cases[i].commands[c]));
			g_assert_true(g_strv_contains(module_commands, cases[i].commands[c]));
		}
		gsurf_module_deactivate(module);
		for (c = 0; cases[i].commands[c] != NULL; c++) {
			g_assert_false(gsurf_module_manager_has_command(def, cases[i].commands[c]));
			/* Back to the stub for the profile tests. */
			gsurf_module_manager_register_command(def, cases[i].commands[c], "stub",
				GSURF_COMMAND_NONE, stub_command, g_strdup(cases[i].commands[c]), g_free);
		}
	}
	g_assert_cmpuint(n, ==, g_strv_length((gchar **)module_commands));
}

/* ================================================================== */
/* 3. Every profile                                                    */
/* ================================================================== */

/* One row per profile. The user profile "mine" comes from the config
 * below and inherits doom. */
typedef struct {
	const gchar        *name;
	const gchar        *modal_enabled;     /* modules.modal.enabled, or NULL */
	const gchar        *modal_normal_keys; /* modules.modal.normal_keys, or NULL */
	const gchar        *wmux_prefix;       /* modules.wmux.prefix, or NULL */
	gboolean            wmux_root_cleared; /* C-h/j/k/l unbound */
	const gchar *const *cx;                /* keys listed after C-x (NULL: no C-x) */
	const gchar *const *typing;            /* "seq=command" that work while typing */
	const gchar *const *not_typing;        /* sequences only for the normal state */
	guint               min_bindings;      /* a floor on the keymap's size */
} ProfileRow;

static const gchar *const cx_keys[] = { "C-f", "C-s", "C-p", "C-P", "b", "C-b", "k",
	"C-c", "2", "3", "0", "1", "o", "5", "r", "t", "x", "h", "C-v", "Left", "Right", NULL };
static const gchar *const cx_emacs_keys[] = { "C-f", "C-s", "C-p", "C-P", "b", "2", "3", "0",
	"1", "o", "5", "r", "t", "x", "h", "C-v", "Left", "Right", NULL };

static const gchar *const doom_typing[] = {
	"C-x C-f=find-file", "C-x C-s=save-page", "C-x C-p=print-pdf", "C-x C-P=print",
	"C-x b=switch-buffer", "M-x=execute-command", "M-SPC b b=switch-buffer",
	"M-SPC m d=dark-mode-toggle-site", "C-x t u=tab-reopen", "C-x x g=reload-nocache",
	"C-x 2=layout-command split-window -v", "C-x Left=previous-buffer", NULL
};
static const gchar *const doom_normal[] = { "SPC b b", "SPC m d", "] b", "[ b", "C-o",
	"C-u", "y y", "z a", "SPC b u", "SPC i a", "SPC m C", NULL };
static const gchar *const emacs_typing[] = {
	"C-x C-f=find-file", "C-x C-s=save-page", "C-x C-p=print-pdf", "C-x C-P=print",
	"C-x 2=layout-command split-window -v", "C-x o=layout-command select-pane -t +1",
	"C-x 5 2=layout-command new-window", "M-x=execute-command", "C-x t u=tab-reopen",
	"C-x x d=dark-mode-toggle-site", "C-h b=describe-bindings", "C-h k=show-keybinds", NULL
};
static const gchar *const emacs_normal[] = { "C-n", "C-v", "M-v", "M-<", "l", "SPC", "C-y",
	"C-u g", NULL };
static const gchar *const vim_typing[] = { NULL };
static const gchar *const vim_normal[] = { ":", "o", "b", "y y", "x", "] b", NULL };
static const gchar *const mine_typing[] = {
	"C-x C-s=open https://example.com", "C-x C-f=find-file", NULL
};
static const gchar *const default_none[] = { NULL };

static const ProfileRow profile_rows[] = {
	{ "default", NULL,   NULL,    NULL,  FALSE, NULL,          default_none, default_none, 0 },
	{ "vim",     "true", NULL,    NULL,  FALSE, NULL,          vim_typing,   vim_normal,   15 },
	{ "doom",    "true", NULL,    NULL,  FALSE, cx_keys,       doom_typing,  doom_normal,  100 },
	{ "emacs",   NULL,   "false", "C-z", TRUE,  cx_emacs_keys, emacs_typing, emacs_normal, 40 },
	{ "mine",    "true", NULL,    "C-a", FALSE, cx_keys,       mine_typing,  doom_normal,  100 },
};

/* The user config every profile test loads: overrides for each built-in
 * profile (checked to stay in their profile) and the user profile. */
static const gchar *user_config =
	"keymap:\n"
	"  profiles:\n"
	"    default: { global: { \"C-c u d\": \"open https://default.example\" } }\n"
	"    vim:     { normal: { \"g s\": \"open https://vim.example\", \"Z Z\": \"\" } }\n"
	"    doom:    { leader: { bindings: { \"o g\": \"open https://doom.example\" } } }\n"
	"    emacs:   { global: { \"C-x C-r\": \"open https://emacs.example\", \"C-x k\": \"\" } }\n"
	"    mine:\n"
	"      inherit: doom\n"
	"      description: a user profile\n"
	"      global: { \"C-x C-s\": \"open https://example.com\" }\n"
	"      modules: { wmux: { prefix: C-a } }\n";

/* The user's own sequence per profile, and the one it unbinds. */
static const struct { const gchar *profile, *added, *command, *removed; } user_overrides[] = {
	{ "default", "C-c u d", "open https://default.example", NULL },
	{ "vim",     "g s",     "open https://vim.example",     "Z Z" },
	{ "doom",    "SPC o g", "open https://doom.example",    NULL },
	{ "emacs",   "C-x C-r", "open https://emacs.example",   "C-x k" },
};

static GsurfKeymapManager *
profiles_manager(void)
{
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GError) error = NULL;
	GsurfKeymapManager *km = gsurf_keymap_manager_new();

	g_assert_true(gsurf_config_load_from_data(config, user_config, -1, &error));
	g_assert_no_error(error);
	gsurf_keymap_manager_load_config(km, config);
	return km;
}

static const ProfileRow *
row_for(const gchar *name)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(profile_rows); i++)
		if (g_strcmp0(profile_rows[i].name, name) == 0)
			return &profile_rows[i];
	g_assert_not_reached();
	return NULL;
}

/* Every profile has a row, and every row a profile (a new built-in
 * profile must be added to the table). */
static void
test_profiles_listed(void)
{
	g_autoptr(GsurfKeymapManager) km = profiles_manager();
	g_auto(GStrv) names = gsurf_keymap_manager_list_profiles(km);
	guint i;

	g_assert_cmpuint(g_strv_length(names), ==, G_N_ELEMENTS(profile_rows));
	for (i = 0; names[i] != NULL; i++)
		g_assert_nonnull(row_for(names[i]));
	g_assert_cmpstr(gsurf_keymap_manager_get_profile_description(km, "mine"), ==,
		"a user profile");
}

/* Every command bound in every profile names an action or a registered
 * command (module commands as listed). */
static void
test_profile_commands_exist(gconstpointer data)
{
	const ProfileRow *row = data;
	g_autoptr(GsurfKeymapManager) km = profiles_manager();
	g_autoptr(GsurfKeymap) map = NULL;
	g_autoptr(GPtrArray) all = NULL;
	guint i;

	install_recorder();
	map = gsurf_keymap_manager_build_keymap(km, row->name, TRUE, "example.com", NULL);
	all = gsurf_keymap_list(map);
	g_assert_cmpuint(all->len, >=, row->min_bindings);
	for (i = 0; i < all->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(all, i);
		g_auto(GStrv) words = g_strsplit(e->command, " ", 2);

		if (!gsurf_module_manager_has_command(gsurf_module_manager_get_default(), words[0]))
			g_error("profile %s: %s is bound to '%s', which is no command",
				row->name, e->sequence, e->command);
	}
}

/* Typing every sequence of the profile's keymap, key by key, runs exactly
 * its command; the same in the typing keymap with typing=TRUE. */
static void
type_whole_keymap(GsurfKeymapManager *km, const ProfileRow *row, gboolean typing)
{
	g_autoptr(GsurfKeymap) map = gsurf_keymap_manager_build_keymap(km, row->name, !typing,
		NULL, NULL);
	g_autoptr(GPtrArray) all = gsurf_keymap_list(map);
	guint i;

	for (i = 0; i < all->len; i++) {
		GsurfKeymapEntry *e = g_ptr_array_index(all, i);
		g_autofree gchar *ran = NULL;
		GsurfKeymapFeed result;

		/* keymap-profile-next would switch away mid-table. */
		result = type_sequence(km, e->sequence, typing);
		if (result != GSURF_KEYMAP_FEED_DONE)
			g_error("profile %s: typing %s gave %d, not a run command",
				row->name, e->sequence, result);
		ran = take_recorded();
		if (g_strcmp0(ran, e->command) != 0)
			g_error("profile %s: %s ran '%s', not '%s'", row->name, e->sequence,
				ran != NULL ? ran : "(nothing)", e->command);
		if (g_strcmp0(e->command, "keymap-profile-next") == 0 ||
		    g_str_has_prefix(e->command, "keymap-profile "))
			gsurf_keymap_manager_set_profile(km, row->name, NULL);
	}
}

static void
test_profile_type_everything(gconstpointer data)
{
	const ProfileRow *row = data;
	g_autoptr(GsurfKeymapManager) km = profiles_manager();

	install_recorder();
	g_assert_true(gsurf_keymap_manager_set_profile(km, row->name, NULL));
	type_whole_keymap(km, row, FALSE);
	type_whole_keymap(km, row, TRUE);
}

/* The sequences that work while typing, and those that must not. */
static void
test_profile_typing(gconstpointer data)
{
	const ProfileRow *row = data;
	g_autoptr(GsurfKeymapManager) km = profiles_manager();
	guint i;

	install_recorder();
	gsurf_keymap_manager_set_profile(km, row->name, NULL);
	for (i = 0; row->typing[i] != NULL; i++) {
		g_auto(GStrv) pair = g_strsplit(row->typing[i], "=", 2);
		g_autofree gchar *ran = NULL;

		g_assert_cmpint(type_sequence(km, pair[0], TRUE), ==, GSURF_KEYMAP_FEED_DONE);
		ran = take_recorded();
		g_assert_cmpstr(ran, ==, pair[1]);
	}
	for (i = 0; row->not_typing[i] != NULL; i++) {
		g_autofree gchar *ran = NULL;

		/* Not the keymap's while typing: the key goes to the field. */
		g_assert_cmpint(type_sequence(km, row->not_typing[i], TRUE), ==,
			GSURF_KEYMAP_FEED_NONE);
		g_assert_false(gsurf_keymap_manager_is_pending(km));
		/* But it is in the normal state. */
		g_assert_cmpint(type_sequence(km, row->not_typing[i], FALSE), ==,
			GSURF_KEYMAP_FEED_DONE);
		ran = take_recorded();
		g_assert_nonnull(ran);
	}
}

/* What which-key lists after C-x. */
static void
test_profile_which_key(gconstpointer data)
{
	const ProfileRow *row = data;
	g_autoptr(GsurfKeymapManager) km = profiles_manager();
	Echo echo = { 0 };
	guint i;

	gsurf_keymap_manager_set_profile(km, row->name, NULL);
	g_signal_connect(km, "pending-changed", G_CALLBACK(on_pending), &echo);
	if (row->cx == NULL) {
		g_assert_cmpint(type_sequence(km, "C-x", FALSE), ==, GSURF_KEYMAP_FEED_NONE);
	} else {
		g_assert_cmpint(type_sequence(km, "C-x", FALSE), ==, GSURF_KEYMAP_FEED_PENDING);
		for (i = 0; row->cx[i] != NULL; i++)
			if (!echo_has_key(&echo, row->cx[i]))
				g_error("profile %s: which-key after C-x lacks %s", row->name, row->cx[i]);
		gsurf_keymap_manager_cancel(km);
	}
	g_signal_handlers_disconnect_by_data(km, &echo);
	echo_clear(&echo);
}

/* Each profile's module switches, after switching to it from every other
 * profile: nothing leaks from the profile before. */
static void
check_modules(GsurfKeymapManager *km, const ProfileRow *row)
{
	YamlMapping *modal = gsurf_keymap_manager_get_module_overrides(km, "modal");
	YamlMapping *wmux = gsurf_keymap_manager_get_module_overrides(km, "wmux");

	if (row->modal_enabled == NULL)
		g_assert_true(modal == NULL || !yaml_mapping_has_member(modal, "enabled"));
	else
		g_assert_cmpstr(yaml_mapping_get_string_member(modal, "enabled"), ==,
			row->modal_enabled);
	if (row->modal_normal_keys == NULL)
		g_assert_true(modal == NULL || !yaml_mapping_has_member(modal, "normal_keys"));
	else
		g_assert_cmpstr(yaml_mapping_get_string_member(modal, "normal_keys"), ==,
			row->modal_normal_keys);
	if (row->wmux_prefix == NULL)
		g_assert_true(wmux == NULL || !yaml_mapping_has_member(wmux, "prefix"));
	else
		g_assert_cmpstr(yaml_mapping_get_string_member(wmux, "prefix"), ==, row->wmux_prefix);
	if (row->wmux_root_cleared) {
		YamlMapping *root = yaml_mapping_get_mapping_member(wmux, "root_bindings");

		static const gchar *const keys[] = { "C-h", "C-j", "C-k", "C-l" };
		guint i;

		/* Each present and unbinding (empty or null). */
		for (i = 0; i < G_N_ELEMENTS(keys); i++) {
			const gchar *value;

			g_assert_true(yaml_mapping_has_member(root, keys[i]));
			value = yaml_mapping_get_string_member(root, keys[i]);
			g_assert_true(value == NULL || *value == '\0');
		}
	} else {
		g_assert_true(wmux == NULL || !yaml_mapping_has_member(wmux, "root_bindings"));
	}
}

static void
test_profile_switching(gconstpointer data)
{
	const ProfileRow *row = data;
	g_autoptr(GsurfKeymapManager) km = profiles_manager();
	guint i;

	for (i = 0; i < G_N_ELEMENTS(profile_rows); i++) {
		g_assert_true(gsurf_keymap_manager_set_profile(km, profile_rows[i].name, NULL));
		check_modules(km, &profile_rows[i]);
		g_assert_true(gsurf_keymap_manager_set_profile(km, row->name, NULL));
		g_assert_cmpstr(gsurf_keymap_manager_get_profile(km), ==, row->name);
		check_modules(km, row);
	}
}

/* A user override applies to its profile only. */
static void
test_profile_user_overrides(gconstpointer data)
{
	const ProfileRow *row = data;
	g_autoptr(GsurfKeymapManager) km = profiles_manager();
	g_autoptr(GsurfKeymapManager) plain = gsurf_keymap_manager_new();
	guint i;

	for (i = 0; i < G_N_ELEMENTS(user_overrides); i++) {
		g_autoptr(GsurfKeymap) map = gsurf_keymap_manager_build_keymap(km, row->name, TRUE,
			NULL, NULL);
		gboolean own = g_strcmp0(user_overrides[i].profile, row->name) == 0 ||
			/* mine inherits doom's overrides too. */
			(g_strcmp0(row->name, "mine") == 0 &&
			 g_strcmp0(user_overrides[i].profile, "doom") == 0);
		const gchar *command = NULL;

		if (own) {
			g_assert_cmpint(gsurf_keymap_lookup_sequence(map, user_overrides[i].added,
				&command), ==, GSURF_KEYMAP_MATCH_COMMAND);
			g_assert_cmpstr(command, ==, user_overrides[i].command);
			if (user_overrides[i].removed != NULL)
				g_assert_cmpint(gsurf_keymap_lookup_sequence(map,
					user_overrides[i].removed, NULL), ==, GSURF_KEYMAP_MATCH_NONE);
		} else {
			/* Others: as built in (an unbind elsewhere does not reach here). */
			g_assert_false(gsurf_keymap_lookup_sequence(map, user_overrides[i].added,
				&command) == GSURF_KEYMAP_MATCH_COMMAND &&
				g_strcmp0(command, user_overrides[i].command) == 0);
			if (user_overrides[i].removed != NULL &&
			    gsurf_keymap_manager_has_profile(plain, row->name)) {
				g_autoptr(GsurfKeymap) builtin = gsurf_keymap_manager_build_keymap(plain,
					row->name, TRUE, NULL, NULL);

				g_assert_cmpint(gsurf_keymap_lookup_sequence(map,
					user_overrides[i].removed, NULL), ==,
					gsurf_keymap_lookup_sequence(builtin, user_overrides[i].removed, NULL));
			}
		}
	}
}

/* ================================================================== */
/* docs/keymap.org                                                     */
/* ================================================================== */

static gchar *
read_doc(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);
	g_autofree gchar *path = g_build_filename(dir, "..", "..", "docs", "keymap.org", NULL);
	g_autoptr(GError) error = NULL;
	gchar *text = NULL;

	if (!g_file_get_contents(path, &text, NULL, &error))
		g_error("cannot read %s: %s", path, error->message);
	return text;
}

/* Org table cell text: ~code~ (or =verbatim=) markup and surrounding
 * blanks removed. */
static gchar *
cell_text(const gchar *cell)
{
	g_autofree gchar *t = g_strstrip(g_strdup(cell));
	gsize len = strlen(t);

	if (len >= 2 && ((t[0] == '=' && t[len - 1] == '=') || (t[0] == '~' && t[len - 1] == '~')))
		return g_strndup(t + 1, len - 2);
	return g_strdup(t);
}

/* The rows of the table under "** Profile: =NAME=" in docs/keymap.org:
 * "| ~keys~ | state | ~command~ | description |". Returns key|state|command. */
static GPtrArray *
doc_rows(const gchar *doc, const gchar *profile)
{
	g_autofree gchar *heading = g_strdup_printf("** Profile: =%s=", profile);
	g_auto(GStrv) lines = g_strsplit(doc, "\n", -1);
	GPtrArray *rows = g_ptr_array_new_with_free_func(g_free);
	gboolean in = FALSE;
	guint i;

	for (i = 0; lines[i] != NULL; i++) {
		const gchar *line = lines[i];

		if (g_str_has_prefix(line, "*")) {
			in = g_str_has_prefix(line, heading);
			continue;
		}
		if (!in || !g_str_has_prefix(line, "| ") || g_str_has_prefix(line, "| Keys"))
			continue;
		{
			g_auto(GStrv) cells = g_strsplit(line + 1, "|", -1);
			g_autofree gchar *keys = NULL, *state = NULL, *command = NULL;

			if (g_strv_length(cells) < 4)
				continue;
			keys = cell_text(cells[0]);
			state = cell_text(cells[1]);
			command = cell_text(cells[2]);
			g_ptr_array_add(rows, g_strdup_printf("%s|%s|%s", keys, state, command));
		}
	}
	return rows;
}

/* The docs list exactly the built-in bindings of each built-in profile:
 * every row resolves in its state, and every binding has a row. */
static void
test_docs_tables(void)
{
	g_autoptr(GsurfKeymapManager) km = gsurf_keymap_manager_new();
	g_autofree gchar *doc = read_doc();
	g_auto(GStrv) names = gsurf_keymap_manager_list_profiles(km);
	guint p;

	for (p = 0; names[p] != NULL; p++) {
		g_autoptr(GPtrArray) rows = doc_rows(doc, names[p]);
		g_autoptr(GsurfKeymap) normal = gsurf_keymap_manager_build_keymap(km, names[p], TRUE,
			NULL, NULL);
		g_autoptr(GsurfKeymap) typing = gsurf_keymap_manager_build_keymap(km, names[p], FALSE,
			NULL, NULL);
		g_autoptr(GPtrArray) all = gsurf_keymap_list(normal);
		g_autoptr(GHashTable) documented = g_hash_table_new_full(g_str_hash, g_str_equal,
			g_free, NULL);
		guint i;

		for (i = 0; i < rows->len; i++) {
			g_auto(GStrv) f = g_strsplit(g_ptr_array_index(rows, i), "|", 3);
			const gchar *command = NULL;
			const gchar *seq = f[0];

			if (gsurf_keymap_lookup_sequence(normal, seq, &command) !=
			        GSURF_KEYMAP_MATCH_COMMAND || g_strcmp0(command, f[2]) != 0)
				g_error("docs/keymap.org, %s: %s is documented as '%s' but is '%s'",
					names[p], seq, f[2], command != NULL ? command : "(unbound)");
			/* global: also while typing; normal and leader: not. */
			if (g_strcmp0(f[1], "global") == 0) {
				g_assert_cmpint(gsurf_keymap_lookup_sequence(typing, seq, NULL), ==,
					GSURF_KEYMAP_MATCH_COMMAND);
			} else if (g_strcmp0(f[1], "normal") == 0 || g_strcmp0(f[1], "leader") == 0 ||
			           g_strcmp0(f[1], "localleader") == 0) {
				if (gsurf_keymap_lookup_sequence(typing, seq, NULL) ==
				        GSURF_KEYMAP_MATCH_COMMAND)
					g_error("docs/keymap.org, %s: %s (%s) also works while typing",
						names[p], seq, f[1]);
			} else {
				g_error("docs/keymap.org, %s: %s has the unknown state '%s'",
					names[p], seq, f[1]);
			}
			g_hash_table_add(documented, g_strdup(seq));
		}

		/* Every binding has a row, except the alt-key copies of the leader
		 * maps (M-SPC ...), which the docs describe once. */
		for (i = 0; i < all->len; i++) {
			GsurfKeymapEntry *e = g_ptr_array_index(all, i);

			if (g_str_has_prefix(e->sequence, "M-SPC "))
				continue;
			if (!g_hash_table_contains(documented, e->sequence))
				g_error("docs/keymap.org, %s: %s (%s) has no row", names[p], e->sequence,
					e->command);
		}
	}
}

int
main(int argc, char *argv[])
{
	guint i;

	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/keymap/trie", test_trie);
	g_test_add_func("/gsurf/keymap/trie-rebind", test_trie_rebind);
	g_test_add_func("/gsurf/keymap/trie-merge", test_trie_merge);
	g_test_add_func("/gsurf/keymap/trie-merge-labels-only", test_trie_merge_labels_only);
	g_test_add_func("/gsurf/keymap/trie-continuations", test_trie_continuations);
	g_test_add_func("/gsurf/keymap/manager/builtins", test_manager_builtins);
	g_test_add_func("/gsurf/keymap/manager/inherit", test_manager_inherit);
	g_test_add_func("/gsurf/keymap/manager/states", test_manager_states);
	g_test_add_func("/gsurf/keymap/manager/config", test_manager_config);
	g_test_add_func("/gsurf/keymap/manager/label-only", test_manager_label_only);
	g_test_add_func("/gsurf/keymap/manager/config-bad-profile", test_manager_config_bad_profile);
	g_test_add_func("/gsurf/keymap/manager/module-overrides", test_manager_module_overrides);
	g_test_add_func("/gsurf/keymap/manager/feed", test_feed);
	g_test_add_func("/gsurf/keymap/manager/passthrough", test_passthrough);
	g_test_add_func("/gsurf/keymap/manager/passthrough-config", test_passthrough_config);
	g_test_add_func("/gsurf/keymap/manager/which-key-delay", test_which_key_delay);
	g_test_add_func("/gsurf/keymap/commands/execute", test_execute_command);
	g_test_add_func("/gsurf/keymap/commands/modules", test_module_commands);
	g_test_add_func("/gsurf/keymap/profiles/listed", test_profiles_listed);
	g_test_add_func("/gsurf/keymap/docs/tables", test_docs_tables);

	/* The per-profile tests, one set per row. */
	for (i = 0; i < G_N_ELEMENTS(profile_rows); i++) {
		const ProfileRow *row = &profile_rows[i];
		g_autofree gchar *p1 = g_strdup_printf("/gsurf/keymap/profile/%s/commands-exist", row->name);
		g_autofree gchar *p2 = g_strdup_printf("/gsurf/keymap/profile/%s/type-everything", row->name);
		g_autofree gchar *p3 = g_strdup_printf("/gsurf/keymap/profile/%s/typing", row->name);
		g_autofree gchar *p4 = g_strdup_printf("/gsurf/keymap/profile/%s/which-key", row->name);
		g_autofree gchar *p5 = g_strdup_printf("/gsurf/keymap/profile/%s/switching", row->name);
		g_autofree gchar *p6 = g_strdup_printf("/gsurf/keymap/profile/%s/user-overrides", row->name);

		g_test_add_data_func(p1, row, test_profile_commands_exist);
		g_test_add_data_func(p2, row, test_profile_type_everything);
		g_test_add_data_func(p3, row, test_profile_typing);
		g_test_add_data_func(p4, row, test_profile_which_key);
		g_test_add_data_func(p5, row, test_profile_switching);
		g_test_add_data_func(p6, row, test_profile_user_overrides);
	}

	return g_test_run();
}
