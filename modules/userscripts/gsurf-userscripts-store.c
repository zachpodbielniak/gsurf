/*
 * gsurf-userscripts-store.c - Per-script values and the enabled state
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * See the header. Compiled into the module and, through an #include,
 * into tests/test-userscripts.c.
 */

#include "gsurf-userscripts-store.h"

#include <gio/gio.h>
#include <glib/gstdio.h>
#include <json-glib/json-glib.h>
#include <yaml-glib.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/file.h>
#include <unistd.h>

#include "util/gsurf-private-file.h"

/* What one entry costs besides its key and value: quotes, colon, comma. */
#define ENTRY_OVERHEAD 4

/* ================================================================== */
/* Values                                                              */
/* ================================================================== */

struct _GsurfUserscriptValues
{
	gchar      *path;
	gsize       max_bytes;
	GHashTable *table;   /* key -> JSON text */
	GHashTable *changed; /* keys set or deleted since the last save */
	gsize       bytes;
};

GsurfUserscriptValues *
gsurf_userscript_values_new(const gchar *path, gsize max_bytes)
{
	GsurfUserscriptValues *self;

	g_return_val_if_fail(path != NULL, NULL);

	self = g_new0(GsurfUserscriptValues, 1);
	self->path = g_strdup(path);
	self->max_bytes = max_bytes > 0 ? max_bytes : GSURF_USERSCRIPT_VALUES_MAX;
	self->table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->changed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	return self;
}

void
gsurf_userscript_values_free(GsurfUserscriptValues *self)
{
	if (self == NULL)
		return;
	g_free(self->path);
	g_hash_table_unref(self->table);
	g_hash_table_unref(self->changed);
	g_free(self);
}

/* The bytes @key = @json counts. */
static gsize
entry_cost(const gchar *key, const gchar *json)
{
	return strlen(key) + strlen(json) + ENTRY_OVERHEAD;
}

/* Reads the file into @table (key -> JSON text). A missing file is an
 * empty table. */
static gboolean
read_values(GsurfUserscriptValues *self, GHashTable *table, GError **error)
{
	g_autoptr(JsonParser) parser = NULL;
	g_autoptr(GError) local = NULL;
	g_autoptr(GList) members = NULL;
	g_autofree gchar *data = NULL;
	JsonNode *root;
	JsonObject *object;
	gsize length = 0;
	GStatBuf st;
	GList *l;

	/* 1. Missing: empty. Too big, or not private: refused unread. */
	if (g_stat(self->path, &st) != 0)
		return TRUE;
	if ((gsize)st.st_size > self->max_bytes * 2) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
			"%s: %" G_GINT64_FORMAT " bytes is over the cap", self->path,
			(gint64)st.st_size);
		return FALSE;
	}
	if (!gsurf_private_file_is_private(self->path, error))
		return FALSE;
	if (!g_file_get_contents(self->path, &data, &length, error))
		return FALSE;

	/* 2. A JSON object of key -> value. */
	parser = json_parser_new_immutable();
	if (!json_parser_load_from_data(parser, data, (gssize)length, &local)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA, "%s: %s", self->path,
			local->message);
		return FALSE;
	}
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: not a JSON object", self->path);
		return FALSE;
	}
	object = json_node_get_object(root);
	members = json_object_get_members(object);
	for (l = members; l != NULL; l = l->next) {
		const gchar *key = l->data;

		g_hash_table_replace(table, g_strdup(key),
			json_to_string(json_object_get_member(object, key), FALSE));
	}
	return TRUE;
}

/* Makes @table (full reference taken) the store's. */
static void
take_table(GsurfUserscriptValues *self, GHashTable *table)
{
	GHashTableIter iter;
	gpointer key, json;

	g_hash_table_unref(self->table);
	self->table = table;
	self->bytes = 0;
	g_hash_table_iter_init(&iter, table);
	while (g_hash_table_iter_next(&iter, &key, &json))
		self->bytes += entry_cost(key, json);
}

gboolean
gsurf_userscript_values_load(GsurfUserscriptValues *self, GError **error)
{
	g_autoptr(GHashTable) table = NULL;
	gboolean ok;

	g_return_val_if_fail(self != NULL, FALSE);

	table = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	ok = read_values(self, table, error);
	if (!ok)
		g_hash_table_remove_all(table);
	take_table(self, g_steal_pointer(&table));
	g_hash_table_remove_all(self->changed);
	return ok;
}

