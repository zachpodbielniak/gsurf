/*
 * gsurf-site-zoom.c - Per-site zoom levels that outlive the browser
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "util/gsurf-site-zoom.h"
#include "util/gsurf-private-file.h"

#include <yaml-glib.h>
#include <gio/gio.h>
#include <math.h>
#include <string.h>

/* Two levels this close are the same level (the zoom actions step by
 * 0.1 in floating point, so 1.0 + 0.1 - 0.1 is not exactly 1.0). */
#define SITE_ZOOM_EPSILON (0.001)

struct _GsurfSiteZoom
{
	GObject     parent_instance;

	gchar      *path;    /* the YAML file, or NULL: memory only */
	GHashTable *levels;  /* site (gchar*) -> gdouble* */
};

G_DEFINE_FINAL_TYPE(GsurfSiteZoom, gsurf_site_zoom, G_TYPE_OBJECT)

static void
gsurf_site_zoom_finalize(GObject *object)
{
	GsurfSiteZoom *self = GSURF_SITE_ZOOM(object);

	g_clear_pointer(&self->path, g_free);
	g_clear_pointer(&self->levels, g_hash_table_unref);
	G_OBJECT_CLASS(gsurf_site_zoom_parent_class)->finalize(object);
}

static void
gsurf_site_zoom_class_init(GsurfSiteZoomClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gsurf_site_zoom_finalize;
}

static void
gsurf_site_zoom_init(GsurfSiteZoom *self)
{
	self->levels = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

GsurfSiteZoom *
gsurf_site_zoom_new(const gchar *path)
{
	GsurfSiteZoom *self = g_object_new(GSURF_TYPE_SITE_ZOOM, NULL);

	self->path = g_strdup(path);
	return self;
}

const gchar *
gsurf_site_zoom_get_path(GsurfSiteZoom *self)
{
	g_return_val_if_fail(GSURF_IS_SITE_ZOOM(self), NULL);
	return self->path;
}

guint
gsurf_site_zoom_get_size(GsurfSiteZoom *self)
{
	g_return_val_if_fail(GSURF_IS_SITE_ZOOM(self), 0);
	return g_hash_table_size(self->levels);
}

GPtrArray *
gsurf_site_zoom_list_sites(GsurfSiteZoom *self)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(GSURF_IS_SITE_ZOOM(self), out);

	g_hash_table_iter_init(&iter, self->levels);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(out, g_strdup(key));
	g_ptr_array_sort_values(out, (GCompareFunc)g_strcmp0);
	return out;
}

gchar *
gsurf_site_zoom_site_for_uri(const gchar *uri)
{
	g_autoptr(GUri) parsed = NULL;
	const gchar *host;

	if (uri == NULL || *uri == '\0')
		return NULL;

	/* Non-strict parsing: a page URI may carry characters a strict RFC
	 * 3986 parser refuses, and only the host matters here. */
	parsed = g_uri_parse(uri, G_URI_FLAGS_NON_DNS | G_URI_FLAGS_ENCODED, NULL);
	if (parsed == NULL)
		return NULL;
	host = g_uri_get_host(parsed);
	if (host == NULL || *host == '\0')
		return NULL;
	return g_ascii_strdown(host, -1);
}

/* Parse one level from the file: a number within the kept range, or
 * FALSE. */
static gboolean
parse_level(YamlNode *node, gdouble *out)
{
	const gchar *text;
	gchar *end = NULL;
	gdouble level;

	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_SCALAR)
		return FALSE;
	text = yaml_node_get_scalar(node);
	if (text == NULL || *text == '\0')
		return FALSE;
	level = g_ascii_strtod(text, &end);
	if (end == text || *end != '\0' || !isfinite(level) ||
	    level < GSURF_SITE_ZOOM_MIN || level > GSURF_SITE_ZOOM_MAX)
		return FALSE;
	*out = level;
	return TRUE;
}

