/*
 * gsurf-media-module.c - Autoplay policy and per-site muting
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfScriptInjector and #GsurfNavigationHook. Its options
 * are config->modules.media (#GsurfMediaConfig); see docs/media.org.
 *
 *   - Autoplay: a document-start user script in every frame of every view
 *     enforces the policy (allow, no-sound, deny) of the page it runs in
 *     until the user interacts with the page. It carries the default and
 *     the per-site rules and matches them against the top-level page's
 *     URI itself, at document start, so the policy follows every
 *     navigation (redirects, history, a link in the same tab) without a
 *     race against the new document. WebKit's own autoplay policy
 *     (WebKitWebsitePolicies) is fixed when a view is constructed and
 *     cannot follow per-site rules across navigations.
 *   - Muting: when a page whose URI matches a site with `muted: true`
 *     commits, the tab is muted (#GsurfView:muted). Leaving for a page no
 *     such site matches unmutes it, but only when the module muted it and
 *     nobody changed the mute since: a tab the user muted stays muted.
 *   - Per-site settings (since 0.11.0): the `autoplay` and `muted` keys
 *     of #GsurfSiteSettings come before `sites`. A change reaches open
 *     tabs at once: muting follows the site, and every tracked view gets
 *     a newer page script (each script carries a generation; an older
 *     one that sees a newer one registered steps aside), which the page
 *     uses from its next load.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>
#include <json-glib/json-glib.h>
#include <string.h>

#define GSURF_TYPE_MEDIA_MODULE (gsurf_media_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfMediaModule, gsurf_media_module, GSURF, MEDIA_MODULE, GsurfModule)

/* Object data on a view: the module muted it (and nobody changed the
 * mute since), so leaving the muted sites may unmute it. */
#define MUTED_BY_MODULE_KEY "gsurf-media-muted-by-module"
/* Object data on a view: the autoplay script was added once. */
#define INJECTED_KEY "gsurf-media-injected"

/* One usable site: its expression compiled. */
typedef struct {
	gchar    *match;     /* the expression, for the page script */
	GRegex   *regex;     /* the same, for muting */
	gchar    *autoplay;  /* a valid policy, or NULL: the default */
	gboolean  muted;
} Site;

struct _GsurfMediaModule
{
	GsurfModule  parent_instance;
	gchar       *autoplay;  /* the default policy (always valid) */
	GPtrArray   *sites;     /* Site*, in config order */
	gchar       *script;    /* the page script, or NULL: nothing to enforce */
	gboolean     changing;  /* the module itself is setting a view's mute */

	/* Since 0.11.0: the site settings store followed (a ref) or NULL,
	 * the views a script went into (weak), the script generation and
	 * the token that lets only our scripts register one. */
	GsurfSiteSettings *store;
	GHashTable  *views;
	guint        generation;
	gchar       *token;
};

static void gsurf_media_injector_init(GsurfScriptInjectorInterface *iface);
static void gsurf_media_navigation_init(GsurfNavigationHookInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfMediaModule, gsurf_media_module, GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_SCRIPT_INJECTOR, gsurf_media_injector_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_NAVIGATION_HOOK, gsurf_media_navigation_init))

static void
site_free(gpointer data)
{
	Site *site = data;

	g_free(site->match);
	g_clear_pointer(&site->regex, g_regex_unref);
	g_free(site->autoplay);
	g_free(site);
}

/* ------------------------------------------------------------------ */
/* The page script                                                      */
/* ------------------------------------------------------------------ */

/*
 * The enforcement, run at document start in the page's own world (it has
 * to replace the page's HTMLMediaElement.prototype.play) of every frame.
 * `cfg` is {autoplay, hosts: [{pattern, autoplay}], sites: [{match,
 * autoplay}]}; `token` and `gen` register the script (see below).
 *
 *  0. Registration (since 0.11.0): the first script of a document defines
 *     a non-writable window.__gsurf_media_reg that only a script holding
 *     the module's token can register with. A view gets a newer script
 *     (a higher `gen`) when the options change; every script asks, when
 *     it acts, whether it is still the newest, and an older one steps
 *     aside, so the newest script alone enforces.
 *  1. The policy: the first per-site setting (`hosts`, the store's
 *     autoplay rules in precedence order) whose pattern matches the
 *     top-level page's host, else the first site whose expression
 *     matches the top-level page's URI and that names a policy, else the
 *     default. A
 *     cross-origin frame cannot read the top URI; it matches the top
 *     origin (location.ancestorOrigins), else its own URI.
 *  2. "Activated": the user has interacted with the page
 *     (navigator.userActivation.hasBeenActive), or, where the engine
 *     lacks that, a trusted pointer or key press was seen in this frame.
 *  3. Until then, play() is wrapped: deny rejects it with a
 *     NotAllowedError DOMException (as an engine autoplay block does),
 *     no-sound mutes the element and lets it play. Capture-phase window
 *     listeners, registered before any page script, catch what does not
 *     call play(): an `autoplay` attribute (loadstart: deny clears it,
 *     no-sound mutes), and any playback that starts anyway (play /
 *     playing: deny pauses, no-sound mutes; volumechange keeps no-sound
 *     muted).
 */
