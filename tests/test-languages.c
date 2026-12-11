/*
 * test-languages.c - The languages pages see: locale names to BCP 47
 * tags, browser.languages, and the C-locale fallback; and (since 0.9.0)
 * the spelling dictionaries derived from them, browser.spell_check /
 * spell_languages, and the runtime spell-check switch
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <gsurf.h>

/* Assert @got is exactly the NULL-terminated @want list. */
static void
assert_strv(gchar **got, const gchar * const *want)
{
	g_autofree gchar *a = g_strjoinv(",", got);
	g_autofree gchar *b = g_strjoinv(",", (gchar **)want);

	g_assert_cmpstr(a, ==, b);
}

/* POSIX locale names and tags normalize; C / POSIX and junk are not
 * languages. */
static void
test_normalize(void)
{
	static const struct { const gchar *in; const gchar *out; } cases[] = {
		{ "en_US.UTF-8", "en-US" },
		{ "de_DE@euro", "de-DE" },
		{ "sr_RS.UTF-8@latin", "sr-RS" },
		{ "en", "en" },
		{ "en-GB", "en-GB" },
		{ " fr_CA ", "fr-CA" },
		{ "zh-Hant-TW", "zh-Hant-TW" },
		{ "C", NULL },
		{ "C.UTF-8", NULL },
		{ "c.utf8", NULL },
		{ "POSIX", NULL },
		{ "", NULL },
		{ "e", NULL },
		{ "english", NULL },
		{ "12-US", NULL },
		{ "en--US", NULL },
		{ "en_US;q=0.9", NULL },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *got = gsurf_languages_normalize_tag(cases[i].in);

		g_assert_cmpstr(got, ==, cases[i].out);
	}
	g_assert_null(gsurf_languages_normalize_tag(NULL));
}

/* A locale's language list: tags in order, no repeats; the C locale (or
 * nothing at all) falls back to en-US. */
static void
test_from_names(void)
{
	static const gchar *const en_us[] = { "en_US.UTF-8", "en_US", "en.UTF-8", "en", "C", NULL };
	static const gchar *const c_only[] = { "C.UTF-8", "C", NULL };
	static const gchar *const mixed[] = { "de_DE.UTF-8", "en", "de-DE", "bogus!", NULL };
	g_auto(GStrv) a = gsurf_languages_from_names(en_us);
	g_auto(GStrv) b = gsurf_languages_from_names(c_only);
	g_auto(GStrv) c = gsurf_languages_from_names(mixed);
	g_auto(GStrv) d = gsurf_languages_from_names(NULL);

	assert_strv(a, (const gchar *const[]){ "en-US", "en", NULL });
	assert_strv(b, (const gchar *const[]){ GSURF_LANGUAGES_FALLBACK, NULL });
	assert_strv(c, (const gchar *const[]){ "de-DE", "en", NULL });
	assert_strv(d, (const gchar *const[]){ "en-US", NULL });
}

/* browser.languages wins when it names a language; otherwise the locale
 * (a configured list of junk warns). */
static void
test_resolve(void)
{
	static const gchar *const configured[] = { "fr_FR", "en", NULL };
	static const gchar *const junk[] = { "C", NULL };
	g_auto(GStrv) a = gsurf_languages_resolve(configured);
	g_auto(GStrv) b = NULL;
	g_auto(GStrv) c = NULL;
	g_auto(GStrv) locale = gsurf_languages_from_names(g_get_language_names());

	assert_strv(a, (const gchar *const[]){ "fr-FR", "en", NULL });
	b = gsurf_languages_resolve(NULL);
	assert_strv(b, (const gchar *const *)locale);
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING, "*browser.languages names no language*");
	c = gsurf_languages_resolve(junk);
	g_test_assert_expected_messages();
	assert_strv(c, (const gchar *const *)locale);
	/* Never "C", whatever the test's locale. */
	g_assert_false(g_strv_contains((const gchar *const *)locale, "C"));
}

/* The YAML: a list, a comma string, an empty list back to the locale. */
static void
test_config(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_null(c->languages);
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  languages: [en-US, de]\n", -1, &error));
	g_assert_no_error(error);
	assert_strv(c->languages, (const gchar *const[]){ "en-US", "de", NULL });
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  languages: \"fr_CA, en\"\n", -1, &error));
	assert_strv(c->languages, (const gchar *const[]){ "fr_CA", "en", NULL });
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  homepage: about:blank\n", -1, &error));
	assert_strv(c->languages, (const gchar *const[]){ "fr_CA", "en", NULL });
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  languages: []\n", -1, &error));
	g_assert_null(c->languages);
}

/* Tags and locale names to enchant/hunspell dictionary names. */
static void
test_dictionary_names(void)
{
	static const struct { const gchar *in; const gchar *out; } cases[] = {
		{ "en-US", "en_US" },
		{ "en_US.UTF-8", "en_US" },
		{ "EN-us", "en_US" },
		{ "de", "de" },
		{ "sr-Latn-RS", "sr_RS" },
		{ "zh-Hant-TW", "zh_TW" },
		{ "es-419", "es_419" },
		{ "de-DE-1996", "de_DE" },
		{ "C", NULL },
		{ "x-private", NULL },
		{ "bogus!", NULL },
		{ NULL, NULL },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *got = gsurf_languages_tag_to_dictionary(cases[i].in);

		g_assert_cmpstr(got, ==, cases[i].out);
	}
}