gboolean
gsurf_site_zoom_load(GsurfSiteZoom *self, GError **error)
{
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) read_error = NULL;
	g_autofree gchar *data = NULL;
	YamlNode *root;
	YamlNode *sites_node;
	YamlMapping *sites;
	guint i, n;

	g_return_val_if_fail(GSURF_IS_SITE_ZOOM(self), FALSE);

	g_hash_table_remove_all(self->levels);
	if (self->path == NULL)
		return TRUE;

	/* Nothing remembered yet. */
	if (!g_file_get_contents(self->path, &data, NULL, &read_error)) {
		if (g_error_matches(read_error, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			return TRUE;
		g_propagate_error(error, g_steal_pointer(&read_error));
		return FALSE;
	}

	/* An empty file is an empty store (the parser refuses no input). */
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

	/* `sites:` maps each site to its level; anything else is ignored so a
	 * later version may add keys. */
	if (!yaml_mapping_has_member(yaml_node_get_mapping(root), "sites"))
		return TRUE;
	sites_node = yaml_mapping_get_member(yaml_node_get_mapping(root), "sites");
	if (sites_node == NULL || yaml_node_get_node_type(sites_node) == YAML_NODE_NULL)
		return TRUE;   /* `sites:` with nothing under it */
	if (yaml_node_get_node_type(sites_node) != YAML_NODE_MAPPING) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: `sites` is not a mapping", self->path);
		return FALSE;
	}

	sites = yaml_node_get_mapping(sites_node);
	n = yaml_mapping_get_size(sites);
	for (i = 0; i < n; i++) {
		const gchar *site = yaml_mapping_get_key(sites, i);
		gdouble level = 0.0;

		if (site == NULL || *site == '\0')
			continue;
		if (!parse_level(yaml_mapping_get_value(sites, i), &level)) {
			g_warning("gsurf: %s: the zoom level of '%s' is not a number "
				"from %.1f to %.1f; ignored", self->path, site,
				GSURF_SITE_ZOOM_MIN, GSURF_SITE_ZOOM_MAX);
			continue;
		}
		g_hash_table_replace(self->levels, g_ascii_strdown(site, -1),
			g_memdup2(&level, sizeof level));
	}
	return TRUE;
}

gboolean
gsurf_site_zoom_lookup(GsurfSiteZoom *self, const gchar *uri, gdouble *level)
{
	g_autofree gchar *site = NULL;
	const gdouble *found;

	g_return_val_if_fail(GSURF_IS_SITE_ZOOM(self), FALSE);

	site = gsurf_site_zoom_site_for_uri(uri);
	if (site == NULL)
		return FALSE;
	found = g_hash_table_lookup(self->levels, site);
	if (found == NULL)
		return FALSE;
	if (level != NULL)
		*level = *found;
	return TRUE;
}

/* The store as YAML, sites sorted so the file diffs cleanly. Levels are
 * written with two decimals: the zoom actions step by 0.1, and anything
 * finer is floating-point noise. */
static gchar *
site_zoom_to_yaml(GsurfSiteZoom *self, GError **error)
{
	g_autoptr(YamlBuilder) builder = yaml_builder_new();
	g_autoptr(YamlGenerator) generator = yaml_generator_new();
	g_autoptr(GPtrArray) sites = g_ptr_array_new();
	GHashTableIter iter;
	gpointer key;
	guint i;

	g_hash_table_iter_init(&iter, self->levels);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(sites, key);
	g_ptr_array_sort_values(sites, (GCompareFunc)g_strcmp0);

	yaml_builder_begin_mapping(builder);
	yaml_builder_set_member_name(builder, "sites");
	yaml_builder_begin_mapping(builder);
	for (i = 0; i < sites->len; i++) {
		const gchar *site = g_ptr_array_index(sites, i);
		const gdouble *level = g_hash_table_lookup(self->levels, site);
		gchar text[G_ASCII_DTOSTR_BUF_SIZE];

		g_ascii_formatd(text, sizeof text, "%.2f", *level);
		yaml_builder_set_member_name(builder, site);
		yaml_builder_add_scalar_value(builder, text, YAML_SCALAR_STYLE_PLAIN);
	}
	yaml_builder_end_mapping(builder);
	yaml_builder_end_mapping(builder);

	yaml_generator_set_root(generator, yaml_builder_get_root(builder));
	return yaml_generator_to_data(generator, NULL, error);
}

gboolean
gsurf_site_zoom_remember(GsurfSiteZoom *self, const gchar *uri, gdouble level,
                         gdouble default_level, GError **error)
{
	g_autofree gchar *site = NULL;
	g_autofree gchar *yaml = NULL;
	const gdouble *old;
	gboolean changed;

	g_return_val_if_fail(GSURF_IS_SITE_ZOOM(self), FALSE);

	site = gsurf_site_zoom_site_for_uri(uri);
	if (site == NULL || !isfinite(level))
		return TRUE;
	level = CLAMP(level, GSURF_SITE_ZOOM_MIN, GSURF_SITE_ZOOM_MAX);
	old = g_hash_table_lookup(self->levels, site);

	/* The default level is what a site has with no entry: forget it.
	 * Otherwise keep the new level, unless it is the one already kept. */
	if (ABS(level - default_level) < SITE_ZOOM_EPSILON) {
		changed = g_hash_table_remove(self->levels, site);
	} else if (old != NULL && ABS(*old - level) < SITE_ZOOM_EPSILON) {
		changed = FALSE;
	} else {
		g_hash_table_replace(self->levels, g_steal_pointer(&site),
			g_memdup2(&level, sizeof level));
		changed = TRUE;
	}

	if (!changed || self->path == NULL)
		return TRUE;

	/* Owner-only: the file lists the sites the user visits. */
	yaml = site_zoom_to_yaml(self, error);
	if (yaml == NULL)
		return FALSE;
	return gsurf_private_write(self->path, yaml, -1, error);
}