static const gchar media_policy_js[] =
	"(function (cfg, token, gen) {\n"
	"'use strict';\n"
	"var reg = window.__gsurf_media_reg;\n"
	"if (typeof reg !== 'function') {\n"
	"  var latest = 0;\n"
	"  reg = function (t, g) {\n"
	"    if (t !== token) return null;\n"
	"    if (g > latest) latest = g;\n"
	"    return function () { return latest; };\n"
	"  };\n"
	"  Object.defineProperty(window, '__gsurf_media_reg',\n"
	"    { value: reg, configurable: false, writable: false, enumerable: false });\n"
	"}\n"
	"var newest = reg(token, gen);\n"
	"if (!newest) return;\n"
	"function mine() { return newest() === gen; }\n"
	"function host_matches(p, h) {\n"
	"  if (p.slice(0, 2) !== '*.') return p === h;\n"
	"  var d = p.slice(2);\n"
	"  return h === d || (h.length > d.length && h.slice(h.length - d.length - 1) === '.' + d);\n"
	"}\n"
	"function top_url() {\n"
	"  try { return window.top.location.href; } catch (e) {}\n"
	"  try {\n"
	"    var a = window.location.ancestorOrigins;\n"
	"    if (a && a.length) return a[a.length - 1] + '/';\n"
	"  } catch (e) {}\n"
	"  return window.location.href;\n"
	"}\n"
	"var policy = cfg.autoplay, url = top_url(), i, re, host = '', found = false;\n"
	"try { host = new URL(url).hostname.toLowerCase().replace(/\\.+$/, ''); } catch (e) {}\n"
	"if (host.charAt(0) === '[') host = host.slice(1, -1);\n"
	"for (i = 0; host && i < cfg.hosts.length; i++) {\n"
	"  if (host_matches(cfg.hosts[i].pattern, host)) {\n"
	"    policy = cfg.hosts[i].autoplay; found = true; break;\n"
	"  }\n"
	"}\n"
	"for (i = 0; !found && i < cfg.sites.length; i++) {\n"
	"  try { re = new RegExp(cfg.sites[i].match); } catch (e) { continue; }\n"
	"  if (re.test(url)) { policy = cfg.sites[i].autoplay; break; }\n"
	"}\n"
	"if (policy !== 'deny' && policy !== 'no-sound') return;\n"
	"var gesture = false;\n"
	"function activated() {\n"
	"  if (gesture) return true;\n"
	"  var ua = navigator.userActivation;\n"
	"  return !!(ua && ua.hasBeenActive);\n"
	"}\n"
	"function on_input(ev) { if (ev.isTrusted) gesture = true; }\n"
	"['pointerdown', 'mousedown', 'keydown', 'touchstart'].forEach(function (t) {\n"
	"  window.addEventListener(t, on_input, true);\n"
	"});\n"
	"function is_media(el) {\n"
	"  return !!el && el.nodeType === 1 && typeof el.canPlayType === 'function';\n"
	"}\n"
	"var proto = HTMLMediaElement.prototype;\n"
	"var real_play = proto.play, real_pause = proto.pause;\n"
	"var desc = Object.getOwnPropertyDescriptor(proto, 'play') ||\n"
	"  { writable: true, enumerable: true, configurable: true };\n"
	"desc.value = ({ play: function () {\n"
	"  if (mine() && !activated()) {\n"
	"    if (policy === 'deny')\n"
	"      return Promise.reject(new DOMException('play() is not allowed before the user '\n"
	"        + 'interacts with the page (gsurf media autoplay: deny)', 'NotAllowedError'));\n"
	"    this.muted = true;\n"
	"  }\n"
	"  return real_play.apply(this, arguments);\n"
	"} }).play;\n"
	"Object.defineProperty(proto, 'play', desc);\n"
	"function hold(ev) {\n"
	"  var el = ev.target;\n"
	"  if (!mine() || !is_media(el) || activated()) return;\n"
	"  if (policy === 'deny') { if (!el.paused) real_pause.call(el); }\n"
	"  else if (!el.muted) el.muted = true;\n"
	"}\n"
	"window.addEventListener('loadstart', function (ev) {\n"
	"  var el = ev.target;\n"
	"  if (!mine() || !is_media(el) || activated()) return;\n"
	"  if (policy === 'deny') el.autoplay = false; else el.muted = true;\n"
	"}, true);\n"
	"window.addEventListener('play', hold, true);\n"
	"window.addEventListener('playing', hold, true);\n"
	"if (policy === 'no-sound') window.addEventListener('volumechange', hold, true);\n"
	"})(";

