/*
 * gsurf-web-process.h - Web-process extension registry
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Some features have to run inside the engine's web process, next to the
 * page (for example rewriting a sub-resource request before it is sent).
 * Modules register such a shared object here, together with the data it
 * needs, and the WebKit backends hand both to every web process they
 * launch. The registry itself is backend-agnostic: it only records paths
 * and #GVariant payloads.
 */

#ifndef GSURF_WEB_PROCESS_H
#define GSURF_WEB_PROCESS_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * gsurf_web_process_extension_register:
 * @name: a unique, stable name (e.g. the owning module's name)
 * @path: absolute path of the web-process extension shared object
 * @data: (nullable) (transfer none): initialization data; a floating
 *   reference is sunk
 *
 * Registers (or replaces) a web-process extension. Web processes launched
 * afterwards load @path and receive @data under @name in their
 * initialization dictionary. Already-running web processes keep the data
 * they started with, so register before the first view is created.
 */
void gsurf_web_process_extension_register(const gchar *name, const gchar *path,
                                          GVariant *data);

/**
 * gsurf_web_process_extension_unregister:
 * @name: the name passed to gsurf_web_process_extension_register()
 *
 * Removes a registered extension. Web processes launched afterwards no
 * longer load it.
 */
void gsurf_web_process_extension_unregister(const gchar *name);

/**
 * gsurf_web_process_extension_get_directory:
 *
 * Returns the directory that holds every registered extension, for the
 * engine's "load all extensions from this directory" setting. With one
 * extension this is the directory it already lives in; with several, a
 * per-process runtime directory of symbolic links is (re)built.
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL when no
 *   extension is registered or the link directory cannot be created
 */
gchar *gsurf_web_process_extension_get_directory(void);

/**
 * gsurf_web_process_extension_build_copy_directory:
 *
 * Fills this process's extension directory (see
 * gsurf_web_process_extension_get_link_directory()) with a copy of every
 * registered extension, named "NAME-FILE.so", and removes anything else
 * there, for an engine whose web processes run in a sandbox (WebKitGTK 6,
 * and WebKitGTK 4.1 with `browser.sandbox`, since 0.10.0). A copy that is
 * still current is kept; a changed one is replaced atomically (written
 * beside it, then renamed), since every new web process asks for the
 * directory again. A sandbox shows the web process only system paths and
 * the paths its context was given before it started; this directory's
 * path is fixed for the process's life, so it can be given to the
 * sandbox before any extension is registered, and copies -- unlike the
 * symbolic links of gsurf_web_process_extension_get_directory() -- do
 * not point outside it.
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL when no
 *   extension is registered or the directory cannot be filled
 *
 * Since: 0.9.1
 */
gchar *gsurf_web_process_extension_build_copy_directory(void);

/**
 * gsurf_web_process_extension_get_link_directory:
 *
 * The per-process directory of symbolic links that
 * gsurf_web_process_extension_get_directory() fills when several
 * extensions are registered ($XDG_RUNTIME_DIR/gsurf/webext-PID), created
 * if missing so a sandbox can be told about it before the links exist.
 *
 * Returns: (transfer full) (nullable): the directory, or %NULL if it
 *   cannot be created
 *
 * Since: 0.9.1
 */
gchar *gsurf_web_process_extension_get_link_directory(void);

/**
 * gsurf_web_process_extension_get_user_data:
 *
 * Returns: (transfer full): an `a{sv}` dictionary mapping each registered
 *   extension's name to its initialization data (extensions registered
 *   without data are omitted)
 */
GVariant *gsurf_web_process_extension_get_user_data(void);

/**
 * gsurf_web_process_sandbox_can_start:
 *
 * Whether the engine's bubblewrap sandbox can start on this system.
 * WebKit ends the whole process when it cannot, so this starts a harmless
 * program first, in a bubblewrap sandbox laid out like the two WebKit
 * makes: one for the web process, and one for the D-Bus proxy beside it
 * when $DBUS_SESSION_BUS_ADDRESS is set. It fails where bubblewrap may
 * not make namespaces (many containers, hardened kernels), without
 * `xdg-dbus-proxy`, and when the directory of the session bus's socket is
 * missing or is the root directory, because WebKit mounts that directory
 * in the proxy's sandbox. In a Flatpak or a Snap nothing is tried and the
 * answer is %TRUE: WebKit uses no bubblewrap of its own there.
 *
 * Tried once per process; later calls return the same answer. The first
 * call waits for the program. Thread-safe, and needs no display.
 *
 * Returns: %TRUE if web processes can be sandboxed
 *
 * Since: 0.11.6
 */
gboolean gsurf_web_process_sandbox_can_start(void);

G_END_DECLS

#endif /* GSURF_WEB_PROCESS_H */
