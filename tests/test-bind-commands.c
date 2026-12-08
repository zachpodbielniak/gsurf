/*
 * test-bind-commands.c - Keys and mouse buttons bound to commands / C callbacks
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Covers (since 0.8.1):
 *   - gsurf_config_set_keybind_command() / _set_mousebind_command() and
 *     their getters: normalization, one binding per key (an action and
 *     a command replace each other), unbinding;
 *   - YAML: a `keybinds:` / `mousebinds:` value that is an action binds
 *     the action, any other value is a command line, `none` removes
 *     either; config-reload carries command bindings over;
 *   - gsurf_config_bind_key_func() / _bind_mouse_func(): the callback is
 *     registered as a command, bound, described in M-x and the keybind
 *     help, refused (and its data freed) for an action's name or a bad
 *     binding;
 *   - gsurf_module_manager_dispatch_bound_command(): runs the callback
 *     with the window and view given, passes no argument, reports an
 *     unknown or failing command and still consumes the press, ignores
 *     action bindings, and is refused in kiosk mode.
 */

#include <gsurf.h>
#include <string.h>

/* --- a callback that records its calls --- */

typedef struct {
	guint        calls;
	GsurfWindow *window;
	GsurfView   *view;
	gchar       *args;
	gboolean     fail;
	gboolean     freed;
} Probe;

static gboolean
probe_func(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
           GError **error)
{
	Probe *probe = user_data;

	probe->calls++;
	probe->window = window;
	probe->view = view;
	g_free(probe->args);
	probe->args = g_strdup(args);
	if (probe->fail) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_FAILED, "probe says no");
		return FALSE;
	}
	return TRUE;
}

static void
probe_destroy(gpointer user_data)
{
	((Probe *)user_data)->freed = TRUE;
}

static void
probe_clear(Probe *probe)
{
	g_clear_pointer(&probe->args, g_free);
}

static GsurfConfig *
config_from(const gchar *yaml)
{
	g_autoptr(GError) error = NULL;
	GsurfConfig *config = gsurf_config_new();

	if (yaml != NULL) {
		g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
		g_assert_no_error(error);
	}
	return config;
}

/* ===== the config API ===== */

static void
test_set_get(void)
{
	g_autoptr(GsurfConfig) config = config_from(NULL);

	/* 1. A key bound to a command line, found however it is spelled. */
	gsurf_config_set_keybind_command(config, "ctrl+y", "  open https://example.org  ");
	g_assert_cmpstr(gsurf_config_get_keybind_command(config, "Ctrl+y"), ==,
		"open https://example.org");
	g_assert_cmpint(gsurf_config_get_keybind_action(config, "Ctrl+y"), ==, GSURF_ACTION_NONE);

	/* 2. An action on the same key replaces the command, and back. */
	gsurf_config_set_keybind(config, "Ctrl+y", GSURF_ACTION_RELOAD);
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+y"));
	g_assert_cmpint(gsurf_config_get_keybind_action(config, "Ctrl+y"), ==, GSURF_ACTION_RELOAD);
	gsurf_config_set_keybind_command(config, "Ctrl+y", "yank-title");
	g_assert_cmpint(gsurf_config_get_keybind_action(config, "Ctrl+y"), ==, GSURF_ACTION_NONE);
	g_assert_cmpstr(gsurf_config_get_keybind_command(config, "Ctrl+y"), ==, "yank-title");

	/* 3. NULL and "" unbind; so does GSURF_ACTION_NONE. */
	gsurf_config_set_keybind_command(config, "Ctrl+y", "");
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+y"));
	gsurf_config_set_keybind_command(config, "Ctrl+y", "x");
	gsurf_config_set_keybind(config, "Ctrl+y", GSURF_ACTION_NONE);
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+y"));

	/* 4. Buttons: the same rules, a separate table. */
	gsurf_config_set_mousebind(config, "Button8", GSURF_ACTION_BACK);
	gsurf_config_set_mousebind_command(config, "Button8", "tab-open https://example.org");
	g_assert_cmpint(gsurf_config_get_mousebind_action(config, "Button8"), ==, GSURF_ACTION_NONE);
	g_assert_cmpstr(gsurf_config_get_mousebind_command(config, "Button8"), ==,
		"tab-open https://example.org");
	g_assert_null(gsurf_config_get_keybind_command(config, "Button8"));
	gsurf_config_set_mousebind_command(config, "Button8", NULL);
	g_assert_null(gsurf_config_get_mousebind_command(config, "Button8"));

	/* 5. NULL bindings are ignored. */
	gsurf_config_set_keybind_command(config, NULL, "x");
	g_assert_null(gsurf_config_get_keybind_command(config, NULL));
}