/* Whether the store sets an autoplay policy other than allow anywhere. */
static gboolean
store_enforces(GPtrArray *rules)
{
	guint i;

	for (i = 0; rules != NULL && i < rules->len; i++)
		if (g_strcmp0(((GsurfSiteSettingsRule *)g_ptr_array_index(rules, i))->value,
		              GSURF_MEDIA_AUTOPLAY_ALLOW) != 0)
			return TRUE;
	return FALSE;
}

/*
 * build_script:
 * @self: the module
 * @always: build one even when every page is allowed (to replace a
 *   script an open view already has)
 *
 * The page script for the current options, with a new generation. NULL
 * when no page can get anything but "allow" and @always is not set (then
 * nothing is injected at all).
 */
static gchar *
build_script(GsurfMediaModule *self, gboolean always)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autoptr(GPtrArray) rules = NULL;
	g_autofree gchar *json = NULL;
	g_autofree gchar *token = NULL;
	gboolean enforce = g_strcmp0(self->autoplay, GSURF_MEDIA_AUTOPLAY_ALLOW) != 0;
	guint i;

	/* 1. {autoplay, hosts, sites}: the per-site settings first, then
	 *    the sites with a policy of their own; the first match decides. */
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "autoplay");
	json_builder_add_string_value(b, self->autoplay);
	json_builder_set_member_name(b, "hosts");
	json_builder_begin_array(b);
	if (self->store != NULL) {
		rules = gsurf_site_settings_list_rules(self->store, "autoplay");
		enforce = enforce || store_enforces(rules);
		for (i = 0; i < rules->len; i++) {
			GsurfSiteSettingsRule *rule = g_ptr_array_index(rules, i);

			json_builder_begin_object(b);
			json_builder_set_member_name(b, "pattern");
			json_builder_add_string_value(b, rule->pattern);
			json_builder_set_member_name(b, "autoplay");
			json_builder_add_string_value(b, rule->value);
			json_builder_end_object(b);
		}
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "sites");
	json_builder_begin_array(b);
	for (i = 0; i < self->sites->len; i++) {
		Site *site = g_ptr_array_index(self->sites, i);

		if (site->autoplay == NULL)
			continue;
		if (g_strcmp0(site->autoplay, GSURF_MEDIA_AUTOPLAY_ALLOW) != 0)
			enforce = TRUE;
		json_builder_begin_object(b);
		json_builder_set_member_name(b, "match");
		json_builder_add_string_value(b, site->match);
		json_builder_set_member_name(b, "autoplay");
		json_builder_add_string_value(b, site->autoplay);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_end_object(b);

	/* 2. Every page allowed: no script. */
	if (!enforce && !always)
		return NULL;
	root = json_builder_get_root(b);
	json = json_to_string(root, FALSE);
	token = g_strescape(self->token, NULL);
	self->generation++;
	return g_strdup_printf("%s%s, \"%s\", %u);", media_policy_js, json, token,
		self->generation);
}

/* Give the open views the current page script (it applies from a view's
 * next load), and use it for new views. A view without one gets its first
 * only when some page is not allowed. */
