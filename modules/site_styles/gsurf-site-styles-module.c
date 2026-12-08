/*
 * gsurf-site-styles-module.c - Inject user stylesheets
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfScriptInjector. Applies:
 *   - a default stylesheet (config `default`, a file) to every view;
 *   - per-domain stylesheets from the `rules` sequence (each a mapping of
 *     `match` + `file`/`css`), scoped to their pattern via WebKit's
 *     user-style allow-list.
 * Its options are config->modules.site_styles (#GsurfSiteStylesConfig).
 * Ports surf's styles[] including per-URI rules.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_SITE_STYLES_MODULE (gsurf_site_styles_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfSiteStylesModule, gsurf_site_styles_module,
                     GSURF, SITE_STYLES_MODULE, GsurfModule)

typedef struct {
	gchar *pattern;   /* WebKit URL allow-pattern, or NULL for all pages */
	gchar *css;       /* stylesheet source */
} StyleRule;

struct _GsurfSiteStylesModule
{
	GsurfModule parent_instance;
	GPtrArray  *rules;   /* StyleRule* (default entry has pattern == NULL) */
};

static void gsurf_site_styles_injector_init(GsurfScriptInjectorInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfSiteStylesModule, gsurf_site_styles_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_site_styles_injector_init))

static void
style_rule_free(gpointer data)
{
	StyleRule *r = data;
	g_free(r->pattern);
	g_free(r->css);
	g_free(r);
}

static gchar *
expand_path(const gchar *path)
{
	/* "~/" and relative paths (against the launch directory). */
	return gsurf_resolve_path(path);
}

static void
add_rule(GsurfSiteStylesModule *self, const gchar *pattern, gchar *css /* takes ownership */)
{
	StyleRule *r;

	if (css == NULL)
		return;
	r = g_new0(StyleRule, 1);
	r->pattern = g_strdup(pattern);
	r->css = css;
	g_ptr_array_add(self->rules, r);
}

static void
add_rule_from_file(GsurfSiteStylesModule *self, const gchar *pattern, const gchar *path)
{
	g_autofree gchar *expanded = expand_path(path);
	gchar *css = NULL;

	if (expanded != NULL && g_file_get_contents(expanded, &css, NULL, NULL))
		add_rule(self, pattern, css);   /* transfers css */
}

static void
gsurf_site_styles_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfSiteStylesModule *self = GSURF_SITE_STYLES_MODULE(injector);
	guint i;

	(void) uri;
	if (view == NULL)
		return;
	if (g_object_get_data(G_OBJECT(view), "gsurf-site-styles-done") != NULL)
		return;
	g_object_set_data(G_OBJECT(view), "gsurf-site-styles-done", GINT_TO_POINTER(1));

	for (i = 0; i < self->rules->len; i++) {
		StyleRule *r = g_ptr_array_index(self->rules, i);
		const gchar *allow[] = { r->pattern, NULL };
		gsurf_view_add_user_style_for(view, r->css, r->pattern != NULL ? allow : NULL);
	}
}

static void
gsurf_site_styles_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_site_styles_inject;
}

static const gchar *gsurf_site_styles_get_name(GsurfModule *m) { return "site_styles"; }
static const gchar *gsurf_site_styles_get_description(GsurfModule *m)
{
	return "Apply default and per-domain user stylesheets";
}

/**
 * gsurf_site_styles_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Rebuilds the stylesheets from config->modules.site_styles
 * (#GsurfSiteStylesConfig, YAML and C configs alike): the `default` file
 * for every page, then each rule's file (or, without one, its CSS)
 * limited to its URL pattern. A rule without a pattern, or with neither
 * file nor CSS, is reported and skipped; an unreadable file is skipped.
 * Without a config there are no stylesheets.
 */
static void
gsurf_site_styles_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfSiteStylesModule *self = GSURF_SITE_STYLES_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfSiteStylesConfig *opts = (config != NULL) ? &config->modules.site_styles : NULL;
	guint i;

	/* 1. Every configure() starts from nothing. */
	g_ptr_array_set_size(self->rules, 0);
	if (opts == NULL)
		return;

	/* 2. The stylesheet for every page. */
	if (opts->default_file != NULL && *opts->default_file != '\0')
		add_rule_from_file(self, NULL, opts->default_file);

	/* 3. The per-site rules, in order. */
	for (i = 0; opts->rules != NULL && i < opts->rules->len; i++) {
		const GsurfSiteStylesConfigRule *rule = g_ptr_array_index(opts->rules, i);

		if (rule->match == NULL || *rule->match == '\0') {
			g_warning("gsurf: site_styles: rules[%u]: no \"match\" pattern; skipped", i);
			continue;
		}
		if (rule->file != NULL && *rule->file != '\0')
			add_rule_from_file(self, rule->match, rule->file);
		else if (rule->css != NULL && *rule->css != '\0')
			add_rule(self, rule->match, g_strdup(rule->css));
		else
			g_warning("gsurf: site_styles: rules[%u] (%s): needs a \"file\" or \"css\"; "
				"skipped", i, rule->match);
	}
}

static gboolean gsurf_site_styles_activate(GsurfModule *m) { return TRUE; }

static void
gsurf_site_styles_module_finalize(GObject *object)
{
	GsurfSiteStylesModule *self = GSURF_SITE_STYLES_MODULE(object);
	g_clear_pointer(&self->rules, g_ptr_array_unref);
	G_OBJECT_CLASS(gsurf_site_styles_module_parent_class)->finalize(object);
}

static void
gsurf_site_styles_module_class_init(GsurfSiteStylesModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_site_styles_module_finalize;
	module_class->activate = gsurf_site_styles_activate;
	module_class->get_name = gsurf_site_styles_get_name;
	module_class->get_description = gsurf_site_styles_get_description;
	module_class->configure = gsurf_site_styles_configure;
}

static void
gsurf_site_styles_module_init(GsurfSiteStylesModule *self)
{
	self->rules = g_ptr_array_new_with_free_func(style_rule_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_SITE_STYLES_MODULE;
}
