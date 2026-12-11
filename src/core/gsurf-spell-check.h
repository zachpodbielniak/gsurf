/*
 * gsurf-spell-check.h - Spell checking of page fields, for every web context
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Whether what is typed into a page's fields is spell-checked, and with
 * which dictionaries, is a setting of the engine's web contexts (the
 * default one and, on WebKitGTK 4.1, one per container), not of a view.
 * The configuration (`browser.spell_check`, `browser.spell_languages`)
 * decides; the active backend applies it to every context it makes and,
 * through the function it installs here, again to all of them when it
 * changes at runtime (the spell-check-toggle command). See
 * docs/configuration.org.
 */

#ifndef GSURF_SPELL_CHECK_H
#define GSURF_SPELL_CHECK_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfSpellCheckApplyFunc:
 *
 * Re-applies the default #GsurfConfig's spell checking (on/off and the
 * dictionaries) to every web context the backend has made.
 *
 * Since: 0.9.0
 */
typedef void (*GsurfSpellCheckApplyFunc)(void);

/**
 * gsurf_spell_check_set_apply_func: (skip)
 * @func: (nullable): the backend's function, %NULL to remove it
 *
 * Installed by the active web backend (WebKit installs its own with its
 * session backend). Without one, changes only reach the configuration.
 *
 * Since: 0.9.0
 */
void gsurf_spell_check_set_apply_func(GsurfSpellCheckApplyFunc func);

/**
 * gsurf_spell_check_get_enabled:
 *
 * Whether spell checking is on: the default #GsurfConfig's
 * `spell_check` (%TRUE without a default config).
 *
 * Returns: %TRUE when fields are spell-checked
 *
 * Since: 0.9.0
 */
gboolean gsurf_spell_check_get_enabled(void);

/**
 * gsurf_spell_check_set_enabled:
 * @enabled: whether to check spelling
 *
 * Turns spell checking on or off at runtime: sets the default
 * #GsurfConfig's `spell_check` and applies it to every web context at
 * once (open views included). Does nothing without a default config.
 *
 * Since: 0.9.0
 */
void gsurf_spell_check_set_enabled(gboolean enabled);

/**
 * gsurf_spell_check_toggle:
 *
 * Flips spell checking for every web context (the spell-check-toggle
 * command).
 *
 * Returns: the new state: %TRUE when spell checking is now on
 *
 * Since: 0.9.0
 */
gboolean gsurf_spell_check_toggle(void);

/**
 * gsurf_spell_check_get_languages:
 *
 * The dictionaries spell checking uses: the default #GsurfConfig's
 * `spell_languages`, else its `languages`, else the locale's, as
 * dictionary names (gsurf_languages_to_dictionaries()).
 *
 * Returns: (transfer full) (array zero-terminated=1): the dictionary
 *   names ("en_US"), never empty
 *
 * Since: 0.9.0
 */
gchar **gsurf_spell_check_get_languages(void);

/**
 * gsurf_spell_check_apply:
 *
 * Re-applies the configuration to every web context, for a host that
 * changed `spell_check` or `spell_languages` in the default
 * #GsurfConfig directly.
 *
 * Since: 0.9.0
 */
void gsurf_spell_check_apply(void);

G_END_DECLS

#endif /* GSURF_SPELL_CHECK_H */
