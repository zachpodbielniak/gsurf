/*
 * gsurf-config.c - YAML-backed configuration
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "config/gsurf-config.h"
#include "config/gsurf-config-field-private.h"
#include "config/gsurf-module-configs-private.h"
#include "core/gsurf-site-settings.h"
#include "util/gsurf-glib-compat-private.h"
#include "util/gsurf-keys.h"
#include "util/gsurf-runtime-dir.h"

#include <yaml-glib.h>
#include <stdio.h>
#include <string.h>

G_DEFINE_TYPE(GsurfConfig, gsurf_config, G_TYPE_OBJECT)

static GsurfConfig *default_config = NULL;

enum {
	SIGNAL_RELOADED,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

/* Expand a leading "~/" to the user's home directory and make a relative
 * path absolute against the launch directory. */
static gchar *
expand_config_path(const gchar *path)
{
	return gsurf_resolve_path(path);
}

/*
 * The typed scalars of the core sections. Only a value that reads as one
 * changes @out: anything else is reported and leaves the default. (yaml-glib
 * alone answers FALSE or 0 for what it does not recognise, so `tls: {strict:
 * 1}` used to turn certificate checks off, and `16px` was a font size of 0.)
 */
static YamlNode *
section_node(YamlMapping *map, const gchar *section, const gchar *key, gchar **where)
{
	if (!yaml_mapping_has_member(map, key))
		return NULL;
	*where = section != NULL ? g_strconcat(section, ".", key, NULL) : g_strdup(key);
	return yaml_mapping_get_member(map, key);
}

static void
load_bool(YamlMapping *map, const gchar *section, const gchar *key, gboolean *out)
{
	g_autofree gchar *where = NULL;
	YamlNode *node = section_node(map, section, key, &where);

	if (node != NULL)
		gsurf_config_node_bool(node, where, out);
}

static gboolean
load_int(YamlMapping *map, const gchar *section, const gchar *key, gint *out)
{
	g_autofree gchar *where = NULL;
	YamlNode *node = section_node(map, section, key, &where);

	return node != NULL && gsurf_config_node_int(node, where, out);
}

static gboolean
load_double(YamlMapping *map, const gchar *section, const gchar *key, gdouble *out)
{
	g_autofree gchar *where = NULL;
	YamlNode *node = section_node(map, section, key, &where);

	return node != NULL && gsurf_config_node_double(node, where, out);
}

static void
load_font_size(YamlMapping *map, const gchar *key, guint *out)
{
	gint size = 0;

	if (!load_int(map, "webkit", key, &size))
		return;
	if (size >= 1 && size <= 1000)
		*out = (guint)size;
	else
		g_warning("gsurf: config: webkit.%s must be 1 to 1000 pixels; keeping %u", key, *out);
}

static void
parse_webkit_settings(GsurfSettings *s, YamlMapping *w)
{
	load_bool(w, "webkit", "javascript", &s->javascript);
	load_bool(w, "webkit", "images", &s->images);
	load_bool(w, "webkit", "webgl", &s->webgl);
	load_bool(w, "webkit", "webaudio", &s->webaudio);
	load_bool(w, "webkit", "media", &s->media);
	load_bool(w, "webkit", "media_stream", &s->media_stream);
	load_bool(w, "webkit", "webrtc", &s->webrtc);
	load_bool(w, "webkit", "plugins", &s->plugins);
	load_bool(w, "webkit", "smooth_scrolling", &s->smooth_scrolling);
	load_bool(w, "webkit", "caret_browsing", &s->caret_browsing);
	load_bool(w, "webkit", "dns_prefetch", &s->dns_prefetch);
	load_bool(w, "webkit", "hyperlink_auditing", &s->hyperlink_auditing);
	load_bool(w, "webkit", "site_quirks", &s->site_quirks);
	load_bool(w, "webkit", "developer_extras", &s->developer_extras);
	load_bool(w, "webkit", "javascript_can_open_windows", &s->js_can_open_windows);
	load_bool(w, "webkit", "javascript_can_access_clipboard", &s->js_can_access_clipboard);
	load_font_size(w, "default_font_size", &s->default_font_size);
	load_font_size(w, "default_monospace_font_size", &s->default_monospace_font_size);
	if (yaml_mapping_has_member(w, "default_charset"))
		gsurf_settings_set_default_charset(s, yaml_mapping_get_string_member(w, "default_charset"));
}

/* Whether a binding's action string unbinds it: "none" or empty. */
static gboolean
binding_is_unbind(const gchar *action_str)
{
	return *action_str == '\0' || g_ascii_strcasecmp(action_str, "none") == 0;
}

