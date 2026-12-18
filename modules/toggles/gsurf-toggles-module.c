/*
 * gsurf-toggles-module.c - Runtime web-engine setting toggles
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfInputHandler: configurable keys toggle individual
 * #GsurfSettings fields on the active view at runtime (JavaScript,
 * images, WebGL, caret browsing, ...). Ports surf's toggle keybinds.
 * The "dark_mode" key is forwarded to the dark_mode module as the
 * dark-mode-toggle action.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <string.h>

#define GSURF_TYPE_TOGGLES_MODULE (gsurf_toggles_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfTogglesModule, gsurf_toggles_module,
                     GSURF, TOGGLES_MODULE, GsurfModule)

struct _GsurfTogglesModule
{
	GsurfModule parent_instance;
	GHashTable *keys;        /* normalized keystring -> setting name (gchar*) */
	gboolean    notify;
};

static void gsurf_toggles_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_toggles_keybind_init(GsurfKeybindProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfTogglesModule, gsurf_toggles_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_toggles_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_toggles_keybind_init))

/* Toggle a named boolean field; returns -1 if unknown, else new value. */
static gint
flip_setting(GsurfSettings *s, const gchar *name)
{
#define TOG(field) do { s->field = !s->field; return s->field; } while (0)
	if (g_strcmp0(name, "javascript") == 0) TOG(javascript);
	if (g_strcmp0(name, "images") == 0) TOG(images);
	if (g_strcmp0(name, "webgl") == 0) TOG(webgl);
	if (g_strcmp0(name, "webaudio") == 0) TOG(webaudio);
	if (g_strcmp0(name, "media_stream") == 0) TOG(media_stream);
	if (g_strcmp0(name, "webrtc") == 0) TOG(webrtc);
	if (g_strcmp0(name, "plugins") == 0) TOG(plugins);
	if (g_strcmp0(name, "smooth_scrolling") == 0) TOG(smooth_scrolling);
	if (g_strcmp0(name, "caret_browsing") == 0) TOG(caret_browsing);
	if (g_strcmp0(name, "site_quirks") == 0) TOG(site_quirks);
	if (g_strcmp0(name, "developer_extras") == 0) TOG(developer_extras);
#undef TOG
	return -1;
}

static gboolean
gsurf_toggles_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                               guint keyval, guint keycode, guint state,
                               GsurfModePolicy mode)
{
	GsurfTogglesModule *self = GSURF_TOGGLES_MODULE(handler);
	GsurfConfig *config = gsurf_config_get_default();
	g_autofree gchar *event = NULL;
	const gchar *name;
	gint value;

	if (view == NULL)
		return FALSE;

	event = gsurf_keys_to_string(keyval, state);
	if (event == NULL)
		return FALSE;

	name = g_hash_table_lookup(self->keys, event);
	if (name == NULL)
		return FALSE;

	/* dark_mode is not a GsurfSettings field: the key is kept for old
	 * configs and forwarded to the dark_mode module's global toggle
	 * (unhandled, and so passed on, when that module is disabled). */
	if (g_strcmp0(name, "dark_mode") == 0)
		return gsurf_module_manager_dispatch_action(gsurf_module_manager_get_default(),
			view, GSURF_ACTION_DARK_MODE_TOGGLE);

	if (config == NULL)
		return FALSE;
	value = flip_setting(config->settings, name);
	if (value < 0)
		return FALSE;

	/* The view's settings as a navigation composes them -- the toggled
	 * defaults, then the setting-provider modules' rules for its page,
	 * then its site's own settings -- not the raw defaults, which
	 * dropped the per-site overrides until the next navigation. */
	{
		g_autoptr(GsurfSettings) composed = gsurf_settings_copy(config->settings);
		GsurfSiteSettings *sites = gsurf_site_settings_get_default();
		const gchar *uri = gsurf_view_get_uri(view);

		gsurf_module_manager_dispatch_apply_settings(gsurf_module_manager_get_default(),
			view, composed, uri);
		if (sites != NULL)
			gsurf_site_settings_apply_settings(sites, composed, uri);
		gsurf_view_apply_settings(view, composed);
	}
	if (self->notify)
		g_message("gsurf: %s %s", name, value ? "on" : "off");
	return TRUE;
}

static void
gsurf_toggles_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_toggles_handle_key_event;
}

static void
gsurf_toggles_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfTogglesModule *self = GSURF_TOGGLES_MODULE(provider);
	GHashTableIter iter;
	gpointer key, value;

	g_hash_table_iter_init(&iter, self->keys);
	while (g_hash_table_iter_next(&iter, &key, &value)) {
		g_autofree gchar *desc = g_strdup_printf("Toggle %s", (const gchar *)value);

		gsurf_keybind_help_append(entries, (const gchar *)key,
			desc, "toggles", (const gchar *)value);
	}
}

static void
gsurf_toggles_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_toggles_list_keybinds;
}

static const gchar *gsurf_toggles_get_name(GsurfModule *m) { return "toggles"; }
static const gchar *gsurf_toggles_get_description(GsurfModule *m)
{
	return "Runtime toggles for JavaScript, images, WebGL, etc.";
}

/**
 * gsurf_toggles_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.toggles, #GsurfTogglesConfig),
 * from YAML or a C config alike, replacing every binding: `keys` maps a
 * setting to its key; a %NULL or "" key binds nothing and a key that is
 * not a key (gsurf_keys_normalize()) is reported. Without a config no
 * key is bound.
 */
static void
gsurf_toggles_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfTogglesModule *self = GSURF_TOGGLES_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfTogglesConfig *opts = (config != NULL) ? &config->modules.toggles : NULL;
	GHashTableIter iter;
	gpointer setting, keystr;

	/* configure() receives a complete snapshot: bindings a previous
	 * configuration made do not survive it. */
	g_hash_table_remove_all(self->keys);
	self->notify = (opts != NULL) ? opts->notify_on_toggle : TRUE;
	if (opts == NULL || opts->keys == NULL)
		return;

	/* Index by the normalized key: that is what a key event looks up. */
	g_hash_table_iter_init(&iter, opts->keys);
	while (g_hash_table_iter_next(&iter, &setting, &keystr)) {
		gchar *norm;

		if (keystr == NULL || *(const gchar *)keystr == '\0')
			continue;
		norm = gsurf_keys_normalize(keystr);
		if (norm == NULL) {
			g_warning("gsurf: toggles: keys.%s: '%s' is not a key; ignored",
				(const gchar *)setting, (const gchar *)keystr);
			continue;
		}
		g_hash_table_replace(self->keys, norm, g_strdup(setting));
	}
}

static gboolean gsurf_toggles_activate(GsurfModule *m) { return TRUE; }

static void
gsurf_toggles_module_finalize(GObject *object)
{
	GsurfTogglesModule *self = GSURF_TOGGLES_MODULE(object);

	g_clear_pointer(&self->keys, g_hash_table_unref);

	G_OBJECT_CLASS(gsurf_toggles_module_parent_class)->finalize(object);
}

static void
gsurf_toggles_module_class_init(GsurfTogglesModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_toggles_module_finalize;
	module_class->activate = gsurf_toggles_activate;
	module_class->get_name = gsurf_toggles_get_name;
	module_class->get_description = gsurf_toggles_get_description;
	module_class->configure = gsurf_toggles_configure;
}

static void
gsurf_toggles_module_init(GsurfTogglesModule *self)
{
	self->keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->notify = TRUE;
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_TOGGLES_MODULE;
}
