/*
 * gsurf-spell-check.c - Spell checking of page fields, for every web context
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The core keeps no state of its own: the default #GsurfConfig holds the
 * setting, and the backend's apply function pushes it into the engine.
 */

#include "core/gsurf-spell-check.h"

#include "config/gsurf-config.h"
#include "util/gsurf-languages.h"

/* The backend's "apply to every context" function, or NULL. */
static GsurfSpellCheckApplyFunc apply_func = NULL;

void
gsurf_spell_check_set_apply_func(GsurfSpellCheckApplyFunc func)
{
	apply_func = func;
}

gboolean
gsurf_spell_check_get_enabled(void)
{
	GsurfConfig *config = gsurf_config_get_default();

	return config != NULL ? config->spell_check : TRUE;
}

void
gsurf_spell_check_apply(void)
{
	if (apply_func != NULL)
		apply_func();
}

void
gsurf_spell_check_set_enabled(gboolean enabled)
{
	GsurfConfig *config = gsurf_config_get_default();

	if (config == NULL)
		return;
	config->spell_check = enabled != FALSE;
	gsurf_spell_check_apply();
}

gboolean
gsurf_spell_check_toggle(void)
{
	gsurf_spell_check_set_enabled(!gsurf_spell_check_get_enabled());
	return gsurf_spell_check_get_enabled();
}

gchar **
gsurf_spell_check_get_languages(void)
{
	GsurfConfig *config = gsurf_config_get_default();

	return gsurf_languages_to_dictionaries(
		config != NULL ? (const gchar * const *)config->spell_languages : NULL,
		config != NULL ? (const gchar * const *)config->languages : NULL);
}