static void
parse_keybinds(GsurfConfig *self, YamlMapping *kb)
{
	GList *keys, *l;

	keys = yaml_mapping_get_members(kb);
	for (l = keys; l != NULL; l = l->next) {
		const gchar *keystr = l->data;
		const gchar *action_str = yaml_mapping_get_string_member(kb, keystr);
		GsurfAction action;

		if (action_str == NULL)
			continue;

		/* "none" (or "") removes a binding an earlier layer made (the
		 * built-in defaults); any other unknown name is ignored. */
		if (binding_is_unbind(action_str)) {
			gsurf_config_set_keybind(self, keystr, GSURF_ACTION_NONE);
			continue;
		}
		/* An action's name binds the action; anything else is a
		 * command line, run when the key is pressed (a command a module
		 * registers later included; an unknown one is reported then). */
		action = gsurf_action_from_string(action_str);
		if (action == GSURF_ACTION_NONE)
			gsurf_config_set_keybind_command(self, keystr, action_str);
		else
			gsurf_config_set_keybind(self, keystr, action);
	}
	g_list_free(keys);
}

/* keymap: {profile, which_key_delay, profiles} */
static void
parse_keymap(GsurfConfig *self, YamlMapping *m)
{
	static const gchar *const known[] = { "profile", "which_key_delay", "profiles", NULL };
	gint delay = 0;
	guint i;

	for (i = 0; i < yaml_mapping_get_size(m); i++)
		if (!g_strv_contains(known, yaml_mapping_get_key(m, i)))
			g_warning("keymap: unknown option '%s' (ignored)", yaml_mapping_get_key(m, i));
	if (yaml_mapping_has_member(m, "profile")) {
		const gchar *profile = yaml_mapping_get_string_member(m, "profile");

		g_free(self->keymap_profile);
		self->keymap_profile = (profile != NULL && *profile != '\0') ? g_strdup(profile) : NULL;
	}
	if (load_int(m, "keymap", "which_key_delay", &delay)) {
		if (delay < -1 || delay > 60000)
			g_warning("keymap.which_key_delay must be -1 to 60000 ms; keeping %d",
				self->which_key_delay);
		else
			self->which_key_delay = delay;
	}
	if (yaml_mapping_has_member(m, "profiles")) {
		YamlNode *node = yaml_mapping_get_member(m, "profiles");

		if (node != NULL && !yaml_node_is_null(node))
			g_ptr_array_add(self->keymap_profile_nodes, yaml_node_ref(node));
	}
}

static void
parse_mousebinds(GsurfConfig *self, YamlMapping *mb)
{
	GList *keys = yaml_mapping_get_members(mb), *l;

	for (l = keys; l != NULL; l = l->next) {
		const gchar *keystr = l->data;
		const gchar *action_str = yaml_mapping_get_string_member(mb, keystr);
		GsurfAction action;

		if (action_str == NULL)
			continue;
		/* "none" (or "") removes a default ("Ctrl+Button4": none turns
		 * Ctrl+wheel zoom off). */
		if (binding_is_unbind(action_str)) {
			gsurf_config_set_mousebind(self, keystr, GSURF_ACTION_NONE);
			continue;
		}
		/* As for keys: an action, else a command line. */
		action = gsurf_action_from_string(action_str);
		if (action == GSURF_ACTION_NONE)
			gsurf_config_set_mousebind_command(self, keystr, action_str);
		else
			gsurf_config_set_mousebind(self, keystr, action);
	}
	g_list_free(keys);
}

/* browser.languages (and, since 0.9.0, browser.spell_languages, @key):
 * a list ("[en-US, de]") or one string ("en-US, de") into *@out; an empty
 * list goes back to the default (NULL). The tags are checked when they
 * are applied (gsurf_languages_resolve(),
 * gsurf_languages_to_dictionaries()). */
static void
parse_language_list(YamlMapping *browser, const gchar *key, gchar ***out)
{
	YamlNode *node = yaml_mapping_get_member(browser, key);
	g_autoptr(GPtrArray) list = g_ptr_array_new_with_free_func(g_free);
	guint i;

	if (node == NULL)
		return;
	if (yaml_node_get_node_type(node) == YAML_NODE_SEQUENCE) {
		YamlSequence *seq = yaml_mapping_get_sequence_member(browser, key);

		for (i = 0; seq != NULL && i < yaml_sequence_get_length(seq); i++) {
			YamlNode *item = yaml_sequence_get_element(seq, i);

			if (item != NULL && yaml_node_get_node_type(item) == YAML_NODE_SCALAR &&
			    yaml_node_get_string(item) != NULL)
				g_ptr_array_add(list, g_strstrip(g_strdup(yaml_node_get_string(item))));
		}
	} else if (yaml_node_get_node_type(node) == YAML_NODE_SCALAR &&
	           yaml_node_get_string(node) != NULL) {
		g_auto(GStrv) parts = g_strsplit(yaml_node_get_string(node), ",", -1);

		for (i = 0; parts[i] != NULL; i++) {
			g_strstrip(parts[i]);
			if (*parts[i] != '\0')
				g_ptr_array_add(list, g_strdup(parts[i]));
		}
	} else {
		g_warning("gsurf: browser.%s must be a list of language tags", key);
		return;
	}
	g_clear_pointer(out, g_strfreev);
	if (list->len == 0)
		return;
	g_ptr_array_add(list, NULL);
	*out = (gchar **)g_ptr_array_free(g_steal_pointer(&list), FALSE);
}

