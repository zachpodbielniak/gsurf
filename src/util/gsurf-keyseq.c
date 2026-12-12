/*
 * gsurf-keyseq.c - Emacs-style key sequences ("C-x C-f", "SPC b b")
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every spelling of a key is first resolved to a (keyval, modifiers)
 * pair, and that pair is named by the same function that names a live
 * key event (gsurf_keyseq_key_from_event()). A configured key and a
 * pressed key therefore meet as equal strings, whatever notation the
 * configuration used.
 */

#include "util/gsurf-keyseq.h"
#include "util/gsurf-keys.h"

#include "gsurf-enums.h"

#include <gdk/gdk.h>
#include <string.h>

G_DEFINE_QUARK(gsurf-keyseq-error-quark, gsurf_keyseq_error)

/* US-layout keys and the character Shift types on them. A configured
 * "Shift+period" or "S-1" is the key a user presses for ">" or "!", and
 * GDK reports exactly that character for the event, so both resolve to
 * the shifted character. */
static const gchar shift_pairs[][2] = {
	{ '.', '>' }, { ',', '<' }, { '/', '?' }, { ';', ':' }, { '\'', '"' },
	{ '[', '{' }, { ']', '}' }, { '-', '_' }, { '=', '+' }, { '`', '~' },
	{ '\\', '|' }, { '1', '!' }, { '2', '@' }, { '3', '#' }, { '4', '$' },
	{ '5', '%' }, { '6', '^' }, { '7', '&' }, { '8', '*' }, { '9', '(' },
	{ '0', ')' },
};

/* The character Shift types on @c, or @c when Shift changes nothing on a
 * US layout. */
static gunichar
shifted_char(gunichar c)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(shift_pairs); i++)
		if ((gunichar)shift_pairs[i][0] == c)
			return (gunichar)shift_pairs[i][1];
	return c;
}

/* Named keys with an Emacs spelling. Lookup is by GDK keyval; the first
 * entry for a keyval is its canonical name. */
typedef struct {
	guint        keyval;
	const gchar *name;
} NamedKey;

static const NamedKey named_keys[] = {
	{ GDK_KEY_space,     "SPC" },
	{ GDK_KEY_Tab,       "TAB" },
	{ GDK_KEY_Return,    "RET" },
	{ GDK_KEY_KP_Enter,  "RET" },
	{ GDK_KEY_Escape,    "ESC" },
	{ GDK_KEY_BackSpace, "DEL" },
};

/* Bare modifier keys never start or continue a sequence. */
static gboolean
is_modifier_keyval(guint keyval)
{
	switch (keyval) {
	case GDK_KEY_Shift_L: case GDK_KEY_Shift_R:
	case GDK_KEY_Control_L: case GDK_KEY_Control_R:
	case GDK_KEY_Alt_L: case GDK_KEY_Alt_R:
	case GDK_KEY_Meta_L: case GDK_KEY_Meta_R:
	case GDK_KEY_Super_L: case GDK_KEY_Super_R:
	case GDK_KEY_Hyper_L: case GDK_KEY_Hyper_R:
	case GDK_KEY_Caps_Lock: case GDK_KEY_Shift_Lock: case GDK_KEY_Num_Lock:
	case GDK_KEY_ISO_Level3_Shift: case GDK_KEY_ISO_Level5_Shift:
	case GDK_KEY_ISO_Level3_Latch: case GDK_KEY_ISO_Level3_Lock:
	case GDK_KEY_Mode_switch:
		return TRUE;
	default:
		return FALSE;
	}
}

/* Prepend the modifier prefixes in their one canonical order. */
static void
append_mods(GString *out, gboolean ctrl, gboolean alt, gboolean shift, gboolean super)
{
	if (ctrl)  g_string_append(out, "C-");
	if (alt)   g_string_append(out, "M-");
	if (shift) g_string_append(out, "S-");
	if (super) g_string_append(out, "s-");
}