gchar *
gsurf_userscript_values_to_json(GsurfUserscriptValues *self)
{
	g_auto(GStrv) keys = NULL;
	GString *out;
	guint i;

	g_return_val_if_fail(self != NULL, NULL);

	/* Sorted, so the file diffs cleanly. Keys are JSON-quoted by
	 * json-glib; values are already JSON. */
	keys = gsurf_userscript_values_list(self);
	out = g_string_new("{");
	for (i = 0; keys[i] != NULL; i++) {
		g_autoptr(JsonNode) node = json_node_new(JSON_NODE_VALUE);
		g_autofree gchar *quoted = NULL;

		json_node_set_string(node, keys[i]);
		quoted = json_to_string(node, FALSE);
		g_string_append_printf(out, "%s%s:%s", i > 0 ? "," : "", quoted,
			(const gchar *)g_hash_table_lookup(self->table, keys[i]));
	}
	g_string_append_c(out, '}');
	return g_string_free(out, FALSE);
}

/* An exclusive lock on @dir, across processes (closing the descriptor
 * releases it), or -1: gsurf processes share the values files, and each
 * reads, merges and replaces one as a whole. */
static gint
lock_dir(const gchar *dir)
{
	gint fd = g_open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);

	while (fd >= 0 && flock(fd, LOCK_EX) != 0) {
		if (errno != EINTR) {
			close(fd);
			return -1;
		}
	}
	return fd;
}

/* gsurf_userscript_values_save() under the lock. */
static gboolean
save_locked(GsurfUserscriptValues *self, GError **error)
{
	g_autoptr(GHashTable) disk = NULL;
	g_autoptr(GError) unread = NULL;
	g_autofree gchar *json = NULL;
	GHashTableIter iter;
	gpointer key;

	/* 1. What is on disk now, another gsurf's values among it, with this
	 *    store's own changes on top. */
	disk = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	if (read_values(self, disk, &unread)) {
		g_hash_table_iter_init(&iter, self->changed);
		while (g_hash_table_iter_next(&iter, &key, NULL)) {
			const gchar *value = g_hash_table_lookup(self->table, key);

			if (value != NULL)
				g_hash_table_replace(disk, g_strdup(key), g_strdup(value));
			else
				g_hash_table_remove(disk, key);
		}
		take_table(self, g_steal_pointer(&disk));
	} else {
		/* 2. A file that cannot be read is set aside, never replaced: it
		 *    may hold everything the script stored. */
		g_autofree gchar *bad = g_strconcat(self->path, ".bad", NULL);

		if (g_rename(self->path, bad) != 0) {
			g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
				"%s; not replaced, since it cannot be kept as %s: %s",
				unread->message, bad, g_strerror(errno));
			return FALSE;
		}
		g_warning("userscripts: %s; kept as %s", unread->message, bad);
	}

	/* 3. Nothing stored: no file. */
	if (g_hash_table_size(self->table) == 0) {
		if (g_unlink(self->path) != 0 && errno != ENOENT) {
			g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
				"cannot remove %s: %s", self->path, g_strerror(errno));
			return FALSE;
		}
		return TRUE;
	}
	/* What a load would refuse is not written (several processes near the
	 * cap at once). */
	json = gsurf_userscript_values_to_json(self);
	if (strlen(json) > self->max_bytes * 2) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
			"%s: the values are over the cap", self->path);
		return FALSE;
	}
	return gsurf_private_write(self->path, json, -1, error);
}

gboolean
gsurf_userscript_values_save(GsurfUserscriptValues *self, GError **error)
{
	g_autofree gchar *dir = NULL;
	gboolean ok;
	gint lock;

	g_return_val_if_fail(self != NULL, FALSE);

	dir = g_path_get_dirname(self->path);
	if (!gsurf_private_mkdir(dir, error))
		return FALSE;
	lock = lock_dir(dir);
	ok = save_locked(self, error);
	if (lock >= 0)
		close(lock);
	if (ok)
		g_hash_table_remove_all(self->changed);
	return ok;
}

const gchar *
gsurf_userscript_values_get(GsurfUserscriptValues *self, const gchar *key)
{
	g_return_val_if_fail(self != NULL, NULL);

	return key != NULL ? g_hash_table_lookup(self->table, key) : NULL;
}

