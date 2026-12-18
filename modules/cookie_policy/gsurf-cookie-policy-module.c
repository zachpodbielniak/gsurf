/*
 * gsurf-cookie-policy-module.c - Cookie accept policy + cycle toggle
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfInputHandler: applies the configured cookie accept
 * policy and cycles it with a key (surf's @Aa toggle). 0=always,
 * 1=never, 2=no-third-party. The policy is the browser's: it goes to
 * every open view (each view's network session, containers included)
 * and, through #GsurfScriptInjector, to every view opened later.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_COOKIE_POLICY_MODULE (gsurf_cookie_policy_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfCookiePolicyModule, gsurf_cookie_policy_module,
                     GSURF, COOKIE_POLICY_MODULE, GsurfModule)

struct _GsurfCookiePolicyModule
{
	GsurfModule parent_instance;
	gint   policy;
	gchar *key_toggle;
};

static void gsurf_cookie_policy_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_cookie_policy_keybind_init(GsurfKeybindProviderInterface *iface);
static void gsurf_cookie_policy_injector_init(GsurfScriptInjectorInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfCookiePolicyModule, gsurf_cookie_policy_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_cookie_policy_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_cookie_policy_keybind_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_cookie_policy_injector_init))

/* Object data on a view: the policy it was given, plus one (0: none). */
#define APPLIED_KEY "gsurf-cookie-policy-applied"


#define DEFAULT_POLICY      (2)   /* no-third-party */
#define DEFAULT_KEY_TOGGLE  "Ctrl+Shift+at"

/* The policy number of @p (0 always, 1 never, 2 no-third-party), or -1
 * when it is none of the three. */
static gint
parse_policy(const gchar *p)
{
	if (g_strcmp0(p, "always") == 0) return 0;
	if (g_strcmp0(p, "never") == 0) return 1;
	if (g_strcmp0(p, "no-third-party") == 0) return 2;
	return -1;
}


/* Every view of every window of the application, for @func. */
static void
foreach_view(gpointer self, void (*func)(gpointer, GsurfView *))
{
	GsurfApplication *app = gsurf_module_manager_get_application(
		gsurf_module_manager_get_default());
	GPtrArray *windows = app != NULL ? gsurf_application_get_windows(app) : NULL;
	guint w;
	guint v;

	for (w = 0; windows != NULL && w < windows->len; w++) {
		GsurfWindow *window = g_ptr_array_index(windows, w);

		for (v = 0; v < gsurf_window_get_n_views(window); v++)
			func(self, gsurf_window_get_nth_view(window, v));
	}
}

/* The policy to @view, unless it has it already. */
static void
apply_view(gpointer data, GsurfView *view)
{
	GsurfCookiePolicyModule *self = data;

	if (GPOINTER_TO_INT(g_object_get_data(G_OBJECT(view), APPLIED_KEY)) == self->policy + 1)
		return;
	g_object_set_data(G_OBJECT(view), APPLIED_KEY, GINT_TO_POINTER(self->policy + 1));
	gsurf_view_set_cookie_accept_policy(view, self->policy);
}

/* A view that navigates (a new one included) gets the policy in force. */
static void
gsurf_cookie_policy_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	(void)uri;
	if (view != NULL)
		apply_view(GSURF_COOKIE_POLICY_MODULE(injector), view);
}

static void
gsurf_cookie_policy_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_cookie_policy_inject;
}

static gboolean
gsurf_cookie_policy_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                                     guint keyval, guint keycode, guint state, GsurfModePolicy mode)
{
	GsurfCookiePolicyModule *self = GSURF_COOKIE_POLICY_MODULE(handler);

	if (view == NULL || self->key_toggle == NULL)
		return FALSE;
	if (!gsurf_keys_match(keyval, state, self->key_toggle))
		return FALSE;

	self->policy = (self->policy + 1) % 3;
	/* every open view, not only this one: other windows, other
	 * containers (their own sessions) */
	apply_view(self, view);
	foreach_view(self, apply_view);
	g_message("gsurf cookie policy: %s",
		self->policy == 1 ? "never" : self->policy == 2 ? "no-third-party" : "always");
	return TRUE;
}

static void
gsurf_cookie_policy_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_cookie_policy_handle_key_event;
}

static void
gsurf_cookie_policy_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfCookiePolicyModule *self = GSURF_COOKIE_POLICY_MODULE(provider);

	gsurf_keybind_help_append(entries, self->key_toggle,
		"Cycle cookie accept policy", "cookie_policy", "toggle-cookie-policy");
}

static void
gsurf_cookie_policy_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_cookie_policy_list_keybinds;
}

static const gchar *gsurf_cookie_policy_get_name(GsurfModule *m) { return "cookie_policy"; }
static const gchar *gsurf_cookie_policy_get_description(GsurfModule *m)
{
	return "Cookie accept policy with a cycle toggle";
}

/**
 * gsurf_cookie_policy_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.cookie_policy,
 * #GsurfCookiePolicyConfig), from YAML or a C config alike. Every call
 * starts from the defaults; an unknown or empty `policy` is reported and
 * the default (no-third-party) used; an empty `key_toggle` unbinds the
 * key. Without a config every option is its default.
 */
static void
gsurf_cookie_policy_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfCookiePolicyModule *self = GSURF_COOKIE_POLICY_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfCookiePolicyConfig *opts = (config != NULL) ? &config->modules.cookie_policy : NULL;
	gint policy;

	/* 1. The defaults. */
	self->policy = DEFAULT_POLICY;
	g_free(self->key_toggle);
	self->key_toggle = g_strdup(DEFAULT_KEY_TOGGLE);
	if (opts == NULL)
		return;

	/* 2. The typed options over them. */
	policy = parse_policy(opts->policy);
	if (policy < 0)
		g_warning("gsurf: cookie_policy: unknown policy '%s' (always, never or "
			"no-third-party); using no-third-party",
			opts->policy != NULL ? opts->policy : "");
	else
		self->policy = policy;
	g_free(self->key_toggle);
	self->key_toggle = (opts->key_toggle != NULL && *opts->key_toggle != '\0')
		? g_strdup(opts->key_toggle) : NULL;
}

static gboolean
gsurf_cookie_policy_activate(GsurfModule *module)
{
	GsurfCookiePolicyModule *self = GSURF_COOKIE_POLICY_MODULE(module);
	GsurfView *view = gsurf_module_manager_get_active_view(gsurf_module_manager_get_default());

	if (view != NULL)
		apply_view(self, view);
	foreach_view(self, apply_view);
	return TRUE;
}

static void
gsurf_cookie_policy_module_finalize(GObject *object)
{
	GsurfCookiePolicyModule *self = GSURF_COOKIE_POLICY_MODULE(object);
	g_clear_pointer(&self->key_toggle, g_free);
	G_OBJECT_CLASS(gsurf_cookie_policy_module_parent_class)->finalize(object);
}

static void
gsurf_cookie_policy_module_class_init(GsurfCookiePolicyModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_cookie_policy_module_finalize;
	module_class->activate = gsurf_cookie_policy_activate;
	module_class->get_name = gsurf_cookie_policy_get_name;
	module_class->get_description = gsurf_cookie_policy_get_description;
	module_class->configure = gsurf_cookie_policy_configure;
}

static void
gsurf_cookie_policy_module_init(GsurfCookiePolicyModule *self)
{
	self->policy = DEFAULT_POLICY;
	self->key_toggle = g_strdup(DEFAULT_KEY_TOGGLE);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_COOKIE_POLICY_MODULE;
}