gchar *
gsurf_keyseq_key_from_event(guint keyval, guint mods)
{
	gboolean ctrl = (mods & GSURF_MOD_CTRL) != 0;
	gboolean alt = (mods & GSURF_MOD_ALT) != 0;
	gboolean shift = (mods & GSURF_MOD_SHIFT) != 0;
	gboolean super = (mods & GSURF_MOD_SUPER) != 0;
	g_autofree gchar *owned = NULL;
	const gchar *name;
	GString *out;
	gunichar uc;
	guint i;

	if (keyval == 0 || is_modifier_keyval(keyval))
		return NULL;

	/* GDK's Shift+Tab. */
	if (keyval == GDK_KEY_ISO_Left_Tab) {
		keyval = GDK_KEY_Tab;
		shift = TRUE;
	}

	out = g_string_new(NULL);

	/* 1. The named keys (SPC, TAB, RET, ESC, DEL): Shift stays explicit. */
	for (i = 0; i < G_N_ELEMENTS(named_keys); i++) {
		if (named_keys[i].keyval == keyval) {
			append_mods(out, ctrl, alt, shift, super);
			g_string_append(out, named_keys[i].name);
			return g_string_free(out, FALSE);
		}
	}

	/* 2. A printable character stands for itself and already says what
	 *    Shift did: "G", ":", "<". A lowercase letter with the Shift mask
	 *    (a synthesized event) is the uppercase letter. */
	uc = gdk_keyval_to_unicode(keyval);
	if (uc != 0 && g_unichar_isgraph(uc)) {
		gchar buf[8];
		gint len;

		if (shift && g_unichar_islower(uc))
			uc = g_unichar_toupper(uc);
		len = g_unichar_to_utf8(uc, buf);
		append_mods(out, ctrl, alt, FALSE, super);
		g_string_append_len(out, buf, len);
		return g_string_free(out, FALSE);
	}

	/* 3. Any other key keeps its GDK name (XF86 keys with their
	 *    prefix, see gsurf_keys_keyval_name()), with an explicit Shift. */
	name = owned = gsurf_keys_keyval_name(keyval);
	if (name == NULL) {
		g_string_free(out, TRUE);
		return NULL;
	}
	append_mods(out, ctrl, alt, shift, super);
	g_string_append(out, name);
	return g_string_free(out, FALSE);
}

/* Strip one core-notation modifier word ("Ctrl+", "alt+") from the start
 * of *@tok, OR-ing it into @mods. Returns whether one was stripped. */
static gboolean
strip_word_modifier(const gchar **tok, guint *mods)
{
	static const struct { const gchar *word; guint mod; } words[] = {
		{ "ctrl+", GSURF_MOD_CTRL }, { "control+", GSURF_MOD_CTRL },
		{ "alt+", GSURF_MOD_ALT },   { "meta+", GSURF_MOD_ALT },
		{ "mod1+", GSURF_MOD_ALT },  { "shift+", GSURF_MOD_SHIFT },
		{ "super+", GSURF_MOD_SUPER }, { "logo+", GSURF_MOD_SUPER },
		{ "mod4+", GSURF_MOD_SUPER },
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(words); i++) {
		gsize n = strlen(words[i].word);

		/* "Ctrl++" names the + key: keep a key after the modifier. */
		if (g_ascii_strncasecmp(*tok, words[i].word, n) == 0 && (*tok)[n] != '\0') {
			*tok += n;
			*mods |= words[i].mod;
			return TRUE;
		}
	}
	return FALSE;
}

/* Strip one Emacs modifier prefix ("C-", "M-", "S-", "s-", "A-") from the
 * start of *@tok, leaving at least one character for the key ("C--" is
 * Ctrl+minus). Returns whether one was stripped. */