/*
 * parse_sites:
 * @self: the config
 * @sites: the `sites:` mapping
 *
 * Each `<pattern>: { key: value, ... }` goes through
 * gsurf_config_set_site(), which reports what it cannot use. A key set
 * to null (`javascript: ~`) removes an earlier document's value.
 */
static void
parse_sites(GsurfConfig *self, YamlMapping *sites)
{
	guint i, n = yaml_mapping_get_size(sites);

	for (i = 0; i < n; i++) {
		const gchar *pattern = yaml_mapping_get_key(sites, i);
		YamlNode *node = yaml_mapping_get_value(sites, i);
		YamlMapping *keys;
		guint k, nk;

		if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
			g_warning("gsurf: config: sites.%s: expected a mapping of settings; ignored",
				pattern != NULL ? pattern : "");
			continue;
		}
		keys = yaml_node_get_mapping(node);
		nk = yaml_mapping_get_size(keys);
		for (k = 0; k < nk; k++) {
			YamlNode *value = yaml_mapping_get_value(keys, k);
			const gchar *text = NULL;

			if (value != NULL && yaml_node_get_node_type(value) == YAML_NODE_SCALAR)
				text = yaml_node_get_scalar(value);
			else if (value != NULL && yaml_node_get_node_type(value) != YAML_NODE_NULL) {
				g_warning("gsurf: config: sites.%s.%s: expected a single value; ignored",
					pattern, yaml_mapping_get_key(keys, k));
				continue;
			}
			gsurf_config_set_site(self, pattern, yaml_mapping_get_key(keys, k), text);
		}
	}
}

gboolean
gsurf_config_set_site(GsurfConfig *self, const gchar *pattern, const gchar *key,
                      const gchar *value)
{
	g_autofree gchar *site = NULL;
	g_autofree gchar *normalized = NULL;
	g_autoptr(GError) error = NULL;
	GHashTable *keys;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), FALSE);

	/* 1. The pattern and the key. */
	site = gsurf_site_settings_normalize_pattern(pattern);
	if (site == NULL) {
		g_warning("gsurf: config: sites: '%s' is not a host or *.domain; ignored",
			pattern != NULL ? pattern : "");
		return FALSE;
	}
	if (!gsurf_site_settings_key_is_valid(key)) {
		g_warning("gsurf: config: sites.%s: unknown setting '%s'; ignored", site,
			key != NULL ? key : "");
		return FALSE;
	}

	/* 2. NULL (or YAML null) removes. */
	keys = g_hash_table_lookup(self->sites, site);
	if (value == NULL || *value == '\0') {
		if (keys != NULL) {
			g_hash_table_remove(keys, key);
			if (g_hash_table_size(keys) == 0)
				g_hash_table_remove(self->sites, site);
		}
		return TRUE;
	}

	/* 3. A usable value. */
	normalized = gsurf_site_settings_normalize_value(key, value, &error);
	if (normalized == NULL) {
		g_warning("gsurf: config: sites.%s: %s; ignored", site, error->message);
		return FALSE;
	}
	if (keys == NULL) {
		keys = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
		g_hash_table_replace(self->sites, g_strdup(site), keys);
	}
	g_hash_table_replace(keys, g_strdup(key), g_steal_pointer(&normalized));
	return TRUE;
}

