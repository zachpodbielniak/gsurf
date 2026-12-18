/*
 * gsurf-hardening-module.c - LibreWolf-style privacy hardening
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Three enforcement layers, one configuration:
 *   - The hardening web-process extension (webext/) rewrites requests in
 *     WebKit's "send-request": https-only upgrades, tracking-parameter
 *     stripping, cross-origin Referer trimming, `Sec-GPC` / `DNT`
 *     headers, cancelled prefetches and pings, and
 *     `navigator.globalPrivacyControl` in the page. The module hands it
 *     the policy with gsurf_web_process_extension_register().
 *   - #GsurfSettingProvider forces WebRTC (and the DNS-prefetch setting,
 *     a no-op in WebKitGTK >= 2.48) off for every navigation (and has the last word: high priority value, so
 *     it runs after uri_params and friends).
 *   - The container registry's session policy: third-party cookies and
 *     intelligent tracking prevention, on the default session and every
 *     container session (gsurf_container_registry_set_policy()).
 * `exempt:` rules switch named per-site features off for pages whose
 * TOP-LEVEL host matches (LibreWolf's site exceptions). The decision
 * logic is shared with the extension: gsurf-hardening-rules.c.
 */

#define _GNU_SOURCE
#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <dlfcn.h>
#include "gsurf-hardening-rules.h"

/* Where the web-process extension is built/installed, relative to the
 * directory holding hardening.so. */
#define GSURF_HARDENING_WEBEXT_SUBDIR "hardening-webext"
#define GSURF_HARDENING_WEBEXT_NAME   "gsurf-hardening-webext.so"

/* The name the extension's data is registered (and looked up) under. */
#define GSURF_HARDENING_WEBEXT_KEY "hardening"

/* Run the setting provider after every default-priority module. */
#define GSURF_HARDENING_PRIORITY 1000

/* WebKit's own session defaults, restored when hardening lets go. */
#define WEBKIT_DEFAULT_ITP           FALSE
#define WEBKIT_DEFAULT_COOKIE_POLICY 2   /* no third-party */

G_MODULE_EXPORT GType gsurf_module_register(void);

#define GSURF_TYPE_HARDENING_MODULE (gsurf_hardening_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfHardeningModule, gsurf_hardening_module,
                     GSURF, HARDENING_MODULE, GsurfModule)

struct _GsurfHardeningModule
{
	GsurfModule           parent_instance;
	GsurfHardeningPolicy *policy;           /* per-site features + exemptions */
	gboolean              enabled;          /* the last configure() saw enabled: true */
	gboolean              itp;
	gint                  cookie_policy;    /* -1 leave, 0 always, 1 never, 2 no 3rd party */
	gchar                *webext_path;      /* NULL = locate next to hardening.so */
	gboolean              webext_registered;
	gboolean              policy_applied;   /* we changed the registry's policy */
};

static void gsurf_hardening_settings_init(GsurfSettingProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfHardeningModule, gsurf_hardening_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SETTING_PROVIDER, gsurf_hardening_settings_init))

/* The tracking parameters stripped when `strip_params:` is not given. */
static const gchar *const default_strip_params[] = {
	"utm_*", "fbclid", "gclid", "dclid", "mc_eid", "igshid", "_hsenc", "yclid", "msclkid",
	NULL
};

/* --- setting provider --- */

/* Runs at the start of every navigation with the URI about to load,
 * which is the top-level page: exemptions apply by its host. */
static void
gsurf_hardening_apply_settings(GsurfSettingProvider *provider, GsurfView *view,
                               GsurfSettings *settings, const gchar *uri)
{
	GsurfHardeningModule *self = GSURF_HARDENING_MODULE(provider);
	g_autofree gchar *host = NULL;
	guint features;

	if (!self->enabled || !gsurf_module_is_active(GSURF_MODULE(self)) || settings == NULL)
		return;
	host = gsurf_host_from_uri(uri);
	features = gsurf_hardening_policy_features_for_host(self->policy, host);
	if (features & GSURF_HARDENING_WEBRTC)
		settings->webrtc = FALSE;
	if (features & GSURF_HARDENING_NO_PREFETCH) {
		settings->dns_prefetch = FALSE;
		/* Hyperlink auditing has no working engine switch any more
		 * (see docs/hardening.org); the extension cancels the pings.
		 * Keep the field truthful for backends that do honour it. */
		settings->hyperlink_auditing = FALSE;
	}
}

static void
gsurf_hardening_settings_init(GsurfSettingProviderInterface *iface)
{
	iface->apply_settings = gsurf_hardening_apply_settings;
}

/* --- web-process extension --- */

