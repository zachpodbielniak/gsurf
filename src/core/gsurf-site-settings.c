/*
 * gsurf-site-settings.c - Per-site settings: one store, three layers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The store keeps two layers of its own (session: memory only; site: the
 * user's runtime choices, mirrored to site-settings.yaml) and reads a
 * third from the configuration (`sites:`). Each layer is a table
 * pattern (gchar*) -> GHashTable key (gchar*) -> normalized value
 * (gchar*); the config layer has the same shape (GsurfConfig::sites). The
 * zoom key is special: its site layer is the #GsurfSiteZoom store, so
 * site-zoom.yaml and the GsurfSiteZoom API keep working unchanged.
 */

#include "core/gsurf-site-settings.h"

#include "config/gsurf-config.h"
#include "core/gsurf-application.h"
#include "core/gsurf-view.h"
#include "module/gsurf-module-manager.h"
#include "util/gsurf-private-file.h"
#include "window/gsurf-window.h"

#include <yaml-glib.h>
#include <gio/gio.h>
#include <glib/gstdio.h>
#include <math.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>

/* The URI the zoom store keys @host by: http://HOST/, with an IPv6
 * literal in brackets -- GUri hands hosts back without them, and
 * "http://::1/" does not parse, so such a site's level was never found. */
static gchar *
site_zoom_uri(const gchar *host)
{
	if (host != NULL && strchr(host, ':') != NULL && host[0] != '[')
		return g_strdup_printf("http://[%s]/", host);
	return g_strdup_printf("http://%s/", host);
}

/* The longest user agent and theme name accepted (sanity bounds). */
#define SITE_USER_AGENT_MAX 4096
#define SITE_THEME_MAX      64

/* ================================================================== */
/* Sources and rules                                                   */
/* ================================================================== */

G_DEFINE_ENUM_TYPE(GsurfSiteSettingSource, gsurf_site_setting_source,
	G_DEFINE_ENUM_VALUE(GSURF_SITE_SETTING_SOURCE_DEFAULT, "default"),
	G_DEFINE_ENUM_VALUE(GSURF_SITE_SETTING_SOURCE_MODULE, "module"),
	G_DEFINE_ENUM_VALUE(GSURF_SITE_SETTING_SOURCE_CONFIG, "config"),
	G_DEFINE_ENUM_VALUE(GSURF_SITE_SETTING_SOURCE_SITE, "site"),
	G_DEFINE_ENUM_VALUE(GSURF_SITE_SETTING_SOURCE_SESSION, "session"))

const gchar *
gsurf_site_setting_source_to_string(GsurfSiteSettingSource source)
{
	switch (source) {
	case GSURF_SITE_SETTING_SOURCE_MODULE:  return "module";
	case GSURF_SITE_SETTING_SOURCE_CONFIG:  return "config";
	case GSURF_SITE_SETTING_SOURCE_SITE:    return "site";
	case GSURF_SITE_SETTING_SOURCE_SESSION: return "session";
	case GSURF_SITE_SETTING_SOURCE_DEFAULT:
	default:                                return "default";
	}
}

GsurfSiteSettingsRule *
gsurf_site_settings_rule_copy(const GsurfSiteSettingsRule *rule)
{
	GsurfSiteSettingsRule *copy;

	g_return_val_if_fail(rule != NULL, NULL);
	copy = g_new0(GsurfSiteSettingsRule, 1);
	copy->pattern = g_strdup(rule->pattern);
	copy->value = g_strdup(rule->value);
	copy->source = rule->source;
	return copy;
}

void
gsurf_site_settings_rule_free(GsurfSiteSettingsRule *rule)
{
	if (rule == NULL)
		return;
	g_free(rule->pattern);
	g_free(rule->value);
	g_free(rule);
}

G_DEFINE_BOXED_TYPE(GsurfSiteSettingsRule, gsurf_site_settings_rule,
	gsurf_site_settings_rule_copy, gsurf_site_settings_rule_free)

/* ================================================================== */
/* The keys                                                            */
/* ================================================================== */

typedef enum {
	KIND_BOOL,     /* "true" / "false" */
	KIND_ENUM,     /* one of choices[] */
	KIND_ZOOM,     /* a level, "%.2f" */
	KIND_AGENT,    /* a user agent or a preset name */
	KIND_THEME     /* a reader theme name */
} KeyKind;

static const gchar *const bool_choices[] = { "true", "false", NULL };
static const gchar *const autoplay_choices[] = { "allow", "no-sound", "deny", NULL };
static const gchar *const permission_choices[] = { "allow", "deny", "ask", NULL };

/* Every key, in minibuffer order. @offset is the #GsurfSettings member
 * of an engine switch (-1 for the others); @reload marks the keys an
 * open page only sees after loading again; @fallback is the built-in
 * default when no module answers (NULL: unknown). */
#define ENGINE(field) G_STRUCT_OFFSET(GsurfSettings, field)
static const struct {
	const gchar        *key;
	KeyKind             kind;
	const gchar *const *choices;
	gboolean            reload;
	gssize              offset;
	const gchar        *fallback;
	const gchar        *description;
} site_keys[] = {
	{ "javascript",     KIND_BOOL,  bool_choices, TRUE,  ENGINE(javascript), NULL,
	  "Run the page's JavaScript" },
	{ "images",         KIND_BOOL,  bool_choices, TRUE,  ENGINE(images), NULL,
	  "Load and show images" },
	{ "webgl",          KIND_BOOL,  bool_choices, TRUE,  ENGINE(webgl), NULL,
	  "Allow WebGL" },
	{ "webaudio",       KIND_BOOL,  bool_choices, TRUE,  ENGINE(webaudio), NULL,
	  "Allow the Web Audio API" },
	{ "media_stream",   KIND_BOOL,  bool_choices, TRUE,  ENGINE(media_stream), NULL,
	  "Allow camera and microphone streams (getUserMedia)" },
	{ "webrtc",         KIND_BOOL,  bool_choices, TRUE,  ENGINE(webrtc), NULL,
	  "Allow WebRTC" },
	{ "caret_browsing", KIND_BOOL,  bool_choices, TRUE,  ENGINE(caret_browsing), NULL,
	  "Caret browsing (a text cursor in the page)" },
	{ "user_agent",     KIND_AGENT, NULL,         TRUE,  -1, NULL,
	  "The user agent (a string or a useragent preset name)" },
	{ "zoom",           KIND_ZOOM,  NULL,         FALSE, -1, NULL,
	  "The page zoom level" },
	{ "dark_mode",      KIND_BOOL,  bool_choices, FALSE, -1, "false",
	  "Dark mode (needs the dark_mode module)" },
	{ "autoplay",       KIND_ENUM,  autoplay_choices, TRUE, -1, "allow",
	  "Media autoplay: allow, no-sound or deny (needs the media module)" },
	{ "muted",          KIND_BOOL,  bool_choices, FALSE, -1, "false",
	  "Mute the tab's audio (needs the media module)" },
	{ "reader",         KIND_BOOL,  bool_choices, FALSE, -1, "false",
	  "Open the site's pages in reader mode (needs the reader module)" },
	{ "reader_theme",   KIND_THEME, NULL,         FALSE, -1, NULL,
	  "The reader mode theme for this site" },
	{ "notifications",  KIND_ENUM,  permission_choices, FALSE, -1, "deny",
	  "Web notifications: allow, deny or ask" },
	{ "geolocation",    KIND_ENUM,  permission_choices, FALSE, -1, "deny",
	  "Location requests: allow, deny or ask" },
};
#undef ENGINE