static void
parse_root(GsurfConfig *self, YamlMapping *root)
{
	YamlMapping *m;
	gdouble number = 0.0;
	gint whole = 0;
	gboolean ignore_yaml = FALSE;

	/* ignore_yaml: true -> skip this document entirely, keeping whatever is
	 * already set (built-in defaults / previously-loaded config). Equivalent
	 * to passing --no-yaml-config. Mirrors gst's behavior. */
	load_bool(root, NULL, "ignore_yaml", &ignore_yaml);
	if (ignore_yaml)
		return;

	/* browser: */
	m = yaml_mapping_get_mapping_member(root, "browser");
	if (m != NULL) {
		/* `~` or "" means no page: about:blank, never a NULL URI (which
		 * reached load_uri_rewritten() and every URI handler at start). */
		if (yaml_mapping_has_member(m, "homepage")) {
			const gchar *v = yaml_mapping_get_string_member(m, "homepage");

			g_free(self->homepage);
			self->homepage = g_strdup(v != NULL && *v != '\0' ? v : "about:blank");
		}
		if (yaml_mapping_has_member(m, "new_view_uri")) {
			const gchar *v = yaml_mapping_get_string_member(m, "new_view_uri");

			g_free(self->new_view_uri);
			self->new_view_uri = g_strdup(v != NULL && *v != '\0' ? v : "about:blank");
		}
		if (load_double(m, "browser", "default_zoom", &number)) {
			if (number > 0.0 && number <= 100.0)
				self->default_zoom = number;
			else
				g_warning("gsurf: config: browser.default_zoom must be more than 0 "
					"(1.0 is 100%%) and at most 100; keeping %g", self->default_zoom);
		}
		load_bool(m, "browser", "remember_zoom", &self->remember_zoom);
		load_bool(m, "browser", "smooth_scroll", &self->smooth_scroll);
		load_bool(m, "browser", "fullscreen_on_start", &self->fullscreen_on_start);
		if (yaml_mapping_has_member(m, "languages"))
			parse_language_list(m, "languages", &self->languages);
		/* Spell checking (since 0.9.0). */
		load_bool(m, "browser", "spell_check", &self->spell_check);
		if (yaml_mapping_has_member(m, "spell_languages"))
			parse_language_list(m, "spell_languages", &self->spell_languages);
		/* The web-process sandbox (since 0.10.0). */
		load_bool(m, "browser", "sandbox", &self->sandbox);
	}

	/* user_agent: (top level) */
	if (yaml_mapping_has_member(root, "user_agent")) {
		g_free(self->user_agent);
		self->user_agent = g_strdup(yaml_mapping_get_string_member(root, "user_agent"));
		gsurf_settings_set_user_agent(self->settings, self->user_agent);
	}

	/* webkit: */
	m = yaml_mapping_get_mapping_member(root, "webkit");
	if (m != NULL)
		parse_webkit_settings(self->settings, m);

	/* window: */
	m = yaml_mapping_get_mapping_member(root, "window");
	if (m != NULL) {
		if (yaml_mapping_has_member(m, "title")) {
			g_free(self->window_title);
			self->window_title = g_strdup(yaml_mapping_get_string_member(m, "title"));
		}
		if (yaml_mapping_has_member(m, "geometry")) {
			const gchar *geo = yaml_mapping_get_string_member(m, "geometry");
			gint w = 0, h = 0;
			if (geo != NULL && sscanf(geo, "%dx%d", &w, &h) == 2 && w > 0 && h > 0) {
				self->window_width = w;
				self->window_height = h;
			}
		}
	}

	/* keybinds: */
	m = yaml_mapping_get_mapping_member(root, "keybinds");
	if (m != NULL)
		parse_keybinds(self, m);

	/* mousebinds: */
	m = yaml_mapping_get_mapping_member(root, "mousebinds");
	if (m != NULL)
		parse_mousebinds(self, m);

	/* keymap: (since 0.7.0; docs/keymap.org). The profiles stay YAML for
	 * the keymap manager: each document's in load order, so a later one
	 * overrides an earlier one binding by binding. */
	m = yaml_mapping_get_mapping_member(root, "keymap");
	if (m != NULL)
		parse_keymap(self, m);

	/* storage: */
	m = yaml_mapping_get_mapping_member(root, "storage");
	if (m != NULL) {
		if (yaml_mapping_has_member(m, "cookie_jar")) {
			g_free(self->cookie_jar);
			self->cookie_jar = expand_config_path(yaml_mapping_get_string_member(m, "cookie_jar"));
		}
		if (yaml_mapping_has_member(m, "data_dir")) {
			g_free(self->data_dir);
			self->data_dir = expand_config_path(yaml_mapping_get_string_member(m, "data_dir"));
		}
		if (yaml_mapping_has_member(m, "cache_dir")) {
			g_free(self->cache_dir);
			self->cache_dir = expand_config_path(yaml_mapping_get_string_member(m, "cache_dir"));
		}
		load_bool(m, "storage", "enable_disk_cache", &self->enable_disk_cache);
	}

	/* network: */
	m = yaml_mapping_get_mapping_member(root, "network");
	if (m != NULL) {
		YamlMapping *proxy = yaml_mapping_get_mapping_member(m, "proxy");
		if (proxy != NULL) {
			if (yaml_mapping_has_member(proxy, "mode")) {
				g_free(self->proxy_mode);
				self->proxy_mode = g_strdup(yaml_mapping_get_string_member(proxy, "mode"));
			}
			if (yaml_mapping_has_member(proxy, "uri")) {
				g_free(self->proxy_uri);
				self->proxy_uri = g_strdup(yaml_mapping_get_string_member(proxy, "uri"));
			}
		}
		load_bool(m, "network", "do_not_track", &self->do_not_track);
	}

	/* tls: */
	m = yaml_mapping_get_mapping_member(root, "tls");
	if (m != NULL)
		load_bool(m, "tls", "strict", &self->tls_strict);

	/* control: (the control socket, docs/control.org) */
	m = yaml_mapping_get_mapping_member(root, "control");
	if (m != NULL) {
		load_bool(m, "control", "enabled", &self->control_enabled);
		if (yaml_mapping_has_member(m, "name")) {
			const gchar *name = yaml_mapping_get_string_member(m, "name");

			g_free(self->control_name);
			self->control_name = (name != NULL && *name != '\0') ? g_strdup(name) : NULL;
		}
	}

	/* lrg: (the --lrg=3d scene, docs/lrg-3d.org) */
	m = yaml_mapping_get_mapping_member(root, "lrg");
	if (m != NULL) {
		if (yaml_mapping_has_member(m, "arrangement")) {
			const gchar *v = yaml_mapping_get_string_member(m, "arrangement");

			g_free(self->lrg_arrangement);
			self->lrg_arrangement = (v != NULL && *v != '\0') ? g_strdup(v) : NULL;
		}
		if (yaml_mapping_has_member(m, "environment")) {
			const gchar *v = yaml_mapping_get_string_member(m, "environment");

			g_free(self->lrg_environment);
			self->lrg_environment = (v != NULL && *v != '\0') ? g_strdup(v) : NULL;
		}
		if (load_double(m, "lrg", "background-fps", &number))
			self->lrg_background_fps = CLAMP(number, 0.2, 60.0);
		if (load_int(m, "lrg", "history-depth", &whole))
			self->lrg_history_depth = CLAMP(whole, 1, 32);
		load_bool(m, "lrg", "reading-single-tab", &self->lrg_reading_single_tab);
	}

	/* editor: the external editor of edit-in-editor (since 0.10.0,
	 * docs/edit-in-editor.org); an empty value goes back to the
	 * environment ($VISUAL / $EDITOR, $TERMINAL). */
	m = yaml_mapping_get_mapping_member(root, "editor");
	if (m != NULL) {
		if (yaml_mapping_has_member(m, "command")) {
			const gchar *v = yaml_mapping_get_string_member(m, "command");

			g_free(self->editor_command);
			self->editor_command = (v != NULL && *v != '\0') ? g_strdup(v) : NULL;
		}
		if (yaml_mapping_has_member(m, "terminal")) {
			const gchar *v = yaml_mapping_get_string_member(m, "terminal");

			g_free(self->editor_terminal);
			self->editor_terminal = (v != NULL && *v != '\0') ? g_strdup(v) : NULL;
		}
	}

	/* sites: per-site settings (since 0.11.0, docs/site-settings.org);
	 * each pattern's keys merge over what earlier documents set. */
	m = yaml_mapping_get_mapping_member(root, "sites");
	if (m != NULL)
		parse_sites(self, m);

	/* modules: each built-in module's section overlays its typed struct
	 * (only the keys this document sets change). The raw mapping is
	 * retained for modules gsurf does not ship. */
	m = yaml_mapping_get_mapping_member(root, "modules");
	if (m != NULL) {
		gsurf_module_configs_load(&self->modules, m);
		g_clear_pointer(&self->modules_mapping, yaml_mapping_unref);
		self->modules_mapping = yaml_mapping_ref(m);
	}
}

