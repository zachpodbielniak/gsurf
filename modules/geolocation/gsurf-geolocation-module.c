/*
 * gsurf-geolocation-module.c - Geolocation permission policy
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfPermissionHandler for geolocation requests.
 *
 * A per-site `geolocation` setting (#GsurfSiteSettings, since 0.11.0) is
 * answered by the core before this policy; the module only tells the
 * site-settings list what it would decide.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_GEOLOCATION_MODULE (gsurf_geolocation_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfGeolocationModule, gsurf_geolocation_module,
                     GSURF, GEOLOCATION_MODULE, GsurfModule)

struct _GsurfGeolocationModule
{
	GsurfModule parent_instance;
	GsurfPermissionVerdict default_verdict;
	GsurfSiteSettings *store;   /* followed for query-default (a ref), or NULL */
};

static void gsurf_geolocation_perm_init(GsurfPermissionHandlerInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfGeolocationModule, gsurf_geolocation_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PERMISSION_HANDLER, gsurf_geolocation_perm_init))

static GsurfPermissionVerdict
gsurf_geolocation_decide(GsurfPermissionHandler *handler, GsurfView *view,
                         const gchar *type, const gchar *origin)
{
	GsurfGeolocationModule *self = GSURF_GEOLOCATION_MODULE(handler);

	if (g_strcmp0(type, "geolocation") == 0)
		return self->default_verdict;
	return GSURF_PERMISSION_PROMPT;
}

static void
gsurf_geolocation_perm_init(GsurfPermissionHandlerInterface *iface)
{
	iface->decide = gsurf_geolocation_decide;
}

static const gchar *gsurf_geolocation_get_name(GsurfModule *m) { return "geolocation"; }
static const gchar *gsurf_geolocation_get_description(GsurfModule *m)
{
	return "Geolocation permission policy";
}

/**
 * gsurf_geolocation_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.geolocation,
 * #GsurfGeolocationConfig), from YAML or a C config alike. `default` is
 * "allow", "deny" or "ask"; %NULL or "" is "deny", and any other value is
 * reported and denies. Without a config every request is denied.
 */
static void
gsurf_geolocation_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfGeolocationModule *self = GSURF_GEOLOCATION_MODULE(module);
	GsurfConfig *config = config_ptr;
	const gchar *def = (config != NULL) ? config->modules.geolocation.default_policy : NULL;

	if (g_strcmp0(def, "allow") == 0)
		self->default_verdict = GSURF_PERMISSION_ALLOW;
	else if (g_strcmp0(def, "ask") == 0)
		self->default_verdict = GSURF_PERMISSION_PROMPT;
	else
		self->default_verdict = GSURF_PERMISSION_DENY;
	if (def != NULL && *def != '\0' && self->default_verdict == GSURF_PERMISSION_DENY &&
	    g_strcmp0(def, "deny") != 0)
		g_warning("gsurf: geolocation: unknown default '%s' (want allow, deny or ask); "
			"using deny", def);
}

/* The policy's name, for the site-settings list (the per-site
 * `geolocation` setting is answered by the core before the modules). */
static gchar *
on_query_default(GsurfSiteSettings *store, const gchar *host, const gchar *key,
                 gpointer data)
{
	GsurfGeolocationModule *self = data;

	(void)store;
	(void)host;
	if (g_strcmp0(key, "geolocation") != 0 || !gsurf_module_is_active(GSURF_MODULE(self)))
		return NULL;
	switch (self->default_verdict) {
	case GSURF_PERMISSION_ALLOW: return g_strdup("allow");
	case GSURF_PERMISSION_DENY:  return g_strdup("deny");
	default:                     return g_strdup("ask");
	}
}

/* Answer the default site settings store's query-default (since 0.11.0). */
static gboolean
gsurf_geolocation_activate(GsurfModule *m)
{
	GsurfGeolocationModule *self = GSURF_GEOLOCATION_MODULE(m);
	GsurfSiteSettings *store = gsurf_site_settings_get_default();

	if (store == self->store)
		return TRUE;
	if (self->store != NULL)
		g_signal_handlers_disconnect_by_data(self->store, self);
	g_set_object(&self->store, store);
	if (store != NULL)
		g_signal_connect(store, "query-default", G_CALLBACK(on_query_default), self);
	return TRUE;
}

static void
gsurf_geolocation_module_finalize(GObject *object)
{
	GsurfGeolocationModule *self = GSURF_GEOLOCATION_MODULE(object);

	if (self->store != NULL)
		g_signal_handlers_disconnect_by_data(self->store, self);
	g_clear_object(&self->store);
	G_OBJECT_CLASS(gsurf_geolocation_module_parent_class)->finalize(object);
}

static void
gsurf_geolocation_module_class_init(GsurfGeolocationModuleClass *klass)
{
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = gsurf_geolocation_module_finalize;
	module_class->activate = gsurf_geolocation_activate;
	module_class->get_name = gsurf_geolocation_get_name;
	module_class->get_description = gsurf_geolocation_get_description;
	module_class->configure = gsurf_geolocation_configure;
}

static void
gsurf_geolocation_module_init(GsurfGeolocationModule *self)
{
	self->default_verdict = GSURF_PERMISSION_DENY;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_GEOLOCATION_MODULE;
}