/* The index of @key in site_keys, or -1. */
static gint
key_index(const gchar *key)
{
	guint i;

	if (key == NULL)
		return -1;
	for (i = 0; i < G_N_ELEMENTS(site_keys); i++)
		if (strcmp(site_keys[i].key, key) == 0)
			return (gint)i;
	return -1;
}

const gchar *const *
gsurf_site_settings_list_keys(void)
{
	static const gchar *keys[G_N_ELEMENTS(site_keys) + 1];
	guint i;

	/* Built on first use from the table, so the two cannot disagree. */
	if (keys[0] == NULL)
		for (i = 0; i < G_N_ELEMENTS(site_keys); i++)
			keys[i] = site_keys[i].key;
	return keys;
}

gboolean
gsurf_site_settings_key_is_valid(const gchar *key)
{
	return key_index(key) >= 0;
}

const gchar *
gsurf_site_settings_key_get_description(const gchar *key)
{
	gint i = key_index(key);

	return i >= 0 ? site_keys[i].description : NULL;
}

gboolean
gsurf_site_settings_key_needs_reload(const gchar *key)
{
	gint i = key_index(key);

	return i >= 0 && site_keys[i].reload;
}

gboolean
gsurf_site_settings_key_is_boolean(const gchar *key)
{
	gint i = key_index(key);

	return i >= 0 && site_keys[i].kind == KIND_BOOL;
}

const gchar *const *
gsurf_site_settings_key_get_choices(const gchar *key)
{
	gint i = key_index(key);

	return i >= 0 ? site_keys[i].choices : NULL;
}

/* A boolean as typed: TRUE with *@out set, or FALSE. */
static gboolean
parse_bool(const gchar *text, gboolean *out)
{
	static const gchar *const yes[] = { "true", "on", "yes", "1", NULL };
	static const gchar *const no[] = { "false", "off", "no", "0", NULL };
	guint i;

	for (i = 0; yes[i] != NULL; i++)
		if (g_ascii_strcasecmp(text, yes[i]) == 0) {
			*out = TRUE;
			return TRUE;
		}
	for (i = 0; no[i] != NULL; i++)
		if (g_ascii_strcasecmp(text, no[i]) == 0) {
			*out = FALSE;
			return TRUE;
		}
	return FALSE;
}

/* Whether @text holds a control character (it would break the YAML file
 * or a request header). */
static gboolean
has_control(const gchar *text)
{
	const guchar *p;

	for (p = (const guchar *)text; *p != '\0'; p++)
		if (*p < 0x20 || *p == 0x7f)
			return TRUE;
	return FALSE;
}

gchar *
gsurf_site_settings_normalize_value(const gchar *key, const gchar *value, GError **error)
{
	gint i = key_index(key);
	g_autofree gchar *text = NULL;
	guint c;

	if (i < 0) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' is not a site setting", key != NULL ? key : "(null)");
		return NULL;
	}
	if (value == NULL || *value == '\0') {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"%s: a value is needed", key);
		return NULL;
	}
	text = g_strstrip(g_strdup(value));

	switch (site_keys[i].kind) {
	case KIND_BOOL: {
		gboolean b = FALSE;

		if (!parse_bool(text, &b)) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"%s: '%s' is not true or false (on/off)", key, value);
			return NULL;
		}
		return g_strdup(b ? "true" : "false");
	}
	case KIND_ENUM:
		for (c = 0; site_keys[i].choices[c] != NULL; c++)
			if (g_ascii_strcasecmp(text, site_keys[i].choices[c]) == 0)
				return g_strdup(site_keys[i].choices[c]);
		{
			g_autofree gchar *names = g_strjoinv(", ", (gchar **)site_keys[i].choices);

			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"%s: '%s' is not one of %s", key, value, names);
		}
		return NULL;
	case KIND_ZOOM: {
		gchar *end = NULL;
		gdouble level = g_ascii_strtod(text, &end);
		gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

		if (end == text || *end != '\0' || !isfinite(level) ||
		    level < GSURF_SITE_ZOOM_MIN || level > GSURF_SITE_ZOOM_MAX) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"zoom: '%s' is not a level from %.1f to %.1f", value,
				GSURF_SITE_ZOOM_MIN, GSURF_SITE_ZOOM_MAX);
			return NULL;
		}
		return g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f", level));
	}
	case KIND_AGENT:
		if (has_control(text) || strlen(text) > SITE_USER_AGENT_MAX ||
		    !g_utf8_validate(text, -1, NULL)) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"user_agent: not a usable user agent (control characters, or longer "
				"than %d bytes)", SITE_USER_AGENT_MAX);
			return NULL;
		}
		return g_steal_pointer(&text);
	case KIND_THEME: {
		const gchar *p;

		for (p = text; *p != '\0'; p++)
			if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_')
				break;
		if (*p != '\0' || strlen(text) > SITE_THEME_MAX) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"reader_theme: '%s' is not a theme name (letters, digits, - and _)",
				value);
			return NULL;
		}
		return g_steal_pointer(&text);
	}
	default:
		break;
	}
	g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "%s: unsupported", key);
	return NULL;
}

/* ================================================================== */
/* Patterns                                                            */
/* ================================================================== */

gchar *
gsurf_site_settings_normalize_pattern(const gchar *pattern)
{
	g_autofree gchar *text = NULL;
	const gchar *host;
	gsize len;
	const gchar *p;

	if (pattern == NULL)
		return NULL;
	text = g_ascii_strdown(pattern, -1);
	g_strstrip(text);

	/* A bracketed IPv6 address is kept without its brackets, the form
	 * GUri gives a host in. */
	len = strlen(text);
	if (len > 2 && text[0] == '[' && text[len - 1] == ']') {
		memmove(text, text + 1, len - 2);
		text[len - 2] = '\0';
	}
	/* "example.org." is example.org. */
	len = strlen(text);
	while (len > 0 && text[len - 1] == '.')
		text[--len] = '\0';

	/* The host part: after "*." for a domain pattern. */
	host = g_str_has_prefix(text, "*.") ? text + 2 : text;
	if (*host == '\0' || *host == '.')
		return NULL;
	for (p = host; *p != '\0'; p++)
		if (!g_ascii_isalnum(*p) && *p != '-' && *p != '.' && *p != '_' && *p != ':')
			return NULL;
	return g_steal_pointer(&text);
}