static gboolean
load_document(GsurfConfig *self, YamlDocument *doc, GError **error)
{
	YamlNode *root;
	YamlMapping *map;

	root = yaml_document_get_root(doc);
	if (root == NULL || yaml_node_get_node_type(root) != YAML_NODE_MAPPING) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"config root is not a mapping");
		return FALSE;
	}

	map = yaml_node_get_mapping(root);
	parse_root(self, map);
	return TRUE;
}

gboolean
gsurf_config_load_from_file(GsurfConfig *self, const gchar *path, GError **error)
{
	g_autoptr(YamlParser) parser = NULL;
	YamlDocument *doc;
	gboolean ok;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(path != NULL, FALSE);

	parser = yaml_parser_new();
	if (!yaml_parser_load_from_file(parser, path, error))
		return FALSE;

	doc = yaml_parser_get_document(parser, 0);
	/* empty, or comments only: a config that sets nothing */
	if (doc == NULL)
		return TRUE;

	ok = load_document(self, doc, error);
	if (ok) {
		g_free(self->config_path);
		self->config_path = g_strdup(path);
	}
	return ok;
}

gboolean
gsurf_config_load_from_data(GsurfConfig *self, const gchar *data, gssize length, GError **error)
{
	g_autoptr(YamlParser) parser = NULL;
	YamlDocument *doc;
	gboolean ok;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), FALSE);
	g_return_val_if_fail(data != NULL, FALSE);

	if (length < 0)
		length = (gssize)strlen(data);

	parser = yaml_parser_new();
	if (!yaml_parser_load_from_data(parser, data, length, error))
		return FALSE;

	doc = yaml_parser_get_document(parser, 0);
	/* empty, or comments only: a config that sets nothing */
	if (doc == NULL)
		return TRUE;

	ok = load_document(self, doc, error);
	return ok;
}

gchar *
gsurf_config_find_default_path(void)
{
	const gchar *xdg = g_get_user_config_dir();
	gchar *path;

	path = g_build_filename(xdg, "gsurf", "config.yaml", NULL);
	if (g_file_test(path, G_FILE_TEST_EXISTS))
		return path;
	g_free(path);

	path = g_build_filename(GSURF_SYSCONFDIR, "gsurf", "config.yaml", NULL);
	if (g_file_test(path, G_FILE_TEST_EXISTS))
		return path;
	g_free(path);

	return NULL;
}

