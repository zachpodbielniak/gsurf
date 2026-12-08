/*
 * gsurf-uri-params-module.c - Per-URI web engine setting overrides
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfSettingProvider: applies regex-matched setting
 * overrides for the URI about to load. Ports surf's uriparams[].
 * Its options are config->modules.uri_params (#GsurfUriParamsConfig).
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_URI_PARAMS_MODULE (gsurf_uri_params_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfUriParamsModule, gsurf_uri_params_module,
                     GSURF, URI_PARAMS_MODULE, GsurfModule)

typedef struct {
	GRegex     *regex;
	GHashTable *settings;  /* field name (gchar*) -> GINT bool */
} UriRule;

struct _GsurfUriParamsModule
{
	GsurfModule parent_instance;
	GPtrArray *rules;   /* UriRule* */
};

static void gsurf_uri_params_provider_init(GsurfSettingProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfUriParamsModule, gsurf_uri_params_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SETTING_PROVIDER, gsurf_uri_params_provider_init))

/* The GsurfSettings booleans a rule can set, by name. */
#define SETTING(field) { #field, G_STRUCT_OFFSET(GsurfSettings, field) }
static const struct {
	const gchar *name;
	gsize        offset;
} bool_fields[] = {
	SETTING(javascript), SETTING(images), SETTING(webgl), SETTING(webaudio),
	SETTING(media_stream), SETTING(webrtc), SETTING(plugins), SETTING(smooth_scrolling),
	SETTING(caret_browsing), SETTING(site_quirks), SETTING(developer_extras),
};
#undef SETTING

/* The index of @name in bool_fields, or -1. */
static gint
find_bool_field(const gchar *name)
{
	guint i;

	for (i = 0; i < G_N_ELEMENTS(bool_fields); i++) {
		if (g_strcmp0(name, bool_fields[i].name) == 0)
			return (gint)i;
	}
	return -1;
}

static void
set_bool_field(GsurfSettings *s, const gchar *name, gboolean v)
{
	gint i = find_bool_field(name);

	if (i >= 0)
		*(gboolean *)((guint8 *)s + bool_fields[i].offset) = v;
}

static void
gsurf_uri_params_apply(GsurfSettingProvider *provider, GsurfView *view,
                       GsurfSettings *settings, const gchar *uri)
{
	GsurfUriParamsModule *self = GSURF_URI_PARAMS_MODULE(provider);
	guint i;

	if (uri == NULL)
		return;

	for (i = 0; i < self->rules->len; i++) {
		UriRule *rule = g_ptr_array_index(self->rules, i);
		GHashTableIter it;
		gpointer k, v;

		if (rule->regex == NULL || !g_regex_match(rule->regex, uri, 0, NULL))
			continue;
		g_hash_table_iter_init(&it, rule->settings);
		while (g_hash_table_iter_next(&it, &k, &v))
			set_bool_field(settings, k, GPOINTER_TO_INT(v));
	}
}

static void
gsurf_uri_params_provider_init(GsurfSettingProviderInterface *iface)
{
	iface->apply_settings = gsurf_uri_params_apply;
}

static const gchar *gsurf_uri_params_get_name(GsurfModule *m) { return "uri_params"; }
static const gchar *gsurf_uri_params_get_description(GsurfModule *m)
{
	return "Per-URI web engine setting overrides";
}

static void
uri_rule_free(gpointer p)
{
	UriRule *r = p;
	if (r->regex != NULL)
		g_regex_unref(r->regex);
	g_hash_table_unref(r->settings);
	g_free(r);
}

/**
 * gsurf_uri_params_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Rebuilds the rules from config->modules.uri_params
 * (#GsurfUriParamsConfig, YAML and C configs alike). A rule without a
 * regex, or whose regex does not compile, is reported and skipped; a
 * setting name the module does not know is reported and ignored.
 * Without a config there are no rules.
 */
static void
gsurf_uri_params_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfUriParamsModule *self = GSURF_URI_PARAMS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfUriParamsConfig *opts = (config != NULL) ? &config->modules.uri_params : NULL;
	guint i;

	/* 1. Every configure() replaces the rules, [] included. */
	g_ptr_array_set_size(self->rules, 0);
	if (opts == NULL)
		return;

	/* 2. Each rule: a compiled regex and its known settings. */
	for (i = 0; opts->rules != NULL && i < opts->rules->len; i++) {
		const GsurfUriParamsConfigRule *src = g_ptr_array_index(opts->rules, i);
		g_autoptr(GError) error = NULL;
		GHashTableIter it;
		gpointer k, v;
		UriRule *rule;
		GRegex *regex;

		if (src->regex == NULL || *src->regex == '\0') {
			g_warning("gsurf: uri_params: rules[%u]: no \"regex\"; skipped", i);
			continue;
		}
		regex = g_regex_new(src->regex, 0, 0, &error);
		if (regex == NULL) {
			g_warning("gsurf: uri_params: rules[%u]: bad regex '%s': %s; skipped",
				i, src->regex, error->message);
			continue;
		}
		rule = g_new0(UriRule, 1);
		rule->regex = regex;
		rule->settings = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
		if (src->settings != NULL) {
			g_hash_table_iter_init(&it, src->settings);
			while (g_hash_table_iter_next(&it, &k, &v)) {
				if (find_bool_field(k) < 0) {
					g_warning("gsurf: uri_params: rules[%u]: unknown setting '%s'; "
						"ignored", i, (const gchar *)k);
					continue;
				}
				g_hash_table_replace(rule->settings, g_strdup(k),
					GINT_TO_POINTER(GPOINTER_TO_INT(v) ? 1 : 0));
			}
		}
		g_ptr_array_add(self->rules, rule);
	}
}

static gboolean gsurf_uri_params_activate(GsurfModule *m) { return TRUE; }

static void
gsurf_uri_params_module_finalize(GObject *object)
{
	GsurfUriParamsModule *self = GSURF_URI_PARAMS_MODULE(object);
	g_clear_pointer(&self->rules, g_ptr_array_unref);
	G_OBJECT_CLASS(gsurf_uri_params_module_parent_class)->finalize(object);
}

static void
gsurf_uri_params_module_class_init(GsurfUriParamsModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_uri_params_module_finalize;
	module_class->activate = gsurf_uri_params_activate;
	module_class->get_name = gsurf_uri_params_get_name;
	module_class->get_description = gsurf_uri_params_get_description;
	module_class->configure = gsurf_uri_params_configure;
}

static void
gsurf_uri_params_module_init(GsurfUriParamsModule *self)
{
	self->rules = g_ptr_array_new_with_free_func(uri_rule_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_URI_PARAMS_MODULE;
}
