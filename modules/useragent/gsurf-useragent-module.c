/*
 * gsurf-useragent-module.c - Per-URI / default user-agent override
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfSettingProvider: sets the user agent for the URI about
 * to load, from regex rules (resolving named presets) or a default.
 * Its options are config->modules.useragent (#GsurfUseragentConfig).
 * Ports surf's useragent patch.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_USERAGENT_MODULE (gsurf_useragent_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfUseragentModule, gsurf_useragent_module,
                     GSURF, USERAGENT_MODULE, GsurfModule)

typedef struct { GRegex *regex; gchar *ua; } UaRule;

struct _GsurfUseragentModule
{
	GsurfModule parent_instance;
	gchar      *default_ua;
	GHashTable *presets;  /* name -> ua */
	GPtrArray  *rules;    /* UaRule* (ua already resolved) */
};

static void gsurf_useragent_provider_init(GsurfSettingProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfUseragentModule, gsurf_useragent_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SETTING_PROVIDER, gsurf_useragent_provider_init))

static void
gsurf_useragent_apply(GsurfSettingProvider *provider, GsurfView *view,
                      GsurfSettings *settings, const gchar *uri)
{
	GsurfUseragentModule *self = GSURF_USERAGENT_MODULE(provider);
	guint i;

	for (i = 0; uri != NULL && i < self->rules->len; i++) {
		UaRule *r = g_ptr_array_index(self->rules, i);
		if (r->regex != NULL && g_regex_match(r->regex, uri, 0, NULL)) {
			gsurf_settings_set_user_agent(settings, r->ua);
			return;
		}
	}
	/* No rule for this site: the module's default, unless the view's
	 * container has its own user agent (gsurf_view_apply_settings() puts
	 * that in place of the global one).  Precedence: site rule, container,
	 * this default, the global setting. */
	if (view != NULL && gsurf_view_get_container_user_agent(view) != NULL)
		return;
	if (self->default_ua != NULL && *self->default_ua != '\0')
		gsurf_settings_set_user_agent(settings, self->default_ua);
}

static void
gsurf_useragent_provider_init(GsurfSettingProviderInterface *iface)
{
	iface->apply_settings = gsurf_useragent_apply;
}

static const gchar *gsurf_useragent_get_name(GsurfModule *m) { return "useragent"; }
static const gchar *gsurf_useragent_get_description(GsurfModule *m)
{
	return "Per-URI and default user-agent override";
}

static void
ua_rule_free(gpointer p)
{
	UaRule *r = p;
	if (r->regex != NULL)
		g_regex_unref(r->regex);
	g_free(r->ua);
	g_free(r);
}

/**
 * gsurf_useragent_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Rebuilds the module from config->modules.useragent
 * (#GsurfUseragentConfig, YAML and C configs alike): the default user
 * agent, the presets, and the rules with their `ua` resolved through the
 * presets (an unknown name is a literal user agent). A rule without a
 * regex or ua, or whose regex does not compile, is reported and
 * skipped. Without a config there is no default and no rule.
 */
static void
gsurf_useragent_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfUseragentModule *self = GSURF_USERAGENT_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfUseragentConfig *opts = (config != NULL) ? &config->modules.useragent : NULL;
	GHashTableIter iter;
	gpointer key, value;
	guint i;

	/* 1. Every configure() starts from nothing: removed presets and
	 *    rules must not linger (matching is first-wins). */
	g_clear_pointer(&self->default_ua, g_free);
	g_hash_table_remove_all(self->presets);
	g_ptr_array_set_size(self->rules, 0);
	if (opts == NULL)
		return;

	/* 2. The default and the presets. */
	self->default_ua = g_strdup(opts->default_ua);
	if (opts->presets != NULL) {
		g_hash_table_iter_init(&iter, opts->presets);
		while (g_hash_table_iter_next(&iter, &key, &value))
			g_hash_table_replace(self->presets, g_strdup(key), g_strdup(value));
	}

	/* 3. The rules, presets resolved, in order. */
	for (i = 0; opts->rules != NULL && i < opts->rules->len; i++) {
		const GsurfUseragentConfigRule *rule = g_ptr_array_index(opts->rules, i);
		g_autoptr(GError) error = NULL;
		const gchar *ua;
		UaRule *compiled;
		GRegex *regex;

		if (rule->regex == NULL || *rule->regex == '\0' || rule->ua == NULL) {
			g_warning("gsurf: useragent: rules[%u]: needs a \"regex\" and a \"ua\"; "
				"skipped", i);
			continue;
		}
		regex = g_regex_new(rule->regex, 0, 0, &error);
		if (regex == NULL) {
			g_warning("gsurf: useragent: rules[%u]: bad regex '%s': %s; skipped",
				i, rule->regex, error->message);
			continue;
		}
		/* A preset name, else the literal string. */
		ua = g_hash_table_lookup(self->presets, rule->ua);
		compiled = g_new0(UaRule, 1);
		compiled->regex = regex;
		compiled->ua = g_strdup(ua != NULL ? ua : rule->ua);
		g_ptr_array_add(self->rules, compiled);
	}
}

static gboolean gsurf_useragent_activate(GsurfModule *m) { return TRUE; }

static void
gsurf_useragent_module_finalize(GObject *object)
{
	GsurfUseragentModule *self = GSURF_USERAGENT_MODULE(object);
	g_clear_pointer(&self->default_ua, g_free);
	g_clear_pointer(&self->presets, g_hash_table_unref);
	g_clear_pointer(&self->rules, g_ptr_array_unref);
	G_OBJECT_CLASS(gsurf_useragent_module_parent_class)->finalize(object);
}

static void
gsurf_useragent_module_class_init(GsurfUseragentModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_useragent_module_finalize;
	module_class->activate = gsurf_useragent_activate;
	module_class->get_name = gsurf_useragent_get_name;
	module_class->get_description = gsurf_useragent_get_description;
	module_class->configure = gsurf_useragent_configure;
}

static void
gsurf_useragent_module_init(GsurfUseragentModule *self)
{
	self->presets = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->rules = g_ptr_array_new_with_free_func(ua_rule_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_USERAGENT_MODULE;
}