gboolean
gsurf_userscript_values_set(GsurfUserscriptValues *self, const gchar *key, const gchar *json,
                            GError **error)
{
	g_autoptr(JsonNode) node = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *normal = NULL;
	const gchar *old;
	gsize cost, old_cost = 0;

	g_return_val_if_fail(self != NULL, FALSE);

	/* 1. A UTF-8 key of bounded length. */
	if (key == NULL || *key == '\0' || strlen(key) > GSURF_USERSCRIPT_KEY_MAX ||
	    !g_utf8_validate(key, -1, NULL)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"a value name must be 1 to %d bytes of UTF-8", GSURF_USERSCRIPT_KEY_MAX);
		return FALSE;
	}

	/* 2. A JSON value, re-serialized (so the file holds nothing else). */
	if (json == NULL || strlen(json) > self->max_bytes) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
			"the value of '%s' is over the %" G_GSIZE_FORMAT "-byte cap", key,
			self->max_bytes);
		return FALSE;
	}
	node = json_from_string(json, &local);
	if (node == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"the value of '%s' is not JSON: %s", key,
			local != NULL ? local->message : "empty");
		return FALSE;
	}
	normal = json_to_string(node, FALSE);

	/* 3. Within the cap after the change. */
	old = g_hash_table_lookup(self->table, key);
	if (old != NULL)
		old_cost = entry_cost(key, old);
	cost = entry_cost(key, normal);
	if (self->bytes - old_cost + cost > self->max_bytes) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
			"storing '%s' would take the script's values over %" G_GSIZE_FORMAT " bytes",
			key, self->max_bytes);
		return FALSE;
	}
	self->bytes = self->bytes - old_cost + cost;
	g_hash_table_replace(self->table, g_strdup(key), g_steal_pointer(&normal));
	g_hash_table_add(self->changed, g_strdup(key));
	return TRUE;
}

gboolean
gsurf_userscript_values_delete(GsurfUserscriptValues *self, const gchar *key)
{
	const gchar *old;

	g_return_val_if_fail(self != NULL, FALSE);

	old = key != NULL ? g_hash_table_lookup(self->table, key) : NULL;
	if (old == NULL)
		return FALSE;
	self->bytes -= entry_cost(key, old);
	g_hash_table_add(self->changed, g_strdup(key));
	g_hash_table_remove(self->table, key);
	return TRUE;
}

gchar **
gsurf_userscript_values_list(GsurfUserscriptValues *self)
{
	g_autoptr(GPtrArray) keys = NULL;
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(self != NULL, NULL);

	keys = g_ptr_array_new();
	g_hash_table_iter_init(&iter, self->table);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(keys, g_strdup(key));
	g_ptr_array_sort_values(keys, (GCompareFunc)g_strcmp0);
	g_ptr_array_add(keys, NULL);
	return (gchar **)g_ptr_array_free(g_steal_pointer(&keys), FALSE);
}

gsize
gsurf_userscript_values_get_size(GsurfUserscriptValues *self)
{
	g_return_val_if_fail(self != NULL, 0);
	return self->bytes;
}

gboolean
gsurf_userscript_values_is_dirty(GsurfUserscriptValues *self)
{
	g_return_val_if_fail(self != NULL, FALSE);
	return g_hash_table_size(self->changed) > 0;
}

/* ================================================================== */
/* State                                                               */
/* ================================================================== */

struct _GsurfUserscriptState
{
	gchar      *path;
	GHashTable *enabled;   /* id -> GINT_TO_POINTER(enabled + 1) */
};

GsurfUserscriptState *
gsurf_userscript_state_new(const gchar *path)
{
	GsurfUserscriptState *self;

	g_return_val_if_fail(path != NULL, NULL);

	self = g_new0(GsurfUserscriptState, 1);
	self->path = g_strdup(path);
	self->enabled = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	return self;
}

void
gsurf_userscript_state_free(GsurfUserscriptState *self)
{
	if (self == NULL)
		return;
	g_free(self->path);
	g_hash_table_unref(self->enabled);
	g_free(self);
}