static void
refresh_script(GsurfMediaModule *self)
{
	g_autofree gchar *pushed = NULL;
	GHashTableIter iter;
	gpointer view;

	g_clear_pointer(&self->script, g_free);
	self->script = build_script(self, FALSE);
	if (g_hash_table_size(self->views) == 0)
		return;
	pushed = self->script != NULL ? g_strdup(self->script) : build_script(self, TRUE);
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &view, NULL)) {
		if (self->script == NULL && g_object_get_data(view, INJECTED_KEY) == NULL)
			continue;
		g_object_set_data(view, INJECTED_KEY, GINT_TO_POINTER(1));
		gsurf_view_add_user_script(GSURF_VIEW(view), pushed, FALSE);
	}
}

/* ------------------------------------------------------------------ */
/* Muting                                                              */
/* ------------------------------------------------------------------ */

/* Whether a site with `muted: true` matches @uri (the config rules). */
static gboolean
rules_want_mute(GsurfMediaModule *self, const gchar *uri)
{
	guint i;

	if (uri == NULL)
		return FALSE;
	for (i = 0; i < self->sites->len; i++) {
		Site *site = g_ptr_array_index(self->sites, i);

		if (site->muted && g_regex_match(site->regex, uri, 0, NULL))
			return TRUE;
	}
	return FALSE;
}

/* Whether @uri's page is muted: its per-site `muted` setting, else the
 * config rules. */
static gboolean
uri_wants_mute(GsurfMediaModule *self, const gchar *uri)
{
	g_autofree gchar *host = NULL;
	gboolean muted;

	if (uri == NULL)
		return FALSE;
	host = gsurf_site_settings_site_for_uri(uri);
	if (self->store != NULL && gsurf_site_settings_lookup_boolean(self->store, host, "muted",
	                                                              &muted))
		return muted;
	return rules_want_mute(self, uri);
}

/* "notify::muted" on a view the module watches: a change the module did
 * not make (the user's tab-mute-toggle, page.mute) makes the mute the
 * user's, so the module will not undo it. */
static void
on_view_muted(GsurfView *view, GParamSpec *pspec, gpointer user_data)
{
	GsurfMediaModule *self = user_data;

	(void)pspec;
	if (!self->changing)
		g_object_set_data(G_OBJECT(view), MUTED_BY_MODULE_KEY, NULL);
}

/* Set @view's mute as the module (on_view_muted() keeps its mark). */
static void
module_set_muted(GsurfMediaModule *self, GsurfView *view, gboolean muted)
{
	self->changing = TRUE;
	gsurf_view_set_muted(view, muted);
	self->changing = FALSE;
}

static void
gsurf_media_after_navigate(GsurfNavigationHook *hook, GsurfView *view, const gchar *uri)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(hook);
	gboolean ours;

	if (view == NULL)
		return;

	/* 1. Watch the view's mute once (dropped with the module). */
	if (g_signal_handler_find(view, G_SIGNAL_MATCH_FUNC | G_SIGNAL_MATCH_DATA, 0, 0, NULL,
			(gpointer)on_view_muted, self) == 0)
		g_signal_connect_object(view, "notify::muted", G_CALLBACK(on_view_muted), self, 0);
	ours = g_object_get_data(G_OBJECT(view), MUTED_BY_MODULE_KEY) != NULL;

	/* 2. A muted site: mute, unless the tab already is (then whoever
	 *    muted it keeps it). */
	if (uri_wants_mute(self, uri)) {
		if (!gsurf_view_get_muted(view)) {
			module_set_muted(self, view, TRUE);
			g_object_set_data(G_OBJECT(view), MUTED_BY_MODULE_KEY, GINT_TO_POINTER(1));
		}
		return;
	}

	/* 3. Elsewhere: undo only the module's own mute. */
	if (ours) {
		g_object_set_data(G_OBJECT(view), MUTED_BY_MODULE_KEY, NULL);
		if (gsurf_view_get_muted(view))
			module_set_muted(self, view, FALSE);
	}
}

static void
gsurf_media_navigation_init(GsurfNavigationHookInterface *iface)
{
	iface->after_navigate = gsurf_media_after_navigate;
}

/* ------------------------------------------------------------------ */
/* Script injection                                                    */
/* ------------------------------------------------------------------ */

static void
on_view_finalized(gpointer data, GObject *where_the_view_was)
{
	GsurfMediaModule *self = data;

	g_hash_table_remove(self->views, where_the_view_was);
}