/* How specifically @pattern matches @host: -1 when it does not, the
 * length of the domain for "*.domain", G_MAXINT for the exact host (it
 * beats every domain). */
static gint
specificity(const gchar *pattern, const gchar *host)
{
	const gchar *domain;
	gsize hlen, dlen;

	if (pattern == NULL || host == NULL)
		return -1;
	if (!g_str_has_prefix(pattern, "*."))
		return strcmp(pattern, host) == 0 ? G_MAXINT : -1;

	/* "*.example.org": example.org itself, or a host ending in
	 * ".example.org". */
	domain = pattern + 2;
	hlen = strlen(host);
	dlen = strlen(domain);
	if (hlen == dlen)
		return strcmp(host, domain) == 0 ? (gint)dlen : -1;
	if (hlen > dlen && host[hlen - dlen - 1] == '.' && strcmp(host + hlen - dlen, domain) == 0)
		return (gint)dlen;
	return -1;
}

gboolean
gsurf_site_settings_pattern_matches(const gchar *pattern, const gchar *host)
{
	return specificity(pattern, host) >= 0;
}

gchar *
gsurf_site_settings_site_for_uri(const gchar *uri)
{
	return gsurf_site_zoom_site_for_uri(uri);
}

/* ================================================================== */
/* The store                                                           */
/* ================================================================== */

struct _GsurfSiteSettings
{
	GObject        parent_instance;

	gchar         *path;      /* site-settings.yaml, or NULL: memory only */
	gboolean       file_bad;  /* unreadable: set aside on the next write */
	gboolean       merging;   /* save_change() reads the file again */
	GHashTable    *site;      /* pattern -> (key -> value), persisted */
	GHashTable    *session;   /* pattern -> (key -> value), memory only */
	GsurfConfig   *config;    /* the `sites:` layer, or NULL: the default */
	GsurfSiteZoom *zoom;      /* the zoom key's site layer, or NULL */
};

G_DEFINE_FINAL_TYPE(GsurfSiteSettings, gsurf_site_settings, G_TYPE_OBJECT)

enum {
	SIG_CHANGED,
	SIG_QUERY_DEFAULT,
	N_SIGNALS
};

static guint signals[N_SIGNALS];

static GsurfSiteSettings *default_store = NULL;

/* A layer table: pattern -> (key -> value). */
static GHashTable *
layer_new(void)
{
	return g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
		(GDestroyNotify)g_hash_table_unref);
}

static GHashTable *
keys_new(void)
{
	return g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
}

static void
gsurf_site_settings_finalize(GObject *object)
{
	GsurfSiteSettings *self = GSURF_SITE_SETTINGS(object);

	g_clear_pointer(&self->path, g_free);
	g_clear_pointer(&self->site, g_hash_table_unref);
	g_clear_pointer(&self->session, g_hash_table_unref);
	g_clear_object(&self->config);
	g_clear_object(&self->zoom);
	G_OBJECT_CLASS(gsurf_site_settings_parent_class)->finalize(object);
}

/* query-default stops at the first handler with an answer. */
static gboolean
first_answer(GSignalInvocationHint *hint, GValue *acc, const GValue *ret, gpointer data)
{
	(void)hint;
	(void)data;
	g_value_copy(ret, acc);
	return g_value_get_string(ret) == NULL;
}

static void
gsurf_site_settings_class_init(GsurfSiteSettingsClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = gsurf_site_settings_finalize;

	/**
	 * GsurfSiteSettings::changed:
	 * @self: the store
	 * @pattern: the site (host or "*.domain") whose choice changed
	 * @key: (nullable): the key, or %NULL when every choice of @pattern
	 *   was forgotten (gsurf_site_settings_reset_site())
	 *
	 * The user's choices changed. Modules owning a key (dark_mode,
	 * media, reader) update open pages; see also
	 * gsurf_site_settings_apply_live().
	 *
	 * Since: 0.11.0
	 */
	signals[SIG_CHANGED] = g_signal_new("changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL, G_TYPE_NONE, 2,
		G_TYPE_STRING, G_TYPE_STRING);

	/**
	 * GsurfSiteSettings::query-default:
	 * @self: the store
	 * @host: the site
	 * @key: the key
	 *
	 * Asked by gsurf_site_settings_describe() for a key no layer sets: a
	 * module that decides @key by its own rules (dark_mode.sites,
	 * media.sites, the permission modules' default, the reader theme)
	 * answers with the value @host gets from it. The first handler that
	 * answers wins.
	 *
	 * Returns: (transfer full) (nullable): the normalized value, or %NULL
	 *   when the handler does not decide @key
	 *
	 * Since: 0.11.0
	 */
	signals[SIG_QUERY_DEFAULT] = g_signal_new("query-default", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, first_answer, NULL, NULL, G_TYPE_STRING, 2,
		G_TYPE_STRING, G_TYPE_STRING);
}

static void
gsurf_site_settings_init(GsurfSiteSettings *self)
{
	self->site = layer_new();
	self->session = layer_new();
}

GsurfSiteSettings *
gsurf_site_settings_new(const gchar *path)
{
	GsurfSiteSettings *self = g_object_new(GSURF_TYPE_SITE_SETTINGS, NULL);

	self->path = g_strdup(path);
	return self;
}

GsurfSiteSettings *
gsurf_site_settings_get_default(void)
{
	return default_store;
}

void
gsurf_site_settings_set_default(GsurfSiteSettings *store)
{
	g_return_if_fail(store == NULL || GSURF_IS_SITE_SETTINGS(store));
	g_set_object(&default_store, store);
}

const gchar *
gsurf_site_settings_get_path(GsurfSiteSettings *self)
{
	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), NULL);
	return self->path;
}

void
gsurf_site_settings_set_config(GsurfSiteSettings *self, gpointer config)
{
	g_return_if_fail(GSURF_IS_SITE_SETTINGS(self));
	g_return_if_fail(config == NULL || GSURF_IS_CONFIG(config));
	g_set_object(&self->config, config);
}

void
gsurf_site_settings_set_zoom_store(GsurfSiteSettings *self, GsurfSiteZoom *zoom)
{
	g_return_if_fail(GSURF_IS_SITE_SETTINGS(self));
	g_return_if_fail(zoom == NULL || GSURF_IS_SITE_ZOOM(zoom));
	g_set_object(&self->zoom, zoom);
}

GsurfSiteZoom *
gsurf_site_settings_get_zoom_store(GsurfSiteSettings *self)
{
	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), NULL);
	return self->zoom;
}

/* The configuration the store reads: its own, else the default one. */
static GsurfConfig *
store_config(GsurfSiteSettings *self)
{
	return self->config != NULL ? self->config : gsurf_config_get_default();
}

