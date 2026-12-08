/*
 * gsurf-userscripts-module.c - Inject user scripts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfScriptInjector. Injects:
 *   - a global script (config `global`) into every view;
 *   - every *.js file in a scripts directory (config `dir`) into every view;
 *   - per-domain scripts from the `rules` mapping (URL-pattern -> file),
 *     each scoped to its pattern via WebKit's user-script allow-list.
 * Its options are config->modules.userscripts (#GsurfUserscriptsConfig).
 * Ports surf's script.js behavior plus per-site scoping.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#define GSURF_TYPE_USERSCRIPTS_MODULE (gsurf_userscripts_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfUserscriptsModule, gsurf_userscripts_module,
                     GSURF, USERSCRIPTS_MODULE, GsurfModule)

typedef struct {
	gchar *pattern;   /* WebKit URL allow-pattern, or NULL for all pages */
	gchar *source;    /* JavaScript source */
} ScriptRule;

struct _GsurfUserscriptsModule
{
	GsurfModule parent_instance;
	gboolean    at_end;
	GPtrArray  *rules;    /* ScriptRule* (global entries have pattern == NULL) */
};

static void gsurf_userscripts_injector_init(GsurfScriptInjectorInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfUserscriptsModule, gsurf_userscripts_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_userscripts_injector_init))

static void
script_rule_free(gpointer data)
{
	ScriptRule *r = data;
	g_free(r->pattern);
	g_free(r->source);
	g_free(r);
}

static gchar *
expand_path(const gchar *path)
{
	/* "~/" and relative paths (against the launch directory). */
	return gsurf_resolve_path(path);
}

static void
add_rule_from_file(GsurfUserscriptsModule *self, const gchar *pattern, const gchar *path)
{
	g_autofree gchar *expanded = expand_path(path);
	g_autofree gchar *source = NULL;

	if (expanded == NULL || !g_file_get_contents(expanded, &source, NULL, NULL))
		return;

	ScriptRule *r = g_new0(ScriptRule, 1);
	r->pattern = g_strdup(pattern);   /* NULL = all pages */
	r->source = g_steal_pointer(&source);
	g_ptr_array_add(self->rules, r);
}

static void
gsurf_userscripts_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(injector);
	guint i;

	(void) uri;
	if (view == NULL)
		return;
	/* Inject once per view (the hook also fires on URI commits). */
	if (g_object_get_data(G_OBJECT(view), "gsurf-userscripts-done") != NULL)
		return;
	g_object_set_data(G_OBJECT(view), "gsurf-userscripts-done", GINT_TO_POINTER(1));

	for (i = 0; i < self->rules->len; i++) {
		ScriptRule *r = g_ptr_array_index(self->rules, i);
		const gchar *allow[] = { r->pattern, NULL };
		gsurf_view_add_user_script_for(view, r->source, self->at_end,
			r->pattern != NULL ? allow : NULL);
	}
}

static void
gsurf_userscripts_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_userscripts_inject;
}

static const gchar *gsurf_userscripts_get_name(GsurfModule *m) { return "userscripts"; }
static const gchar *gsurf_userscripts_get_description(GsurfModule *m)
{
	return "Inject global, directory, and per-domain user JavaScript";
}

static void
load_dir(GsurfUserscriptsModule *self, const gchar *path)
{
	g_autofree gchar *expanded = expand_path(path);
	g_autoptr(GDir) dir = NULL;
	const gchar *name;

	if (expanded == NULL)
		return;
	dir = g_dir_open(expanded, 0, NULL);
	if (dir == NULL)
		return;
	while ((name = g_dir_read_name(dir)) != NULL) {
		if (g_str_has_suffix(name, ".js")) {
			g_autofree gchar *full = g_build_filename(expanded, name, NULL);
			add_rule_from_file(self, NULL, full);
		}
	}
}

/**
 * gsurf_userscripts_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Rebuilds the scripts from config->modules.userscripts
 * (#GsurfUserscriptsConfig, YAML and C configs alike): `global`, every
 * `*.js` in `dir`, then each rule's file limited to its URL pattern.
 * An `inject_time` other than start or end, and a rule without a
 * pattern, are reported (end is used; the rule is skipped). Unreadable
 * files are skipped. Without a config there are no scripts.
 */
static void
gsurf_userscripts_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfUserscriptsConfig *opts = (config != NULL) ? &config->modules.userscripts : NULL;
	guint i;

	/* 1. Every configure() starts from the defaults. */
	self->at_end = TRUE;
	g_ptr_array_set_size(self->rules, 0);
	if (opts == NULL)
		return;

	/* 2. When to inject. */
	if (g_strcmp0(opts->inject_time, "start") == 0)
		self->at_end = FALSE;
	else if (opts->inject_time != NULL && g_strcmp0(opts->inject_time, "end") != 0)
		g_warning("gsurf: userscripts: inject_time '%s' is not start or end; using end",
			opts->inject_time);

	/* 3. Scripts for every page, then the per-site ones in order. */
	if (opts->global != NULL && *opts->global != '\0')
		add_rule_from_file(self, NULL, opts->global);
	if (opts->dir != NULL && *opts->dir != '\0')
		load_dir(self, opts->dir);
	for (i = 0; opts->rules != NULL && i < opts->rules->len; i++) {
		const GsurfUserscriptsConfigRule *rule = g_ptr_array_index(opts->rules, i);

		if (rule->match == NULL || *rule->match == '\0') {
			g_warning("gsurf: userscripts: rules[%u]: no URL pattern; skipped", i);
			continue;
		}
		if (rule->file != NULL && *rule->file != '\0')
			add_rule_from_file(self, rule->match, rule->file);
	}
}

static gboolean gsurf_userscripts_activate(GsurfModule *m) { return TRUE; }

static void
gsurf_userscripts_module_finalize(GObject *object)
{
	GsurfUserscriptsModule *self = GSURF_USERSCRIPTS_MODULE(object);
	g_clear_pointer(&self->rules, g_ptr_array_unref);
	G_OBJECT_CLASS(gsurf_userscripts_module_parent_class)->finalize(object);
}

static void
gsurf_userscripts_module_class_init(GsurfUserscriptsModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_userscripts_module_finalize;
	module_class->activate = gsurf_userscripts_activate;
	module_class->get_name = gsurf_userscripts_get_name;
	module_class->get_description = gsurf_userscripts_get_description;
	module_class->configure = gsurf_userscripts_configure;
}

static void
gsurf_userscripts_module_init(GsurfUserscriptsModule *self)
{
	self->at_end = TRUE;
	self->rules = g_ptr_array_new_with_free_func(script_rule_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_USERSCRIPTS_MODULE;
}