/* Remember @view (weakly) for later script updates. */
static void
track_view(GsurfMediaModule *self, GsurfView *view)
{
	if (g_hash_table_contains(self->views, view))
		return;
	g_hash_table_add(self->views, view);
	g_object_weak_ref(G_OBJECT(view), on_view_finalized, self);
}

static void
gsurf_media_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(injector);

	(void)uri;
	if (view == NULL)
		return;
	/* Every view is known, with a script or not: an autoplay setting made
	 * later has to reach it (refresh_script()). */
	track_view(self, view);
	/* Once per view, at document start in every frame; nothing while every
	 * page is allowed. */
	if (self->script == NULL || g_object_get_data(G_OBJECT(view), INJECTED_KEY) != NULL)
		return;
	g_object_set_data(G_OBJECT(view), INJECTED_KEY, GINT_TO_POINTER(1));
	gsurf_view_add_user_script(view, self->script, FALSE);
}

static void
gsurf_media_injector_init(GsurfScriptInjectorInterface *iface)
{
	iface->inject = gsurf_media_inject;
}

/* ------------------------------------------------------------------ */
/* Site settings                                                       */
/* ------------------------------------------------------------------ */

/* autoplay or muted changed (or a site was reset): new scripts for the
 * open views, and the mute of the site's tabs follows at once. */
static void
on_site_changed(GsurfSiteSettings *store, const gchar *pattern, const gchar *key,
                gpointer data)
{
	GsurfMediaModule *self = data;
	g_autoptr(GPtrArray) views = NULL;
	guint i;

	(void)store;
	if (key == NULL || g_strcmp0(key, "autoplay") == 0)
		refresh_script(self);
	if (key != NULL && g_strcmp0(key, "muted") != 0)
		return;
	views = gsurf_site_settings_views_for_site(pattern);
	for (i = 0; i < views->len; i++) {
		GsurfView *view = g_ptr_array_index(views, i);

		gsurf_media_after_navigate(GSURF_NAVIGATION_HOOK(self), view,
			gsurf_view_get_uri(view));
	}
}

/* What the module's own rules give @host (for the site-settings list). */
static gchar *
on_query_default(GsurfSiteSettings *store, const gchar *host, const gchar *key,
                 gpointer data)
{
	GsurfMediaModule *self = data;
	g_autofree gchar *uri = NULL;
	guint i;

	(void)store;
	if (!gsurf_module_is_active(GSURF_MODULE(self)))
		return NULL;
	uri = g_strdup_printf("https://%s/", host);
	if (g_strcmp0(key, "muted") == 0)
		return g_strdup(rules_want_mute(self, uri) ? "true" : "false");
	if (g_strcmp0(key, "autoplay") != 0)
		return NULL;
	for (i = 0; i < self->sites->len; i++) {
		Site *site = g_ptr_array_index(self->sites, i);

		if (site->autoplay != NULL && g_regex_match(site->regex, uri, 0, NULL))
			return g_strdup(site->autoplay);
	}
	return g_strdup(self->autoplay);
}

/* Follow the default site settings store (connect, or move over). */
static void
follow_store(GsurfMediaModule *self)
{
	GsurfSiteSettings *store = gsurf_site_settings_get_default();

	if (store == self->store)
		return;
	if (self->store != NULL) {
		g_signal_handlers_disconnect_by_data(self->store, self);
		g_clear_object(&self->store);
	}
	if (store == NULL)
		return;
	self->store = g_object_ref(store);
	g_signal_connect(store, "changed", G_CALLBACK(on_site_changed), self);
	g_signal_connect(store, "query-default", G_CALLBACK(on_query_default), self);
}

/* ------------------------------------------------------------------ */
/* GsurfModule                                                         */
/* ------------------------------------------------------------------ */

static const gchar *
gsurf_media_get_name(GsurfModule *module)
{
	(void)module;
	return "media";
}

static const gchar *
gsurf_media_get_description(GsurfModule *module)
{
	(void)module;
	return "Autoplay policy (allow, no-sound, deny) and per-site muting";
}

/**
 * gsurf_media_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Rebuilds the policy and the sites from config->modules.media
 * (#GsurfMediaConfig, YAML and C configs alike). An unknown default
 * policy is reported and "allow" used; a site without an expression, or
 * with one that does not compile, is reported and skipped; a site's
 * unknown policy is reported and the default used. Without a config
 * every page is allowed and nothing is muted.
 */
