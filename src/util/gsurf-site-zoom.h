/*
 * gsurf-site-zoom.h - Per-site zoom levels that outlive the browser
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A #GsurfSiteZoom remembers the zoom level the user chose for each site
 * (the URI's host, lowercased: "www.example.com" and "example.com" are
 * two sites) and stores it in a small YAML file, so the level comes back
 * the next time the site is opened, in this run or a later one:
 *
 *   sites:
 *     example.com: 1.2
 *     news.example.org: 0.8
 *
 * A site at the default zoom has no entry. Without a file (an ephemeral
 * session) the levels live in memory only. The gsurf binary keeps one
 * while `browser.remember_zoom` is on (the default).
 */

#ifndef GSURF_SITE_ZOOM_H
#define GSURF_SITE_ZOOM_H

#include <glib-object.h>

G_BEGIN_DECLS

/**
 * GSURF_SITE_ZOOM_FILE_NAME:
 *
 * The name of the zoom file inside the data directory.
 */
#define GSURF_SITE_ZOOM_FILE_NAME "site-zoom.yaml"

/**
 * GSURF_SITE_ZOOM_MIN:
 *
 * The smallest zoom level kept (and loaded) for a site.
 */
#define GSURF_SITE_ZOOM_MIN (0.1)

/**
 * GSURF_SITE_ZOOM_MAX:
 *
 * The largest zoom level kept (and loaded) for a site.
 */
#define GSURF_SITE_ZOOM_MAX (10.0)

#define GSURF_TYPE_SITE_ZOOM (gsurf_site_zoom_get_type())

G_DECLARE_FINAL_TYPE(GsurfSiteZoom, gsurf_site_zoom, GSURF, SITE_ZOOM, GObject)

/**
 * gsurf_site_zoom_new:
 * @path: (nullable) (type filename): the YAML file the levels are kept
 *   in, or %NULL to keep them in memory only
 *
 * Creates an empty store. Call gsurf_site_zoom_load() to read @path.
 *
 * Returns: (transfer full): a new #GsurfSiteZoom
 */
GsurfSiteZoom *gsurf_site_zoom_new(const gchar *path);

/**
 * gsurf_site_zoom_get_path:
 * @self: a #GsurfSiteZoom
 *
 * Returns: (nullable) (type filename): the file of the store, or %NULL
 *   for a store in memory only
 */
const gchar *gsurf_site_zoom_get_path(GsurfSiteZoom *self);

/**
 * gsurf_site_zoom_load:
 * @self: a #GsurfSiteZoom
 * @error: return location for a #GError
 *
 * Replaces the levels in memory with the ones in the file. A missing
 * file is not an error (nothing is remembered yet), nor is a store in
 * memory only. An entry that is not a level between
 * %GSURF_SITE_ZOOM_MIN and %GSURF_SITE_ZOOM_MAX is skipped with a
 * warning.
 *
 * Returns: %TRUE on success, %FALSE with @error set when the file
 *   cannot be read or is not a YAML mapping
 */
gboolean gsurf_site_zoom_load(GsurfSiteZoom *self, GError **error);

/**
 * gsurf_site_zoom_site_for_uri:
 * @uri: (nullable): a URI
 *
 * The site a URI's zoom level is remembered under: its host, lowercased,
 * without the port.
 *
 * Returns: (transfer full) (nullable): the site, or %NULL when @uri has
 *   no host (about:blank, file://, a data: URI)
 */
gchar *gsurf_site_zoom_site_for_uri(const gchar *uri);

/**
 * gsurf_site_zoom_lookup:
 * @self: a #GsurfSiteZoom
 * @uri: (nullable): the URI of a page
 * @level: (out) (optional): where to store the level
 *
 * Looks up the level remembered for the site of @uri.
 *
 * Returns: %TRUE when a level is remembered for the site
 */
gboolean gsurf_site_zoom_lookup(GsurfSiteZoom *self, const gchar *uri, gdouble *level);

/**
 * gsurf_site_zoom_remember:
 * @self: a #GsurfSiteZoom
 * @uri: (nullable): the URI of the page that was zoomed
 * @level: the page's new zoom level
 * @default_level: the zoom level a site has when nothing is remembered
 * @error: return location for a #GError
 *
 * Remembers @level for the site of @uri, or forgets the site when @level
 * is @default_level, and writes the file (owner-only, atomically) when
 * that changed anything. A URI without a host is ignored. @level is
 * clamped to %GSURF_SITE_ZOOM_MIN .. %GSURF_SITE_ZOOM_MAX.
 *
 * Returns: %TRUE on success (including when nothing had to change),
 *   %FALSE with @error set when the file could not be written; the level
 *   is remembered in memory either way
 */
gboolean gsurf_site_zoom_remember(GsurfSiteZoom *self, const gchar *uri, gdouble level,
                                  gdouble default_level, GError **error);

/**
 * gsurf_site_zoom_get_size:
 * @self: a #GsurfSiteZoom
 *
 * Returns: the number of sites with a remembered level
 */
guint gsurf_site_zoom_get_size(GsurfSiteZoom *self);

/**
 * gsurf_site_zoom_list_sites:
 * @self: a #GsurfSiteZoom
 *
 * Returns: (transfer full) (element-type utf8): every site with a
 *   remembered level, sorted
 *
 * Since: 0.11.0
 */
GPtrArray *gsurf_site_zoom_list_sites(GsurfSiteZoom *self);

G_END_DECLS

#endif /* GSURF_SITE_ZOOM_H */
