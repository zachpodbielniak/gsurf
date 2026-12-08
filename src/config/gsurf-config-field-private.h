/*
 * gsurf-config-field-private.h - Field tables for the typed module configs
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every built-in module's options live in a plain C struct
 * (config/modules/gsurf-<name>-config.h, gathered in #GsurfModuleConfigs
 * as GsurfConfig::modules), like gst's GstConfig::modules. Each struct is
 * described by a table of #GsurfConfigField, one per YAML key, from
 * which one engine (gsurf-config-field.c) does what every module would
 * otherwise write by hand:
 *
 *   - overlay a YAML `modules.<name>:` mapping onto the struct (only the
 *     keys present change; a value of the wrong type is reported and the
 *     field keeps its value; an unknown key is reported),
 *   - free the struct's heap fields,
 *   - describe the struct as JSON (gsurfctl config get modules.<name>).
 *
 * Defaults are not in the table: each module's _init() function sets
 * them in plain C, where they read like the docs.
 *
 * Scalars, string lists and string maps are generic. Anything shaped
 * otherwise (a list of rules, a list of containers) is a
 * %GSURF_CONFIG_FIELD_CUSTOM field with its own load/clear/to_json.
 *
 * Internal to libgsurf: not installed, not introspected.
 */

#ifndef GSURF_CONFIG_FIELD_PRIVATE_H
#define GSURF_CONFIG_FIELD_PRIVATE_H

#include <glib.h>
#include <json-glib/json-glib.h>
#include <yaml-glib.h>

G_BEGIN_DECLS

/**
 * GsurfConfigFieldType:
 * @GSURF_CONFIG_FIELD_BOOL: #gboolean; YAML true/false (yes/no, on/off)
 * @GSURF_CONFIG_FIELD_INT: #gint; a YAML integer
 * @GSURF_CONFIG_FIELD_DOUBLE: #gdouble; a YAML number
 * @GSURF_CONFIG_FIELD_STRING: `gchar *`, owned, nullable; a YAML scalar
 *   (any scalar is taken as its text). `null`, `~` and `''` all load as
 *   "" (yaml-glib parses an empty scalar as null, so YAML cannot tell
 *   them apart): %NULL only ever comes from a default or a C config, and
 *   modules treat %NULL and "" alike unless %NULL means "the default"
 * @GSURF_CONFIG_FIELD_STRV: `gchar **`, owned, nullable; a YAML sequence
 *   of scalars (a single scalar is a one-element list, `null` is %NULL)
 * @GSURF_CONFIG_FIELD_STRMAP: `GHashTable *` utf8 -> utf8, owned,
 *   never %NULL; a YAML mapping of scalars (a `null` value is kept as
 *   %NULL: "unbind"), replacing the whole table
 * @GSURF_CONFIG_FIELD_CUSTOM: any other shape: the field's own
 *   load/clear/to_json functions
 */
typedef enum
{
	GSURF_CONFIG_FIELD_BOOL,
	GSURF_CONFIG_FIELD_INT,
	GSURF_CONFIG_FIELD_DOUBLE,
	GSURF_CONFIG_FIELD_STRING,
	GSURF_CONFIG_FIELD_STRV,
	GSURF_CONFIG_FIELD_STRMAP,
	GSURF_CONFIG_FIELD_CUSTOM
} GsurfConfigFieldType;

/**
 * GsurfConfigFieldLoadFunc:
 * @field: the struct member (its address)
 * @node: the YAML value (never %NULL)
 * @where: "modules.<name>.<key>", for warnings
 *
 * Replaces the member with @node's value. A value it cannot use is
 * reported (g_warning naming @where) and the member keeps its value.
 */
typedef void (*GsurfConfigFieldLoadFunc)(gpointer field, YamlNode *node, const gchar *where);

/**
 * GsurfConfigFieldClearFunc:
 * @field: the struct member (its address)
 *
 * Frees what the member owns and leaves it empty (as _init() would not:
 * the module's _init() runs after this when a default is wanted).
 */
typedef void (*GsurfConfigFieldClearFunc)(gpointer field);

/**
 * GsurfConfigFieldCopyFunc:
 * @dest: the member of an empty (zeroed) struct
 * @src: the same member of the struct copied
 *
 * Makes @dest a deep copy of @src.
 */
typedef void (*GsurfConfigFieldCopyFunc)(gpointer dest, gconstpointer src);

/**
 * GsurfConfigFieldToJsonFunc:
 * @field: the struct member (its address)
 *
 * Returns: (transfer full): the member as JSON
 */
typedef JsonNode *(*GsurfConfigFieldToJsonFunc)(gconstpointer field);

/**
 * GsurfConfigField:
 * @key: the YAML key under `modules.<name>:`
 * @type: the member's shape
 * @offset: G_STRUCT_OFFSET() of the member in the module's struct
 * @load: %GSURF_CONFIG_FIELD_CUSTOM only
 * @clear: %GSURF_CONFIG_FIELD_CUSTOM only
 * @to_json: %GSURF_CONFIG_FIELD_CUSTOM only
 * @copy: %GSURF_CONFIG_FIELD_CUSTOM only
 *
 * One YAML key of a module's struct. A table ends with a %NULL @key.
 */
