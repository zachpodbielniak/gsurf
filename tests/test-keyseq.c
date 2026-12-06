/*
 * test-keyseq.c - Emacs-style key notation and key events (gsurf-keyseq)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every spelling of a key must name the same canonical key, and a key
 * event must name it exactly as a profile writes it: that equality is
 * what makes a configured sequence match a typed one.
 */

#include <gsurf.h>
#include <gdk/gdk.h>

/* Spellings of one key and the canonical name they all give. */
typedef struct {
	const gchar *spelling;
	const gchar *canonical;
} Spelling;

static const Spelling spellings[] = {
	/* Modifiers, both notations, any order of words. */
	{ "C-x", "C-x" },          { "Ctrl+x", "C-x" },      { "control+x", "C-x" },
	{ "M-x", "M-x" },          { "Alt+x", "M-x" },       { "Meta+x", "M-x" },
	{ "A-x", "M-x" },          { "s-a", "s-a" },         { "Super+a", "s-a" },
	{ "C-M-x", "C-M-x" },      { "Alt+Ctrl+x", "C-M-x" },
	/* A letter carries Shift in its case. */
	{ "G", "G" },              { "S-g", "G" },           { "Shift+g", "G" },
	{ "C-P", "C-P" },          { "C-S-p", "C-P" },       { "Ctrl+Shift+p", "C-P" },
	{ "Ctrl+Shift+P", "C-P" },
	/* Printable keys stand for the character Shift types. */
	{ ":", ":" },              { "colon", ":" },         { "Shift+semicolon", ":" },
	{ "S-;", ":" },            { ">", ">" },             { "Shift+period", ">" },
	{ "M-<", "M-<" },          { "Alt+less", "M-<" },    { "M-S-,", "M-<" },
	{ "!", "!" },              { "S-1", "!" },           { "?", "?" },
	{ "question", "?" },       { "]", "]" },             { "bracketright", "]" },
	{ "C--", "C--" },          { "Ctrl+minus", "C--" },  { "C-+", "C-+" },
	{ "Ctrl+plus", "C-+" },    { "Ctrl++", "C-+" },      { "C-=", "C-=" },
	{ "`", "`" },              { "#", "#" },
	/* Named keys. */
	{ "SPC", "SPC" },          { "space", "SPC" },       { "Space", "SPC" },
	{ "M-SPC", "M-SPC" },      { "TAB", "TAB" },         { "Tab", "TAB" },
	{ "S-TAB", "S-TAB" },      { "Shift+Tab", "S-TAB" }, { "ISO_Left_Tab", "S-TAB" },
	{ "RET", "RET" },          { "Return", "RET" },      { "<return>", "RET" },
	{ "enter", "RET" },        { "ESC", "ESC" },         { "Escape", "ESC" },
	{ "<escape>", "ESC" },     { "DEL", "DEL" },         { "BackSpace", "DEL" },
	{ "Delete", "Delete" },    { "<delete>", "Delete" },
	{ "F5", "F5" },            { "f5", "F5" },           { "<f5>", "F5" },
	{ "Left", "Left" },        { "<left>", "Left" },     { "left", "Left" },
	{ "C-M-S-Left", "C-M-S-Left" }, { "Ctrl+Alt+Shift+Left", "C-M-S-Left" },
	{ "Home", "Home" },        { "Page_Down", "Page_Down" }, { "pgdn", "Page_Down" },
};

/* Every spelling normalizes to its canonical key, and the canonical key
 * to itself. */
static void
test_normalize(void)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(spellings); i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *key = gsurf_keyseq_normalize_key(spellings[i].spelling, &error);
		g_autofree gchar *again = NULL;

		g_assert_no_error(error);
		g_assert_cmpstr(key, ==, spellings[i].canonical);
		again = gsurf_keyseq_normalize_key(key, &error);
		g_assert_no_error(error);
		g_assert_cmpstr(again, ==, key);
	}
}