/* The extension ships next to hardening.so ("hardening-webext/"),
 * wherever the module was loaded from: the build tree, an install, an
 * AppImage. */
static gchar *
find_webext(GsurfHardeningModule *self)
{
	g_autofree gchar *dir = NULL;
	gchar *path;
	Dl_info info;

	if (self->webext_path != NULL)
		return g_file_test(self->webext_path, G_FILE_TEST_IS_REGULAR)
			? g_strdup(self->webext_path) : NULL;
	if (dladdr((void *)gsurf_module_register, &info) == 0 || info.dli_fname == NULL)
		return NULL;
	dir = g_path_get_dirname(info.dli_fname);
	path = g_build_filename(dir, GSURF_HARDENING_WEBEXT_SUBDIR, GSURF_HARDENING_WEBEXT_NAME, NULL);
	if (!g_path_is_absolute(path)) {
		g_autofree gchar *cwd = gsurf_get_launch_dir();
		gchar *absolute = g_build_filename(cwd, path, NULL);

		g_free(path);
		path = absolute;
	}
	if (!g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
		g_free(path);
		return NULL;
	}
	return path;
}

/* Undo everything a previous configure() put in force outside the
 * module: the extension registration and the session policy. */
static void
release_effects(GsurfHardeningModule *self)
{
	if (self->webext_registered)
		gsurf_web_process_extension_unregister(GSURF_HARDENING_WEBEXT_KEY);
	self->webext_registered = FALSE;
	if (self->policy_applied)
		gsurf_container_registry_set_policy(gsurf_container_registry_get_default(),
			WEBKIT_DEFAULT_ITP, WEBKIT_DEFAULT_COOKIE_POLICY);
	self->policy_applied = FALSE;
}

/* --- configuration --- */

static void apply_effects(GsurfHardeningModule *self);

static gchar *
expand_path(const gchar *path)
{
	if (path == NULL || *path == '\0')
		return NULL;
	/* "~", "~/" and relative paths (against the launch directory). */
	return gsurf_resolve_path(path);
}

/* `strip_params`: glob names; an empty list strips nothing, %NULL is the
 * default list. An empty name is reported and skipped. */
static gchar **
check_strip_params(gchar * const *params)
{
	GPtrArray *out;
	guint i;

	if (params == NULL)
		return g_strdupv((gchar **)default_strip_params);
	out = g_ptr_array_new();
	for (i = 0; params[i] != NULL; i++) {
		if (*params[i] == '\0') {
			g_warning("gsurf hardening: strip_params[%u] is not a parameter name; ignored", i);
			continue;
		}
		g_ptr_array_add(out, g_strdup(params[i]));
	}
	g_ptr_array_add(out, NULL);
	return (gchar **)g_ptr_array_free(out, FALSE);
}

/* `referer`: off | trim_cross_origin | strip_cross_origin (or false). */
static GsurfHardeningReferer
parse_referer(const gchar *name)
{
	GsurfHardeningReferer policy = GSURF_HARDENING_REFERER_TRIM_CROSS_ORIGIN;

	if (name == NULL || *name == '\0')
		return policy;
	/* YAML's `false` / `no` read as "off" too. */
	if (g_ascii_strcasecmp(name, "false") == 0 || g_ascii_strcasecmp(name, "no") == 0)
		return GSURF_HARDENING_REFERER_OFF;
	if (!gsurf_hardening_referer_from_name(name, &policy)) {
		g_warning("gsurf hardening: unknown referer policy '%s' (want off, "
			"trim_cross_origin or strip_cross_origin); using trim_cross_origin", name);
		policy = GSURF_HARDENING_REFERER_TRIM_CROSS_ORIGIN;
	}
	return policy;
}

/* `third_party_cookies`: allow | block | block_all (or a boolean:
 * true = block). Returns the registry's cookie policy number. */
static gint
parse_cookie_policy(const gchar *name)
{
	if (name == NULL || *name == '\0')
		return 2;
	if (g_ascii_strcasecmp(name, "block") == 0 || g_ascii_strcasecmp(name, "true") == 0)
		return 2;
	if (g_ascii_strcasecmp(name, "allow") == 0 || g_ascii_strcasecmp(name, "false") == 0)
		return 0;
	if (g_ascii_strcasecmp(name, "block_all") == 0)
		return 1;
	g_warning("gsurf hardening: unknown third_party_cookies value '%s' (want allow, "
		"block or block_all); using block", name);
	return 2;
}

/* Join an array of names for a message. */
static gchar *
join_names(GPtrArray *names)
{
	g_ptr_array_add(names, NULL);
	return g_strjoinv(", ", (gchar **)names->pdata);
}