/* The config layer: GsurfConfig::sites, or NULL. */
static GHashTable *
config_layer(GsurfSiteSettings *self)
{
	GsurfConfig *config = store_config(self);

	return config != NULL ? config->sites : NULL;
}

/* ------------------------------------------------------------------ */
/* Lookups                                                             */
/* ------------------------------------------------------------------ */

/*
 * layer_lookup:
 * @layer: (nullable): a layer table
 * @host: the site
 * @key: the key
 *
 * The most specific pattern of @layer that matches @host and sets @key.
 *
 * Returns: (transfer none) (nullable): its value
 */
static const gchar *
layer_lookup(GHashTable *layer, const gchar *host, const gchar *key)
{
	GHashTableIter iter;
	gpointer pattern, keys;
	const gchar *best = NULL;
	gint best_rank = -1;

	if (layer == NULL || host == NULL)
		return NULL;
	g_hash_table_iter_init(&iter, layer);
	while (g_hash_table_iter_next(&iter, &pattern, &keys)) {
		const gchar *value = g_hash_table_lookup(keys, key);
		gint rank;

		if (value == NULL)
			continue;
		rank = specificity(pattern, host);
		if (rank > best_rank) {
			best_rank = rank;
			best = value;
		}
	}
	return best;
}

/* The default zoom of the configuration (1.0 without one). */
static gdouble
default_zoom(GsurfSiteSettings *self)
{
	GsurfConfig *config = store_config(self);

	return config != NULL ? config->default_zoom : 1.0;
}

/* The `sites:` config's zoom for @host, or FALSE. */
static gboolean
config_zoom(GsurfSiteSettings *self, const gchar *host, gdouble *level)
{
	const gchar *text = layer_lookup(config_layer(self), host, "zoom");

	if (text == NULL)
		return FALSE;
	*level = g_ascii_strtod(text, NULL);
	return TRUE;
}

gboolean
gsurf_site_settings_lookup_zoom(GsurfSiteSettings *self, const gchar *host, gdouble *level,
                                GsurfSiteSettingSource *source)
{
	g_autofree gchar *uri = NULL;
	gdouble found = 0.0;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), FALSE);
	g_return_val_if_fail(level != NULL, FALSE);

	if (source != NULL)
		*source = GSURF_SITE_SETTING_SOURCE_DEFAULT;
	if (host == NULL)
		return FALSE;

	/* 1. The remembered level (the zoom store keeps exact hosts). */
	uri = site_zoom_uri(host);
	if (self->zoom != NULL && gsurf_site_zoom_lookup(self->zoom, uri, &found)) {
		*level = found;
		if (source != NULL)
			*source = GSURF_SITE_SETTING_SOURCE_SITE;
		return TRUE;
	}

	/* 2. The config's. */
	if (config_zoom(self, host, &found)) {
		*level = found;
		if (source != NULL)
			*source = GSURF_SITE_SETTING_SOURCE_CONFIG;
		return TRUE;
	}
	return FALSE;
}

gchar *
gsurf_site_settings_lookup(GsurfSiteSettings *self, const gchar *host, const gchar *key,
                           GsurfSiteSettingSource *source)
{
	const gchar *value;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), NULL);

	if (source != NULL)
		*source = GSURF_SITE_SETTING_SOURCE_DEFAULT;
	if (host == NULL || key_index(key) < 0)
		return NULL;

	/* zoom: the zoom store, then the config. */
	if (strcmp(key, "zoom") == 0) {
		gdouble level;
		gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

		if (!gsurf_site_settings_lookup_zoom(self, host, &level, source))
			return NULL;
		return g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f", level));
	}

	/* Session, site, config: the first layer that sets it. */
	if ((value = layer_lookup(self->session, host, key)) != NULL) {
		if (source != NULL)
			*source = GSURF_SITE_SETTING_SOURCE_SESSION;
		return g_strdup(value);
	}
	if ((value = layer_lookup(self->site, host, key)) != NULL) {
		if (source != NULL)
			*source = GSURF_SITE_SETTING_SOURCE_SITE;
		return g_strdup(value);
	}
	if ((value = layer_lookup(config_layer(self), host, key)) != NULL) {
		if (source != NULL)
			*source = GSURF_SITE_SETTING_SOURCE_CONFIG;
		return g_strdup(value);
	}
	return NULL;
}

gboolean
gsurf_site_settings_lookup_boolean(GsurfSiteSettings *self, const gchar *host,
                                   const gchar *key, gboolean *value)
{
	g_autofree gchar *text = NULL;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), FALSE);
	g_return_val_if_fail(value != NULL, FALSE);

	text = gsurf_site_settings_lookup(self, host, key, NULL);
	if (text == NULL)
		return FALSE;
	*value = strcmp(text, "true") == 0;
	return TRUE;
}

/* The engine's value of @key for @host without the store: the global
 * settings as the setting-provider modules leave them. *@from_module is
 * set when a module changed it. */
static gchar *
engine_default(GsurfSiteSettings *self, const gchar *host, gint index, gboolean *from_module)
{
	GsurfConfig *config = store_config(self);
	g_autoptr(GsurfSettings) settings = NULL;
	g_autofree gchar *uri = strchr(host, ':') != NULL && host[0] != '['
		? g_strdup_printf("https://[%s]/", host) : g_strdup_printf("https://%s/", host);
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();

	*from_module = FALSE;
	if (config == NULL || config->settings == NULL)
		return NULL;
	settings = gsurf_settings_copy(config->settings);
	if (mgr != NULL)
		gsurf_module_manager_dispatch_apply_settings(mgr, NULL, settings, uri);

	if (site_keys[index].offset >= 0) {
		gboolean before = G_STRUCT_MEMBER(gboolean, config->settings, site_keys[index].offset);
		gboolean after = G_STRUCT_MEMBER(gboolean, settings, site_keys[index].offset);

		*from_module = before != after;
		return g_strdup(after ? "true" : "false");
	}
	/* user_agent: "" is the engine's own. */
	*from_module = g_strcmp0(config->settings->user_agent, settings->user_agent) != 0;
	return g_strdup(settings->user_agent != NULL ? settings->user_agent : "");
}

gchar *
gsurf_site_settings_describe(GsurfSiteSettings *self, const gchar *host, const gchar *key,
                             GsurfSiteSettingSource *source)
{
	gchar *value;
	gint index = key_index(key);
	GsurfSiteSettingSource from = GSURF_SITE_SETTING_SOURCE_DEFAULT;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), NULL);

	if (source != NULL)
		*source = GSURF_SITE_SETTING_SOURCE_DEFAULT;
	if (index < 0 || host == NULL)
		return NULL;

	/* 1. A layer of the store. */
	value = gsurf_site_settings_lookup(self, host, key, &from);
	if (value != NULL) {
		if (source != NULL)
			*source = from;
		return value;
	}

	/* 2. Engine switches and the user agent: the providers' result. */
	if (site_keys[index].offset >= 0 || site_keys[index].kind == KIND_AGENT) {
		gboolean from_module = FALSE;

		value = engine_default(self, host, index, &from_module);
		if (source != NULL && from_module)
			*source = GSURF_SITE_SETTING_SOURCE_MODULE;
		return value;
	}

	/* 3. Zoom: the default zoom. */
	if (site_keys[index].kind == KIND_ZOOM) {
		gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

		return g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f", default_zoom(self)));
	}

	/* 4. A module that decides the key, else the built-in default. */
	g_signal_emit(self, signals[SIG_QUERY_DEFAULT], 0, host, key, &value);
	if (value != NULL) {
		if (source != NULL)
			*source = GSURF_SITE_SETTING_SOURCE_MODULE;
		return value;
	}
	return g_strdup(site_keys[index].fallback);
}

