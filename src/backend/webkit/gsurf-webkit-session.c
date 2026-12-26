/*
 * gsurf-webkit-session.c - Per-container WebKit sessions
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "backend/webkit/gsurf-webkit-session.h"
#include "backend/webkit/gsurf-webkit-content.h"
#include "backend/webkit/gsurf-webkit-common.h"
#include "backend/webkit/gsurf-webkit-protocol.h"
#include "config/gsurf-config.h"
#include "core/gsurf-container-registry.h"
#include "util/gsurf-private-file.h"
#include "util/gsurf-runtime-dir.h"
#include "util/gsurf-languages.h"
#include "core/gsurf-spell-check.h"

/* Map gsurf's cookie policy number onto WebKit's enum. */
static WebKitCookieAcceptPolicy
cookie_policy_from_int(gint policy)
{
	switch (policy) {
	case 1:  return WEBKIT_COOKIE_POLICY_ACCEPT_NEVER;
	case 2:  return WEBKIT_COOKIE_POLICY_ACCEPT_NO_THIRD_PARTY;
	default: return WEBKIT_COOKIE_POLICY_ACCEPT_ALWAYS;
	}
}

/* Whether @value differs from what @session got under @key the last time
 * (always the first time); remembers it. What gsurf sets from the config
 * is set again only when the config changed: every new view comes by
 * here, and a proxy chosen since (gsurf_view_set_proxy(), proxy_switch)
 * must stay. */
static gboolean
changed_for(gpointer session, const gchar *key, const gchar *value)
{
	const gchar *last = g_object_get_data(G_OBJECT(session), key);

	if (value == NULL)
		value = "";
	if (g_strcmp0(last, value) == 0)
		return FALSE;
	g_object_set_data_full(G_OBJECT(session), key, g_strdup(value), g_free);
	return TRUE;
}

/* The same for the config's proxy. */
static gboolean
config_proxy_changed_for(gpointer session)
{
	GsurfConfig *cfg = gsurf_config_get_default();
	g_autofree gchar *value = g_strdup_printf("%s %s",
		cfg != NULL && cfg->proxy_mode != NULL ? cfg->proxy_mode : "",
		cfg != NULL && cfg->proxy_uri != NULL ? cfg->proxy_uri : "");

	return changed_for(session, "gsurf-config-proxy", value);
}

/* --- The default container's session (config->ephemeral, since 0.11.3) --- */

/* The registry's policy as last given for the default session, for a
 * private one made later. */
static gboolean default_policy_set = FALSE;
static gboolean default_itp = FALSE;
static gint     default_cookie_policy = -1;
/* Given while a private session stood in for the engine's default. */
static gboolean default_policy_pending = FALSE;

/* The default container's session while config->ephemeral is set; made on
 * first use and kept. */
static gpointer private_session = NULL;

static void session_apply_policy(gpointer native, gboolean itp, gint cookie_policy);
static gpointer session_create(const gchar *id, const gchar *data_dir, const gchar *cache_dir);
static void apply_policy_to(gpointer session, gboolean itp, gint cookie_policy);

static gboolean
is_private(void)
{
	GsurfConfig *cfg = gsurf_config_get_default();

	return cfg != NULL && cfg->ephemeral;
}

/* A session that leaves nothing behind: a normal one over directories in
 * this process's runtime directory, like a temporary container's (WebKit's
 * own ephemeral sessions cannot store Blobs in IndexedDB and drop them in
 * the working directory; see docs/containers.org). Cookies stay in
 * memory. Without a runtime directory, WebKit's ephemeral session. */
static gpointer
get_private_session(void)
{
	g_autofree gchar *root = NULL;
	g_autofree gchar *data = NULL;
	g_autofree gchar *cache = NULL;
	g_autoptr(GError) error = NULL;

	if (private_session != NULL)
		return private_session;
	/* "default" is never a container's id. */
	root = gsurf_runtime_dir_get_temp_container_dir(GSURF_CONTAINER_DEFAULT);
	if (root != NULL) {
		data = g_build_filename(root, "data", NULL);
		cache = g_build_filename(root, "cache", NULL);
		if (!gsurf_private_mkdir(data, &error) || !gsurf_private_mkdir(cache, &error)) {
			g_warning("gsurf: private session: %s; using WebKit's ephemeral one",
				error->message);
			g_clear_pointer(&data, g_free);
		}
	}
	private_session = session_create(NULL, data, cache);
	if (default_policy_set)
		apply_policy_to(private_session, default_itp, default_cookie_policy);
	return private_session;
}

