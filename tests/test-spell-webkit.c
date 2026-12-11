/*
 * test-spell-webkit.c - Spell checking on real WebKit contexts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * With WebKitGTK 4.1 (GTK3) or 6.0 (GTK4):
 *   - browser.spell_check and browser.spell_languages reach the web
 *     context of a new view, and (4.1) the separate context of a
 *     container's view too;
 *   - the spell-check-toggle command flips every one of those contexts at
 *     once, and back;
 *   - a config with spell checking off leaves new contexts off;
 *   - gsurf's context-menu handler (its "Open Link in New Tab" rework and
 *     the modules' entries) keeps WebKit's spelling entries (guesses,
 *     ignore, learn) in place, first and in order.
 * The dictionaries asserted are the ones installed (hunspell-en-US on
 * Fedora): WebKit reports only languages enchant can load. Runs only with
 * GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

/* The web context @view browses with. */
static WebKitWebContext *
context_of(GsurfView *view)
{
	return webkit_web_view_get_context(gsurf_webkit_test_native(view));
}

/* Whether enchant can load @name here (a dictionary is installed). */
static gboolean
have_dictionary(const gchar *name)
{
	g_autofree gchar *aff = g_strdup_printf("/usr/share/hunspell/%s.aff", name);
	g_autofree gchar *myspell = g_strdup_printf("/usr/share/myspell/%s.aff", name);

	return g_file_test(aff, G_FILE_TEST_EXISTS) || g_file_test(myspell, G_FILE_TEST_EXISTS);
}

/* A default config from @yaml. */
static GsurfConfig *
use_config(const gchar *yaml)
{
	g_autoptr(GError) error = NULL;
	GsurfConfig *config = gsurf_config_new();

	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(config);
	return config;
}

/* 1. The config reaches every context; the toggle flips them all. */
static void
test_contexts_and_toggle(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) manager = NULL;
	g_autoptr(GsurfView) plain = NULL;
	g_autoptr(GsurfView) contained = NULL;
	g_autoptr(GError) error = NULL;
	WebKitWebContext *contexts[2];
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	config = use_config("browser:\n  spell_check: true\n  spell_languages: [en-US]\n");
	plain = gsurf_view_new();
	contained = gsurf_view_new_full(NULL, GSURF_CONTAINER_TEMPORARY, NULL, FALSE);
	contexts[0] = context_of(plain);
	contexts[1] = context_of(contained);
#ifdef GSURF_BACKEND_GTK3
	/* 4.1 isolates containers by context: there are two to reach. */
	g_assert_true(contexts[0] != contexts[1]);
#endif

	/* 1. On, with the configured dictionary, everywhere. */
	for (i = 0; i < G_N_ELEMENTS(contexts); i++) {
		const gchar * const *languages =
			webkit_web_context_get_spell_checking_languages(contexts[i]);

		g_assert_true(webkit_web_context_get_spell_checking_enabled(contexts[i]));
		if (have_dictionary("en_US")) {
			g_assert_nonnull(languages);
			g_assert_true(g_strv_contains(languages, "en_US"));
		}
	}

	/* 2. The command flips every context, and back. */
	manager = gsurf_module_manager_new();
	g_assert_true(gsurf_module_manager_execute_command(manager, NULL, plain,
		"spell-check-toggle", &error));
	g_assert_no_error(error);
	g_assert_false(config->spell_check);
	for (i = 0; i < G_N_ELEMENTS(contexts); i++)
		g_assert_false(webkit_web_context_get_spell_checking_enabled(contexts[i]));
	g_assert_true(gsurf_module_manager_execute_command(manager, NULL, contained,
		"spell-check-toggle", &error));
	g_assert_true(config->spell_check);
	for (i = 0; i < G_N_ELEMENTS(contexts); i++)
		g_assert_true(webkit_web_context_get_spell_checking_enabled(contexts[i]));

	/* 3. Off in the config: a new view's context is off. */
	g_clear_object(&contained);
	g_assert_true(gsurf_config_load_from_data(config, "browser:\n  spell_check: false\n", -1,
		&error));
	contained = gsurf_view_new_full(NULL, GSURF_CONTAINER_TEMPORARY, NULL, FALSE);
	g_assert_false(webkit_web_context_get_spell_checking_enabled(context_of(contained)));

	g_clear_object(&contained);
	g_clear_object(&plain);
	gsurf_config_set_default(NULL);
}