/* `exempt`: host rules whose data carries `skip`. All or nothing: a
 * missing or bad pattern drops the whole list (with a warning) rather
 * than leaving a half-applied set of exceptions. Unknown `skip` names
 * are reported and ignored. Returns the a(sa{sv}) rules the policy and
 * the extension read (a rule without `skip` has none in its data), or
 * NULL. */
static GVariant *
parse_exemptions(GPtrArray *exempt)
{
	g_autoptr(GVariant) variant = NULL;
	GVariantBuilder rules;
	guint i;

	if (exempt == NULL || exempt->len == 0)
		return NULL;

	/* 1. Every pattern must compile (as GsurfHostRules compiles them). */
	for (i = 0; i < exempt->len; i++) {
		const GsurfHardeningConfigExemption *rule = g_ptr_array_index(exempt, i);
		g_autoptr(GError) error = NULL;
		g_autoptr(GRegex) regex = NULL;

		if (rule == NULL || rule->match == NULL) {
			g_warning("gsurf hardening: exempt: host rule %u has no 'match' pattern; "
				"no site exceptions are in force", i + 1);
			return NULL;
		}
		if (*rule->match == '\0') {
			g_warning("gsurf hardening: exempt: empty host pattern; "
				"no site exceptions are in force");
			return NULL;
		}
		regex = g_regex_new(rule->match, G_REGEX_CASELESS | G_REGEX_OPTIMIZE, 0, &error);
		if (regex == NULL) {
			g_warning("gsurf hardening: exempt: invalid host pattern '%s': %s; "
				"no site exceptions are in force", rule->match, error->message);
			return NULL;
		}
	}

	/* 2. The rules, then every rule's `skip` names checked with the
	 *    extension's parser. */
	g_variant_builder_init(&rules, G_VARIANT_TYPE("a(sa{sv})"));
	for (i = 0; i < exempt->len; i++) {
		const GsurfHardeningConfigExemption *rule = g_ptr_array_index(exempt, i);
		g_autoptr(GVariant) skip = NULL;
		g_autoptr(GPtrArray) unknown = g_ptr_array_new_with_free_func(g_free);
		g_autoptr(GPtrArray) session_wide = g_ptr_array_new_with_free_func(g_free);
		GVariantBuilder data;
		guint mask;

		g_variant_builder_init(&data, G_VARIANT_TYPE("a{sv}"));
		if (rule->skip != NULL) {
			skip = g_variant_ref_sink(g_variant_new_strv(
				(const gchar * const *)rule->skip, -1));
			g_variant_builder_add(&data, "{sv}", "skip", skip);
		}
		g_variant_builder_add(&rules, "(sa{sv})", rule->match, &data);

		mask = gsurf_hardening_skip_mask(skip, unknown, session_wide);
		if (unknown->len > 0) {
			g_autofree gchar *names = join_names(unknown);

			g_warning("gsurf hardening: exempt[%u] ('%s'): unknown skip name(s) %s; "
				"known: https_only, strip_params, referer, gpc, dnt, no_prefetch, webrtc, all",
				i, rule->match, names);
		}
		if (session_wide->len > 0) {
			g_autofree gchar *names = join_names(session_wide);

			g_warning("gsurf hardening: exempt[%u] ('%s'): %s apply to whole sessions "
				"and cannot be exempted per site; ignored", i, rule->match, names);
		}
		if (mask == 0)
			g_warning("gsurf hardening: exempt[%u] ('%s') skips nothing", i, rule->match);
	}
	variant = g_variant_ref_sink(g_variant_builder_end(&rules));
	return g_steal_pointer(&variant);
}

/**
 * gsurf_hardening_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.hardening,
 * #GsurfHardeningConfig), from YAML or a C config alike, replacing
 * everything a previous configure() put in force, and checks what the
 * types allow but the module does not (enum strings, empty parameter
 * names, exemption patterns and skip names). `enabled` is honoured here
 * too, so a later configure() can switch the module. Without a config
 * every option is its default and the module keeps its enabled state.
 */
