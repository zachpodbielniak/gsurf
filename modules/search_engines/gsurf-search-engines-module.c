/*
 * gsurf-search-engines-module.c - Prefix-based search engines
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfUriHandler: rewrites bar input such as "g cats" into a
 * search-engine URL, and (optionally) sends bare words to the default
 * engine. Ports surf's searchengines patch.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <string.h>

#define GSURF_TYPE_SEARCH_ENGINES_MODULE (gsurf_search_engines_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfSearchEnginesModule, gsurf_search_engines_module,
                     GSURF, SEARCH_ENGINES_MODULE, GsurfModule)

struct _GsurfSearchEnginesModule
{
	GsurfModule parent_instance;

	GHashTable *engines;          /* prefix (gchar*) -> url template (gchar*) */
	gchar      *default_url;      /* template for bare words, or NULL */
	gboolean    default_is_search;
};

static void gsurf_search_engines_uri_handler_init(GsurfUriHandlerInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfSearchEnginesModule, gsurf_search_engines_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_URI_HANDLER,
		gsurf_search_engines_uri_handler_init))

/* TRUE when normalization produces a real URI, including https hosts,
 * file paths, and schemes such as mailto:, magnet:, and about:. Those must
 * not be sent to the default search engine. The same helper backs the
 * address bar and the command line. */
static gboolean
looks_like_url(const gchar *s)
{
	g_autofree gchar *normalized = gsurf_view_normalize_uri(s);
	const gchar *colon;

	if (normalized == NULL)
		return FALSE;
	/* "error: foo bar" is no address (gsurf_view_normalize_uri() leaves
	 * it alone), though it starts like one. */
	colon = strchr(normalized, ':');
	if (colon != NULL && g_ascii_isspace((guchar)colon[1]) &&
	    g_ascii_strncasecmp(normalized, "javascript:", 11) != 0)
		return FALSE;
	return g_uri_peek_scheme(normalized) != NULL;
}

/* Replace the first "%s" in @template with the URL-escaped @query. */
static gchar *
build_search_url(const gchar *template, const gchar *query)
{
	g_autofree gchar *escaped = g_uri_escape_string(query, NULL, FALSE);
	const gchar *pct = strstr(template, "%s");
	GString *out;

	if (pct == NULL)
		return g_strconcat(template, escaped, NULL);

	out = g_string_new_len(template, pct - template);
	g_string_append(out, escaped);
	g_string_append(out, pct + 2);
	return g_string_free(out, FALSE);
}

static gchar *
gsurf_search_engines_rewrite_uri(GsurfUriHandler *handler, const gchar *input)
{
	GsurfSearchEnginesModule *self = GSURF_SEARCH_ENGINES_MODULE(handler);
	GHashTableIter iter;
	gpointer key, value;
	g_autofree gchar *trimmed = NULL;
	const gchar *best_url = NULL;
	gsize best_length = 0;

	if (input == NULL)
		return NULL;
	trimmed = g_strstrip(g_strdup(input));
	input = trimmed;
	if (*input == '\0')
		return NULL;

	/* Most-specific prefix wins, independently of hash iteration order. */
	g_hash_table_iter_init(&iter, self->engines);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		const gchar *prefix = key;
		gsize length = strlen(prefix);

		if (length > best_length && g_str_has_prefix(input, prefix)) {
			best_length = length;
			best_url = value;
		}
	}
	if (best_url != NULL)
		return build_search_url(best_url, input + best_length);

	/* Bare words -> default engine. */
	if (self->default_is_search && self->default_url != NULL &&
	    !looks_like_url(input))
		return build_search_url(self->default_url, input);

	return NULL;
}

static void
gsurf_search_engines_uri_handler_init(GsurfUriHandlerInterface *iface)
{
	iface->rewrite_uri = gsurf_search_engines_rewrite_uri;
}

static const gchar *
gsurf_search_engines_get_name(GsurfModule *module)
{
	return "search_engines";
}

static const gchar *
gsurf_search_engines_get_description(GsurfModule *module)
{
	return "Prefix-based search engines with default-engine fallback";
}

/**
 * gsurf_search_engines_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.search_engines,
 * #GsurfSearchEnginesConfig), from YAML or a C config alike, replacing
 * all routing state. Engines without a URL are dropped; an engine without
 * a prefix can only be the default. Without a config nothing is routed.
 */
static void
gsurf_search_engines_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfSearchEnginesModule *self = GSURF_SEARCH_ENGINES_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfSearchEnginesConfig *opts =
		(config != NULL) ? &config->modules.search_engines : NULL;
	const gchar *default_name;
	guint i;

	/* configure() receives a complete snapshot, not a delta. Removed
	 * engines and defaults must not survive a reload, even an absent node. */
	g_hash_table_remove_all(self->engines);
	g_clear_pointer(&self->default_url, g_free);
	self->default_is_search = TRUE;
	if (opts == NULL)
		return;

	self->default_is_search = opts->default_is_search;
	default_name = opts->default_engine;
	for (i = 0; opts->engines != NULL && i < opts->engines->len; i++) {
		const GsurfSearchEnginesConfigEngine *e = g_ptr_array_index(opts->engines, i);

		if (e == NULL || e->url == NULL || *e->url == '\0')
			continue;

		/* An empty prefix would capture every address. Default-only
		 * engines may omit the prefix or explicitly leave it empty. */
		if (e->prefix != NULL && *e->prefix != '\0')
			g_hash_table_replace(self->engines, g_strdup(e->prefix), g_strdup(e->url));
		if (default_name != NULL && *default_name != '\0' &&
		    g_strcmp0(e->name, default_name) == 0) {
			g_free(self->default_url);
			self->default_url = g_strdup(e->url);
		}
	}
}

static gboolean
gsurf_search_engines_activate(GsurfModule *module)
{
	return TRUE;
}

static void
gsurf_search_engines_module_finalize(GObject *object)
{
	GsurfSearchEnginesModule *self = GSURF_SEARCH_ENGINES_MODULE(object);

	g_clear_pointer(&self->engines, g_hash_table_unref);
	g_clear_pointer(&self->default_url, g_free);

	G_OBJECT_CLASS(gsurf_search_engines_module_parent_class)->finalize(object);
}

static void
gsurf_search_engines_module_class_init(GsurfSearchEnginesModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_search_engines_module_finalize;

	module_class->activate = gsurf_search_engines_activate;
	module_class->get_name = gsurf_search_engines_get_name;
	module_class->get_description = gsurf_search_engines_get_description;
	module_class->configure = gsurf_search_engines_configure;
}

static void
gsurf_search_engines_module_init(GsurfSearchEnginesModule *self)
{
	self->engines = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->default_url = NULL;
	self->default_is_search = TRUE;
}

/* Module entry point. */
G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_SEARCH_ENGINES_MODULE;
}