static void
gsurf_media_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfMediaConfig *opts = config != NULL ? &config->modules.media : NULL;
	guint i;

	/* 1. Every configure() starts from nothing. */
	g_ptr_array_set_size(self->sites, 0);
	g_clear_pointer(&self->script, g_free);
	g_free(self->autoplay);
	self->autoplay = g_strdup(GSURF_MEDIA_AUTOPLAY_ALLOW);
	if (opts == NULL) {
		follow_store(self);
		refresh_script(self);
		return;
	}

	/* 2. The default policy. */
	if (opts->autoplay != NULL && *opts->autoplay != '\0') {
		if (gsurf_media_config_autoplay_is_valid(opts->autoplay)) {
			g_free(self->autoplay);
			self->autoplay = g_strdup(opts->autoplay);
		} else {
			g_warning("gsurf: media: autoplay \"%s\" is not allow, no-sound or deny; "
				"using allow", opts->autoplay);
		}
	}

	/* 3. The sites, in order. */
	for (i = 0; opts->sites != NULL && i < opts->sites->len; i++) {
		const GsurfMediaConfigSite *in = g_ptr_array_index(opts->sites, i);
		g_autoptr(GError) error = NULL;
		GRegex *regex;
		Site *site;

		if (in->match == NULL || *in->match == '\0') {
			g_warning("gsurf: media: sites[%u]: no \"match\" expression; skipped", i);
			continue;
		}
		regex = g_regex_new(in->match, G_REGEX_OPTIMIZE, 0, &error);
		if (regex == NULL) {
			g_warning("gsurf: media: sites[%u]: \"%s\" is not a regular expression (%s); "
				"skipped", i, in->match, error->message);
			continue;
		}
		site = g_new0(Site, 1);
		site->match = g_strdup(in->match);
		site->regex = regex;
		site->muted = in->muted;
		if (in->autoplay != NULL && *in->autoplay != '\0') {
			if (gsurf_media_config_autoplay_is_valid(in->autoplay))
				site->autoplay = g_strdup(in->autoplay);
			else
				g_warning("gsurf: media: sites[%u] (%s): autoplay \"%s\" is not allow, "
					"no-sound or deny; using the default", i, in->match, in->autoplay);
		}
		g_ptr_array_add(self->sites, site);
	}

	/* 4. The page script for views made from now on (and for open
	 *    views that have one). */
	follow_store(self);
	refresh_script(self);
}

static gboolean
gsurf_media_activate(GsurfModule *module)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(module);

	/* A store set after configure(): its rules join the script. */
	if (self->store != gsurf_site_settings_get_default()) {
		follow_store(self);
		refresh_script(self);
	}
	return TRUE;
}

static void
gsurf_media_module_finalize(GObject *object)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(object);
	GHashTableIter iter;
	gpointer view;

	/* Stop watching views and the store. */
	g_hash_table_iter_init(&iter, self->views);
	while (g_hash_table_iter_next(&iter, &view, NULL))
		g_object_weak_unref(G_OBJECT(view), on_view_finalized, self);
	g_clear_pointer(&self->views, g_hash_table_unref);
	if (self->store != NULL)
		g_signal_handlers_disconnect_by_data(self->store, self);
	g_clear_object(&self->store);
	g_clear_pointer(&self->token, g_free);
	g_clear_pointer(&self->sites, g_ptr_array_unref);
	g_clear_pointer(&self->autoplay, g_free);
	g_clear_pointer(&self->script, g_free);
	G_OBJECT_CLASS(gsurf_media_module_parent_class)->finalize(object);
}

static void
gsurf_media_module_class_init(GsurfMediaModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_media_module_finalize;
	module_class->activate = gsurf_media_activate;
	module_class->get_name = gsurf_media_get_name;
	module_class->get_description = gsurf_media_get_description;
	module_class->configure = gsurf_media_configure;
}

static void
gsurf_media_module_init(GsurfMediaModule *self)
{
	self->sites = g_ptr_array_new_with_free_func(site_free);
	self->autoplay = g_strdup(GSURF_MEDIA_AUTOPLAY_ALLOW);
	self->views = g_hash_table_new(g_direct_hash, g_direct_equal);
	/* Only our page scripts know it (pages cannot read user scripts). */
	self->token = g_strdup_printf("%08x%08x%08x%08x", g_random_int(), g_random_int(),
		g_random_int(), g_random_int());
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MEDIA_MODULE;
}