/* What is not a key is an error, never a guess. */
static void
test_normalize_errors(void)
{
	static const gchar *const bad[] = { "nosuchkey", "C-", "C-nosuch", "Shift_L", "Control_R" };
	g_autoptr(GError) error = NULL;
	guint i;

	g_assert_null(gsurf_keyseq_normalize_key("", &error));
	g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY);
	g_clear_error(&error);
	g_assert_null(gsurf_keyseq_normalize_key(NULL, &error));
	g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY);
	g_clear_error(&error);
	for (i = 0; i < G_N_ELEMENTS(bad); i++) {
		g_assert_null(gsurf_keyseq_normalize_key(bad[i], &error));
		g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_UNKNOWN_KEY);
		g_clear_error(&error);
	}
}

/* An event as GDK reports it, and the key a profile writes for it. */
typedef struct {
	guint        keyval;
	guint        mods;
	const gchar *expected;
} Event;

static const Event events[] = {
	{ GDK_KEY_x,            GSURF_MOD_CTRL,                    "C-x" },
	{ GDK_KEY_x,            GSURF_MOD_ALT,                     "M-x" },
	{ GDK_KEY_P,            GSURF_MOD_CTRL | GSURF_MOD_SHIFT,  "C-P" },
	/* A synthesized event: lowercase keyval with the Shift mask. */
	{ GDK_KEY_p,            GSURF_MOD_CTRL | GSURF_MOD_SHIFT,  "C-P" },
	{ GDK_KEY_G,            GSURF_MOD_SHIFT,                   "G" },
	{ GDK_KEY_g,            0,                                 "g" },
	{ GDK_KEY_colon,        GSURF_MOD_SHIFT,                   ":" },
	{ GDK_KEY_less,         GSURF_MOD_ALT | GSURF_MOD_SHIFT,   "M-<" },
	{ GDK_KEY_greater,      GSURF_MOD_ALT | GSURF_MOD_SHIFT,   "M->" },
	{ GDK_KEY_plus,         GSURF_MOD_CTRL | GSURF_MOD_SHIFT,  "C-+" },
	{ GDK_KEY_minus,        GSURF_MOD_CTRL,                    "C--" },
	{ GDK_KEY_bracketright, 0,                                 "]" },
	{ GDK_KEY_space,        0,                                 "SPC" },
	{ GDK_KEY_space,        GSURF_MOD_ALT,                     "M-SPC" },
	{ GDK_KEY_Tab,          0,                                 "TAB" },
	{ GDK_KEY_ISO_Left_Tab, GSURF_MOD_SHIFT,                   "S-TAB" },
	{ GDK_KEY_Return,       0,                                 "RET" },
	{ GDK_KEY_KP_Enter,     0,                                 "RET" },
	{ GDK_KEY_Escape,       0,                                 "ESC" },
	{ GDK_KEY_BackSpace,    0,                                 "DEL" },
	{ GDK_KEY_F5,           0,                                 "F5" },
	{ GDK_KEY_Left,         GSURF_MOD_CTRL | GSURF_MOD_ALT | GSURF_MOD_SHIFT, "C-M-S-Left" },
	{ GDK_KEY_a,            GSURF_MOD_SUPER,                   "s-a" },
	{ GDK_KEY_1,            GSURF_MOD_CTRL,                    "C-1" },
};

/* Events name their key exactly as a profile writes it. */
static void
test_from_event(void)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(events); i++) {
		g_autofree gchar *key = gsurf_keyseq_key_from_event(events[i].keyval, events[i].mods);
		g_autofree gchar *written = gsurf_keyseq_normalize_key(events[i].expected, NULL);

		g_assert_cmpstr(key, ==, events[i].expected);
		g_assert_cmpstr(key, ==, written);
	}
}

/* key_to_event is the inverse: every spelling's event names it back,
 * and every event's key gives that event's key again. */
static void
test_to_event(void)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(spellings); i++) {
		g_autofree gchar *back = NULL;
		guint keyval = 0, mods = 0;

		g_assert_true(gsurf_keyseq_key_to_event(spellings[i].spelling, &keyval, &mods));
		back = gsurf_keyseq_key_from_event(keyval, mods);
		g_assert_cmpstr(back, ==, spellings[i].canonical);
	}
	for (i = 0; i < G_N_ELEMENTS(events); i++) {
		g_autofree gchar *back = NULL;
		guint keyval = 0, mods = 0;

		g_assert_true(gsurf_keyseq_key_to_event(events[i].expected, &keyval, &mods));
		back = gsurf_keyseq_key_from_event(keyval, mods);
		g_assert_cmpstr(back, ==, events[i].expected);
	}
	g_assert_false(gsurf_keyseq_key_to_event("nosuchkey", &(guint){0}, &(guint){0}));
}

