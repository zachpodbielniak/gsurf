/*
 * gsurf-notifications-module.c - Web notification permission policy
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfPermissionHandler for Web Notification requests.
 * (libnotify/gcr are unavailable on this platform, so OS-level notifying
 * is left to the engine; this module governs the permission policy.)
 *
 * A per-site `notifications` setting (#GsurfSiteSettings, since 0.11.0) is
 * answered by the core before this policy; the module only tells the
 * site-settings list what it would decide.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_NOTIFICATIONS_MODULE (gsurf_notifications_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfNotificationsModule, gsurf_notifications_module,
                     GSURF, NOTIFICATIONS_MODULE, GsurfModule)

struct _GsurfNotificationsModule
{
	GsurfModule parent_instance;
	GsurfPermissionVerdict policy;
	GsurfSiteSettings *store;   /* followed for query-default (a ref), or NULL */
};

static void gsurf_notifications_perm_init(GsurfPermissionHandlerInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfNotificationsModule, gsurf_notifications_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PERMISSION_HANDLER, gsurf_notifications_perm_init))

static GsurfPermissionVerdict
gsurf_notifications_decide(GsurfPermissionHandler *handler, GsurfView *view,
                           const gchar *type, const gchar *origin)
{
	GsurfNotificationsModule *self = GSURF_NOTIFICATIONS_MODULE(handler);

	if (g_strcmp0(type, "notification") == 0)
		return self->policy;
	return GSURF_PERMISSION_PROMPT;
}

static void
gsurf_notifications_perm_init(GsurfPermissionHandlerInterface *iface)
{
	iface->decide = gsurf_notifications_decide;
}

static const gchar *gsurf_notifications_get_name(GsurfModule *m) { return "notifications"; }
static const gchar *gsurf_notifications_get_description(GsurfModule *m)
{
	return "Web notification permission policy";
}

/**
 * gsurf_notifications_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.notifications,
 * #GsurfNotificationsConfig), from YAML or a C config alike.
 * `allow_web_notifications` is "allow", "deny" or "ask"; %NULL or "" is
 * "ask", and any other value is reported and asks. Without a config
 * every request asks.
 */
static void
gsurf_notifications_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfNotificationsModule *self = GSURF_NOTIFICATIONS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const gchar *p = (config != NULL)
		? config->modules.notifications.allow_web_notifications : NULL;

	if (g_strcmp0(p, "allow") == 0)
		self->policy = GSURF_PERMISSION_ALLOW;
	else if (g_strcmp0(p, "deny") == 0)
		self->policy = GSURF_PERMISSION_DENY;
	else
		self->policy = GSURF_PERMISSION_PROMPT;
	if (p != NULL && *p != '\0' && self->policy == GSURF_PERMISSION_PROMPT &&
	    g_strcmp0(p, "ask") != 0)
		g_warning("gsurf: notifications: unknown allow_web_notifications '%s' "
			"(want allow, deny or ask); using ask", p);
}

/* The policy's name, for the site-settings list (the per-site
 * `notifications` setting is answered by the core before the modules). */
static gchar *
on_query_default(GsurfSiteSettings *store, const gchar *host, const gchar *key,
                 gpointer data)
{
	GsurfNotificationsModule *self = data;

	(void)store;
	(void)host;
	if (g_strcmp0(key, "notifications") != 0 || !gsurf_module_is_active(GSURF_MODULE(self)))
		return NULL;
	switch (self->policy) {
	case GSURF_PERMISSION_ALLOW: return g_strdup("allow");
	case GSURF_PERMISSION_DENY:  return g_strdup("deny");
	default:                     return g_strdup("ask");
	}
}

/* Answer the default site settings store's query-default (since 0.11.0). */
static gboolean
gsurf_notifications_activate(GsurfModule *m)
{
	GsurfNotificationsModule *self = GSURF_NOTIFICATIONS_MODULE(m);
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
gsurf_notifications_module_finalize(GObject *object)
{
	GsurfNotificationsModule *self = GSURF_NOTIFICATIONS_MODULE(object);

	if (self->store != NULL)
		g_signal_handlers_disconnect_by_data(self->store, self);
	g_clear_object(&self->store);
	G_OBJECT_CLASS(gsurf_notifications_module_parent_class)->finalize(object);
}

static void
gsurf_notifications_module_class_init(GsurfNotificationsModuleClass *klass)
{
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	G_OBJECT_CLASS(klass)->finalize = gsurf_notifications_module_finalize;
	module_class->activate = gsurf_notifications_activate;
	module_class->get_name = gsurf_notifications_get_name;
	module_class->get_description = gsurf_notifications_get_description;
	module_class->configure = gsurf_notifications_configure;
}

static void
gsurf_notifications_module_init(GsurfNotificationsModule *self)
{
	self->policy = GSURF_PERMISSION_PROMPT;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_NOTIFICATIONS_MODULE;
}