GsurfAction
gsurf_config_get_keybind_action(GsurfConfig *self, const gchar *keystring)
{
	g_autofree gchar *norm = NULL;
	gpointer val;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), GSURF_ACTION_NONE);

	if (keystring == NULL)
		return GSURF_ACTION_NONE;

	norm = gsurf_keys_normalize(keystring);
	if (norm == NULL)
		return GSURF_ACTION_NONE;

	val = g_hash_table_lookup(self->keybinds, norm);
	return val != NULL ? (GsurfAction)GPOINTER_TO_UINT(val) : GSURF_ACTION_NONE;
}

GsurfAction
gsurf_config_get_mousebind_action(GsurfConfig *self, const gchar *binding)
{
	gpointer val;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), GSURF_ACTION_NONE);
	if (binding == NULL)
		return GSURF_ACTION_NONE;
	val = g_hash_table_lookup(self->mousebinds, binding);
	return val != NULL ? (GsurfAction)GPOINTER_TO_UINT(val) : GSURF_ACTION_NONE;
}

void
gsurf_config_set_keybind(GsurfConfig *self, const gchar *keystring, GsurfAction action)
{
	gchar *norm;

	g_return_if_fail(GSURF_IS_CONFIG(self));
	if (keystring == NULL)
		return;

	norm = gsurf_keys_normalize(keystring);
	if (norm == NULL)
		return;

	/* One binding per key: an action replaces a command there. */
	g_hash_table_remove(self->keybind_commands, norm);
	if (action == GSURF_ACTION_NONE) {
		g_hash_table_remove(self->keybinds, norm);
		g_free(norm);
	} else {
		g_hash_table_replace(self->keybinds, norm, GUINT_TO_POINTER(action));
	}
}

void
gsurf_config_set_mousebind(GsurfConfig *self, const gchar *binding, GsurfAction action)
{
	gchar *norm;

	g_return_if_fail(GSURF_IS_CONFIG(self));
	if (binding == NULL)
		return;

	norm = gsurf_keys_normalize(binding);
	if (norm == NULL)
		return;

	g_hash_table_remove(self->mousebind_commands, norm);
	if (action == GSURF_ACTION_NONE) {
		g_hash_table_remove(self->mousebinds, norm);
		g_free(norm);
	} else {
		g_hash_table_replace(self->mousebinds, norm, GUINT_TO_POINTER(action));
	}
}

/* Bind (or, with NULL/"", unbind) @binding to a command line in
 * @commands, dropping an action bound to it in @actions. */
static void
set_binding_command(GHashTable *actions, GHashTable *commands, const gchar *binding,
                    const gchar *command)
{
	gchar *norm;

	if (binding == NULL)
		return;
	norm = gsurf_keys_normalize(binding);
	if (norm == NULL)
		return;
	g_hash_table_remove(actions, norm);
	if (command == NULL || *command == '\0') {
		g_hash_table_remove(commands, norm);
		g_free(norm);
		return;
	}
	g_hash_table_replace(commands, norm, g_strstrip(g_strdup(command)));
}

void
gsurf_config_set_keybind_command(GsurfConfig *self, const gchar *keystring, const gchar *command)
{
	g_return_if_fail(GSURF_IS_CONFIG(self));
	set_binding_command(self->keybinds, self->keybind_commands, keystring, command);
}

void
gsurf_config_set_mousebind_command(GsurfConfig *self, const gchar *binding, const gchar *command)
{
	g_return_if_fail(GSURF_IS_CONFIG(self));
	set_binding_command(self->mousebinds, self->mousebind_commands, binding, command);
}

/* The command line @binding is bound to in @commands, or NULL. */
static const gchar *
get_binding_command(GHashTable *commands, const gchar *binding)
{
	g_autofree gchar *norm = NULL;

	if (binding == NULL)
		return NULL;
	norm = gsurf_keys_normalize(binding);
	return norm != NULL ? g_hash_table_lookup(commands, norm) : NULL;
}

const gchar *
gsurf_config_get_keybind_command(GsurfConfig *self, const gchar *keystring)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);
	return get_binding_command(self->keybind_commands, keystring);
}

const gchar *
gsurf_config_get_mousebind_command(GsurfConfig *self, const gchar *binding)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);
	return get_binding_command(self->mousebind_commands, binding);
}

GHashTable *
gsurf_config_list_keybind_commands(GsurfConfig *self)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);
	return g_hash_table_ref(self->keybind_commands);
}

void
gsurf_config_set_keymap_profile(GsurfConfig *self, const gchar *profile)
{
	g_return_if_fail(GSURF_IS_CONFIG(self));
	g_free(self->keymap_profile);
	self->keymap_profile = (profile != NULL && *profile != '\0') ? g_strdup(profile) : NULL;
}

GPtrArray *
gsurf_config_get_keymap_profile_nodes(GsurfConfig *self)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);
	return self->keymap_profile_nodes;
}

gpointer
gsurf_config_get_module_node(GsurfConfig *self, const gchar *module_name)
{
	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);

	if (self->modules_mapping == NULL || module_name == NULL)
		return NULL;

	return yaml_mapping_get_member((YamlMapping *)self->modules_mapping, module_name);
}

GsurfConfig *
gsurf_config_get_default(void)
{
	return default_config;
}