/* spell_languages wins when it names a language; else the page languages
 * decide (browser.languages, else the locale's); duplicates fold. */
static void
test_dictionaries(void)
{
	static const gchar *const spell[] = { "de_DE", "en-US", "en_US.UTF-8", NULL };
	static const gchar *const pages[] = { "fr-CA", "fr", NULL };
	static const gchar *const junk[] = { "C", NULL };
	g_auto(GStrv) a = gsurf_languages_to_dictionaries(spell, pages);
	g_auto(GStrv) b = gsurf_languages_to_dictionaries(NULL, pages);
	g_auto(GStrv) c = NULL;
	g_auto(GStrv) d = gsurf_languages_to_dictionaries(NULL, NULL);
	g_auto(GStrv) locale = gsurf_languages_from_names(g_get_language_names());
	guint i;

	assert_strv(a, (const gchar *const[]){ "de_DE", "en_US", NULL });
	assert_strv(b, (const gchar *const[]){ "fr_CA", "fr", NULL });

	/* A list of no languages warns and falls back to the page languages. */
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING,
		"*browser.spell_languages names no language*");
	c = gsurf_languages_to_dictionaries(junk, pages);
	g_test_assert_expected_messages();
	assert_strv(c, (const gchar *const[]){ "fr_CA", "fr", NULL });

	/* Nothing configured: the locale's languages, as dictionaries. */
	g_assert_cmpuint(g_strv_length(d), >, 0);
	for (i = 0; locale[i] != NULL; i++) {
		g_autofree gchar *name = gsurf_languages_tag_to_dictionary(locale[i]);

		g_assert_true(g_strv_contains((const gchar *const *)d, name));
	}
}

/* browser.spell_check / spell_languages in YAML, their defaults, and a
 * reload carrying them over. */
static void
test_spell_config(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_autoptr(GsurfConfig) fresh = gsurf_config_new();
	g_autoptr(GError) error = NULL;

	g_assert_true(c->spell_check);
	g_assert_null(c->spell_languages);
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  spell_check: false\n  spell_languages: [en-GB, de_DE]\n", -1, &error));
	g_assert_no_error(error);
	g_assert_false(c->spell_check);
	assert_strv(c->spell_languages, (const gchar *const[]){ "en-GB", "de_DE", NULL });
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  spell_languages: \"fr, it\"\n", -1, &error));
	assert_strv(c->spell_languages, (const gchar *const[]){ "fr", "it", NULL });
	g_assert_false(c->spell_check);

	/* A wrong shape warns and keeps the list. */
	g_test_expect_message(G_LOG_DOMAIN, G_LOG_LEVEL_WARNING,
		"*browser.spell_languages must be a list of language tags*");
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  spell_languages: {a: b}\n", -1, &error));
	g_test_assert_expected_messages();
	assert_strv(c->spell_languages, (const gchar *const[]){ "fr", "it", NULL });

	/* A reload copies both. */
	gsurf_config_reload_from(fresh, c);
	g_assert_false(fresh->spell_check);
	assert_strv(fresh->spell_languages, (const gchar *const[]){ "fr", "it", NULL });

	/* An empty list goes back to the default. */
	g_assert_true(gsurf_config_load_from_data(c,
		"browser:\n  spell_languages: []\n", -1, &error));
	g_assert_null(c->spell_languages);
}

static guint applied;

static void
count_apply(void)
{
	applied++;
}

/* The runtime switch: the default config holds it, every change goes to
 * the backend's apply function; without a config it reads on and does
 * nothing. */
static void
test_spell_switch(void)
{
	g_autoptr(GsurfConfig) c = gsurf_config_new();
	g_auto(GStrv) names = NULL;

	gsurf_config_set_default(NULL);
	gsurf_spell_check_set_apply_func(count_apply);
	applied = 0;
	g_assert_true(gsurf_spell_check_get_enabled());
	gsurf_spell_check_set_enabled(FALSE);
	g_assert_true(gsurf_spell_check_get_enabled());
	g_assert_cmpuint(applied, ==, 0);

	gsurf_config_set_default(c);
	g_assert_false(gsurf_spell_check_toggle());
	g_assert_false(c->spell_check);
	g_assert_cmpuint(applied, ==, 1);
	g_assert_true(gsurf_spell_check_toggle());
	g_assert_true(c->spell_check);
	g_assert_cmpuint(applied, ==, 2);
	gsurf_spell_check_apply();
	g_assert_cmpuint(applied, ==, 3);

	/* The dictionaries follow the default config. */
	c->languages = g_strsplit("de-AT,en", ",", -1);
	names = gsurf_spell_check_get_languages();
	assert_strv(names, (const gchar *const[]){ "de_AT", "en", NULL });

	gsurf_spell_check_set_apply_func(NULL);
	gsurf_spell_check_set_enabled(FALSE);
	g_assert_cmpuint(applied, ==, 3);
	gsurf_config_set_default(NULL);
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/languages/normalize", test_normalize);
	g_test_add_func("/gsurf/languages/from-names", test_from_names);
	g_test_add_func("/gsurf/languages/resolve", test_resolve);
	g_test_add_func("/gsurf/languages/config", test_config);
	g_test_add_func("/gsurf/languages/dictionary-names", test_dictionary_names);
	g_test_add_func("/gsurf/languages/dictionaries", test_dictionaries);
	g_test_add_func("/gsurf/languages/spell-config", test_spell_config);
	g_test_add_func("/gsurf/languages/spell-switch", test_spell_switch);
	return g_test_run();
}