/* 2. Without spell_languages, the page languages pick the dictionaries. */
static void
test_languages_follow_browser_languages(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfView) view = NULL;
	const gchar * const *languages;

	if (!gsurf_webkit_test_init())
		return;
	if (!have_dictionary("en_GB")) {
		g_test_skip("no en_GB dictionary (hunspell-en-GB)");
		return;
	}
	config = use_config("browser:\n  languages: [en-GB]\n  spell_languages: []\n");
	view = gsurf_view_new();
	languages = webkit_web_context_get_spell_checking_languages(context_of(view));
	g_assert_nonnull(languages);
	g_assert_true(g_strv_contains(languages, "en_GB"));
	g_clear_object(&view);
	gsurf_config_set_default(NULL);
}

/* The stock actions of @menu's items, in order, as a string. */
static gchar *
menu_actions(WebKitContextMenu *menu)
{
	GString *out = g_string_new(NULL);
	GList *l;

	for (l = webkit_context_menu_get_items(menu); l != NULL; l = l->next)
		g_string_append_printf(out, "%d,",
			(gint)webkit_context_menu_item_get_stock_action(l->data));
	return g_string_free(out, FALSE);
}

/* 3. gsurf's menu rework leaves the spelling entries alone. */
static void
test_menu_keeps_spelling(void)
{
	g_autoptr(GsurfView) view = NULL;
	g_autoptr(WebKitContextMenu) menu = NULL;
	g_autoptr(WebKitHitTestResult) hit = NULL;
	g_autofree gchar *before = NULL;
	g_autofree gchar *after = NULL;
	gboolean handled = TRUE;

	if (!gsurf_webkit_test_init())
		return;
	view = gsurf_view_new();
	menu = webkit_context_menu_new();
	webkit_context_menu_append(menu, webkit_context_menu_item_new_from_stock_action_with_label(
		WEBKIT_CONTEXT_MENU_ACTION_SPELLING_GUESS, "hello"));
	webkit_context_menu_append(menu, webkit_context_menu_item_new_from_stock_action_with_label(
		WEBKIT_CONTEXT_MENU_ACTION_SPELLING_GUESS, "help"));
	webkit_context_menu_append(menu,
		webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_NO_GUESSES_FOUND));
	webkit_context_menu_append(menu,
		webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_IGNORE_SPELLING));
	webkit_context_menu_append(menu,
		webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_LEARN_SPELLING));
	webkit_context_menu_append(menu,
		webkit_context_menu_item_new_from_stock_action(WEBKIT_CONTEXT_MENU_ACTION_PASTE));
	hit = g_object_new(WEBKIT_TYPE_HIT_TEST_RESULT,
		"context", WEBKIT_HIT_TEST_RESULT_CONTEXT_DOCUMENT |
		           WEBKIT_HIT_TEST_RESULT_CONTEXT_EDITABLE, NULL);
	before = menu_actions(menu);

	/* What WebKit does on a right click: gsurf's handler runs. */
#ifdef GSURF_BACKEND_GTK4
	g_signal_emit_by_name(gsurf_webkit_test_native(view), "context-menu", menu, hit, &handled);
#else
	g_signal_emit_by_name(gsurf_webkit_test_native(view), "context-menu", menu, NULL, hit,
		&handled);
#endif
	g_assert_false(handled);   /* the menu is shown, not swallowed */
	after = menu_actions(menu);

	/* Every entry WebKit offered is still there, first and in order. */
	g_assert_true(g_str_has_prefix(after, before));
	g_clear_object(&view);
}

int
main(int argc, char *argv[])
{
	g_autofree gchar *home = g_dir_make_tmp("gsurf-spell-gui-XXXXXX", NULL);
	g_autofree gchar *data = g_build_filename(home, "data", NULL);
	g_autofree gchar *cache = g_build_filename(home, "cache", NULL);
	gint result;

	/* Keep WebKit's and the temporary containers' data out of the home. */
	g_setenv("XDG_DATA_HOME", data, TRUE);
	g_setenv("XDG_CACHE_HOME", cache, TRUE);
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/spell/webkit/contexts-and-toggle", test_contexts_and_toggle);
	g_test_add_func("/gsurf/spell/webkit/languages-follow-browser-languages",
		test_languages_follow_browser_languages);
	g_test_add_func("/gsurf/spell/webkit/menu-keeps-spelling", test_menu_keeps_spelling);
	result = g_test_run();

	gsurf_test_rmtree(home);
	return result;
}
