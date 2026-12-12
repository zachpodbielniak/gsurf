/*
 * gsurf - sensible starter configuration (C form)
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The C-config equivalent of data/sensible-config.yaml: a curated,
 * privacy-leaning daily-driver setup. Install as ~/.config/gsurf/config.c
 * (gsurf compiles it via crispy with content-hash caching) and it overrides
 * the YAML config.
 *
 * What is set where, and why:
 *   - Core scalar settings (browser, web engine, TLS, storage, network,
 *     window) are plain struct assignments — the natural C path.
 *   - Key/mouse bindings use gsurf_config_set_keybind()/_set_mousebind(),
 *     which normalize the binding string exactly like the YAML loader.
 *   - Module options are typed structs too (config->modules.<name>, as in
 *     gst): one assignment per option, named like its YAML key. Strings
 *     and lists go through GSURF_CONFIG_SET_STRING()/_STRV(), maps through
 *     g_hash_table_replace(), list entries through the module's _new().
 */

/* #define CRISPY_PARAMS "-I/custom/path -lmylib" */

#include <gsurf/gsurf.h>

/* Every module's options are a typed struct in config->modules
 * (src/config/gsurf-module-configs.h): one assignment per option,
 * named like its YAML key. A module not mentioned keeps the built-in
 * default (data/default-config.yaml). */