static gboolean
strip_emacs_modifier(const gchar **tok, guint *mods)
{
	const gchar *t = *tok;
	guint mod;

	if (t[0] == '\0' || t[1] != '-' || t[2] == '\0')
		return FALSE;
	switch (t[0]) {
	case 'C': mod = GSURF_MOD_CTRL;  break;
	case 'M': case 'A': mod = GSURF_MOD_ALT; break;
	case 'S': mod = GSURF_MOD_SHIFT; break;
	case 's': mod = GSURF_MOD_SUPER; break;
	default:  return FALSE;
	}
	*mods |= mod;
	*tok = t + 2;
	return TRUE;
}

/* Resolve a key name without modifiers to a GDK keyval: one character,
 * an Emacs name (SPC, RET, <f5>, <return>) or a GDK name in any case. */
static guint
resolve_keyval(const gchar *name)
{
	static const struct { const gchar *alias; guint keyval; } aliases[] = {
		{ "spc", GDK_KEY_space },     { "space", GDK_KEY_space },
		{ "tab", GDK_KEY_Tab },       { "ret", GDK_KEY_Return },
		{ "return", GDK_KEY_Return }, { "enter", GDK_KEY_Return },
		{ "esc", GDK_KEY_Escape },    { "escape", GDK_KEY_Escape },
		{ "del", GDK_KEY_BackSpace }, { "backspace", GDK_KEY_BackSpace },
		{ "bspace", GDK_KEY_BackSpace }, { "delete", GDK_KEY_Delete },
		{ "pgup", GDK_KEY_Page_Up },  { "prior", GDK_KEY_Page_Up },
		{ "pgdn", GDK_KEY_Page_Down }, { "next", GDK_KEY_Page_Down },
	};
	g_autofree gchar *inner = NULL;
	gsize len = strlen(name);
	guint keyval;
	guint i;

	/* Emacs angle brackets: "<f5>", "<left>", "<return>". */
	if (len > 2 && name[0] == '<' && name[len - 1] == '>') {
		inner = g_strndup(name + 1, len - 2);
		name = inner;
	}

	/* One character is that character's key. */
	if (g_utf8_strlen(name, -1) == 1) {
		return gdk_unicode_to_keyval(g_utf8_get_char(name));
	}

	for (i = 0; i < G_N_ELEMENTS(aliases); i++)
		if (g_ascii_strcasecmp(name, aliases[i].alias) == 0)
			return aliases[i].keyval;

	/* A GDK name as written ("Left", "F5", "colon", "ISO_Left_Tab"), then
	 * capitalized ("left" -> "Left", "f5" -> "F5"). */
	keyval = gdk_keyval_from_name(name);
	if (keyval == GDK_KEY_VoidSymbol || keyval == 0) {
		g_autofree gchar *cap = g_strdup(name);

		cap[0] = g_ascii_toupper(cap[0]);
		keyval = gdk_keyval_from_name(cap);
	}
	return (keyval == GDK_KEY_VoidSymbol) ? 0 : keyval;
}

gchar *
gsurf_keyseq_normalize_key(const gchar *key, GError **error)
{
	const gchar *tok;
	guint mods = 0;
	guint keyval;
	gunichar uc;
	gchar *out;

	if (key == NULL || *key == '\0') {
		g_set_error_literal(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY,
			"no key given");
		return NULL;
	}

	/* 1. Modifiers: core words ("Ctrl+") or Emacs prefixes ("C-"); a key
	 *    may mix them ("C-Shift+Tab" is not useful, but harmless). */
	tok = key;
	while (strip_word_modifier(&tok, &mods) || strip_emacs_modifier(&tok, &mods))
		;

	/* 2. The key itself. */
	keyval = resolve_keyval(tok);
	if (keyval == 0) {
		g_set_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_UNKNOWN_KEY,
			"'%s' is not a key (in '%s')", tok, key);
		return NULL;
	}

	/* 3. Shift on a printable key means the character Shift types:
	 *    "Shift+period" is ">", "S-a" is "A". Events report that
	 *    character, so resolve it here the same way. */
	uc = gdk_keyval_to_unicode(keyval);
	if ((mods & GSURF_MOD_SHIFT) != 0 && uc != 0 && g_unichar_isgraph(uc) &&
	    !g_unichar_isalpha(uc)) {
		keyval = gdk_unicode_to_keyval(shifted_char(uc));
		mods &= ~GSURF_MOD_SHIFT;
	}

	out = gsurf_keyseq_key_from_event(keyval, mods);
	if (out == NULL)
		g_set_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_UNKNOWN_KEY,
			"'%s' is a modifier, not a key", key);
	return out;
}