void
gsurf_config_set_default(GsurfConfig *config)
{
	g_set_object(&default_config, config);
}

gpointer
gsurf_config_dup_module_config(GsurfConfig *self, const gchar *module_name, gpointer overrides)
{
	const GsurfModuleConfigClass *klass = gsurf_module_configs_lookup(module_name);
	gpointer copy;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);
	if (klass == NULL)
		return NULL;
	copy = g_malloc0(klass->size);
	gsurf_config_fields_copy(klass, copy, gsurf_module_configs_get(&self->modules, module_name));
	if (overrides != NULL)
		gsurf_config_fields_load(klass, copy, overrides);
	return copy;
}

gchar **
gsurf_config_list_builtin_modules(void)
{
	const GsurfModuleConfigClass *const *classes = gsurf_module_configs_get_classes();
	GStrvBuilder *builder = g_strv_builder_new();
	guint i;

	for (i = 0; classes[i] != NULL; i++)
		g_strv_builder_add(builder, classes[i]->name);
	return g_strv_builder_unref_to_strv(builder);
}

gchar *
gsurf_config_dup_module_json(GsurfConfig *self, const gchar *module_name)
{
	const GsurfModuleConfigClass *klass = gsurf_module_configs_lookup(module_name);
	g_autoptr(JsonNode) node = NULL;
	g_autoptr(JsonGenerator) generator = NULL;

	g_return_val_if_fail(GSURF_IS_CONFIG(self), NULL);
	if (klass == NULL)
		return NULL;
	node = gsurf_config_fields_to_json(klass, gsurf_module_configs_get(&self->modules,
		module_name));
	generator = json_generator_new();
	json_generator_set_root(generator, node);
	return json_generator_to_data(generator, NULL);
}

void
gsurf_config_free_module_config(const gchar *module_name, gpointer module_config)
{
	const GsurfModuleConfigClass *klass = gsurf_module_configs_lookup(module_name);

	if (module_config == NULL)
		return;
	g_return_if_fail(klass != NULL);
	gsurf_config_fields_clear(klass, module_config);
	g_free(module_config);
}

static void
gsurf_config_finalize(GObject *object)
{
	GsurfConfig *self = GSURF_CONFIG(object);

	g_clear_pointer(&self->homepage, g_free);
	g_clear_pointer(&self->new_view_uri, g_free);
	g_clear_pointer(&self->user_agent, g_free);
	g_clear_pointer(&self->window_title, g_free);
	g_clear_pointer(&self->config_path, g_free);
	g_clear_pointer(&self->keybinds, g_hash_table_unref);
	g_clear_pointer(&self->mousebinds, g_hash_table_unref);
	g_clear_pointer(&self->keybind_commands, g_hash_table_unref);
	g_clear_pointer(&self->mousebind_commands, g_hash_table_unref);
	g_clear_pointer(&self->cookie_jar, g_free);
	g_clear_pointer(&self->data_dir, g_free);
	g_clear_pointer(&self->cache_dir, g_free);
	g_clear_pointer(&self->proxy_mode, g_free);
	g_clear_pointer(&self->proxy_uri, g_free);
	g_clear_pointer(&self->control_name, g_free);
	g_clear_pointer(&self->lrg_arrangement, g_free);
	g_clear_pointer(&self->lrg_environment, g_free);
	g_clear_pointer(&self->languages, g_strfreev);
	g_clear_pointer(&self->spell_languages, g_strfreev);
	g_clear_pointer(&self->editor_command, g_free);
	g_clear_pointer(&self->editor_terminal, g_free);
	g_clear_pointer(&self->sites, g_hash_table_unref);
	g_clear_pointer(&self->modules_mapping, yaml_mapping_unref);
	gsurf_module_configs_clear(&self->modules);
	g_clear_pointer(&self->keymap_profile, g_free);
	g_clear_pointer(&self->keymap_profile_nodes, g_ptr_array_unref);
	g_clear_object(&self->settings);

	if (default_config == self)
		default_config = NULL;

	G_OBJECT_CLASS(gsurf_config_parent_class)->finalize(object);
}

static void
gsurf_config_class_init(GsurfConfigClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gsurf_config_finalize;

	/**
	 * GsurfConfig::reloaded:
	 * @self: the #GsurfConfig
	 *
	 * Emitted by gsurf_config_reload_from() once the reloadable fields
	 * hold the newly read values, for whoever keeps state derived from
	 * them. Since: 0.7.3
	 */
	signals[SIGNAL_RELOADED] = g_signal_new("reloaded", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 0);
}

/* Replace *@dst with a copy of @src. */
static void
take_string(gchar **dst, const gchar *src)
{
	g_free(*dst);
	*dst = g_strdup(src);
}

