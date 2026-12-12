/*
 * gsurf-module-configs.h - Typed options of every built-in module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * One plain C struct per built-in module (config/modules/), gathered in
 * #GsurfModuleConfigs and embedded in #GsurfConfig as `modules`, as in
 * gst. The YAML loader overlays them (only the keys a file sets change);
 * a C config (gsurf_config_init()) assigns them directly:
 *
 *   config->modules.session.enabled = TRUE;
 *   config->modules.session.autosave_interval = 30;
 *   GSURF_CONFIG_SET_STRING(config->modules.session.key_save, "Ctrl+Alt+s");
 *
 * Strings (`gchar *`) and string lists (`gchar **`) are owned by the
 * config: replace them with GSURF_CONFIG_SET_STRING() and
 * GSURF_CONFIG_SET_STRV(). Maps (`GHashTable *`, utf8 -> utf8) are
 * never %NULL: g_hash_table_replace() / _remove() / _remove_all() them
 * with g_strdup()ed keys and values. Lists of entries (`GPtrArray *`)
 * free their elements: add entries made by the module's _new() function.
 *
 * Modules read their struct in configure() (config->modules.<name>) and
 * validate it there, so a value set from C is checked like one from
 * YAML. A module gsurf does not ship has no struct: it reads its raw
 * YAML section with gsurf_config_get_module_node().
 */

#ifndef GSURF_MODULE_CONFIGS_H
#define GSURF_MODULE_CONFIGS_H

#include <glib.h>

#include "config/modules/gsurf-adblock-config.h"
#include "config/modules/gsurf-bookmarks-config.h"
#include "config/modules/gsurf-cert-manager-config.h"
#include "config/modules/gsurf-chromebar-config.h"
#include "config/modules/gsurf-containers-config.h"
#include "config/modules/gsurf-cookie-policy-config.h"
#include "config/modules/gsurf-dark-mode-config.h"
#include "config/modules/gsurf-downloads-config.h"
#include "config/modules/gsurf-externalpipe-config.h"
#include "config/modules/gsurf-find-bar-config.h"
#include "config/modules/gsurf-form-autofill-config.h"
#include "config/modules/gsurf-frames-config.h"
#include "config/modules/gsurf-geolocation-config.h"
#include "config/modules/gsurf-hardening-config.h"
#include "config/modules/gsurf-history-config.h"
#include "config/modules/gsurf-homepage-config.h"
#include "config/modules/gsurf-inspector-config.h"
#include "config/modules/gsurf-mcp-config.h"
#include "config/modules/gsurf-media-config.h"
#include "config/modules/gsurf-minibuffer-config.h"
#include "config/modules/gsurf-modal-config.h"
#include "config/modules/gsurf-mpris-config.h"
#include "config/modules/gsurf-notifications-config.h"
#include "config/modules/gsurf-omnibar-config.h"
#include "config/modules/gsurf-playexternal-config.h"
#include "config/modules/gsurf-proxy-switch-config.h"
#include "config/modules/gsurf-reader-config.h"
#include "config/modules/gsurf-search-engines-config.h"
#include "config/modules/gsurf-session-config.h"
#include "config/modules/gsurf-site-styles-config.h"
#include "config/modules/gsurf-spacesearch-config.h"
#include "config/modules/gsurf-status-bar-config.h"
#include "config/modules/gsurf-tab-discard-config.h"
#include "config/modules/gsurf-tabs-config.h"
#include "config/modules/gsurf-toggles-config.h"
#include "config/modules/gsurf-uri-params-config.h"
#include "config/modules/gsurf-useragent-config.h"
#include "config/modules/gsurf-userscripts-config.h"
#include "config/modules/gsurf-view-source-config.h"
#include "config/modules/gsurf-wmux-config.h"

G_BEGIN_DECLS

/**
 * GSURF_CONFIG_SET_STRING:
 * @field: an lvalue of type `gchar *` owned by the config
 * @value: (nullable): the new value (copied)
 *
 * Replaces a string option, freeing the old value.
 */
#define GSURF_CONFIG_SET_STRING(field, value) \
	do { gchar *gsurf_set_old_ = (field); (field) = g_strdup(value); g_free(gsurf_set_old_); } while (0)

/**
 * GSURF_CONFIG_SET_STRV:
 * @field: an lvalue of type `gchar **` owned by the config
 * @value: (nullable): the new %NULL-terminated list (copied)
 *
 * Replaces a string-list option, freeing the old list.
 */
