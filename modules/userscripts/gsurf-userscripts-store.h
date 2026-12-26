/*
 * gsurf-userscripts-store.h - Per-script values and the enabled state
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The userscripts module's files under $XDG_DATA_HOME/gsurf/userscripts/
 * (GLib, json-glib, yaml-glib and gsurf's private-file helpers only, so
 * tests/test-userscripts.c compiles it in):
 *   - <id>/values.json: what one script stored with GM_setValue(), a JSON
 *     object of key -> any JSON value, written atomically at mode 0600 in
 *     a 0700 directory and capped in size (#GsurfUserscriptValues);
 *   - state.yaml: which scripts are switched off (`scripts: {<id>:
 *     {enabled: false}}`), so toggling a script never edits the script
 *     (#GsurfUserscriptState).
 * See docs/userscripts.org, "Files on disk".
 */

#ifndef GSURF_USERSCRIPTS_STORE_H
#define GSURF_USERSCRIPTS_STORE_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GSURF_USERSCRIPT_VALUES_MAX:
 *
 * The default size cap of one script's values (1 MiB, counted as the
 * JSON text of every key and value).
 *
 * Since: 0.11.0
 */
#define GSURF_USERSCRIPT_VALUES_MAX (1024 * 1024)

/**
 * GSURF_USERSCRIPT_KEY_MAX:
 *
 * The longest value name (1024 bytes).
 *
 * Since: 0.11.0
 */
#define GSURF_USERSCRIPT_KEY_MAX 1024

/**
 * GsurfUserscriptValues:
 *
 * One script's GM_setValue() store: an in-memory table backed by a JSON
 * file. Opaque.
 *
 * Since: 0.11.0
 */
typedef struct _GsurfUserscriptValues GsurfUserscriptValues;

/**
 * gsurf_userscript_values_new:
 * @path: the values file (`.../<id>/values.json`)
 * @max_bytes: the size cap (0: %GSURF_USERSCRIPT_VALUES_MAX)
 *
 * An empty store for @path; gsurf_userscript_values_load() reads it.
 *
 * Returns: (transfer full): the store
 *
 * Since: 0.11.0
 */
GsurfUserscriptValues *gsurf_userscript_values_new(const gchar *path, gsize max_bytes);

/**
 * gsurf_userscript_values_free:
 * @self: (nullable) (transfer full): a store
 *
 * Frees @self (unsaved changes are lost: save first).
 *
 * Since: 0.11.0
 */
void gsurf_userscript_values_free(GsurfUserscriptValues *self);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfUserscriptValues, gsurf_userscript_values_free)

/**
 * gsurf_userscript_values_load:
 * @self: a store
 * @error: return location for a #GError
 *
 * Replaces the table with the file's content. A missing file is an empty
 * store. A file over twice the cap, one that is not a JSON object, or
 * one that is not private to the user is refused (the table is left
 * empty).
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_values_load(GsurfUserscriptValues *self, GError **error);

/**
 * gsurf_userscript_values_save:
 * @self: a store
 * @error: return location for a #GError
 *
 * Brings the file up to date with this store's changes: under a lock on
 * its directory the file is read again, the keys set or deleted here
 * since the last save are applied, and the result is written atomically
 * at mode 0600 (its directory 0700) and becomes the table, so values
 * another gsurf process stored meanwhile stay (since 0.11.3). An empty
 * result removes the file. A file that cannot be read (broken JSON,
 * loose permissions, over twice the cap) is renamed to `<path>.bad`
 * first, and nothing is written when that fails. Clears the dirty flag.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_values_save(GsurfUserscriptValues *self, GError **error);

/**
 * gsurf_userscript_values_get:
 * @self: a store
 * @key: a value name
 *
 * Returns: (transfer none) (nullable): the value as JSON text, or %NULL
 *
 * Since: 0.11.0
 */
const gchar *gsurf_userscript_values_get(GsurfUserscriptValues *self, const gchar *key);