/* ------------------------------------------------------------------ */
/* The file                                                            */
/* ------------------------------------------------------------------ */

/* A warning about the file's contents, given once: not again when
 * save_change() reads the same file to merge a change. */
#define load_warning(self, ...) G_STMT_START { \
	if (!(self)->merging) \
		g_warning(__VA_ARGS__); \
} G_STMT_END

/*
 * load_site:
 * @self: the store
 * @pattern_text: the site as written
 * @node: its mapping
 *
 * One `sites:` entry into the site layer: a bad pattern, an unknown key
 * or a bad value is reported and skipped.
 */
static void
load_site(GsurfSiteSettings *self, const gchar *pattern_text, YamlNode *node)
{
	g_autofree gchar *pattern = gsurf_site_settings_normalize_pattern(pattern_text);
	g_autoptr(GHashTable) keys = NULL;
	YamlMapping *map;
	guint i, n;

	if (pattern == NULL) {
		load_warning(self, "gsurf: %s: '%s' is not a host or *.domain; skipped", self->path,
			pattern_text != NULL ? pattern_text : "");
		return;
	}
	if (node == NULL || yaml_node_get_node_type(node) != YAML_NODE_MAPPING) {
		load_warning(self, "gsurf: %s: %s: expected a mapping of settings; skipped", self->path,
			pattern);
		return;
	}
	keys = keys_new();
	map = yaml_node_get_mapping(node);
	n = yaml_mapping_get_size(map);
	for (i = 0; i < n; i++) {
		const gchar *key = yaml_mapping_get_key(map, i);
		YamlNode *value_node = yaml_mapping_get_value(map, i);
		const gchar *text = NULL;
		g_autoptr(GError) error = NULL;
		gchar *value;

		if (value_node != NULL && yaml_node_get_node_type(value_node) == YAML_NODE_SCALAR)
			text = yaml_node_get_scalar(value_node);
		/* zoom lives in site-zoom.yaml; anything else must be known. */
		if (g_strcmp0(key, "zoom") == 0) {
			load_warning(self, "gsurf: %s: %s: zoom is kept in %s; ignored", self->path, pattern,
				GSURF_SITE_ZOOM_FILE_NAME);
			continue;
		}
		value = gsurf_site_settings_normalize_value(key, text, &error);
		if (value == NULL) {
			load_warning(self, "gsurf: %s: %s: %s; skipped", self->path, pattern, error->message);
			continue;
		}
		g_hash_table_replace(keys, g_strdup(key), value);
	}
	if (g_hash_table_size(keys) > 0)
		g_hash_table_replace(self->site, g_steal_pointer(&pattern), g_steal_pointer(&keys));
}

gboolean
gsurf_site_settings_load(GsurfSiteSettings *self, GError **error)
{
	g_autoptr(YamlParser) parser = NULL;
	g_autoptr(GError) local = NULL;
	g_autofree gchar *data = NULL;
	YamlNode *root, *sites;
	YamlMapping *map;
	guint i, n;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), FALSE);

	g_hash_table_remove_all(self->site);
	self->file_bad = FALSE;
	if (self->path == NULL)
		return TRUE;

	/* 1. Nothing chosen yet. */
	if (!g_file_get_contents(self->path, &data, NULL, &local)) {
		if (g_error_matches(local, G_FILE_ERROR, G_FILE_ERROR_NOENT))
			return TRUE;
		/* There but unreadable (EACCES, EIO): kept as .bad before the
		 * next change replaces it, as a file that does not parse is. */
		self->file_bad = TRUE;
		g_propagate_error(error, g_steal_pointer(&local));
		return FALSE;
	}

	/* 2. Permissions: report, but still use the data (the file lists
	 *    the sites the user visits; the next write makes it 0600). */
	if (!self->merging && !gsurf_private_file_is_private(self->path, &local)) {
		g_warning("gsurf: %s: %s; it is rewritten with mode 0600 on the next change",
			self->path, local->message);
		g_clear_error(&local);
	}

	/* 3. Parse; an empty file is an empty store. */
	if (*g_strstrip(data) == '\0')
		return TRUE;
	parser = yaml_parser_new();
	if (!yaml_parser_load_from_data(parser, data, -1, error)) {
		self->file_bad = TRUE;
		return FALSE;
	}
	root = yaml_parser_get_root(parser);
	if (root == NULL || yaml_node_get_node_type(root) == YAML_NODE_NULL)
		return TRUE;
	if (yaml_node_get_node_type(root) != YAML_NODE_MAPPING) {
		self->file_bad = TRUE;
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: not a YAML mapping", self->path);
		return FALSE;
	}
	map = yaml_node_get_mapping(root);
	if (!yaml_mapping_has_member(map, "sites"))
		return TRUE;
	sites = yaml_mapping_get_member(map, "sites");
	if (sites == NULL || yaml_node_get_node_type(sites) == YAML_NODE_NULL)
		return TRUE;
	if (yaml_node_get_node_type(sites) != YAML_NODE_MAPPING) {
		self->file_bad = TRUE;
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: `sites` is not a mapping", self->path);
		return FALSE;
	}

	/* 4. Every site. */
	map = yaml_node_get_mapping(sites);
	n = yaml_mapping_get_size(map);
	for (i = 0; i < n; i++)
		load_site(self, yaml_mapping_get_key(map, i), yaml_mapping_get_value(map, i));
	return TRUE;
}

/* Append @text as a YAML double-quoted scalar. */
static void
append_quoted(GString *out, const gchar *text)
{
	const gchar *p;

	g_string_append_c(out, '"');
	for (p = text; *p != '\0'; p++) {
		if (*p == '"' || *p == '\\')
			g_string_append_c(out, '\\');
		if ((guchar)*p >= 0x20)
			g_string_append_c(out, *p);
	}
	g_string_append_c(out, '"');
}

/* The keys of @table, sorted (the file diffs cleanly). */
static GPtrArray *
sorted_keys(GHashTable *table)
{
	GPtrArray *keys = g_ptr_array_new();
	GHashTableIter iter;
	gpointer key;

	g_hash_table_iter_init(&iter, table);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(keys, key);
	g_ptr_array_sort_values(keys, (GCompareFunc)g_strcmp0);
	return keys;
}