void
gsurf_config_reload_from(GsurfConfig *self, GsurfConfig *source)
{
	g_return_if_fail(GSURF_IS_CONFIG(self));
	g_return_if_fail(GSURF_IS_CONFIG(source));

	/* 1. Pages and the engine: read whenever a view is made or settings
	 * are applied, so new values take effect from here on. */
	take_string(&self->homepage, source->homepage);
	take_string(&self->new_view_uri, source->new_view_uri);
	take_string(&self->user_agent, source->user_agent);
	self->default_zoom = source->default_zoom;
	self->smooth_scroll = source->smooth_scroll;
	self->remember_zoom = source->remember_zoom;
	g_set_object(&self->settings, source->settings);
	g_strfreev(self->languages);
	self->languages = g_strdupv(source->languages);
	self->spell_check = source->spell_check;
	g_strfreev(self->spell_languages);
	self->spell_languages = g_strdupv(source->spell_languages);
	/* Read by every edit-in-editor run (since 0.10.0). */
	take_string(&self->editor_command, source->editor_command);
	take_string(&self->editor_terminal, source->editor_terminal);
	/* Per-site settings (since 0.11.0): the store reads them on every
	 * lookup, so the new section applies from the next one. */
	g_clear_pointer(&self->sites, g_hash_table_unref);
	self->sites = g_hash_table_ref(source->sites);

	/* 2. Keys: the flat keybinds and mousebinds, and the keymap. */
	g_clear_pointer(&self->keybinds, g_hash_table_unref);
	self->keybinds = g_hash_table_ref(source->keybinds);
	g_clear_pointer(&self->mousebinds, g_hash_table_unref);
	self->mousebinds = g_hash_table_ref(source->mousebinds);
	g_clear_pointer(&self->keybind_commands, g_hash_table_unref);
	self->keybind_commands = g_hash_table_ref(source->keybind_commands);
	g_clear_pointer(&self->mousebind_commands, g_hash_table_unref);
	self->mousebind_commands = g_hash_table_ref(source->mousebind_commands);
	take_string(&self->keymap_profile, source->keymap_profile);
	self->which_key_delay = source->which_key_delay;
	g_clear_pointer(&self->keymap_profile_nodes, g_ptr_array_unref);
	self->keymap_profile_nodes = g_ptr_array_ref(source->keymap_profile_nodes);

	/* 3. Module options: the typed structs move over (@source gets fresh
	 *    defaults), and the raw mapping for modules gsurf does not ship. */
	gsurf_module_configs_clear(&self->modules);
	self->modules = source->modules;
	gsurf_module_configs_init(&source->modules);
	g_clear_pointer(&self->modules_mapping, yaml_mapping_unref);
	if (source->modules_mapping != NULL)
		self->modules_mapping = yaml_mapping_ref(source->modules_mapping);
	take_string(&self->config_path, source->config_path);

	g_signal_emit(self, signals[SIGNAL_RELOADED], 0);
}

static void
gsurf_config_init(GsurfConfig *self)
{
	self->homepage = g_strdup(GSURF_DEFAULT_HOMEPAGE);
	self->new_view_uri = g_strdup(GSURF_DEFAULT_HOMEPAGE);
	self->user_agent = NULL;
	self->window_title = g_strdup("gsurf");
	self->window_width = GSURF_DEFAULT_WIDTH;
	self->window_height = GSURF_DEFAULT_HEIGHT;
	self->default_zoom = GSURF_DEFAULT_ZOOM;
	self->remember_zoom = TRUE;
	self->spell_check = TRUE;      /* since 0.9.0 */
	self->spell_languages = NULL;  /* from browser.languages */
	self->sandbox = TRUE;          /* since 0.10.0 */
	self->editor_command = NULL;   /* since 0.10.0: $VISUAL, $EDITOR */
	self->editor_terminal = NULL;  /* $TERMINAL -e, a known terminal */
	self->sites = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)g_hash_table_unref);   /* since 0.11.0 */
	self->keymap_profile = NULL;
	self->which_key_delay = 0;
	self->keymap_profile_nodes = g_ptr_array_new_with_free_func((GDestroyNotify)yaml_node_unref);
	self->smooth_scroll = TRUE;
	self->fullscreen_on_start = FALSE;

	self->settings = gsurf_settings_new();
	self->keybinds = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->mousebinds = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	self->keybind_commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->mousebind_commands = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
	self->modules_mapping = NULL;
	gsurf_module_configs_init(&self->modules);
	self->config_path = NULL;

	self->cookie_jar = NULL;
	self->data_dir = NULL;
	self->cache_dir = NULL;
	self->enable_disk_cache = TRUE;
	self->proxy_mode = g_strdup("default");
	self->proxy_uri = NULL;
	self->do_not_track = FALSE;  /* sent only by the hardening module */
	self->tls_strict = TRUE;
	self->ephemeral = FALSE;
	self->control_enabled = TRUE;
	self->control_name = NULL;
	self->lrg_arrangement = NULL;
	self->lrg_environment = NULL;
	self->lrg_background_fps = 4.0;
	self->lrg_history_depth = 8;
	self->lrg_reading_single_tab = TRUE;
}

GsurfConfig *
gsurf_config_new(void)
{
	return g_object_new(GSURF_TYPE_CONFIG, NULL);
}