/**
 * gsurf_userscript_values_set:
 * @self: a store
 * @key: a value name (UTF-8, at most %GSURF_USERSCRIPT_KEY_MAX bytes)
 * @json: the value as JSON text (any JSON value)
 * @error: return location for a #GError
 *
 * Sets @key in memory (gsurf_userscript_values_save() writes it). A key
 * or value that is not valid, or a change that would take the store over
 * its cap, is refused and nothing changes.
 *
 * Returns: %TRUE when set
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_values_set(GsurfUserscriptValues *self, const gchar *key,
                                     const gchar *json, GError **error);

/**
 * gsurf_userscript_values_delete:
 * @self: a store
 * @key: a value name
 *
 * Removes @key in memory.
 *
 * Returns: whether it was there
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_values_delete(GsurfUserscriptValues *self, const gchar *key);

/**
 * gsurf_userscript_values_list:
 * @self: a store
 *
 * Returns: (transfer full) (array zero-terminated=1): the value names,
 *   sorted
 *
 * Since: 0.11.0
 */
gchar **gsurf_userscript_values_list(GsurfUserscriptValues *self);

/**
 * gsurf_userscript_values_to_json:
 * @self: a store
 *
 * Returns: (transfer full): the whole table as one JSON object text
 *
 * Since: 0.11.0
 */
gchar *gsurf_userscript_values_to_json(GsurfUserscriptValues *self);

/**
 * gsurf_userscript_values_get_size:
 * @self: a store
 *
 * Returns: the bytes the table counts against its cap
 *
 * Since: 0.11.0
 */
gsize gsurf_userscript_values_get_size(GsurfUserscriptValues *self);

/**
 * gsurf_userscript_values_is_dirty:
 * @self: a store
 *
 * Returns: whether it changed since it was loaded or saved
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_values_is_dirty(GsurfUserscriptValues *self);

/**
 * GsurfUserscriptState:
 *
 * Which scripts are switched off (state.yaml). Opaque.
 *
 * Since: 0.11.0
 */
typedef struct _GsurfUserscriptState GsurfUserscriptState;

/**
 * gsurf_userscript_state_new:
 * @path: the state file
 *
 * Returns: (transfer full): an empty state for @path (every script on)
 *
 * Since: 0.11.0
 */
GsurfUserscriptState *gsurf_userscript_state_new(const gchar *path);

/**
 * gsurf_userscript_state_free:
 * @self: (nullable) (transfer full): a state
 *
 * Since: 0.11.0
 */
void gsurf_userscript_state_free(GsurfUserscriptState *self);

G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfUserscriptState, gsurf_userscript_state_free)

/**
 * gsurf_userscript_state_load:
 * @self: a state
 * @error: return location for a #GError
 *
 * Reads the file (missing: every script on). Entries that are not
 * `<id>: {enabled: BOOL}` are skipped with a warning.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_state_load(GsurfUserscriptState *self, GError **error);

/**
 * gsurf_userscript_state_save:
 * @self: a state
 * @error: return location for a #GError
 *
 * Writes the file atomically at mode 0600, ids sorted.
 *
 * Returns: %TRUE on success
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_state_save(GsurfUserscriptState *self, GError **error);

/**
 * gsurf_userscript_state_get_enabled:
 * @self: a state
 * @id: a script id
 *
 * Returns: whether the script is on (%TRUE unless switched off)
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_state_get_enabled(GsurfUserscriptState *self, const gchar *id);

/**
 * gsurf_userscript_state_set_enabled:
 * @self: a state
 * @id: a script id
 * @enabled: on or off
 *
 * Switches a script in memory (save to keep it).
 *
 * Returns: whether that changed anything
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_state_set_enabled(GsurfUserscriptState *self, const gchar *id,
                                            gboolean enabled);

/**
 * gsurf_userscript_state_forget:
 * @self: a state
 * @id: a script id
 *
 * Drops what the state knows of @id (a deleted script).
 *
 * Returns: whether it knew anything
 *
 * Since: 0.11.0
 */
gboolean gsurf_userscript_state_forget(GsurfUserscriptState *self, const gchar *id);

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_STORE_H */