/* YAML: an action's name is an action; anything else is a command. */
static void
test_yaml(void)
{
	g_autoptr(GsurfConfig) config = config_from(
		"keybinds:\n"
		"  \"Ctrl+r\": reload\n"
		"  \"Ctrl+y\": \"open https://example.org\"\n"
		"  \"Ctrl+u\": yank-title\n"
		"mousebinds:\n"
		"  Button8: back\n"
		"  Button9: \"js history.forward()\"\n");
	g_autoptr(GsurfConfig) fresh = NULL;
	g_autoptr(GHashTable) listed = NULL;

	g_assert_cmpint(gsurf_config_get_keybind_action(config, "Ctrl+r"), ==, GSURF_ACTION_RELOAD);
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+r"));
	g_assert_cmpstr(gsurf_config_get_keybind_command(config, "Ctrl+y"), ==,
		"open https://example.org");
	g_assert_cmpstr(gsurf_config_get_keybind_command(config, "Ctrl+u"), ==, "yank-title");
	g_assert_cmpint(gsurf_config_get_mousebind_action(config, "Button8"), ==, GSURF_ACTION_BACK);
	g_assert_cmpstr(gsurf_config_get_mousebind_command(config, "Button9"), ==,
		"js history.forward()");
	listed = gsurf_config_list_keybind_commands(config);
	g_assert_cmpuint(g_hash_table_size(listed), ==, 2);

	/* A later document: `none` removes a command binding too, and an
	 * action replaces one. */
	g_assert_true(gsurf_config_load_from_data(config,
		"keybinds:\n  \"Ctrl+y\": none\n  \"Ctrl+u\": stop\n"
		"mousebinds:\n  Button9: none\n", -1, NULL));
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+y"));
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+u"));
	g_assert_cmpint(gsurf_config_get_keybind_action(config, "Ctrl+u"), ==, GSURF_ACTION_STOP);
	g_assert_null(gsurf_config_get_mousebind_command(config, "Button9"));

	/* config-reload carries the command bindings over. */
	fresh = config_from("keybinds:\n  \"Ctrl+k\": \"layout-command split-window -h\"\n");
	gsurf_config_reload_from(config, fresh);
	g_assert_cmpstr(gsurf_config_get_keybind_command(config, "Ctrl+k"), ==,
		"layout-command split-window -h");
	g_assert_cmpint(gsurf_config_get_keybind_action(config, "Ctrl+u"), ==, GSURF_ACTION_NONE);
}

/* ===== callbacks ===== */

static void
test_bind_func(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GsurfConfig) config = config_from(NULL);
	g_autoptr(GPtrArray) commands = NULL;
	Probe probe = { 0 };
	Probe refused = { 0 };
	gboolean described = FALSE;
	guint i;

	/* 1. Registered as a command and bound to the key. */
	g_assert_true(gsurf_config_bind_key_func(config, "ctrl+alt+y", "test-yank",
		"Yank for the test", probe_func, &probe, probe_destroy));
	g_assert_true(gsurf_module_manager_has_command(mgr, "test-yank"));
	g_assert_cmpstr(gsurf_module_manager_get_command_description(mgr, "test-yank"), ==,
		"Yank for the test");
	g_assert_cmpstr(gsurf_config_get_keybind_command(config, "Ctrl+Alt+y"), ==, "test-yank");
	commands = gsurf_module_manager_list_commands(mgr);
	for (i = 0; i < commands->len; i++)
		if (g_strcmp0(gsurf_keybind_help_get_key(g_ptr_array_index(commands, i)), "test-yank") == 0)
			described = TRUE;
	g_assert_true(described);

	/* 2. A button; no description: the name. */
	g_assert_true(gsurf_config_bind_mouse_func(config, "Button9", "test-button", NULL,
		probe_func, &probe, NULL));
	g_assert_cmpstr(gsurf_module_manager_get_command_description(mgr, "test-button"), ==,
		"test-button");
	g_assert_cmpstr(gsurf_config_get_mousebind_command(config, "Button9"), ==, "test-button");

	/* 3. Refused: an action's name, a bad key, no function. The data is
	 *    freed, nothing is registered or bound. */
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*cannot bind to 'reload' (the name of an action)*");
	g_assert_false(gsurf_config_bind_key_func(config, "Ctrl+F12", "reload", NULL,
		probe_func, &refused, probe_destroy));
	g_test_assert_expected_messages();
	g_assert_true(refused.freed);
	g_assert_null(gsurf_config_get_keybind_command(config, "Ctrl+F12"));
	refused.freed = FALSE;
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*key '': cannot bind*not a valid binding*");
	g_assert_false(gsurf_config_bind_key_func(config, "", "test-other", NULL,
		probe_func, &refused, probe_destroy));
	g_test_assert_expected_messages();
	g_assert_true(refused.freed);
	g_assert_false(gsurf_module_manager_has_command(mgr, "test-other"));
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*no name or function*");
	g_assert_false(gsurf_config_bind_mouse_func(config, "Button2", "test-other", NULL,
		NULL, NULL, NULL));
	g_test_assert_expected_messages();

	/* 4. Unregistering frees the data. */
	gsurf_module_manager_unregister_command(mgr, "test-yank");
	g_assert_true(probe.freed);
	gsurf_module_manager_unregister_command(mgr, "test-button");
	probe_clear(&probe);
}