/*
 * save:
 * @self: the store
 * @error: return location for a #GError
 *
 * Writes the site layer to the file (atomically, 0600, directory 0700);
 * nothing for a store in memory only. Booleans are written as true or
 * false, strings double-quoted. An unreadable file found by
 * gsurf_site_settings_load() is kept as <path>.bad first.
 */
static gboolean
save(GsurfSiteSettings *self, GError **error)
{
	g_autoptr(GString) out = g_string_new(NULL);
	g_autoptr(GPtrArray) patterns = NULL;
	guint i, k;

	if (self->path == NULL)
		return TRUE;

	if (self->file_bad) {
		g_autofree gchar *bad = g_strconcat(self->path, ".bad", NULL);

		if (g_rename(self->path, bad) == 0)
			g_message("gsurf: kept the unreadable %s as %s", self->path, bad);
		self->file_bad = FALSE;
	}

	g_string_append(out,
		"# gsurf per-site settings: the choices made with the site-settings\n"
		"# commands, gsurfctl site and site.set. A site is a host, or *.domain\n"
		"# for the domain and its subdomains; see docs/site-settings.org.\n"
		"# Edit only while gsurf is not running (it rewrites this file).\n"
		"version: 1\n");
	patterns = sorted_keys(self->site);
	g_string_append(out, patterns->len == 0 ? "sites: {}\n" : "sites:\n");
	for (i = 0; i < patterns->len; i++) {
		const gchar *pattern = g_ptr_array_index(patterns, i);
		GHashTable *keys = g_hash_table_lookup(self->site, pattern);
		g_autoptr(GPtrArray) names = sorted_keys(keys);

		g_string_append(out, "  ");
		append_quoted(out, pattern);
		g_string_append(out, ":\n");
		for (k = 0; k < names->len; k++) {
			const gchar *key = g_ptr_array_index(names, k);
			const gchar *value = g_hash_table_lookup(keys, key);

			g_string_append_printf(out, "    %s: ", key);
			if (gsurf_site_settings_key_is_boolean(key) ||
			    gsurf_site_settings_key_get_choices(key) != NULL)
				g_string_append(out, value);
			else
				append_quoted(out, value);
			g_string_append_c(out, '\n');
		}
	}
	return gsurf_private_write(self->path, out->str, (gssize)out->len, error);
}

/* ------------------------------------------------------------------ */
/* Changes                                                             */
/* ------------------------------------------------------------------ */

static gboolean layer_set(GHashTable *layer, const gchar *pattern, const gchar *key,
                          const gchar *value);

/*
 * save_change:
 * @self: the store
 * @site: the site changed
 * @key: (nullable): the key changed, or %NULL for the whole site removed
 * @value: (nullable): its new value, %NULL to remove it
 * @error: return location for a #GError
 *
 * Writes one change of this process without losing those of another
 * gsurf on the same data directory (session slots allow several): under
 * an exclusive lock on its directory, the file is read again, this
 * change is laid over what it holds now, and the result is written and
 * kept in memory. A file that cannot be read keeps the memory as it
 * was (and is set aside as .bad by save()).
 */
static gboolean
save_change(GsurfSiteSettings *self, const gchar *site, const gchar *key, const gchar *value,
            GError **error)
{
	g_autofree gchar *dir = NULL;
	g_autoptr(GError) local = NULL;
	GHashTable *mine;
	gboolean ok;
	gint fd;

	if (self->path == NULL)
		return TRUE;

	/* 1. One writer at a time, across processes: a lock on the
	 *    directory (the file itself is replaced by every write, and a
	 *    lock file would be one more file there). */
	dir = g_path_get_dirname(self->path);
	g_mkdir_with_parents(dir, 0700);
	fd = g_open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0);
	if (fd >= 0)
		while (flock(fd, LOCK_EX) != 0 && errno == EINTR)
			;

	/* 2. What the file holds now, with this change over it. */
	mine = self->site;
	self->site = g_hash_table_new_similar(mine);
	self->merging = TRUE;   /* load()'s mode warning was given already */
	ok = gsurf_site_settings_load(self, &local);
	self->merging = FALSE;
	if (ok) {
		g_hash_table_unref(mine);
		if (key == NULL)
			g_hash_table_remove(self->site, site);
		else
			layer_set(self->site, site, key, value);
	} else {
		/* unreadable: our memory as it was (load() marked the file bad) */
		g_hash_table_unref(self->site);
		self->site = mine;
	}

	/* 3. Written while still locked. */
	ok = save(self, error);
	if (fd >= 0)
		close(fd);
	return ok;
}

/* Set or remove @key of @pattern in @layer; TRUE when it changed. */
static gboolean
layer_set(GHashTable *layer, const gchar *pattern, const gchar *key, const gchar *value)
{
	GHashTable *keys = g_hash_table_lookup(layer, pattern);
	gboolean changed;

	if (value == NULL) {
		if (keys == NULL)
			return FALSE;
		changed = g_hash_table_remove(keys, key);
		if (g_hash_table_size(keys) == 0)
			g_hash_table_remove(layer, pattern);
		return changed;
	}
	if (keys == NULL) {
		keys = keys_new();
		g_hash_table_replace(layer, g_strdup(pattern), keys);
	}
	if (g_strcmp0(g_hash_table_lookup(keys, key), value) == 0)
		return FALSE;
	g_hash_table_replace(keys, g_strdup(key), g_strdup(value));
	return TRUE;
}

/*
 * set_zoom:
 * @self: the store
 * @host: an exact host
 * @value: (nullable): a normalized level, or NULL to forget it
 * @error: return location for a #GError
 *
 * zoom writes through to the zoom store. The level the site has without
 * a remembered one (the config's, else the default zoom) is what the
 * zoom store treats as "forget".
 */
static gboolean
set_zoom(GsurfSiteSettings *self, const gchar *host, const gchar *value, GError **error)
{
	g_autofree gchar *uri = NULL;
	gdouble before = 0.0, base, level;
	gboolean had, ok;

	if (self->zoom == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
			"zoom: no zoom store (browser.remember_zoom is off)");
		return FALSE;
	}
	if (g_str_has_prefix(host, "*.")) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"zoom: is kept per host; use sites: in the config for a domain");
		return FALSE;
	}
	uri = site_zoom_uri(host);
	had = gsurf_site_zoom_lookup(self->zoom, uri, &before);
	if (!config_zoom(self, host, &base))
		base = default_zoom(self);
	level = value != NULL ? g_ascii_strtod(value, NULL) : base;
	ok = gsurf_site_zoom_remember(self->zoom, uri, level, base, error);

	/* Changed when the remembered level appeared, went or moved. */
	{
		gdouble after = 0.0;
		gboolean has = gsurf_site_zoom_lookup(self->zoom, uri, &after);

		if (had != has || (had && ABS(before - after) > 0.001))
			g_signal_emit(self, signals[SIG_CHANGED], 0, host, "zoom");
	}
	return ok;
}

