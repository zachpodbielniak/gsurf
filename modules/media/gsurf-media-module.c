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
 * `cfg` is {autoplay, sites: [{match, autoplay}]}.
 *
 *  1. The policy: the first site whose expression matches the top-level
 *     page's URI and that names a policy, else the default. A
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
	"(function (cfg) {\n"
	"'use strict';\n"
	"function top_url() {\n"
	"  try { return window.top.location.href; } catch (e) {}\n"
	"  try {\n"
	"    var a = window.location.ancestorOrigins;\n"
	"    if (a && a.length) return a[a.length - 1] + '/';\n"
	"  } catch (e) {}\n"
	"  return window.location.href;\n"
	"}\n"
	"var policy = cfg.autoplay, url = top_url(), i, re;\n"
	"for (i = 0; i < cfg.sites.length; i++) {\n"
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
	"  if (!activated()) {\n"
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
	"  if (!is_media(el) || activated()) return;\n"
	"  if (policy === 'deny') { if (!el.paused) real_pause.call(el); }\n"
	"  else if (!el.muted) el.muted = true;\n"
	"}\n"
	"window.addEventListener('loadstart', function (ev) {\n"
	"  var el = ev.target;\n"
	"  if (!is_media(el) || activated()) return;\n"
	"  if (policy === 'deny') el.autoplay = false; else el.muted = true;\n"
	"}, true);\n"
	"window.addEventListener('play', hold, true);\n"
	"window.addEventListener('playing', hold, true);\n"
	"if (policy === 'no-sound') window.addEventListener('volumechange', hold, true);\n"
	"})(";

/* The page script for the current options, or NULL when no page can get
 * anything but "allow" (then nothing is injected at all). */
static gchar *
build_script(GsurfMediaModule *self)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *json = NULL;
	gboolean enforce = g_strcmp0(self->autoplay, GSURF_MEDIA_AUTOPLAY_ALLOW) != 0;
	guint i;

	/* 1. {autoplay, sites}: only the sites with a policy of their own
	 *    take part; the first one that matches decides. */
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "autoplay");
	json_builder_add_string_value(b, self->autoplay);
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
	if (!enforce)
		return NULL;
	root = json_builder_get_root(b);
	json = json_to_string(root, FALSE);
	return g_strconcat(media_policy_js, json, ");", NULL);
}

/* ------------------------------------------------------------------ */
/* Muting                                                              */
/* ------------------------------------------------------------------ */

/* Whether a site with `muted: true` matches @uri. */
static gboolean
uri_wants_mute(GsurfMediaModule *self, const gchar *uri)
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
gsurf_media_inject(GsurfScriptInjector *injector, GsurfView *view, const gchar *uri)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(injector);

	(void)uri;
	/* Once per view, at document start in every frame; nothing when every
	 * page is allowed. A view keeps the options it was made with. */
	if (view == NULL || self->script == NULL ||
	    g_object_get_data(G_OBJECT(view), INJECTED_KEY) != NULL)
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
	if (opts == NULL)
		return;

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

	/* 4. The page script for views made from now on. */
	self->script = build_script(self);
}

static gboolean
gsurf_media_activate(GsurfModule *module)
{
	(void)module;
	return TRUE;
}

static void
gsurf_media_module_finalize(GObject *object)
{
	GsurfMediaModule *self = GSURF_MEDIA_MODULE(object);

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
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_MEDIA_MODULE;
}