static void
sensible_modules(GsurfModuleConfigs *m)
{
	static const gchar *const insert_keys[] = { "i", "a", NULL };
	static const gchar *const host_files[] = { "~/.config/gsurf/adblock/hosts", NULL };
	static const gchar *const none[] = { NULL };

	/* --- modal: vim NORMAL/INSERT modes and link hints --- */
	m->modal.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->modal.start_mode, "normal");
	GSURF_CONFIG_SET_STRV(m->modal.insert_keys, insert_keys);
	m->modal.scroll_step = 60;
	GSURF_CONFIG_SET_STRING(m->modal.hint_key, "f");
	GSURF_CONFIG_SET_STRING(m->modal.hint_key_newview, "F");
	GSURF_CONFIG_SET_STRING(m->modal.hint_chars, "asdfghjkl");
	GSURF_CONFIG_SET_STRING(m->modal.hint_bg, "#ffd700");
	GSURF_CONFIG_SET_STRING(m->modal.hint_fg, "#000000");
	m->modal.hint_font_size = 11;

	/* --- chromebar: the address bar --- */
	m->chromebar.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->chromebar.key_focus, "Ctrl+l");

	/* --- search_engines: this set replaces the built-in ddg/google --- */
	m->search_engines.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->search_engines.default_engine, "ddg");
	m->search_engines.default_is_search = TRUE;
	g_ptr_array_set_size(m->search_engines.engines, 0);
	g_ptr_array_add(m->search_engines.engines, gsurf_search_engines_config_engine_new(
		"ddg", "d ", "https://duckduckgo.com/?q=%s"));
	g_ptr_array_add(m->search_engines.engines, gsurf_search_engines_config_engine_new(
		"google", "g ", "https://www.google.com/search?q=%s"));
	g_ptr_array_add(m->search_engines.engines, gsurf_search_engines_config_engine_new(
		"wiki", "w ", "https://en.wikipedia.org/w/index.php?search=%s"));
	g_ptr_array_add(m->search_engines.engines, gsurf_search_engines_config_engine_new(
		"gh", "gh ", "https://github.com/search?q=%s"));

	/* --- tabs --- */
	m->tabs.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->tabs.key_new, "Ctrl+t");
	GSURF_CONFIG_SET_STRING(m->tabs.key_close, "Ctrl+w");
	GSURF_CONFIG_SET_STRING(m->tabs.key_next, "Ctrl+Tab");
	GSURF_CONFIG_SET_STRING(m->tabs.key_prev, "Ctrl+Shift+Tab");
	m->tabs.sidebar = FALSE;
	GSURF_CONFIG_SET_STRING(m->tabs.on_close_parent, "promote");

	/* tmux-style panes (wmux) are opt-in: m->wmux.enabled = TRUE;
	 * docs/wmux.org has a cookbook of setups. */

	/* Reader mode is opt-in: m->reader.enabled = TRUE; then bind
	 * reader-toggle / reader-theme-next (docs/reader.org). */
	/* User scripts are opt-in: m->userscripts.enabled = TRUE; then bind
	 * userscripts / userscript-new / userscript-menu (docs/userscripts.org);
	 * m->userscripts.install_from_links = FALSE keeps *.user.js links as text. */

	/* --- history, homepage --- */
	m->history.enabled = TRUE;
	m->history.log_titles = TRUE;
	m->history.max_entries = 10000;
	{
		/* Never log one-time links or local admin pages (URI regexes). */
		static const gchar *const history_exclude[] = {
			"[?&](token|code|state)=",
			"^https?://(localhost|127\\.0\\.0\\.1)(:[0-9]+)?/",
			NULL
		};

		GSURF_CONFIG_SET_STRV(m->history.exclude, history_exclude);
	}
	m->homepage.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->homepage.uri, "https://duckduckgo.com");
	GSURF_CONFIG_SET_STRING(m->homepage.key_home, "Ctrl+Home");

	/* --- toggles: setting -> key; this set replaces the built-in one --- */
	m->toggles.enabled = TRUE;
	m->toggles.notify_on_toggle = TRUE;
	g_hash_table_remove_all(m->toggles.keys);
	g_hash_table_replace(m->toggles.keys, g_strdup("javascript"), g_strdup("Ctrl+Shift+s"));
	g_hash_table_replace(m->toggles.keys, g_strdup("images"), g_strdup("Ctrl+Shift+m"));
	g_hash_table_replace(m->toggles.keys, g_strdup("webgl"), g_strdup("Ctrl+Shift+w"));
	g_hash_table_replace(m->toggles.keys, g_strdup("caret_browsing"), g_strdup("Ctrl+i"));
	g_hash_table_replace(m->toggles.keys, g_strdup("developer_extras"), g_strdup("Ctrl+Shift+d"));

	/* --- find_bar, cookie_policy --- */
	m->find_bar.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->find_bar.key_next, "n");
	GSURF_CONFIG_SET_STRING(m->find_bar.key_prev, "N");
	m->cookie_policy.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->cookie_policy.policy, "no-third-party");
	GSURF_CONFIG_SET_STRING(m->cookie_policy.key_toggle, "Ctrl+Shift+at");

	/* --- adblock: hosts-format lists only (`make adblock-lists`) --- */
	m->adblock.enabled = TRUE;
	GSURF_CONFIG_SET_STRV(m->adblock.host_files, host_files);
	GSURF_CONFIG_SET_STRV(m->adblock.whitelist, none);

	/* --- downloads, bookmarks, playexternal, inspector --- */
	m->downloads.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->downloads.dir, "~/Downloads");
	m->downloads.persist = TRUE;
	m->downloads.max_entries = 200;
	m->downloads.notify = TRUE;
	m->bookmarks.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->bookmarks.file, "~/.local/share/gsurf/bookmarks");
	GSURF_CONFIG_SET_STRING(m->bookmarks.dmenu_cmd, "dmenu -l 20 -i");
	GSURF_CONFIG_SET_STRING(m->bookmarks.key_add, "Ctrl+d");
	GSURF_CONFIG_SET_STRING(m->bookmarks.key_open, "Ctrl+Shift+d");
	m->playexternal.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->playexternal.command, "mpv --");
	GSURF_CONFIG_SET_STRING(m->playexternal.key, "Ctrl+m");
	m->inspector.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->inspector.key, "Ctrl+Shift+i");

	/* --- view_source: M-x view-source, in a child tab --- */
	m->view_source.enabled = TRUE;
	m->view_source.new_tab = TRUE;
	m->view_source.max_bytes = 8 * 1024 * 1024;
	m->view_source.wrap = TRUE;
	m->view_source.line_numbers = TRUE;
	GSURF_CONFIG_SET_STRING(m->view_source.theme, "catppuccin-mocha");

	/* --- dark_mode, status_bar, permissions --- */
	m->dark_mode.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->dark_mode.mode, "auto");
	m->dark_mode.force_dark_css = FALSE;
	m->status_bar.enabled = TRUE;
	m->geolocation.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->geolocation.default_policy, "deny");
	m->notifications.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->notifications.allow_web_notifications, "ask");

	/* --- media: autoplay left as WebKit does it (docs/media.org); turn
	 *     it on with no-sound or deny to keep pages quiet until used --- */
	m->media.enabled = FALSE;
	GSURF_CONFIG_SET_STRING(m->media.autoplay, GSURF_MEDIA_AUTOPLAY_ALLOW);
	/* g_ptr_array_add(m->media.sites, gsurf_media_config_site_new(
	 *     "^https://(www\\.)?youtube\\.com/", GSURF_MEDIA_AUTOPLAY_ALLOW, FALSE)); */

	/* --- mpris: the tab that played last answers playerctl and the
	 *     desktop's media keys (docs/mpris.org) --- */
	m->mpris.enabled = TRUE;
	GSURF_CONFIG_SET_STRING(m->mpris.identity, GSURF_MPRIS_DEFAULT_IDENTITY);
	GSURF_CONFIG_SET_STRING(m->mpris.follow, GSURF_MPRIS_FOLLOW_LAST_PLAYING);

	/* --- tab memory (docs/tab-memory.org): unload background tabs
	 *     unused for 30 minutes; never one on screen, playing or being
	 *     typed in --- */
	m->tab_discard.enabled = TRUE;
	m->tab_discard.after_minutes = 30;
	m->tab_discard.max_loaded = 0;
	m->tab_discard.keep_playing = TRUE;
}