/* Point a cookie manager at an SQLite store, creating its directory
 * owner-only (cookies are credentials). */
static void
set_cookie_storage(WebKitCookieManager *cm, const gchar *path)
{
	g_autofree gchar *dir = NULL;
	g_autoptr(GError) error = NULL;

	if (path == NULL || *path == '\0')
		return;
	dir = g_path_get_dirname(path);
	if (!gsurf_private_mkdir(dir, &error)) {
		g_warning("gsurf: cookie storage: %s", error->message);
		return;
	}
	webkit_cookie_manager_set_persistent_storage(cm, path,
		WEBKIT_COOKIE_PERSISTENT_STORAGE_SQLITE);
}

void
gsurf_webkit_session_apply_languages(WebKitWebContext *ctx)
{
	GsurfConfig *cfg = gsurf_config_get_default();
	g_auto(GStrv) languages = NULL;

	if (ctx == NULL)
		return;
	languages = gsurf_languages_resolve(cfg != NULL ?
		(const gchar * const *)cfg->languages : NULL);
	webkit_web_context_set_preferred_languages(ctx, (const gchar * const *)languages);
}

/* --- Spell checking (since 0.9.0) --- */

/* Every web context spell checking was applied to (borrowed; each
 * removes itself when finalized), so a runtime change reaches them all:
 * the default context and, on 4.1, each container's. */
static GSList *spelling_contexts = NULL;

/* A tracked context is being finalized: forget it. */
static void
on_spelling_context_gone(gpointer data, GObject *where_the_object_was)
{
	(void)data;
	spelling_contexts = g_slist_remove(spelling_contexts, where_the_object_was);
}

/* Set @ctx's spell checking from the default config. */
static void
apply_spelling_to(WebKitWebContext *ctx)
{
	g_auto(GStrv) dictionaries = gsurf_spell_check_get_languages();

	webkit_web_context_set_spell_checking_languages(ctx,
		(const gchar * const *)dictionaries);
	webkit_web_context_set_spell_checking_enabled(ctx, gsurf_spell_check_get_enabled());
}

void
gsurf_webkit_session_apply_spelling(WebKitWebContext *ctx)
{
	if (ctx == NULL)
		return;
	/* Track it once, for gsurf_webkit_session_apply_spelling_all(). */
	if (g_slist_find(spelling_contexts, ctx) == NULL) {
		spelling_contexts = g_slist_prepend(spelling_contexts, ctx);
		g_object_weak_ref(G_OBJECT(ctx), on_spelling_context_gone, NULL);
	}
	apply_spelling_to(ctx);
}

void
gsurf_webkit_session_apply_spelling_all(void)
{
	GSList *l;

	for (l = spelling_contexts; l != NULL; l = l->next)
		apply_spelling_to(WEBKIT_WEB_CONTEXT(l->data));
}

/* The proxy for a session: @proxy is a container's (a URL, or
 * GSURF_CONTAINER_PROXY_NONE for direct), or NULL for the global
 * network.proxy (mode none / custom / default = the system's).  Returns the
 * mode; *out_settings receives the custom settings (transfer full) or NULL.
 * GIO carries every scheme: http, https (TLS to the proxy), socks4,
 * socks4a, socks5 and socks. */
static WebKitNetworkProxyMode
proxy_settings_for(const gchar *proxy, const gchar * const *ignore_hosts,
                   WebKitNetworkProxySettings **out_settings)
{
	GsurfConfig *cfg = gsurf_config_get_default();

	*out_settings = NULL;
	if (proxy != NULL) {
		if (g_strcmp0(proxy, GSURF_CONTAINER_PROXY_NONE) == 0)
			return WEBKIT_NETWORK_PROXY_MODE_NO_PROXY;
		*out_settings = webkit_network_proxy_settings_new(proxy, ignore_hosts);
		return WEBKIT_NETWORK_PROXY_MODE_CUSTOM;
	}
	if (cfg != NULL && g_strcmp0(cfg->proxy_mode, "none") == 0)
		return WEBKIT_NETWORK_PROXY_MODE_NO_PROXY;
	if (cfg != NULL && g_strcmp0(cfg->proxy_mode, "custom") == 0 &&
	    cfg->proxy_uri != NULL && *cfg->proxy_uri != '\0') {
		*out_settings = webkit_network_proxy_settings_new(cfg->proxy_uri, NULL);
		return WEBKIT_NETWORK_PROXY_MODE_CUSTOM;
	}
	return WEBKIT_NETWORK_PROXY_MODE_DEFAULT;
}