#define GSURF_CONFIG_SET_STRV(field, value) \
	do { gchar **gsurf_set_old_ = (field); \
	     (field) = g_strdupv((gchar **)(value)); g_strfreev(gsurf_set_old_); } while (0)

/**
 * GsurfModuleConfigs:
 * @adblock: `modules.adblock:`
 * @bookmarks: `modules.bookmarks:`
 * @cert_manager: `modules.cert_manager:`
 * @chromebar: `modules.chromebar:`
 * @containers: `modules.containers:`
 * @cookie_policy: `modules.cookie_policy:`
 * @dark_mode: `modules.dark_mode:`
 * @downloads: `modules.downloads:`
 * @externalpipe: `modules.externalpipe:`
 * @find_bar: `modules.find_bar:`
 * @form_autofill: `modules.form_autofill:`
 * @frames: `modules.frames:`
 * @geolocation: `modules.geolocation:`
 * @hardening: `modules.hardening:`
 * @history: `modules.history:`
 * @homepage: `modules.homepage:`
 * @inspector: `modules.inspector:`
 * @mcp: `modules.mcp:`
 * @media: `modules.media:` (since 0.9.0)
 * @minibuffer: `modules.minibuffer:`
 * @modal: `modules.modal:`
 * @mpris: `modules.mpris:` (since 0.10.0)
 * @notifications: `modules.notifications:`
 * @omnibar: `modules.omnibar:`
 * @playexternal: `modules.playexternal:`
 * @proxy_switch: `modules.proxy_switch:`
 * @reader: `modules.reader:` (since 0.9.0)
 * @search_engines: `modules.search_engines:`
 * @session: `modules.session:`
 * @site_styles: `modules.site_styles:`
 * @spacesearch: `modules.spacesearch:`
 * @status_bar: `modules.status_bar:`
 * @tab_discard: `modules.tab_discard:` (since 0.10.0)
 * @tabs: `modules.tabs:`
 * @toggles: `modules.toggles:`
 * @uri_params: `modules.uri_params:`
 * @useragent: `modules.useragent:`
 * @userscripts: `modules.userscripts:`
 * @view_source: `modules.view_source:` (since 0.9.0)
 * @wmux: `modules.wmux:`
 *
 * The options of every built-in module, one struct each.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfModuleConfigs
{
	GsurfAdblockConfig          adblock;
	GsurfBookmarksConfig        bookmarks;
	GsurfCertManagerConfig      cert_manager;
	GsurfChromebarConfig        chromebar;
	GsurfContainersConfig       containers;
	GsurfCookiePolicyConfig     cookie_policy;
	GsurfDarkModeConfig         dark_mode;
	GsurfDownloadsConfig        downloads;
	GsurfExternalpipeConfig     externalpipe;
	GsurfFindBarConfig          find_bar;
	GsurfFormAutofillConfig     form_autofill;
	GsurfFramesConfig           frames;
	GsurfGeolocationConfig      geolocation;
	GsurfHardeningConfig        hardening;
	GsurfHistoryConfig          history;
	GsurfHomepageConfig         homepage;
	GsurfInspectorConfig        inspector;
	GsurfMcpConfig              mcp;
	GsurfMediaConfig            media;
	GsurfMinibufferConfig       minibuffer;
	GsurfModalConfig            modal;
	GsurfMprisConfig            mpris;
	GsurfNotificationsConfig    notifications;
	GsurfOmnibarConfig          omnibar;
	GsurfPlayexternalConfig     playexternal;
	GsurfProxySwitchConfig      proxy_switch;
	GsurfReaderConfig           reader;
	GsurfSearchEnginesConfig    search_engines;
	GsurfSessionConfig          session;
	GsurfSiteStylesConfig       site_styles;
	GsurfSpacesearchConfig      spacesearch;
	GsurfStatusBarConfig        status_bar;
	GsurfTabDiscardConfig       tab_discard;
	GsurfTabsConfig             tabs;
	GsurfTogglesConfig          toggles;
	GsurfUriParamsConfig        uri_params;
	GsurfUseragentConfig        useragent;
	GsurfUserscriptsConfig      userscripts;
	GsurfViewSourceConfig       view_source;
	GsurfWmuxConfig             wmux;
} GsurfModuleConfigs;

G_END_DECLS

#endif /* GSURF_MODULE_CONFIGS_H */
