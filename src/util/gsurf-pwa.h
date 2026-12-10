/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef GSURF_PWA_H
#define GSURF_PWA_H

#include <gio/gio.h>

G_BEGIN_DECLS

/**
 * gsurf_pwa_install:
 * @uri: absolute HTTP or HTTPS site URI
 * @name: (nullable): display name, or %NULL to use the hostname
 * @executable: absolute path to the installed gsurf executable or AppImage
 * @applications_dir: absolute destination applications directory
 * @error: (out) (optional): return location for an error
 *
 * Installs a desktop launcher for the exact URI in kiosk mode. Reinstalling
 * the same URI replaces its launcher; names never become filesystem paths.
 * Does not initialize a display, run the browser, or fetch site resources:
 * the launcher uses the gsurf icon, or the favicon gsurf_pwa_set_favicon()
 * stored for the same URI earlier (a reinstall keeps it).
 *
 * Returns: (transfer full): installed path, or %NULL on failure
 */
gchar *gsurf_pwa_install(const gchar *uri, const gchar *name,
	const gchar *executable, const gchar *applications_dir, GError **error);

/**
 * gsurf_pwa_install_full:
 * @uri: absolute HTTP or HTTPS site URI
 * @name: (nullable): display name, or %NULL to use the hostname
 * @container: (nullable): the container the app always opens in (an id, a
 *   container name, "temporary" or "default"), or %NULL to place it by the
 *   container rules like any startup tab
 * @executable: absolute path to the installed gsurf executable or AppImage
 * @applications_dir: absolute destination applications directory
 * @error: (out) (optional): return location for an error
 *
 * gsurf_pwa_install() with a pinned container: the launcher runs
 * `gsurf --kiosk --container CONTAINER -- URI`.  The container is resolved
 * when the app starts (its config may change after installing).
 *
 * Returns: (transfer full): installed path, or %NULL on failure
 */
gchar *gsurf_pwa_install_full(const gchar *uri, const gchar *name,
	const gchar *container, const gchar *executable,
	const gchar *applications_dir, GError **error);

/**
 * GsurfPwaEntry:
 * @id: the indexable id: a slug of @name ("My Mail" -> "my-mail"), with the
 *   first 8 hex digits of the launcher's URL hash appended when two apps
 *   would share a slug (and the scope when one URL is installed in both), so
 *   it is unique within a listing and stable as long as the set of names is
 * @name: the display name
 * @uri: (nullable): the site URL, or %NULL if the launcher could not be read
 * @path: the launcher file
 * @system: %TRUE for a system-wide launcher, %FALSE for a per-user one
 * @container: (nullable): the pinned container (--pwa-container), or %NULL
 *   when the app is placed by the container rules
 *
 * One installed PWA launcher, as listed by gsurf_pwa_list().
 */
typedef struct {
	gchar    *id;
	gchar    *name;
	gchar    *uri;
	gchar    *path;
	gboolean  system;
	gchar    *container;
} GsurfPwaEntry;

/**
 * gsurf_pwa_entry_free: (skip)
 * @entry: (nullable): an entry
 */
void gsurf_pwa_entry_free(GsurfPwaEntry *entry);

/**
 * gsurf_pwa_list: (skip)
 * @user_dir: (nullable): the per-user applications directory
 * @system_dir: (nullable): the system applications directory
 *
 * Finds the launchers gsurf_pwa_install() wrote (gsurf-pwa-SHA256.desktop)
 * in both directories (either may be missing) and gives each a unique id.
 * The URL comes from the launcher's X-Gsurf-PWA-URI key, or for launchers
 * written before that key existed, from its Exec line.  Sorted by id.
 *
 * Returns: (transfer full) (element-type GsurfPwaEntry): the entries
 */
GPtrArray *gsurf_pwa_list(const gchar *user_dir, const gchar *system_dir);

/**
 * gsurf_pwa_find: (skip)
 * @entries: (element-type GsurfPwaEntry): a listing from gsurf_pwa_list()
 * @query: an id, a display name (case-insensitive), or a URL
 * @error: (out) (optional): return location for an error
 *
 * Looks @query up: an exact id wins; otherwise the display name or URL must
 * match exactly one entry.  Several matches fail with %G_IO_ERROR_EXISTS
 * naming their ids; none with %G_IO_ERROR_NOT_FOUND.
 *
 * Returns: (transfer none) (nullable): the entry, owned by @entries
 */
GsurfPwaEntry *gsurf_pwa_find(GPtrArray *entries, const gchar *query, GError **error);

/**
 * gsurf_pwa_uninstall: (skip)
 * @entry: an entry from gsurf_pwa_list()
 * @out_trashed: (out) (optional): %TRUE if the launcher went to the trash,
 *   %FALSE if it was deleted (no trash on that filesystem)
 * @error: (out) (optional): return location for an error
 *
 * Removes the launcher and its stored favicon, to the trash when possible
 * so they can be restored.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_pwa_uninstall(const GsurfPwaEntry *entry, gboolean *out_trashed,
	GError **error);

/**
 * gsurf_pwa_icon_path:
 * @launcher_path: a launcher written by gsurf_pwa_install() (a
 *   `gsurf-pwa-SHA256.desktop` file)
 *
 * Where that launcher's favicon is stored: `gsurf/pwa-icons/` next to its
 * applications directory, named after the launcher, as a PNG
 * (`~/.local/share/applications/gsurf-pwa-H.desktop` has
 * `~/.local/share/gsurf/pwa-icons/gsurf-pwa-H.png`).  The file may not
 * exist.
 *
 * Returns: (transfer full): the icon path
 */
gchar *gsurf_pwa_icon_path(const gchar *launcher_path);

/**
 * gsurf_pwa_fetch_favicon:
 * @uri: absolute HTTP or HTTPS site URI
 * @destination: absolute path of the PNG to write
 * @error: (out) (optional): return location for an error
 *
 * Downloads a site's icon and stores it as a PNG.  The page at @uri is read
 * for its icon links (`<link rel="icon">`, `apple-touch-icon`, and the
 * icons of a linked web app manifest); the largest one that decodes wins,
 * and `/favicon.ico` on the page's origin is the last resort.  The image is
 * scaled to fit 256x256 (a vector icon is rendered at 256) and replaces
 * @destination atomically.  Blocks on the network (15 s timeout per
 * request); needs no display.
 *
 * Returns: %TRUE when an icon was stored
 */
gboolean gsurf_pwa_fetch_favicon(const gchar *uri, const gchar *destination,
	GError **error);

/**
 * gsurf_pwa_set_favicon:
 * @launcher_path: a launcher written by gsurf_pwa_install()
 * @uri: the launcher's site URI
 * @error: (out) (optional): return location for an error
 *
 * Fetches the site's favicon into gsurf_pwa_icon_path() and points the
 * launcher's `Icon` key at it.  On failure the launcher and any icon
 * already stored are left as they were.
 *
 * Returns: %TRUE when the favicon was stored and the launcher updated
 */
gboolean gsurf_pwa_set_favicon(const gchar *launcher_path, const gchar *uri,
	GError **error);

G_END_DECLS
#endif
