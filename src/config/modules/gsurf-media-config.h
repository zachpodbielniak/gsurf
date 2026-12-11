/*
 * gsurf-media-config.h - Typed options of the media module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.media:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.media.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.media.autoplay, "no-sound");
 *   g_ptr_array_add(config->modules.media.sites,
 *       gsurf_media_config_site_new("^https://www\\.youtube\\.com/", "allow", FALSE));
 *   g_ptr_array_add(config->modules.media.sites,
 *       gsurf_media_config_site_new("://([^/]*\\.)?news\\.example/", NULL, TRUE));
 *
 * See docs/media.org.
 */

#ifndef GSURF_MEDIA_CONFIG_H
#define GSURF_MEDIA_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_MEDIA_AUTOPLAY_ALLOW:
 *
 * `autoplay: allow`: pages start media as they please (WebKit's own
 * behaviour, and the default).
 *
 * Since: 0.9.0
 */
#define GSURF_MEDIA_AUTOPLAY_ALLOW "allow"

/**
 * GSURF_MEDIA_AUTOPLAY_NO_SOUND:
 *
 * `autoplay: no-sound`: before the user has interacted with the page,
 * media plays muted.
 *
 * Since: 0.9.0
 */
#define GSURF_MEDIA_AUTOPLAY_NO_SOUND "no-sound"

/**
 * GSURF_MEDIA_AUTOPLAY_DENY:
 *
 * `autoplay: deny`: before the user has interacted with the page, media
 * does not play: autoplay stays paused and play() rejects with a
 * NotAllowedError.
 *
 * Since: 0.9.0
 */
#define GSURF_MEDIA_AUTOPLAY_DENY "deny"

/**
 * gsurf_media_config_autoplay_is_valid:
 * @policy: (nullable): an autoplay policy name
 *
 * Whether @policy is one of #GSURF_MEDIA_AUTOPLAY_ALLOW,
 * #GSURF_MEDIA_AUTOPLAY_NO_SOUND and #GSURF_MEDIA_AUTOPLAY_DENY.
 *
 * Returns: %TRUE for a known policy
 *
 * Since: 0.9.0
 */
gboolean gsurf_media_config_autoplay_is_valid(const gchar *policy);

/**
 * GsurfMediaConfigSite:
 * @match: (nullable): a regular expression searched for in the page's URI
 *   (`match`); %NULL, "" or an invalid expression is reported and the
 *   site skipped
 * @autoplay: (nullable): the autoplay policy of matching pages
 *   (`autoplay`); %NULL: the default `autoplay`. An unknown policy is
 *   reported and treated as %NULL
 * @muted: mute the tab while it shows a matching page (`muted`, default
 *   %FALSE)
 *
 * One element of `modules.media.sites`. For the autoplay policy the first
 * site that matches and sets @autoplay decides; @muted applies when any
 * matching site sets it.
 *
 * Since: 0.9.0
 */
typedef struct _GsurfMediaConfigSite
{
	gchar    *match;
	gchar    *autoplay;
	gboolean  muted;
} GsurfMediaConfigSite;

/**
 * gsurf_media_config_site_new: (skip)
 * @match: (nullable): the URI regular expression
 * @autoplay: (nullable): the autoplay policy, %NULL for the default
 * @muted: whether matching pages are muted
 *
 * A site to add to `config->modules.media.sites`, which takes ownership.
 *
 * Returns: (transfer full): a new site, to free with
 *   gsurf_media_config_site_free()
 *
 * Since: 0.9.0
 */
GsurfMediaConfigSite *gsurf_media_config_site_new(const gchar *match, const gchar *autoplay,
                                                  gboolean muted);

/**
 * gsurf_media_config_site_free: (skip)
 * @site: (nullable) (transfer full): a site
 *
 * Frees @site and its strings.
 *
 * Since: 0.9.0
 */
void gsurf_media_config_site_free(GsurfMediaConfigSite *site);

/**
 * GsurfMediaConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @autoplay: (nullable): the autoplay policy of pages no site sets one
 *   for (`autoplay`: "allow", "no-sound" or "deny"; default "allow";
 *   %NULL or "": "allow"; an unknown value is reported and "allow" used)
 * @sites: (element-type GsurfMediaConfigSite): per-site rules (`sites`,
 *   default empty; never %NULL from the loader), in order; the array frees
 *   its elements
 *
 * The options of the media module (`modules.media:`).
 *
 * Since: 0.9.0
 */
typedef struct _GsurfMediaConfig
{
	gboolean   enabled;
	gchar     *autoplay;
	GPtrArray *sites;
} GsurfMediaConfig;

G_END_DECLS

#endif /* GSURF_MEDIA_CONFIG_H */