#ifdef GSURF_BACKEND_GTK4
/* ---------------- WebKitGTK 6.0: WebKitNetworkSession ---------------- */

/* Set @ns's proxy (see proxy_settings_for()). */
static void
session_set_proxy(WebKitNetworkSession *ns, const gchar *proxy,
                  const gchar * const *ignore_hosts)
{
	WebKitNetworkProxySettings *ps = NULL;
	WebKitNetworkProxyMode mode = proxy_settings_for(proxy, ignore_hosts, &ps);

	webkit_network_session_set_proxy_settings(ns, mode, ps);
	if (ps != NULL)
		webkit_network_proxy_settings_free(ps);
}

/* Configure TLS, cookies and proxy on one network session. The cache
 * model lives on the (shared) web context in 6.0. */
static void
prepare_session(WebKitNetworkSession *ns, const gchar *cookie_path)
{
	GsurfConfig *cfg = gsurf_config_get_default();

	if (cfg == NULL)
		return;
	webkit_network_session_set_tls_errors_policy(ns,
		cfg->tls_strict ? WEBKIT_TLS_ERRORS_POLICY_FAIL : WEBKIT_TLS_ERRORS_POLICY_IGNORE);
	if (changed_for(ns, "gsurf-config-cookies", cookie_path))
		set_cookie_storage(webkit_network_session_get_cookie_manager(ns), cookie_path);
	/* The global proxy; a container with its own gets apply_proxy next. */
	if (config_proxy_changed_for(ns))
		session_set_proxy(ns, NULL, NULL);
}

static void
session_apply_proxy(gpointer native, const gchar *proxy, const gchar * const *ignore_hosts)
{
	if (native == NULL)
		return;
	session_set_proxy(WEBKIT_NETWORK_SESSION(native), proxy, ignore_hosts);
	/* gopher and gemini are fetched by gsurf, not WebKit: same proxy */
	gsurf_webkit_protocol_set_session_proxy(G_OBJECT(native), proxy);
}

static gpointer
session_create(const gchar *id, const gchar *data_dir, const gchar *cache_dir)
{
	WebKitNetworkSession *ns;
	g_autofree gchar *cookies = NULL;

	/* A container's session may be gsurf's first touch of WebKit. */
	gsurf_webkit_content_attach_context(webkit_web_context_get_default());
	if (data_dir == NULL) {
		ns = webkit_network_session_new_ephemeral();
	} else {
		ns = webkit_network_session_new(data_dir, cache_dir);
		if (id != NULL)
			cookies = g_build_filename(data_dir, "cookies.sqlite", NULL);
	}
	prepare_session(ns, cookies);
	return ns;
}

static void
apply_policy_to(gpointer session, gboolean itp, gint cookie_policy)
{
	WebKitNetworkSession *ns = session;

	webkit_network_session_set_itp_enabled(ns, itp);
	if (cookie_policy >= 0)
		webkit_cookie_manager_set_accept_policy(
			webkit_network_session_get_cookie_manager(ns),
			cookie_policy_from_int(cookie_policy));
}