gboolean
gsurf_userscript_state_load(GsurfUserscriptState *self, GError **error)
{
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) read_error = NULL;
	g_autofree gchar *data = NULL;
	YamlNode *root, *scripts_node;
	YamlMapping *scripts;
	guint i, n;

	g_return_val_if_fail(self != NULL, FALSE);

	g_hash_table_remove_all(self->enabled);

	/* 1. Missing or empty: every script on. */
	if (!g_file_get_contents(self->path, &data, NULL, &read_error)) {
		if (g_error_matches(read_error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			return TRUE;
		g_propagate_error(error, g_steal_pointer(&read_error));
		return FALSE;
	}
	if (*g_strstrip(data) == '\0')
		return TRUE;
	parser = yaml_parser_new();
	if (!yaml_parser_load_from_data(parser, data, -1, error))
		return FALSE;
	root = yaml_parser_get_root(parser);
	if (root == NULL)
		return TRUE;
	if (yaml_node_get_node_type(root) != YAML_NODE_MAPPING) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: not a YAML mapping", self->path);
		return FALSE;
	}

	/* 2. scripts: {id: {enabled: bool}}; other keys are left for later
	 *    versions. */
	if (!yaml_mapping_has_member(yaml_node_get_mapping(root), "scripts"))
		return TRUE;
	scripts_node = yaml_mapping_get_member(yaml_node_get_mapping(root), "scripts");
	if (scripts_node == NULL || yaml_node_get_node_type(scripts_node) == YAML_NODE_NULL)
		return TRUE;
	if (yaml_node_get_node_type(scripts_node) != YAML_NODE_MAPPING) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: `scripts` is not a mapping", self->path);
		return FALSE;
	}
	scripts = yaml_node_get_mapping(scripts_node);
	n = yaml_mapping_get_size(scripts);
	for (i = 0; i < n; i++) {
		const gchar *id = yaml_mapping_get_key(scripts, i);
		YamlNode *entry = yaml_mapping_get_value(scripts, i);
		YamlNode *flag = NULL;
		const gchar *text;

		if (id != NULL && entry != NULL &&
		    yaml_node_get_node_type(entry) == YAML_NODE_MAPPING &&
		    yaml_mapping_has_member(yaml_node_get_mapping(entry), "enabled"))
			flag = yaml_mapping_get_member(yaml_node_get_mapping(entry), "enabled");
		text = flag != NULL && yaml_node_get_node_type(flag) == YAML_NODE_SCALAR
			? yaml_node_get_scalar(flag) : NULL;
		if (g_strcmp0(text, "true") == 0 || g_strcmp0(text, "false") == 0) {
			g_hash_table_replace(self->enabled, g_strdup(id),
				GINT_TO_POINTER(g_strcmp0(text, "true") == 0 ? 2 : 1));
		} else {
			g_warning("gsurf: userscripts: %s: scripts.%s is not {enabled: true|false}; "
				"ignored", self->path, id != NULL ? id : "?");
		}
	}
	return TRUE;
}

gboolean
gsurf_userscript_state_save(GsurfUserscriptState *self, GError **error)
{
	g_autoptr(YamlBuilder) builder = yaml_builder_new();
	g_autoptr(YamlGenerator) generator = yaml_generator_new();
	g_autoptr(GPtrArray) ids = g_ptr_array_new();
	g_autofree gchar *yaml = NULL;
	GHashTableIter iter;
	gpointer key;
	guint i;

	g_return_val_if_fail(self != NULL, FALSE);

	g_hash_table_iter_init(&iter, self->enabled);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(ids, key);
	g_ptr_array_sort_values(ids, (GCompareFunc)g_strcmp0);

	yaml_builder_begin_mapping(builder);
	yaml_builder_set_member_name(builder, "scripts");
	yaml_builder_begin_mapping(builder);
	for (i = 0; i < ids->len; i++) {
		const gchar *id = g_ptr_array_index(ids, i);

		yaml_builder_set_member_name(builder, id);
		yaml_builder_begin_mapping(builder);
		yaml_builder_set_member_name(builder, "enabled");
		yaml_builder_add_scalar_value(builder,
			GPOINTER_TO_INT(g_hash_table_lookup(self->enabled, id)) == 2 ? "true" : "false",
			YAML_SCALAR_STYLE_PLAIN);
		yaml_builder_end_mapping(builder);
	}
	yaml_builder_end_mapping(builder);
	yaml_builder_end_mapping(builder);
	yaml_generator_set_root(generator, yaml_builder_get_root(builder));
	yaml = yaml_generator_to_data(generator, NULL, error);
	if (yaml == NULL)
		return FALSE;
	return gsurf_private_write(self->path, yaml, -1, error);
}

gboolean
gsurf_userscript_state_get_enabled(GsurfUserscriptState *self, const gchar *id)
{
	g_return_val_if_fail(self != NULL, TRUE);

	return id == NULL || GPOINTER_TO_INT(g_hash_table_lookup(self->enabled, id)) != 1;
}

gboolean
gsurf_userscript_state_set_enabled(GsurfUserscriptState *self, const gchar *id,
                                   gboolean enabled)
{
	gint want = enabled ? 2 : 1;

	g_return_val_if_fail(self != NULL, FALSE);
	g_return_val_if_fail(id != NULL, FALSE);

	if (gsurf_userscript_state_get_enabled(self, id) == !!enabled)
		return FALSE;
	g_hash_table_replace(self->enabled, g_strdup(id), GINT_TO_POINTER(want));
	return TRUE;
}

gboolean
gsurf_userscript_state_forget(GsurfUserscriptState *self, const gchar *id)
{
	g_return_val_if_fail(self != NULL, FALSE);

	return id != NULL && g_hash_table_remove(self->enabled, id);
}
