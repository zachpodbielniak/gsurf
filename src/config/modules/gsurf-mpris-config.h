/*
 * gsurf-mpris-config.h - Typed options of the mpris module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.mpris:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.mpris.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.mpris.identity, "gsurf (work)");
 *   GSURF_CONFIG_SET_STRING(config->modules.mpris.follow, GSURF_MPRIS_FOLLOW_ACTIVE);
 *
 * See docs/mpris.org.
 */

#ifndef GSURF_MPRIS_CONFIG_H
#define GSURF_MPRIS_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_MPRIS_FOLLOW_ACTIVE:
 *
 * `follow: active`: the player is the active tab of the active window,
 * whatever it plays.
 *
 * Since: 0.10.0
 */
#define GSURF_MPRIS_FOLLOW_ACTIVE "active"

/**
 * GSURF_MPRIS_FOLLOW_LAST_PLAYING:
 *
 * `follow: last-playing` (the default): the player is the tab that most
 * recently started playing media, so switching tabs does not take the
 * media keys away from the music; with no such tab, the active tab.
 *
 * Since: 0.10.0
 */
#define GSURF_MPRIS_FOLLOW_LAST_PLAYING "last-playing"

/**
 * GSURF_MPRIS_DEFAULT_IDENTITY:
 *
 * The default `identity`: the name MPRIS clients show for the player.
 *
 * Since: 0.10.0
 */
#define GSURF_MPRIS_DEFAULT_IDENTITY "gsurf"

/**
 * gsurf_mpris_config_follow_is_valid:
 * @follow: (nullable): a `follow` value
 *
 * Whether @follow is #GSURF_MPRIS_FOLLOW_ACTIVE or
 * #GSURF_MPRIS_FOLLOW_LAST_PLAYING.
 *
 * Returns: %TRUE for a known value
 *
 * Since: 0.10.0
 */
gboolean gsurf_mpris_config_follow_is_valid(const gchar *follow);

/**
 * GsurfMprisConfig:
 * @enabled: run the module (`enabled`, default %FALSE; the shipped
 *   configs turn it on)
 * @identity: (nullable): the player's name in MPRIS clients (`identity`,
 *   default "gsurf"; %NULL or "": the default)
 * @follow: (nullable): which tab the player controls (`follow`:
 *   "active" or "last-playing"; default "last-playing"; %NULL or "": the
 *   default; an unknown value is reported and the default used)
 *
 * The options of the mpris module (`modules.mpris:`).
 *
 * Since: 0.10.0
 */
typedef struct _GsurfMprisConfig
{
	gboolean  enabled;
	gchar    *identity;
	gchar    *follow;
} GsurfMprisConfig;

G_END_DECLS

#endif /* GSURF_MPRIS_CONFIG_H */