G_MODULE_EXPORT gboolean
gsurf_config_init(void)
{
	GsurfConfig *config = gsurf_config_get_default();
	GsurfSettings *s;

	if (config == NULL)
		return FALSE;
	s = config->settings;

	/* ===== Browser / general ===== */
	g_free(config->homepage);
	config->homepage = g_strdup("https://duckduckgo.com");
	g_free(config->new_view_uri);
	config->new_view_uri = g_strdup("https://duckduckgo.com");
	config->default_zoom = 1.0;
	config->smooth_scroll = TRUE;
	config->fullscreen_on_start = FALSE;
	config->spell_check = TRUE;       /* page fields, via enchant (hunspell-<lang>) */
	/* g_strfreev(config->spell_languages);
	 * config->spell_languages = g_strsplit("en-US,de", ",", -1); */
	config->sandbox = TRUE;           /* web processes in bubblewrap (GTK4: always) */

	/* Empty UA = engine default (the useragent module can override per-site). */
	gsurf_settings_set_user_agent(s, "");

	/* ===== Web engine defaults (privacy-leaning) ===== */
	s->javascript = TRUE;
	s->images = TRUE;
	s->webgl = FALSE;                 /* fingerprinting / GPU surface */
	s->webaudio = TRUE;
	s->media = TRUE;
	s->media_stream = FALSE;          /* camera/mic off until trusted */
	s->webrtc = FALSE;                /* avoid local-IP leakage */
	s->plugins = FALSE;
	s->smooth_scrolling = TRUE;
	s->caret_browsing = FALSE;
	s->dns_prefetch = FALSE;
	s->hyperlink_auditing = FALSE;    /* drop <a ping> beacons */
	s->site_quirks = TRUE;
	s->developer_extras = FALSE;      /* inspector module flips on demand */
	s->js_can_open_windows = FALSE;
	s->js_can_access_clipboard = FALSE;
	s->default_font_size = 16;
	s->default_monospace_font_size = 13;
	gsurf_settings_set_default_charset(s, "UTF-8");

	/* ===== TLS / storage / network ===== */
	config->tls_strict = TRUE;

	g_free(config->cache_dir);
	config->cache_dir = g_build_filename(g_get_user_cache_dir(), "gsurf", NULL);
	g_free(config->data_dir);
	config->data_dir = g_build_filename(g_get_user_data_dir(), "gsurf", NULL);
	g_free(config->cookie_jar);
	config->cookie_jar = g_build_filename(g_get_user_data_dir(), "gsurf", "cookies.sqlite", NULL);
	config->enable_disk_cache = TRUE;

	g_free(config->proxy_mode);
	config->proxy_mode = g_strdup("default");      /* default | none | custom */
	g_free(config->proxy_uri);
	config->proxy_uri = g_strdup("");
	config->do_not_track = FALSE;                  /* DNT header, via the hardening module */

	/* ===== Control socket (gsurfctl, docs/control.org) ===== */
	config->control_enabled = TRUE;
	g_free(config->control_name);
	config->control_name = NULL;                   /* e.g. g_strdup("main"): gsurfctl -i main */

	/* ===== External editor (edit-in-editor, docs/edit-in-editor.org) ===== */
	g_free(config->editor_command);
	config->editor_command = NULL;                 /* $VISUAL, then $EDITOR; e.g. g_strdup("emacsclient -c") */
	g_free(config->editor_terminal);
	config->editor_terminal = NULL;                /* $TERMINAL -e, else gst -e, foot, ...; e.g. g_strdup("gst -e") */

	/* ===== Per-site settings (`sites:`, docs/site-settings.org) =====
	 * A host or "*.domain" (the domain and its subdomains); the most
	 * specific pattern wins per key; NULL removes one. The user's choices
	 * (M-x site-settings, gsurfctl site) beat these, these beat the
	 * uri_params / useragent / media / dark_mode rules. */
	/* gsurf_config_set_site(config, "*.example.org", "javascript", "false"); */
	/* gsurf_config_set_site(config, "*.example.org", "zoom", "1.25"); */
	/* gsurf_config_set_site(config, "news.example.com", "dark_mode", "on"); */
	/* gsurf_config_set_site(config, "video.example.net", "autoplay", "deny"); */

	/* ===== 3D (--lrg=3d, docs/lrg-3d.org) ===== */
	g_free(config->lrg_arrangement);
	config->lrg_arrangement = g_strdup("carousel"); /* grid, free, single-panel, stack */
	g_free(config->lrg_environment);
	config->lrg_environment = g_strdup("studio");   /* sky, workshop, cockpit, void */
	config->lrg_background_fps = 4.0;
	config->lrg_history_depth = 8;
	config->lrg_reading_single_tab = TRUE;

	/* ===== Window ===== */
	g_free(config->window_title);
	config->window_title = g_strdup("gsurf");
	config->window_width = 1280;
	config->window_height = 800;

	/* ===== Core keybinds (vim letters come from the `modal` module) ===== */
	gsurf_config_set_keybind(config, "Ctrl+r",       GSURF_ACTION_RELOAD);
	gsurf_config_set_keybind(config, "Ctrl+Shift+r", GSURF_ACTION_RELOAD_NOCACHE);
	gsurf_config_set_keybind(config, "Escape",       GSURF_ACTION_STOP);
	gsurf_config_set_keybind(config, "Alt+Left",     GSURF_ACTION_BACK);
	gsurf_config_set_keybind(config, "Alt+Right",    GSURF_ACTION_FORWARD);
	gsurf_config_set_keybind(config, "Ctrl+plus",    GSURF_ACTION_ZOOM_IN);
	gsurf_config_set_keybind(config, "Ctrl+minus",   GSURF_ACTION_ZOOM_OUT);
	gsurf_config_set_keybind(config, "Ctrl+0",       GSURF_ACTION_ZOOM_RESET);
	gsurf_config_set_keybind(config, "F11",          GSURF_ACTION_TOGGLE_FULLSCREEN);
	gsurf_config_set_keybind(config, "Ctrl+q",       GSURF_ACTION_QUIT);
	gsurf_config_set_keybind(config, "?",            GSURF_ACTION_SHOW_KEYBINDS);
	/* Since 0.9.0: keys bound to commands, in every keymap profile unless
	 * the profile binds the chord first (emacs: C-h is help). */
	gsurf_config_set_keybind_command(config, "F1",           "describe-bindings");
	gsurf_config_set_keybind_command(config, "Ctrl+h",       "history");
	gsurf_config_set_keybind_command(config, "Ctrl+Shift+y", "downloads");
	gsurf_config_set_keybind_command(config, "Ctrl+Alt+m",   "tab-mute-toggle");
	gsurf_config_set_keybind_command(config, "Ctrl+Alt+r",   "reader-toggle");
	gsurf_config_set_keybind_command(config, "Ctrl+u",       "view-source");
	/* Since 0.10.0: media keys while gsurf has the focus (mpris module) */
	gsurf_config_set_keybind_command(config, "XF86AudioPlay",  "media-play-pause");
	gsurf_config_set_keybind_command(config, "XF86AudioPause", "media-play-pause");
	gsurf_config_set_keybind_command(config, "XF86AudioNext",  "media-next");
	gsurf_config_set_keybind_command(config, "XF86AudioPrev",  "media-previous");
	gsurf_config_set_keybind_command(config, "XF86AudioStop",  "media-stop");

	/* --lrg=3d (docs/lrg-3d.org); elsewhere these keys reach the page */
	gsurf_config_set_keybind(config, "Alt+Shift+a",         GSURF_ACTION_LRG_CYCLE_ARRANGEMENT);
	gsurf_config_set_keybind(config, "Alt+Shift+e",         GSURF_ACTION_LRG_CYCLE_ENVIRONMENT);
	gsurf_config_set_keybind(config, "Alt+Shift+r",         GSURF_ACTION_LRG_READING);
	gsurf_config_set_keybind(config, "Alt+Shift+h",         GSURF_ACTION_LRG_HISTORY);
	gsurf_config_set_keybind(config, "Alt+Shift+f",         GSURF_ACTION_LRG_FOCUS);
	gsurf_config_set_keybind(config, "Alt+Shift+p",         GSURF_ACTION_LRG_PIN);
	gsurf_config_set_keybind(config, "Alt+Shift+u",         GSURF_ACTION_LRG_UNPIN_ALL);
	gsurf_config_set_keybind(config, "Alt+Shift+c",         GSURF_ACTION_LRG_CAMERA_RESET);
	gsurf_config_set_keybind(config, "Alt+Shift+o",         GSURF_ACTION_LRG_OVERVIEW);
	gsurf_config_set_keybind(config, "Alt+Shift+Left",      GSURF_ACTION_LRG_ORBIT_LEFT);
	gsurf_config_set_keybind(config, "Alt+Shift+Right",     GSURF_ACTION_LRG_ORBIT_RIGHT);
	gsurf_config_set_keybind(config, "Alt+Shift+Up",        GSURF_ACTION_LRG_ORBIT_UP);
	gsurf_config_set_keybind(config, "Alt+Shift+Down",      GSURF_ACTION_LRG_ORBIT_DOWN);
	gsurf_config_set_keybind(config, "Alt+Shift+z",         GSURF_ACTION_LRG_ZOOM_IN);
	gsurf_config_set_keybind(config, "Alt+Shift+x",         GSURF_ACTION_LRG_ZOOM_OUT);

	/* ===== Mousebinds ===== */
	gsurf_config_set_mousebind(config, "Button8",      GSURF_ACTION_BACK);
	gsurf_config_set_mousebind(config, "Button9",      GSURF_ACTION_FORWARD);
	gsurf_config_set_mousebind(config, "Button2",      GSURF_ACTION_OPEN_NEW_VIEW_BACKGROUND);
	gsurf_config_set_mousebind(config, "Ctrl+Button1", GSURF_ACTION_OPEN_NEW_VIEW_BACKGROUND);
	gsurf_config_set_mousebind(config, "Ctrl+Button4", GSURF_ACTION_ZOOM_IN);
	gsurf_config_set_mousebind(config, "Ctrl+Button5", GSURF_ACTION_ZOOM_OUT);

	/* ===== Modules ===== (typed structs; see sensible_modules()) */
	sensible_modules(&config->modules);

	return TRUE;
}