/* A bare modifier press names no key: it neither starts nor breaks a
 * sequence (Shift on its way to C-P). */
static void
test_modifier_events(void)
{
	static const guint mods[] = {
		GDK_KEY_Shift_L, GDK_KEY_Shift_R, GDK_KEY_Control_L, GDK_KEY_Control_R,
		GDK_KEY_Alt_L, GDK_KEY_Super_L, GDK_KEY_Caps_Lock, GDK_KEY_ISO_Level3_Shift,
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(mods); i++)
		g_assert_null(gsurf_keyseq_key_from_event(mods[i], GSURF_MOD_SHIFT));
	g_assert_null(gsurf_keyseq_key_from_event(0, 0));
}

/* Sequences: keys separated by any whitespace; any bad key fails the
 * whole sequence. */
static void
test_parse(void)
{
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) a = gsurf_keyseq_parse("C-x C-f", &error);
	g_auto(GStrv) b = gsurf_keyseq_parse("  SPC   b\tb ", &error);
	g_auto(GStrv) c = gsurf_keyseq_parse("Ctrl+x Ctrl+Shift+p", &error);
	g_autofree gchar *joined = NULL;

	g_assert_no_error(error);
	g_assert_cmpuint(g_strv_length(a), ==, 2);
	g_assert_cmpstr(a[0], ==, "C-x");
	g_assert_cmpstr(a[1], ==, "C-f");
	g_assert_cmpuint(g_strv_length(b), ==, 3);
	g_assert_cmpstr(b[0], ==, "SPC");
	g_assert_cmpstr(b[2], ==, "b");
	g_assert_cmpstr(c[1], ==, "C-P");

	joined = gsurf_keyseq_join((const gchar *const *)c, -1);
	g_assert_cmpstr(joined, ==, "C-x C-P");
	g_free(joined);
	joined = gsurf_keyseq_join((const gchar *const *)b, 2);
	g_assert_cmpstr(joined, ==, "SPC b");

	g_assert_null(gsurf_keyseq_parse("", &error));
	g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY);
	g_clear_error(&error);
	g_assert_null(gsurf_keyseq_parse("   ", &error));
	g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY);
	g_clear_error(&error);
	g_assert_null(gsurf_keyseq_parse("C-x nosuchkey", &error));
	g_assert_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_UNKNOWN_KEY);
}

/* Which keys may start a sequence while typing in a field. */
static void
test_is_modified(void)
{
	g_assert_true(gsurf_keyseq_key_is_modified("C-x"));
	g_assert_true(gsurf_keyseq_key_is_modified("M-SPC"));
	g_assert_true(gsurf_keyseq_key_is_modified("s-a"));
	g_assert_true(gsurf_keyseq_key_is_modified("C-M-S-Left"));
	g_assert_false(gsurf_keyseq_key_is_modified("S-TAB"));
	g_assert_false(gsurf_keyseq_key_is_modified("G"));
	g_assert_false(gsurf_keyseq_key_is_modified("SPC"));
	g_assert_false(gsurf_keyseq_key_is_modified("-"));
	g_assert_false(gsurf_keyseq_key_is_modified(NULL));
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/keyseq/normalize", test_normalize);
	g_test_add_func("/gsurf/keyseq/normalize-errors", test_normalize_errors);
	g_test_add_func("/gsurf/keyseq/from-event", test_from_event);
	g_test_add_func("/gsurf/keyseq/to-event", test_to_event);
	g_test_add_func("/gsurf/keyseq/modifier-events", test_modifier_events);
	g_test_add_func("/gsurf/keyseq/parse", test_parse);
	g_test_add_func("/gsurf/keyseq/is-modified", test_is_modified);

	return g_test_run();
}