gboolean
gsurf_keyseq_key_to_event(const gchar *key, guint *keyval, guint *mods)
{
	g_autofree gchar *canonical = gsurf_keyseq_normalize_key(key, NULL);
	const gchar *tok;
	guint i;

	*keyval = 0;
	*mods = 0;
	if (canonical == NULL)
		return FALSE;

	/* 1. The canonical prefixes. */
	tok = canonical;
	while (strip_emacs_modifier(&tok, mods))
		;

	/* 2. Named keys, then one character, then a GDK name. */
	for (i = 0; i < G_N_ELEMENTS(named_keys); i++) {
		if (g_strcmp0(tok, named_keys[i].name) == 0) {
			*keyval = named_keys[i].keyval;
			return TRUE;
		}
	}
	if (g_utf8_strlen(tok, -1) == 1) {
		gunichar uc = g_utf8_get_char(tok);
		guint j;

		*keyval = gdk_unicode_to_keyval(uc);
		/* GDK reports Shift with an uppercase letter or a shifted symbol. */
		if (g_unichar_isupper(uc))
			*mods |= GSURF_MOD_SHIFT;
		for (j = 0; j < G_N_ELEMENTS(shift_pairs); j++)
			if ((gunichar)shift_pairs[j][1] == uc)
				*mods |= GSURF_MOD_SHIFT;
		return TRUE;
	}
	*keyval = gdk_keyval_from_name(tok);
	return *keyval != 0 && *keyval != GDK_KEY_VoidSymbol;
}

gchar **
gsurf_keyseq_parse(const gchar *sequence, GError **error)
{
	g_autoptr(GStrvBuilder) builder = g_strv_builder_new();
	g_auto(GStrv) parts = NULL;
	guint i, n = 0;

	if (sequence == NULL) {
		g_set_error_literal(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY,
			"no key sequence given");
		return NULL;
	}

	/* Keys are separated by any run of whitespace. */
	parts = g_strsplit_set(sequence, " \t\n", -1);
	for (i = 0; parts[i] != NULL; i++) {
		gchar *key;

		if (*parts[i] == '\0')
			continue;
		key = gsurf_keyseq_normalize_key(parts[i], error);
		if (key == NULL)
			return NULL;
		g_strv_builder_take(builder, key);
		n++;
	}
	if (n == 0) {
		g_set_error(error, GSURF_KEYSEQ_ERROR, GSURF_KEYSEQ_ERROR_EMPTY,
			"'%s' names no key", sequence);
		return NULL;
	}
	return g_strv_builder_end(builder);
}

gchar *
gsurf_keyseq_join(const gchar *const *keys, gssize n_keys)
{
	GString *out = g_string_new(NULL);
	gssize i;

	for (i = 0; keys != NULL && (n_keys < 0 ? keys[i] != NULL : i < n_keys); i++) {
		if (i > 0)
			g_string_append_c(out, ' ');
		g_string_append(out, keys[i]);
	}
	return g_string_free(out, FALSE);
}

gboolean
gsurf_keyseq_key_is_modified(const gchar *key)
{
	const gchar *tok = key;
	guint mods = 0;

	if (key == NULL)
		return FALSE;
	while (strip_emacs_modifier(&tok, &mods))
		;
	return (mods & (GSURF_MOD_CTRL | GSURF_MOD_ALT | GSURF_MOD_SUPER)) != 0;
}