static void
gsurf_hardening_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfHardeningModule *self = GSURF_HARDENING_MODULE(module);
	GsurfConfig *config = config_ptr;
	g_autoptr(GsurfConfig) defaults = NULL;
	g_autoptr(GVariant) exemptions = NULL;
	const GsurfHardeningConfig *opts;
	GsurfHardeningPolicy *policy;

	/* Start from a clean slate: a reconfigure (including one to a config
	 * without a hardening section) replaces everything. */
	release_effects(self);
	g_clear_pointer(&self->webext_path, g_free);

	/* No config: every option its default (a fresh config's struct). */
	if (config == NULL) {
		defaults = gsurf_config_new();
		opts = &defaults->modules.hardening;
		self->enabled = gsurf_module_get_enabled(module);
	} else {
		opts = &config->modules.hardening;
		/* `enabled` is normally applied by the manager before
		 * configure(); honour it here too so a later configure() can
		 * switch it. */
		self->enabled = opts->enabled;
		gsurf_module_set_enabled(module, self->enabled);
	}

	/* Per-site features. DNT follows the core `network.do_not_track` key
	 * unless the module sets it (dnt -1). */
	policy = gsurf_hardening_policy_new();
	policy->https_only = opts->https_only;
	policy->https_only_local = opts->https_only_local;
	g_strfreev(policy->strip_params);
	policy->strip_params = check_strip_params(opts->strip_params);
	policy->referer = parse_referer(opts->referer);
	policy->gpc = opts->gpc;
	policy->dnt = opts->dnt < 0 ? (config != NULL && config->do_not_track) : opts->dnt != 0;
	policy->no_prefetch = opts->no_prefetch;
	policy->webrtc_off = !opts->webrtc;
	exemptions = parse_exemptions(opts->exempt);
	gsurf_hardening_policy_set_exemptions(policy, exemptions);
	g_clear_pointer(&self->policy, gsurf_hardening_policy_free);
	self->policy = policy;

	/* Session-wide protections. */
	self->itp = opts->itp;
	self->cookie_policy = parse_cookie_policy(opts->third_party_cookies);
	self->webext_path = expand_path(opts->web_process_extension);

	/* In force now if the module runs; otherwise activate() puts it in
	 * force (a module toggled on at run time included). */
	if (gsurf_module_is_active(module))
		apply_effects(self);
}

/*
 * apply_effects:
 * Puts the configured session policy and the web-process extension in
 * force; release_effects() undoes both. Nothing when disabled.
 */
static void
apply_effects(GsurfHardeningModule *self)
{
	g_autofree gchar *webext = NULL;

	if (!self->enabled || self->policy_applied || self->webext_registered)
		return;

	/* The session policy reaches existing and future sessions. */
	gsurf_container_registry_set_policy(gsurf_container_registry_get_default(),
		self->itp, self->cookie_policy);
	self->policy_applied = TRUE;

	/* The request-level features need the extension in every web
	 * process started from now on. */
	webext = find_webext(self);
	if (webext == NULL) {
		g_message("gsurf hardening: web-process extension not found next to hardening.so; "
			"https_only, strip_params, referer, gpc, dnt and prefetch blocking are disabled");
		return;
	}
	gsurf_web_process_extension_register(GSURF_HARDENING_WEBEXT_KEY, webext,
		gsurf_hardening_policy_to_variant(self->policy));
	self->webext_registered = TRUE;
}

static gboolean
gsurf_hardening_activate(GsurfModule *m)
{
	apply_effects(GSURF_HARDENING_MODULE(m));
	return TRUE;
}

/* Toggled off at run time: WebKit's session defaults back, and no
 * extension in web processes started from now on. */
static void
gsurf_hardening_deactivate(GsurfModule *m)
{
	release_effects(GSURF_HARDENING_MODULE(m));
}

static const gchar *gsurf_hardening_get_name(GsurfModule *m) { return "hardening"; }
static const gchar *gsurf_hardening_get_description(GsurfModule *m)
{
	return "LibreWolf-style privacy hardening with per-site exemptions";
}

static void
gsurf_hardening_module_finalize(GObject *object)
{
	GsurfHardeningModule *self = GSURF_HARDENING_MODULE(object);

	release_effects(self);
	g_clear_pointer(&self->policy, gsurf_hardening_policy_free);
	g_clear_pointer(&self->webext_path, g_free);

	G_OBJECT_CLASS(gsurf_hardening_module_parent_class)->finalize(object);
}

static void
gsurf_hardening_module_class_init(GsurfHardeningModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_hardening_module_finalize;
	module_class->activate = gsurf_hardening_activate;
	module_class->deactivate = gsurf_hardening_deactivate;
	module_class->get_name = gsurf_hardening_get_name;
	module_class->get_description = gsurf_hardening_get_description;
	module_class->configure = gsurf_hardening_configure;
}

static void
gsurf_hardening_module_init(GsurfHardeningModule *self)
{
	self->policy = gsurf_hardening_policy_new();
	self->cookie_policy = -1;
	gsurf_module_set_priority(GSURF_MODULE(self), GSURF_HARDENING_PRIORITY);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_HARDENING_MODULE;
}