void
gsurf_webkit_session_prepare_default(void)
{
	GsurfConfig *cfg = gsurf_config_get_default();
	WebKitWebContext *ctx = webkit_web_context_get_default();

	/* Before anything here can start a subprocess (see above). */
	gsurf_webkit_content_attach_context(ctx);
	if (cfg == NULL)
		return;
	webkit_web_context_set_cache_model(ctx,
		cfg->enable_disk_cache ? WEBKIT_CACHE_MODEL_WEB_BROWSER
		                       : WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
	/* One web context in 6.0: containers differ in network sessions. */
	gsurf_webkit_session_apply_languages(ctx);
	gsurf_webkit_session_apply_spelling(ctx);
	/* A private session got its setup when it was made; its proxy and
	 * TLS policy follow the config like the default one's. */
	prepare_session(gsurf_webkit_session_get_native(NULL),
		cfg->ephemeral ? NULL : cfg->cookie_jar);
	/* The engine's default session is used after all (ephemeral off again). */
	if (default_policy_pending && !cfg->ephemeral)
		session_apply_policy(NULL, default_itp, default_cookie_policy);
}

gpointer
gsurf_webkit_session_get_native(gpointer native)
{
	if (native != NULL)
		return native;
	return is_private() ? get_private_session() : webkit_network_session_get_default();
}

WebKitWebContext *
gsurf_webkit_session_get_context(gpointer native)
{
	(void)native;
	return webkit_web_context_get_default();
}

#else
/* ---------------- WebKitGTK 4.1: WebKitWebContext ---------------- */

/* Set @ctx's proxy (see proxy_settings_for()).  The context-level setter is
 * what WebKitGTK 4.1 exposes (deprecated in favour of the data manager's). */
static void
context_set_proxy(WebKitWebContext *ctx, const gchar *proxy,
                  const gchar * const *ignore_hosts)
{
	WebKitNetworkProxySettings *ps = NULL;
	WebKitNetworkProxyMode mode = proxy_settings_for(proxy, ignore_hosts, &ps);

	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	webkit_web_context_set_network_proxy_settings(ctx, mode, ps);
	G_GNUC_END_IGNORE_DEPRECATIONS
	if (ps != NULL)
		webkit_network_proxy_settings_free(ps);
}

/* Configure TLS, cache, cookies and proxy on one web context. These
 * context-level setters are deprecated in favour of the website data
 * manager API in newer WebKitGTK, but they are what 4.1 exposes. */
static void
prepare_context(WebKitWebContext *ctx, const gchar *cookie_path)
{
	GsurfConfig *cfg = gsurf_config_get_default();

	if (cfg == NULL)
		return;

	G_GNUC_BEGIN_IGNORE_DEPRECATIONS
	webkit_web_context_set_tls_errors_policy(ctx,
		cfg->tls_strict ? WEBKIT_TLS_ERRORS_POLICY_FAIL : WEBKIT_TLS_ERRORS_POLICY_IGNORE);
	webkit_web_context_set_cache_model(ctx,
		cfg->enable_disk_cache ? WEBKIT_CACHE_MODEL_WEB_BROWSER
		                       : WEBKIT_CACHE_MODEL_DOCUMENT_VIEWER);
	if (changed_for(ctx, "gsurf-config-cookies", cookie_path))
		set_cookie_storage(webkit_web_context_get_cookie_manager(ctx), cookie_path);
	G_GNUC_END_IGNORE_DEPRECATIONS
	/* The global proxy; a container with its own gets apply_proxy next. */
	if (config_proxy_changed_for(ctx))
		context_set_proxy(ctx, NULL, NULL);
	gsurf_webkit_session_apply_languages(ctx);
	gsurf_webkit_session_apply_spelling(ctx);
}

static void
session_apply_proxy(gpointer native, const gchar *proxy, const gchar * const *ignore_hosts)
{
	if (native == NULL)
		return;
	context_set_proxy(WEBKIT_WEB_CONTEXT(native), proxy, ignore_hosts);
	/* gopher and gemini are fetched by gsurf, not WebKit: same proxy */
	gsurf_webkit_protocol_set_session_proxy(G_OBJECT(native), proxy);
}

static gpointer
session_create(const gchar *id, const gchar *data_dir, const gchar *cache_dir)
{
	WebKitWebContext *ctx;
	g_autofree gchar *cookies = NULL;

	if (data_dir == NULL) {
		ctx = webkit_web_context_new_ephemeral();
	} else {
		g_autoptr(WebKitWebsiteDataManager) mgr = webkit_website_data_manager_new(
			"base-data-directory", data_dir,
			"base-cache-directory", cache_dir,
			NULL);

		ctx = webkit_web_context_new_with_website_data_manager(mgr);
		if (id != NULL)
			cookies = g_build_filename(data_dir, "cookies.sqlite", NULL);
	}
	/* Web-process extensions (adblock, hardening) must reach this
	 * context's processes too, and its sandbox (browser.sandbox) is
	 * set before anything can start one of them. */
	gsurf_webkit_content_attach_context(ctx);
	prepare_context(ctx, cookies);
	return ctx;
}

static void
apply_policy_to(gpointer session, gboolean itp, gint cookie_policy)
{
	WebKitWebContext *ctx = session;

	/* The first touch of a context may start a subprocess: set its
	 * sandbox before (gsurf_webkit_content_attach_context()). */
	gsurf_webkit_content_attach_context(ctx);
	webkit_website_data_manager_set_itp_enabled(
		webkit_web_context_get_website_data_manager(ctx), itp);
	if (cookie_policy >= 0)
		webkit_cookie_manager_set_accept_policy(
			webkit_web_context_get_cookie_manager(ctx),
			cookie_policy_from_int(cookie_policy));
}

void
gsurf_webkit_session_prepare_default(void)
{
	GsurfConfig *cfg = gsurf_config_get_default();

	/* The sandbox and the extension directory before anything here can
	 * start a subprocess of the context. */
	gsurf_webkit_content_attach_context(gsurf_webkit_session_get_native(NULL));
	if (cfg == NULL)
		return;
	/* A private context got its setup when it was made; its proxy and TLS
	 * policy follow the config like the default one's. */
	prepare_context(gsurf_webkit_session_get_native(NULL),
		cfg->ephemeral ? NULL : cfg->cookie_jar);
	/* The engine's default session is used after all (ephemeral off again). */
	if (default_policy_pending && !cfg->ephemeral)
		session_apply_policy(NULL, default_itp, default_cookie_policy);
}

WebKitWebContext *
gsurf_webkit_session_get_context(gpointer native)
{
	return WEBKIT_WEB_CONTEXT(gsurf_webkit_session_get_native(native));
}

gpointer
gsurf_webkit_session_get_native(gpointer native)
{
	if (native != NULL)
		return native;
	return is_private() ? get_private_session() : (gpointer)webkit_web_context_get_default();
}
#endif

/* The registry's policy, for one session or (@native NULL) the default
 * container's: the engine's default and a private one, made or to come. */
static void
session_apply_policy(gpointer native, gboolean itp, gint cookie_policy)
{
	if (native != NULL) {
		apply_policy_to(native, itp, cookie_policy);
		return;
	}
	default_policy_set = TRUE;
	default_itp = itp;
	default_cookie_policy = cookie_policy;
	if (private_session != NULL)
		apply_policy_to(private_session, itp, cookie_policy);
	default_policy_pending = is_private();
	if (default_policy_pending)
		return;
#ifdef GSURF_BACKEND_GTK4
	/* The first touch of WebKit may start a subprocess: give the sandbox
	 * its paths before (gsurf_webkit_content_attach_context()). */
	gsurf_webkit_content_attach_context(webkit_web_context_get_default());
	apply_policy_to(webkit_network_session_get_default(), itp, cookie_policy);
#else
	apply_policy_to(webkit_web_context_get_default(), itp, cookie_policy);
#endif
}

static void
on_download_started(GObject *session, WebKitDownload *download, gpointer user_data)
{
	(void)session;
	(void)user_data;
	gsurf_webkit_common_track_download(download);
}

void
gsurf_webkit_session_track_downloads(WebKitWebView *webview)
{
#ifdef GSURF_BACKEND_GTK4
	GObject *session = G_OBJECT(webkit_web_view_get_network_session(webview));
#else
	GObject *session = G_OBJECT(webkit_web_view_get_context(webview));
#endif

	if (session == NULL || g_object_get_data(session, "gsurf-downloads-tracked") != NULL)
		return;
	g_object_set_data(session, "gsurf-downloads-tracked", GINT_TO_POINTER(1));
	g_signal_connect(session, "download-started", G_CALLBACK(on_download_started), NULL);
}

static void
session_destroy(gpointer native)
{
	g_object_unref(native);
}

static const GsurfSessionBackend webkit_session_backend = {
	session_create,
	session_destroy,
	session_apply_policy,
	session_apply_proxy,
};

void
gsurf_webkit_session_install(void)
{
	gsurf_container_registry_set_session_backend(
		gsurf_container_registry_get_default(), &webkit_session_backend);
	/* spell-check-toggle reaches every context through this. */
	gsurf_spell_check_set_apply_func(gsurf_webkit_session_apply_spelling_all);
}