gboolean
gsurf_site_settings_set_full(GsurfSiteSettings *self, const gchar *pattern, const gchar *key,
                             const gchar *value, gboolean temporary, GError **error)
{
	g_autofree gchar *site = NULL;
	g_autofree gchar *normalized = NULL;
	gboolean changed_site = FALSE, changed_session = FALSE;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), FALSE);

	/* 1. Check the site, the key and the value. */
	site = gsurf_site_settings_normalize_pattern(pattern);
	if (site == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' is not a host or *.domain", pattern != NULL ? pattern : "(null)");
		return FALSE;
	}
	if (key_index(key) < 0) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' is not a site setting", key != NULL ? key : "(null)");
		return FALSE;
	}
	if (value != NULL) {
		normalized = gsurf_site_settings_normalize_value(key, value, error);
		if (normalized == NULL)
			return FALSE;
	}
	if (strcmp(key, "zoom") == 0)
		return set_zoom(self, site, normalized, error);

	/* 2. Forget both choices, or set the one of the layer asked for. */
	if (normalized == NULL) {
		changed_session = layer_set(self->session, site, key, NULL);
		changed_site = layer_set(self->site, site, key, NULL);
	} else if (temporary) {
		changed_session = layer_set(self->session, site, key, normalized);
	} else {
		changed_site = layer_set(self->site, site, key, normalized);
	}
	if (!changed_site && !changed_session)
		return TRUE;

	/* 3. Tell the modules first: the memory is right even when the file
	 *    cannot be written. */
	g_signal_emit(self, signals[SIG_CHANGED], 0, site, key);
	if (changed_site)
		return save_change(self, site, key, temporary ? NULL : normalized, error);
	return TRUE;
}

gboolean
gsurf_site_settings_set(GsurfSiteSettings *self, const gchar *pattern, const gchar *key,
                        const gchar *value, GError **error)
{
	return gsurf_site_settings_set_full(self, pattern, key, value, FALSE, error);
}

gboolean
gsurf_site_settings_reset_site(GsurfSiteSettings *self, const gchar *pattern, GError **error)
{
	g_autofree gchar *site = NULL;
	gboolean changed_site, changed = FALSE;
	gboolean ok = TRUE;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), FALSE);

	site = gsurf_site_settings_normalize_pattern(pattern);
	if (site == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"'%s' is not a host or *.domain", pattern != NULL ? pattern : "(null)");
		return FALSE;
	}

	/* 1. The zoom level (exact hosts only). */
	if (self->zoom != NULL && !g_str_has_prefix(site, "*.")) {
		g_autofree gchar *uri = site_zoom_uri(site);

		if (gsurf_site_zoom_lookup(self->zoom, uri, NULL)) {
			gdouble base;

			if (!config_zoom(self, site, &base))
				base = default_zoom(self);
			ok = gsurf_site_zoom_remember(self->zoom, uri, base, base, error);
			changed = TRUE;
		}
	}

	/* 2. Both layers of the store. */
	changed = g_hash_table_remove(self->session, site) || changed;
	changed_site = g_hash_table_remove(self->site, site);
	if (!changed && !changed_site)
		return ok;
	g_signal_emit(self, signals[SIG_CHANGED], 0, site, NULL);
	/* The other choices are saved even when the zoom could not be
	 * forgotten on disk: they are gone from memory already, and would
	 * otherwise come back at the next start. The zoom's error stands. */
	if (changed_site && ok)
		return save_change(self, site, NULL, NULL, error);
	if (changed_site)
		save_change(self, site, NULL, NULL, NULL);
	return ok;
}

/* ------------------------------------------------------------------ */
/* Listing                                                             */
/* ------------------------------------------------------------------ */

GPtrArray *
gsurf_site_settings_list_sites(GsurfSiteSettings *self)
{
	g_autoptr(GHashTable) seen = g_hash_table_new(g_str_hash, g_str_equal);
	GPtrArray *out = g_ptr_array_new_with_free_func(g_free);
	GHashTableIter iter;
	gpointer key;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), out);

	g_hash_table_iter_init(&iter, self->session);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_hash_table_add(seen, key);
	g_hash_table_iter_init(&iter, self->site);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_hash_table_add(seen, key);

	g_hash_table_iter_init(&iter, seen);
	while (g_hash_table_iter_next(&iter, &key, NULL))
		g_ptr_array_add(out, g_strdup(key));
	if (self->zoom != NULL) {
		g_autoptr(GPtrArray) zoomed = gsurf_site_zoom_list_sites(self->zoom);
		guint i;

		for (i = 0; i < zoomed->len; i++)
			if (!g_hash_table_contains(seen, g_ptr_array_index(zoomed, i)))
				g_ptr_array_add(out, g_strdup(g_ptr_array_index(zoomed, i)));
	}
	g_ptr_array_sort_values(out, (GCompareFunc)g_strcmp0);
	return out;
}

GHashTable *
gsurf_site_settings_dup_choices(GsurfSiteSettings *self, const gchar *pattern)
{
	GHashTable *out = keys_new();
	g_autofree gchar *site = gsurf_site_settings_normalize_pattern(pattern);
	GHashTable *keys;
	GHashTableIter iter;
	gpointer key, value;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), out);
	if (site == NULL)
		return out;

	/* Site first, the session over it. */
	if ((keys = g_hash_table_lookup(self->site, site)) != NULL) {
		g_hash_table_iter_init(&iter, keys);
		while (g_hash_table_iter_next(&iter, &key, &value))
			g_hash_table_replace(out, g_strdup(key), g_strdup(value));
	}
	if ((keys = g_hash_table_lookup(self->session, site)) != NULL) {
		g_hash_table_iter_init(&iter, keys);
		while (g_hash_table_iter_next(&iter, &key, &value))
			g_hash_table_replace(out, g_strdup(key), g_strdup(value));
	}
	if (self->zoom != NULL && !g_str_has_prefix(site, "*.")) {
		g_autofree gchar *uri = site_zoom_uri(site);
		gdouble level;

		if (gsurf_site_zoom_lookup(self->zoom, uri, &level)) {
			gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

			g_hash_table_replace(out, g_strdup("zoom"),
				g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f", level)));
		}
	}
	return out;
}

/* Rules sort: exact hosts first (by name), then domains, the longest
 * (most specific) first. */
static gint
compare_rules(gconstpointer a, gconstpointer b)
{
	const GsurfSiteSettingsRule *ra = *(GsurfSiteSettingsRule *const *)a;
	const GsurfSiteSettingsRule *rb = *(GsurfSiteSettingsRule *const *)b;
	gboolean wa = g_str_has_prefix(ra->pattern, "*.");
	gboolean wb = g_str_has_prefix(rb->pattern, "*.");
	gsize la, lb;

	if (wa != wb)
		return wa ? 1 : -1;
	la = strlen(ra->pattern);
	lb = strlen(rb->pattern);
	if (wa && la != lb)
		return la > lb ? -1 : 1;
	return strcmp(ra->pattern, rb->pattern);
}