/* What the gsurf binary does with a key or button no module took. */
static void
test_dispatch(void)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	g_autoptr(GsurfConfig) config = config_from(NULL);
	g_autoptr(GsurfConfig) kiosk = config_from(NULL);
	Probe probe = { 0 };

	g_assert_true(gsurf_config_bind_key_func(config, "Ctrl+y", "test-dispatch", NULL,
		probe_func, &probe, NULL));
	gsurf_config_set_mousebind_command(config, "Button9", "test-dispatch");
	gsurf_config_set_keybind(config, "Ctrl+r", GSURF_ACTION_RELOAD);

	/* 1. A key bound to the callback runs it, with no argument. */
	g_assert_true(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Ctrl+y", FALSE));
	g_assert_cmpuint(probe.calls, ==, 1);
	g_assert_null(probe.args);

	/* 2. A button too; the key table is not the button table. */
	g_assert_true(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Button9", TRUE));
	g_assert_cmpuint(probe.calls, ==, 2);
	g_assert_false(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Button9", FALSE));

	/* 3. Not a command binding: an action, or nothing. */
	g_assert_false(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Ctrl+r", FALSE));
	g_assert_false(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Ctrl+q", FALSE));
	g_assert_cmpuint(probe.calls, ==, 2);

	/* 4. A failing callback and an unknown command are reported; the
	 *    press is still consumed. */
	probe.fail = TRUE;
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*key 'Ctrl+y' -> 'test-dispatch': probe says no*");
	g_assert_true(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Ctrl+y", FALSE));
	g_test_assert_expected_messages();
	probe.fail = FALSE;
	gsurf_config_set_keybind_command(config, "Ctrl+u", "no-such-command");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*'no-such-command' is not a command or an action*");
	g_assert_true(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Ctrl+u", FALSE));
	g_test_assert_expected_messages();

	/* 5. Kiosk mode (a PWA) refuses registered commands. */
	kiosk->kiosk = TRUE;
	gsurf_config_set_default(kiosk);
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING, "*not allowed in kiosk mode*");
	g_assert_true(gsurf_module_manager_dispatch_bound_command(mgr, config, NULL, NULL,
		"Ctrl+y", FALSE));
	g_test_assert_expected_messages();
	gsurf_config_set_default(NULL);
	g_assert_cmpuint(probe.calls, ==, 3);

	gsurf_module_manager_unregister_command(mgr, "test-dispatch");
	probe_clear(&probe);
}

/* Keys bound to commands show in the keybind help, with the command's
 * description when it is registered and the line itself otherwise. */
static void
test_help(void)
{
	g_autoptr(GsurfModuleManager) mgr = gsurf_module_manager_new();
	g_autoptr(GsurfConfig) config = config_from(NULL);
	g_autoptr(GPtrArray) rows = NULL;
	Probe probe = { 0 };
	gboolean seen_registered = FALSE;
	gboolean seen_line = FALSE;
	guint i;

	gsurf_module_manager_register_command(mgr, "test-help", "Help row", GSURF_COMMAND_NONE,
		probe_func, &probe, NULL);
	gsurf_config_set_keybind_command(config, "Ctrl+y", "test-help");
	gsurf_config_set_keybind_command(config, "Ctrl+u", "open https://example.org");
	gsurf_module_manager_set_config(mgr, config);
	rows = gsurf_module_manager_collect_keybinds(mgr);
	for (i = 0; i < rows->len; i++) {
		GsurfKeybindHelp *row = g_ptr_array_index(rows, i);

		if (g_strcmp0(gsurf_keybind_help_get_key(row), "Ctrl+y") == 0) {
			g_assert_cmpstr(gsurf_keybind_help_get_description(row), ==, "Help row");
			g_assert_cmpstr(gsurf_keybind_help_get_action(row), ==, "test-help");
			seen_registered = TRUE;
		}
		if (g_strcmp0(gsurf_keybind_help_get_key(row), "Ctrl+u") == 0) {
			g_assert_cmpstr(gsurf_keybind_help_get_description(row), ==,
				"open https://example.org");
			seen_line = TRUE;
		}
	}
	g_assert_true(seen_registered);
	g_assert_true(seen_line);
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/bind-commands/set-get", test_set_get);
	g_test_add_func("/gsurf/bind-commands/yaml", test_yaml);
	g_test_add_func("/gsurf/bind-commands/bind-func", test_bind_func);
	g_test_add_func("/gsurf/bind-commands/dispatch", test_dispatch);
	g_test_add_func("/gsurf/bind-commands/help", test_help);
	return g_test_run();
}
