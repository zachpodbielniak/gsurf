/*
 * gsurf-keyseq.h - Emacs-style key sequences ("C-x C-f", "SPC b b")
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The notation of keymap profiles (docs/keymap.org). One key is written
 * the way Emacs prints it, and that spelling is also the canonical form
 * that key events are compared in:
 *
 *   - modifiers as prefixes, always in the order C- (Ctrl), M- (Alt/Meta),
 *     S- (Shift), s- (Super): "C-x", "M-x", "C-M-S-Left";
 *   - a letter carries Shift in its case: "G", "C-P" (Ctrl+Shift+p);
 *   - any other printable character stands for itself, with the Shift
 *     needed to type it folded in: ":", "<", "+", "]", "?";
 *   - named keys: SPC, TAB, RET, ESC, DEL, and GDK names for the rest
 *     ("Left", "F5", "Home", "Delete"); Shift on them is explicit ("S-TAB").
 *
 * Parsing also accepts the core keybinding notation ("Ctrl+Shift+p",
 * "Alt+less"), GDK names for printable keys ("colon", "period", "space"),
 * Emacs angle brackets ("<f5>", "<left>") and the long Emacs names
 * ("<return>", "<escape>"), so every spelling of one key gives one
 * canonical string. A sequence is keys separated by whitespace.
 */

#ifndef GSURF_KEYSEQ_H
#define GSURF_KEYSEQ_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_KEYSEQ_ERROR:
 *
 * The error domain of key sequence parsing.
 */
#define GSURF_KEYSEQ_ERROR (gsurf_keyseq_error_quark())

/**
 * GsurfKeyseqError:
 * @GSURF_KEYSEQ_ERROR_EMPTY: the sequence names no key
 * @GSURF_KEYSEQ_ERROR_UNKNOWN_KEY: a key name is not a key
 *
 * Errors of gsurf_keyseq_parse() and gsurf_keyseq_normalize_key().
 */
typedef enum {
	GSURF_KEYSEQ_ERROR_EMPTY,
	GSURF_KEYSEQ_ERROR_UNKNOWN_KEY
} GsurfKeyseqError;

GQuark gsurf_keyseq_error_quark(void);

/**
 * gsurf_keyseq_key_from_event:
 * @keyval: a GDK keyval
 * @mods: a #GsurfKeyMod modifier mask
 *
 * The canonical name of a key event, as a profile writes it ("C-x",
 * "G", ":", "SPC", "S-TAB"). A bare modifier press (Shift_L, Control_R,
 * ...) has no name: it never starts or continues a sequence.
 *
 * Returns: (transfer full) (nullable): the key, or %NULL for a bare
 *   modifier or a keyval without a name
 */
gchar *gsurf_keyseq_key_from_event(guint keyval, guint mods);

/**
 * gsurf_keyseq_normalize_key:
 * @key: one key in any accepted spelling ("C-x", "Ctrl+x", "<f5>", "colon")
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (nullable): the canonical key, or %NULL with
 *   @error set when @key is not a key
 */
gchar *gsurf_keyseq_normalize_key(const gchar *key, GError **error);

/**
 * gsurf_keyseq_parse:
 * @sequence: keys separated by whitespace ("C-x C-f", "SPC b b", "g g")
 * @error: return location for a #GError
 *
 * Returns: (transfer full) (array zero-terminated=1) (nullable): the
 *   canonical keys, or %NULL with @error set
 */
gchar **gsurf_keyseq_parse(const gchar *sequence, GError **error);

/**
 * gsurf_keyseq_key_to_event:
 * @key: one key in any accepted spelling
 * @keyval: (out): the GDK keyval a keyboard sends for it
 * @mods: (out): the #GsurfKeyMod mask it is sent with (Shift included
 *   for an uppercase letter or a character typed with Shift)
 *
 * The key event for @key, the inverse of gsurf_keyseq_key_from_event():
 * feeding the event back through that function gives @key's canonical
 * name. Used to type sequences (keymap.press, tests).
 *
 * Returns: %TRUE when @key is a key
 */
gboolean gsurf_keyseq_key_to_event(const gchar *key, guint *keyval, guint *mods);

/**
 * gsurf_keyseq_join:
 * @keys: (array length=n_keys): canonical keys
 * @n_keys: the number of keys in @keys, or -1 when @keys is
 *   %NULL-terminated
 *
 * Writes a sequence the way Emacs echoes it: the keys separated by one
 * space ("C-x C-f").
 *
 * Returns: (transfer full): the sequence
 */
gchar *gsurf_keyseq_join(const gchar *const *keys, gssize n_keys);

/**
 * gsurf_keyseq_key_is_modified:
 * @key: a canonical key
 *
 * Whether @key carries Ctrl, Alt or Super ("C-x", "M-x", "s-a"): the
 * keys that start a sequence even while a text field has the focus.
 *
 * Returns: %TRUE for a key with Ctrl, Alt or Super
 */
gboolean gsurf_keyseq_key_is_modified(const gchar *key);

G_END_DECLS

#endif /* GSURF_KEYSEQ_H */