/* Append @layer's rules for @key to @out, sorted, as @source. */
static void
append_rules(GPtrArray *out, GHashTable *layer, const gchar *key,
             GsurfSiteSettingSource source)
{
	g_autoptr(GPtrArray) rules = g_ptr_array_new();
	GHashTableIter iter;
	gpointer pattern, keys;
	guint i;

	if (layer == NULL)
		return;
	g_hash_table_iter_init(&iter, layer);
	while (g_hash_table_iter_next(&iter, &pattern, &keys)) {
		const gchar *value = g_hash_table_lookup(keys, key);
		GsurfSiteSettingsRule *rule;

		if (value == NULL)
			continue;
		rule = g_new0(GsurfSiteSettingsRule, 1);
		rule->pattern = g_strdup(pattern);
		rule->value = g_strdup(value);
		rule->source = source;
		g_ptr_array_add(rules, rule);
	}
	g_ptr_array_sort(rules, compare_rules);
	for (i = 0; i < rules->len; i++)
		g_ptr_array_add(out, g_ptr_array_index(rules, i));
}

GPtrArray *
gsurf_site_settings_list_rules(GsurfSiteSettings *self, const gchar *key)
{
	GPtrArray *out = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_site_settings_rule_free);

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), out);
	if (key_index(key) < 0)
		return out;

	/* zoom: the remembered levels, then the config. */
	if (strcmp(key, "zoom") == 0 && self->zoom != NULL) {
		g_autoptr(GPtrArray) zoomed = gsurf_site_zoom_list_sites(self->zoom);
		guint i;

		for (i = 0; i < zoomed->len; i++) {
			g_autofree gchar *uri = site_zoom_uri(
				(const gchar *)g_ptr_array_index(zoomed, i));
			GsurfSiteSettingsRule *rule;
			gchar buf[G_ASCII_DTOSTR_BUF_SIZE];
			gdouble level = 0.0;

			gsurf_site_zoom_lookup(self->zoom, uri, &level);
			rule = g_new0(GsurfSiteSettingsRule, 1);
			rule->pattern = g_strdup(g_ptr_array_index(zoomed, i));
			rule->value = g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f", level));
			rule->source = GSURF_SITE_SETTING_SOURCE_SITE;
			g_ptr_array_add(out, rule);
		}
	} else {
		append_rules(out, self->session, key, GSURF_SITE_SETTING_SOURCE_SESSION);
		append_rules(out, self->site, key, GSURF_SITE_SETTING_SOURCE_SITE);
	}
	append_rules(out, config_layer(self), key, GSURF_SITE_SETTING_SOURCE_CONFIG);
	return out;
}

/* ------------------------------------------------------------------ */
/* Applying                                                            */
/* ------------------------------------------------------------------ */

void
gsurf_site_settings_apply_settings(GsurfSiteSettings *self, GsurfSettings *settings,
                                   const gchar *uri)
{
	g_autofree gchar *host = NULL;
	g_autofree gchar *agent = NULL;
	guint i;

	g_return_if_fail(GSURF_IS_SITE_SETTINGS(self));
	g_return_if_fail(GSURF_IS_SETTINGS(settings));

	host = gsurf_site_settings_site_for_uri(uri);
	if (host == NULL)
		return;

	/* 1. The engine switches. */
	for (i = 0; i < G_N_ELEMENTS(site_keys); i++) {
		gboolean on;

		if (site_keys[i].offset < 0)
			continue;
		if (gsurf_site_settings_lookup_boolean(self, host, site_keys[i].key, &on))
			G_STRUCT_MEMBER(gboolean, settings, site_keys[i].offset) = on;
	}

	/* 2. The user agent: a useragent preset by name, else literal. */
	agent = gsurf_site_settings_lookup(self, host, "user_agent", NULL);
	if (agent != NULL) {
		GsurfConfig *config = store_config(self);
		const gchar *preset = (config != NULL && config->modules.useragent.presets != NULL)
			? g_hash_table_lookup(config->modules.useragent.presets, agent) : NULL;

		gsurf_settings_set_user_agent(settings, preset != NULL ? preset : agent);
	}
}

GPtrArray *
gsurf_site_settings_views_for_site(const gchar *pattern)
{
	GsurfModuleManager *mgr = gsurf_module_manager_get_default();
	GsurfApplication *app = mgr != NULL ? gsurf_module_manager_get_application(mgr) : NULL;
	GPtrArray *windows = app != NULL ? gsurf_application_get_windows(app) : NULL;
	GPtrArray *out = g_ptr_array_new();
	guint w, v;

	for (w = 0; windows != NULL && w < windows->len; w++) {
		GsurfWindow *window = g_ptr_array_index(windows, w);

		for (v = 0; v < gsurf_window_get_n_views(window); v++) {
			GsurfView *view = gsurf_window_get_nth_view(window, v);
			g_autofree gchar *host = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));

			if (host == NULL)
				continue;
			if (pattern == NULL || gsurf_site_settings_pattern_matches(pattern, host))
				g_ptr_array_add(out, view);
		}
	}
	return out;
}

guint
gsurf_site_settings_apply_live(GsurfSiteSettings *self, const gchar *pattern,
                               const gchar *key)
{
	g_autofree gchar *site = NULL;
	g_autoptr(GPtrArray) views = NULL;
	guint i, reloaded = 0;

	g_return_val_if_fail(GSURF_IS_SITE_SETTINGS(self), 0);

	site = gsurf_site_settings_normalize_pattern(pattern);
	if (site == NULL)
		return 0;
	views = gsurf_site_settings_views_for_site(site);
	for (i = 0; i < views->len; i++) {
		GsurfView *view = g_ptr_array_index(views, i);
		g_autofree gchar *host = gsurf_site_settings_site_for_uri(gsurf_view_get_uri(view));

		/* 1. Zoom at once: the site's level, else the default. */
		if (key == NULL || strcmp(key, "zoom") == 0) {
			gdouble level;

			if (!gsurf_site_settings_lookup_zoom(self, host, &level, NULL))
				level = default_zoom(self);
			if (ABS(gsurf_view_get_zoom_level(view) - level) > 0.001)
				gsurf_view_set_zoom_level(view, level);
		}

		/* 2. What the page only sees when it loads again. A discarded tab
		 *    has no page to reload: it loads with the new settings when it
		 *    is shown again, and reloading it now would wake it. */
		if ((key == NULL || gsurf_site_settings_key_needs_reload(key)) &&
		    !gsurf_view_get_discarded(view)) {
			gsurf_view_reload(view, FALSE);
			reloaded++;
		}
	}
	return reloaded;
}
