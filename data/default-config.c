/*
 * gsurf - Default C Configuration
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Install: cp default-config.c ~/.config/gsurf/config.c
 * Auto-compile: gsurf (compiles with content-hash caching via crispy)
 *
 * The CRISPY_PARAMS define below is optional. If present, the config
 * compiler extracts it and passes the value as extra flags to gcc.
 * Remove or modify it if you need custom include paths or libraries.
 */

/* #define CRISPY_PARAMS "-I/custom/path -lmylib" */

#include <gsurf/gsurf.h>

/*
 * gsurf_config_init:
 *
 * Entry point called after the YAML config is loaded but before modules
 * are activated. Any values set here override the YAML.
 *
 * The GsurfConfig singleton is available via gsurf_config_get_default().
 * You have full access to all GObject APIs and all gsurf types.
 *
 * Returns: TRUE on success, FALSE to fall back to YAML-only config.
 */
G_MODULE_EXPORT gboolean
gsurf_config_init(void)
{
	GsurfConfig *config;

	config = gsurf_config_get_default();
	if (config == NULL)
		return FALSE;

	/* --- Browser --- */
	/* g_free(config->homepage); */
	/* config->homepage = g_strdup("https://duckduckgo.com"); */
	/* config->default_zoom = 1.25; */

	/* --- Window --- */
	/* config->window_width = 1280; */
	/* config->window_height = 800; */
	/* g_free(config->window_title); config->window_title = g_strdup("gsurf"); */

	/* --- Control socket (gsurfctl) --- */
	/* config->control_enabled = FALSE; */
	/* g_free(config->control_name); config->control_name = g_strdup("work"); */

	/* --- Languages pages see (navigator.language, Accept-Language);
	 *     NULL = the locale's, en-US under the C locale --- */
	/* g_strfreev(config->languages); config->languages = g_strsplit("en-US,de", ",", -1); */

	/* --- Spell checking of page fields (enchant; NULL spell_languages =
	 *     the languages above, else the locale's) --- */
	/* config->spell_check = FALSE; */
	/* g_strfreev(config->spell_languages); config->spell_languages = g_strsplit("en-US,de", ",", -1); */

	/* --- Web-process sandbox (bubblewrap; GTK3 only, GTK4 always
	 *     sandboxes; since 0.10.0) --- */
	/* config->sandbox = FALSE; */
	/* --- External editor of edit-in-editor (docs/edit-in-editor.org;
	 *     NULL = $VISUAL / $EDITOR, and $TERMINAL -e / a known terminal) --- */
	/* g_free(config->editor_command); config->editor_command = g_strdup("emacsclient -c"); */
	/* g_free(config->editor_terminal); config->editor_terminal = g_strdup("gst -e"); */

	/* --- Per-site settings (`sites:`, docs/site-settings.org, since
	 *     0.11.0): a host or "*.domain"; NULL removes one --- */
	/* gsurf_config_set_site(config, "*.example.org", "javascript", "false"); */
	/* gsurf_config_set_site(config, "news.example.com", "dark_mode", "on"); */
	/* gsurf_config_set_site(config, "news.example.com", "zoom", "1.25"); */

	/* --- 3D (--lrg=3d, docs/lrg-3d.org) --- */
	/* g_free(config->lrg_arrangement); config->lrg_arrangement = g_strdup("grid"); */
	/* g_free(config->lrg_environment); config->lrg_environment = g_strdup("sky"); */
	/* config->lrg_background_fps = 4.0; */
	/* config->lrg_history_depth = 8; */
	/* config->lrg_reading_single_tab = FALSE; */

	/* --- Web engine defaults (GsurfSettings) --- */
	/* config->settings->javascript = TRUE; */
	/* config->settings->webgl = FALSE; */
	/* gsurf_settings_set_user_agent(config->settings, "MyAgent/1.0"); */

	/* --- Keybinds / mousebinds (the setters normalize the binding string
	 *     to match runtime key lookups; pass GSURF_ACTION_NONE to remove) --- */
	/* gsurf_config_set_keybind(config, "Ctrl+r", GSURF_ACTION_RELOAD); */
	/* gsurf_config_set_keybind(config, "?", GSURF_ACTION_SHOW_KEYBINDS); */
	/* gsurf_config_set_keybind(config, "Alt+Shift+a", GSURF_ACTION_LRG_CYCLE_ARRANGEMENT); */
	/* gsurf_config_set_mousebind(config, "Button8", GSURF_ACTION_BACK); */
	/* gsurf_config_set_mousebind(config, "Ctrl+Button4", GSURF_ACTION_NONE); (no Ctrl+wheel zoom) */

	/* --- Module options: typed structs, one field per YAML key
	 *     (config->modules.<name>.<key>; see sensible-config.c).
	 *     Strings and lists go through GSURF_CONFIG_SET_STRING()/_STRV(). --- */
	/* config->modules.modal.hint_font_size = 15; (larger f/F labels) */
	/* config->modules.session.enabled = TRUE; */
	/* config->modules.session.auto_restore = TRUE; */
	/* GSURF_CONFIG_SET_STRING(config->modules.session.key_save, "Ctrl+Alt+s"); */
	/* config->modules.session.restore_scroll = FALSE;  (no scroll positions) */
	/* Tab memory (docs/tab-memory.org): unload background tabs sooner,
	 * keep at most 12 loaded, never unload mail: */
	/* config->modules.tab_discard.after_minutes = 10; */
	/* config->modules.tab_discard.max_loaded = 12; */
	/* GSURF_CONFIG_SET_STRV(config->modules.tab_discard.exclude,
	 *     ((const gchar *[]){ "^https://mail\\.example\\.org/", NULL })); */
	/* config->modules.media.enabled = TRUE;  (autoplay policy, docs/media.org) */
	/* GSURF_CONFIG_SET_STRING(config->modules.media.autoplay, GSURF_MEDIA_AUTOPLAY_NO_SOUND); */
	/* g_ptr_array_add(config->modules.media.sites,
	 *     gsurf_media_config_site_new("://([^/]*\\.)?news\\.example/", NULL, TRUE)); */
	/* MPRIS (docs/mpris.org): on in the YAML defaults; follow the active tab: */
	/* GSURF_CONFIG_SET_STRING(config->modules.mpris.follow, GSURF_MPRIS_FOLLOW_ACTIVE); */
	/* gsurf_config_set_keybind_command(config, "XF86AudioPlay", "media-play-pause"); */
	/* User scripts (docs/userscripts.org): Greasemonkey-style scripts from
	 * ~/.config/gsurf/scripts, *.user.js links offer an install: */
	/* config->modules.userscripts.enabled = TRUE; */
	/* config->modules.userscripts.xhr_timeout = 20;  (GM_xmlhttpRequest, seconds) */
	/* config->modules.userscripts.gm_api = FALSE;  (no GM API: GM_info only) */
	/* Reader mode (docs/reader.org), themed Catppuccin Mocha: */
	/* config->modules.reader.enabled = TRUE; */
	/* GSURF_CONFIG_SET_STRING(config->modules.reader.theme, "catppuccin-mocha"); */

	(void)config;
	return TRUE;
}