typedef struct
{
	const gchar                *key;
	GsurfConfigFieldType        type;
	gsize                       offset;
	GsurfConfigFieldLoadFunc    load;
	GsurfConfigFieldClearFunc   clear;
	GsurfConfigFieldToJsonFunc  to_json;
	GsurfConfigFieldCopyFunc    copy;
} GsurfConfigField;

/* Table rows: GSURF_CONFIG_FIELD_ROW(GsurfSessionConfig, BOOL, "slots", slots). */
#define GSURF_CONFIG_FIELD_ROW(type_, kind_, key_, member_) \
	{ (key_), GSURF_CONFIG_FIELD_##kind_, G_STRUCT_OFFSET(type_, member_), NULL, NULL, NULL, NULL }
#define GSURF_CONFIG_FIELD_CUSTOM_ROW(type_, key_, member_, load_, clear_, to_json_, copy_) \
	{ (key_), GSURF_CONFIG_FIELD_CUSTOM, G_STRUCT_OFFSET(type_, member_), \
	  (load_), (clear_), (to_json_), (copy_) }
#define GSURF_CONFIG_FIELD_END { NULL, 0, 0, NULL, NULL, NULL, NULL }

/**
 * GsurfModuleConfigClass:
 * @name: the module name (the key under `modules:`)
 * @offset: G_STRUCT_OFFSET() of the module's struct in #GsurfModuleConfigs
 * @size: sizeof() the module's struct
 * @fields: its field table; `enabled` is implied (every struct starts
 *   with `gboolean enabled`) and must not be listed
 * @init: sets every default (the struct is zeroed first); may be %NULL
 *   when every default is zero / %NULL / empty
 * @validate: optional: called after a YAML overlay, to report values the
 *   types allow but the module never will (left to the module's
 *   configure() otherwise)
 * @legacy: the module still reads its raw YAML node: only `enabled` is
 *   loaded and unknown keys are not reported (a port in progress)
 *
 * What the engine knows about one built-in module.
 */
typedef struct
{
	const gchar             *name;
	gsize                    offset;
	gsize                    size;
	const GsurfConfigField  *fields;
	void                   (*init)(gpointer config);
	void                   (*validate)(gpointer config);
	gboolean                 legacy;
} GsurfModuleConfigClass;

/* --- the engine (gsurf-config-field.c) --- */

G_GNUC_INTERNAL void      gsurf_config_fields_init     (const GsurfModuleConfigClass *klass,
                                                        gpointer config);
G_GNUC_INTERNAL void      gsurf_config_fields_clear    (const GsurfModuleConfigClass *klass,
                                                        gpointer config);
G_GNUC_INTERNAL void      gsurf_config_fields_load     (const GsurfModuleConfigClass *klass,
                                                        gpointer config, YamlMapping *mapping);
G_GNUC_INTERNAL JsonNode *gsurf_config_fields_to_json  (const GsurfModuleConfigClass *klass,
                                                        gconstpointer config);
/* @dest (zeroed, klass->size bytes) becomes a deep copy of @src. */
G_GNUC_INTERNAL void      gsurf_config_fields_copy     (const GsurfModuleConfigClass *klass,
                                                        gpointer dest, gconstpointer src);

/* --- building blocks for CUSTOM fields --- */

/* The text of a scalar @node, or NULL (reported against @where) when it
 * is not a scalar. A YAML null gives NULL without a report; *is_null
 * (optional) tells the two apart. */
G_GNUC_INTERNAL const gchar *gsurf_config_node_scalar  (YamlNode *node, const gchar *where,
                                                        gboolean *is_null);
G_GNUC_INTERNAL gboolean  gsurf_config_node_bool       (YamlNode *node, const gchar *where,
                                                        gboolean *out);
G_GNUC_INTERNAL gboolean  gsurf_config_node_int        (YamlNode *node, const gchar *where,
                                                        gint *out);
G_GNUC_INTERNAL gboolean  gsurf_config_node_double     (YamlNode *node, const gchar *where,
                                                        gdouble *out);
/* A sequence of scalars (or one scalar) as a new strv; FALSE (reported)
 * when it is neither. A YAML null gives *out = NULL and TRUE. */
G_GNUC_INTERNAL gboolean  gsurf_config_node_strv       (YamlNode *node, const gchar *where,
                                                        gchar ***out);
G_GNUC_INTERNAL JsonNode *gsurf_config_json_string     (const gchar *value);
G_GNUC_INTERNAL JsonNode *gsurf_config_json_strv       (const gchar * const *value);
G_GNUC_INTERNAL JsonNode *gsurf_config_json_strmap     (GHashTable *value);
/* A new utf8 -> utf8 table (g_free both). */
G_GNUC_INTERNAL GHashTable *gsurf_config_strmap_new    (void);

G_END_DECLS

#endif /* GSURF_CONFIG_FIELD_PRIVATE_H */
