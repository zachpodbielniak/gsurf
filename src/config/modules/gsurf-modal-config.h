/*
 * gsurf-modal-config.h - Typed options of the modal module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.modal:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   static const gchar *insert[] = { "i", "I", NULL };
 *
 *   config->modules.modal.enabled = TRUE;
 *   config->modules.modal.scroll_step = 60;
 *   config->modules.modal.hint_font_size = 15;
 *   GSURF_CONFIG_SET_STRV(config->modules.modal.insert_keys, insert);
 *   GSURF_CONFIG_SET_STRING(config->modules.modal.start_mode, "insert");
 *
 * A keymap profile's `modules.modal:` (normal_keys, start_mode) is laid
 * over a copy of this struct while the profile is active. See
 * docs/keybindings.org, "Modal / vim navigation".
 */

#ifndef GSURF_MODAL_CONFIG_H
#define GSURF_MODAL_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfModalConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @start_mode: (nullable): the mode at configuration, "normal" or
 *   "insert" (`start_mode`, default "normal"; anything but "insert" is
 *   NORMAL)
 * @insert_keys: (array zero-terminated=1) (nullable): bare key names that
 *   enter INSERT (`insert_keys`, a list or one name, default `[i, a]`;
 *   an empty list or %NULL leaves only the enter-insert-mode action; a
 *   YAML value that is not a list of key names is reported and the
 *   previous list kept)
 * @normal_keys: bind the NORMAL keys (`normal_keys`, default %TRUE;
 *   %FALSE keeps the modes, hints and actions but binds no key)
 * @scroll_step: pixels j/k/h/l scroll (`scroll_step`, default 40)
 * @hint_key: (nullable): the key that shows link hints (`hint_key`,
 *   default "f"; %NULL or "" unbinds it)
 * @hint_key_newview: (nullable): the same, following in a new view
 *   (`hint_key_newview`, default "F"; %NULL or "" unbinds it)
 * @hint_chars: (nullable): the label alphabet (`hint_chars`, default
 *   "asdfghjkl"; %NULL or "" is reported and the default used)
 * @hint_bg: (nullable): the labels' background, a CSS colour (`hint_bg`,
 *   default "#ffd700"; %NULL or "": the default)
 * @hint_fg: (nullable): the labels' text colour (`hint_fg`, default
 *   "#000000"; %NULL or "": the default)
 * @hint_font_size: the labels' font size in CSS pixels (`hint_font_size`,
 *   default 11; below 1 is reported and the default used)
 *
 * The options of the modal module (`modules.modal:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfModalConfig
{
	gboolean   enabled;
	gchar     *start_mode;
	gchar    **insert_keys;
	gboolean   normal_keys;
	gint       scroll_step;
	gchar     *hint_key;
	gchar     *hint_key_newview;
	gchar     *hint_chars;
	gchar     *hint_bg;
	gchar     *hint_fg;
	gint       hint_font_size;
} GsurfModalConfig;

G_END_DECLS

#endif /* GSURF_MODAL_CONFIG_H */
