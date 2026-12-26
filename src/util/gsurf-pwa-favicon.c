/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * gsurf-pwa-favicon.c - site icons for PWA launchers
 *
 * Copyright (C) 2026 Zach Podbielniak
 *
 * `gsurf --pwa` runs before GTK, configuration or modules, so the favicon is
 * fetched without WebKit: libsoup reads the page, a small scanner pulls the
 * icon links out of its <link> tags (and the icons of a linked web app
 * manifest), gdk-pixbuf decodes the candidates largest first, and the
 * winner is stored as a PNG next to the launcher.  Every request is bounded
 * (timeout, size cap), and nothing is written unless an icon decoded.
 */
#include "util/gsurf-pwa.h"
#include "gsurf-version.h"

#include <errno.h>
#include <string.h>
#include <glib/gstdio.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>

/* The stored icon fits this square; vector icons are rendered at it. */
#define PWA_ICON_SIZE 256
/* Request bounds: a page or manifest, an image, and the timeout. */
#define PWA_PAGE_MAX (2 * 1024 * 1024)
#define PWA_IMAGE_MAX (4 * 1024 * 1024)
#define PWA_TIMEOUT_SECONDS 15
/* Scores for icons that state no size. */
#define PWA_SCORE_TOUCH 180
#define PWA_SCORE_ICON 32
#define PWA_SCORE_FALLBACK 1

/* One icon worth trying: its absolute URL and how good it promises to be. */
typedef struct {
	gchar *url;
	gint   score;
	guint  order;
} Candidate;

static void
candidate_free(gpointer data)
{
	Candidate *c = data;

	g_free(c->url);
	g_free(c);
}

/* Largest score first; equal scores keep document order. */
static gint
compare_candidates(gconstpointer a, gconstpointer b)
{
	const Candidate *ca = *(const Candidate *const *)a;
	const Candidate *cb = *(const Candidate *const *)b;

	if (ca->score != cb->score)
		return cb->score - ca->score;
	return (gint)ca->order - (gint)cb->order;
}

/* Add @href, resolved against @base, unless it is not http(s) or is
 * already listed (then the better score is kept). */
static void
add_candidate(GPtrArray *out, const gchar *base, const gchar *href, gint score)
{
	g_autofree gchar *url = NULL;
	Candidate *c;
	guint i;

	if (href == NULL || *href == '\0')
		return;
	url = g_uri_resolve_relative(base, href, G_URI_FLAGS_ENCODED, NULL);
	if (url == NULL || (!g_str_has_prefix(url, "http://") &&
	                    !g_str_has_prefix(url, "https://")))
		return;
	for (i = 0; i < out->len; i++) {
		c = g_ptr_array_index(out, i);
		if (g_strcmp0(c->url, url) == 0) {
			c->score = MAX(c->score, score);
			return;
		}
	}
	c = g_new0(Candidate, 1);
	c->url = g_steal_pointer(&url);
	c->score = score;
	c->order = out->len;
	g_ptr_array_add(out, c);
}

/* The largest edge named by a `sizes` value ("16x16 32x32", "any"), 0 when
 * none is given; "any" (a vector icon) counts as the stored size. */
static gint
size_score(const gchar *sizes)
{
	g_auto(GStrv) parts = NULL;
	gint best = 0;
	guint i;

	if (sizes == NULL)
		return 0;
	parts = g_strsplit_set(sizes, " \t\n", -1);
	for (i = 0; parts[i] != NULL; i++) {
		gint64 w;

		if (g_ascii_strcasecmp(parts[i], "any") == 0) {
			best = MAX(best, PWA_ICON_SIZE);
			continue;
		}
		w = g_ascii_strtoll(parts[i], NULL, 10);
		if (w > 0 && w <= 4096)
			best = MAX(best, (gint)w);
	}
	return best;
}

/* Undo the few character references icon URLs carry ("&amp;"). */
static gchar *
decode_entities(const gchar *text)
{
	static const struct { const gchar *ref; gchar ch; } refs[] = {
		{ "&amp;", '&' }, { "&#38;", '&' }, { "&quot;", '"' },
		{ "&#39;", '\'' }, { "&apos;", '\'' }, { "&lt;", '<' }, { "&gt;", '>' },
	};
	GString *out = g_string_new(NULL);
	const gchar *p = text;

	while (*p != '\0') {
		gboolean matched = FALSE;
		guint i;

		if (*p == '&') {
			for (i = 0; i < G_N_ELEMENTS(refs); i++) {
				gsize len = strlen(refs[i].ref);

				if (g_ascii_strncasecmp(p, refs[i].ref, len) == 0) {
					g_string_append_c(out, refs[i].ch);
					p += len;
					matched = TRUE;
					break;
				}
			}
		}
		if (!matched)
			g_string_append_c(out, *p++);
	}
	return g_string_free(out, FALSE);
}

/* Parse the attributes of one tag (the text between "<link" and ">") into
 * a lowercase-name -> decoded-value table. */
static GHashTable *
parse_attributes(const gchar *p, const gchar *end)
{
	GHashTable *attrs = g_hash_table_new_full(g_str_hash, g_str_equal,
		g_free, g_free);

	while (p < end) {
		const gchar *name;
		g_autofree gchar *key = NULL;
		g_autofree gchar *raw = NULL;

		while (p < end && (g_ascii_isspace(*p) || *p == '/'))
			p++;
		name = p;
		while (p < end && !g_ascii_isspace(*p) && *p != '=' && *p != '/')
			p++;
		if (p == name)
			break;
		key = g_ascii_strdown(name, p - name);
		while (p < end && g_ascii_isspace(*p))
			p++;
		if (p < end && *p == '=') {
			const gchar *value;

			p++;
			while (p < end && g_ascii_isspace(*p))
				p++;
			if (p < end && (*p == '"' || *p == '\'')) {
				gchar quote = *p++;

				value = p;
				while (p < end && *p != quote)
					p++;
				raw = g_strndup(value, p - value);
				if (p < end)
					p++;
			} else {
				value = p;
				while (p < end && !g_ascii_isspace(*p))
					p++;
				raw = g_strndup(value, p - value);
			}
		}
		g_hash_table_replace(attrs, g_steal_pointer(&key),
			raw != NULL ? decode_entities(raw) : g_strdup(""));
	}
	return attrs;
}

/* Whether the space-separated @rel contains @token (any case). */
static gboolean
rel_has(const gchar *rel, const gchar *token)
{
	g_auto(GStrv) parts = NULL;
	guint i;

	if (rel == NULL)
		return FALSE;
	parts = g_strsplit_set(rel, " \t\n", -1);
	for (i = 0; parts[i] != NULL; i++)
		if (g_ascii_strcasecmp(parts[i], token) == 0)
			return TRUE;
	return FALSE;
}

/* Collect the icon links of @html (resolved against @base) into @out, and
 * return the manifest URL if the page links one. */
static gchar *
scan_page(const gchar *html, gsize length, const gchar *base, GPtrArray *out)
{
	g_autofree gchar *lower = g_ascii_strdown(html, length);
	g_autofree gchar *manifest = NULL;
	const gchar *p = lower;
	const gchar *stop = lower + length;

	while ((p = strstr(p, "<link")) != NULL && p < stop) {
		const gchar *start = p + 5;
		const gchar *end = strchr(start, '>');
		g_autoptr(GHashTable) attrs = NULL;
		const gchar *rel;
		const gchar *href_lower;
		g_autofree gchar *href = NULL;
		gint score;

		if (end == NULL)
			break;
		p = end + 1;
		if (!g_ascii_isspace(*start))
			continue;
		/* Attribute names and rel come from the lowercased copy; the
		 * href must keep its case, so it is re-read from @html. */
		attrs = parse_attributes(start, end);
		rel = g_hash_table_lookup(attrs, "rel");
		href_lower = g_hash_table_lookup(attrs, "href");
		if (href_lower == NULL)
			continue;
		{
			g_autoptr(GHashTable) real = parse_attributes(
				html + (start - lower), html + (end - lower));

			href = g_strdup(g_hash_table_lookup(real, "href"));
		}
		if (rel_has(rel, "manifest")) {
			if (manifest == NULL)
				manifest = g_uri_resolve_relative(base, href,
					G_URI_FLAGS_ENCODED, NULL);
			continue;
		}
		score = size_score(g_hash_table_lookup(attrs, "sizes"));
		if (rel_has(rel, "apple-touch-icon") ||
		    rel_has(rel, "apple-touch-icon-precomposed")) {
			add_candidate(out, base, href, score > 0 ? score : PWA_SCORE_TOUCH);
		} else if (rel_has(rel, "icon") || rel_has(rel, "mask-icon")) {
			const gchar *type = g_hash_table_lookup(attrs, "type");

			/* An SVG draws at any size; a monochrome mask-icon only
			 * when nothing else is offered. */
			if (score == 0 && ((type != NULL && strstr(type, "svg") != NULL) ||
			    g_str_has_suffix(href_lower, ".svg")))
				score = PWA_ICON_SIZE;
			if (score == 0)
				score = PWA_SCORE_ICON;
			if (rel_has(rel, "mask-icon"))
				score = PWA_SCORE_FALLBACK + 1;
			add_candidate(out, base, href, score);
		}
	}
	return g_steal_pointer(&manifest);
}

/* GET @url into memory, at most @max bytes, following redirects.
 * *final_url gets the URL after redirects (for resolving relative links),
 * *content_type the response's media type. */
static GBytes *
http_get(SoupSession *session, const gchar *url, gsize max, gchar **final_url,
         gchar **content_type, GError **error)
{
	g_autoptr(SoupMessage) msg = NULL;
	g_autoptr(GInputStream) stream = NULL;
	g_autoptr(GByteArray) data = g_byte_array_new();
	guint status;

	msg = soup_message_new(SOUP_METHOD_GET, url);
	if (msg == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"cannot request '%s'", url);
		return NULL;
	}
	stream = soup_session_send(session, msg, NULL, error);
	if (stream == NULL)
		return NULL;
	status = soup_message_get_status(msg);
	if (!SOUP_STATUS_IS_SUCCESSFUL(status)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_FAILED,
			"%s: HTTP %u %s", url, status,
			soup_message_get_reason_phrase(msg) != NULL
				? soup_message_get_reason_phrase(msg) : "");
		return NULL;
	}
	for (;;) {
		guint8 buffer[16384];
		gssize n = g_input_stream_read(stream, buffer, sizeof buffer, NULL, error);

		if (n < 0)
			return NULL;
		if (n == 0)
			break;
		if (data->len + (gsize)n > max) {
			g_set_error(error, G_IO_ERROR, G_IO_ERROR_MESSAGE_TOO_LARGE,
				"%s: larger than %" G_GSIZE_FORMAT " bytes", url, max);
			return NULL;
		}
		g_byte_array_append(data, buffer, (guint)n);
	}
	if (final_url != NULL)
		*final_url = g_uri_to_string(soup_message_get_uri(msg));
	if (content_type != NULL)
		*content_type = g_strdup(soup_message_headers_get_content_type(
			soup_message_get_response_headers(msg), NULL));
	return g_byte_array_free_to_bytes(g_steal_pointer(&data));
}

/* Add the icons of the web app manifest at @url.  Icons only meant to be
 * masked (padded for a circle crop) rank below ordinary ones. */
static void
scan_manifest(SoupSession *session, const gchar *url, GPtrArray *out)
{
	g_autoptr(GBytes) body = NULL;
	g_autoptr(JsonParser) parser = json_parser_new();
	g_autofree gchar *final_url = NULL;
	JsonNode *root;
	JsonArray *icons;
	gconstpointer data;
	gsize length;
	guint i;

	body = http_get(session, url, PWA_PAGE_MAX, &final_url, NULL, NULL);
	if (body == NULL)
		return;
	data = g_bytes_get_data(body, &length);
	/* An empty manifest: NULL. */
	if (data == NULL)
		return;
	if (!json_parser_load_from_data(parser, data, (gssize)length, NULL))
		return;
	root = json_parser_get_root(parser);
	if (root == NULL || !JSON_NODE_HOLDS_OBJECT(root) ||
	    !json_object_has_member(json_node_get_object(root), "icons"))
		return;
	{
		JsonNode *node = json_object_get_member(json_node_get_object(root), "icons");

		if (!JSON_NODE_HOLDS_ARRAY(node))
			return;
		icons = json_node_get_array(node);
	}
	for (i = 0; i < json_array_get_length(icons); i++) {
		JsonNode *node = json_array_get_element(icons, i);
		JsonObject *icon;
		const gchar *src;
		const gchar *purpose;
		const gchar *type;
		gint score;

		if (!JSON_NODE_HOLDS_OBJECT(node))
			continue;
		icon = json_node_get_object(node);
		src = json_object_get_string_member_with_default(icon, "src", NULL);
		purpose = json_object_get_string_member_with_default(icon, "purpose", "any");
		type = json_object_get_string_member_with_default(icon, "type", NULL);
		score = size_score(json_object_get_string_member_with_default(icon,
			"sizes", NULL));
		if (score == 0 && type != NULL && strstr(type, "svg") != NULL)
			score = PWA_ICON_SIZE;
		if (score == 0)
			score = PWA_SCORE_ICON;
		if (!rel_has(purpose, "any"))
			score /= 2;
		add_candidate(out, final_url, src, score);
	}
}

/* Keep the decoded icon within the stored size; a vector (or any image the
 * loader can render at another size) smaller than that is drawn at it. */
static void
on_size_prepared(GdkPixbufLoader *loader, gint width, gint height, gpointer data)
{
	gboolean vector = GPOINTER_TO_INT(data);
	gdouble scale;

	if (width <= 0 || height <= 0)
		return;
	if (width <= PWA_ICON_SIZE && height <= PWA_ICON_SIZE && !vector)
		return;
	scale = (gdouble)PWA_ICON_SIZE / MAX(width, height);
	gdk_pixbuf_loader_set_size(loader, MAX(1, (gint)(width * scale + 0.5)),
		MAX(1, (gint)(height * scale + 0.5)));
}

/* Decode @bytes (any format gdk-pixbuf reads: PNG, ICO, SVG, ...) into a
 * pixbuf that fits the stored size. */
static GdkPixbuf *
decode_icon(GBytes *bytes, const gchar *url, GError **error)
{
	g_autoptr(GdkPixbufLoader) loader = gdk_pixbuf_loader_new();
	g_autofree gchar *lower = g_ascii_strdown(url, -1);
	gconstpointer data;
	gsize length;
	gboolean vector;
	GdkPixbuf *pixbuf;
	GdkPixbuf *fitted;
	gint w, h;

	data = g_bytes_get_data(bytes, &length);
	vector = strstr(lower, ".svg") != NULL ||
		(length > 0 && g_strstr_len(data, MIN(length, 512), "<svg") != NULL);
	g_signal_connect(loader, "size-prepared", G_CALLBACK(on_size_prepared),
		GINT_TO_POINTER(vector));
	if (!gdk_pixbuf_loader_write(loader, data, length, error)) {
		gdk_pixbuf_loader_close(loader, NULL);
		return NULL;
	}
	if (!gdk_pixbuf_loader_close(loader, error))
		return NULL;
	pixbuf = gdk_pixbuf_loader_get_pixbuf(loader);
	if (pixbuf == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
			"%s: not an image", url);
		return NULL;
	}
	/* A loader that ignored the requested size (ICO picks its own entry). */
	w = gdk_pixbuf_get_width(pixbuf);
	h = gdk_pixbuf_get_height(pixbuf);
	if (w > PWA_ICON_SIZE || h > PWA_ICON_SIZE) {
		gdouble scale = (gdouble)PWA_ICON_SIZE / MAX(w, h);

		fitted = gdk_pixbuf_scale_simple(pixbuf, MAX(1, (gint)(w * scale + 0.5)),
			MAX(1, (gint)(h * scale + 0.5)), GDK_INTERP_HYPER);
		return fitted;
	}
	return g_object_ref(pixbuf);
}

/* Write @pixbuf to @destination as a PNG, atomically. */
static gboolean
store_png(GdkPixbuf *pixbuf, const gchar *destination, GError **error)
{
	g_autofree gchar *buffer = NULL;
	g_autofree gchar *directory = g_path_get_dirname(destination);
	g_autoptr(GFile) file = g_file_new_for_path(destination);
	gsize length = 0;

	if (!gdk_pixbuf_save_to_buffer(pixbuf, &buffer, &length, "png", error, NULL))
		return FALSE;
	if (g_mkdir_with_parents(directory, 0755) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"Cannot create icon directory '%s': %s", directory, g_strerror(errno));
		return FALSE;
	}
	if (!g_file_replace_contents(file, buffer, length, NULL, FALSE,
		G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, error))
		return FALSE;
	/* System icons must stay readable with a restrictive umask. */
	if (g_chmod(destination, 0644) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"Cannot make icon '%s' readable: %s", destination, g_strerror(errno));
		return FALSE;
	}
	return TRUE;
}

gchar *
gsurf_pwa_icon_path(const gchar *launcher_path)
{
	g_autofree gchar *directory = NULL;
	g_autofree gchar *share = NULL;
	g_autofree gchar *base = NULL;
	g_autofree gchar *stem = NULL;

	g_return_val_if_fail(launcher_path != NULL, NULL);

	directory = g_path_get_dirname(launcher_path);
	share = g_path_get_dirname(directory);
	base = g_path_get_basename(launcher_path);
	stem = g_str_has_suffix(base, ".desktop")
		? g_strndup(base, strlen(base) - strlen(".desktop")) : g_strdup(base);
	return g_strdup_printf("%s/gsurf/pwa-icons/%s.png", share, stem);
}

gboolean
gsurf_pwa_fetch_favicon(const gchar *uri, const gchar *destination, GError **error)
{
	g_autoptr(SoupSession) session = NULL;
	g_autoptr(GPtrArray) candidates = g_ptr_array_new_with_free_func(candidate_free);
	g_autoptr(GBytes) page = NULL;
	g_autoptr(GError) page_error = NULL;
	g_autoptr(GString) failures = g_string_new(NULL);
	g_autofree gchar *base = NULL;
	g_autofree gchar *manifest = NULL;
	g_autofree gchar *user_agent = NULL;
	guint i;

	g_return_val_if_fail(uri != NULL, FALSE);
	g_return_val_if_fail(destination != NULL && g_path_is_absolute(destination), FALSE);

	/* A browser-like agent: some sites answer a bare client with a bot
	 * check page instead of their own. */
	user_agent = g_strdup_printf("Mozilla/5.0 (X11; Linux x86_64) "
		"AppleWebKit/605.1.15 (KHTML, like Gecko) gsurf/%s", GSURF_VERSION_STRING);
	session = soup_session_new_with_options("timeout", PWA_TIMEOUT_SECONDS,
		"user-agent", user_agent, NULL);

	/* 1. The page's own icon links, and its manifest's icons. */
	page = http_get(session, uri, PWA_PAGE_MAX, &base, NULL, &page_error);
	if (page != NULL) {
		gsize length;
		const gchar *html = g_bytes_get_data(page, &length);

		/* An empty page has no data at all (NULL), and no links. */
		if (html != NULL)
			manifest = scan_page(html, length, base, candidates);
		if (manifest != NULL)
			scan_manifest(session, manifest, candidates);
	} else {
		base = g_strdup(uri);
	}
	/* 2. The conventional location, last. */
	add_candidate(candidates, base, "/favicon.ico", PWA_SCORE_FALLBACK);
	g_ptr_array_sort(candidates, compare_candidates);

	/* 3. The best one that downloads and decodes. */
	for (i = 0; i < candidates->len; i++) {
		Candidate *c = g_ptr_array_index(candidates, i);
		g_autoptr(GBytes) image = NULL;
		g_autoptr(GdkPixbuf) pixbuf = NULL;
		g_autoptr(GError) local = NULL;
		g_autofree gchar *type = NULL;
		g_autofree gchar *final_url = NULL;

		image = http_get(session, c->url, PWA_IMAGE_MAX, &final_url, &type, &local);
		/* A page instead of an image: usually a redirect to a login or
		 * error page because the site has no icon there. */
		if (image != NULL && type != NULL && g_str_has_prefix(type, "text/html")) {
			g_set_error(&local, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
				"%s: not an image (served an HTML page%s%s)", c->url,
				g_strcmp0(final_url, c->url) != 0 ? ", redirected to " : "",
				g_strcmp0(final_url, c->url) != 0 ? final_url : "");
			g_clear_pointer(&image, g_bytes_unref);
		}
		if (image != NULL)
			pixbuf = decode_icon(image, c->url, &local);
		if (pixbuf != NULL)
			return store_png(pixbuf, destination, error);
		g_string_append_printf(failures, "%s%s", failures->len > 0 ? "; " : "",
			local != NULL ? local->message : c->url);
	}
	if (page_error != NULL)
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"no favicon for %s (page: %s; %s)", uri, page_error->message,
			failures->str);
	else
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"no favicon for %s (%s)", uri, failures->str);
	return FALSE;
}

gboolean
gsurf_pwa_set_favicon(const gchar *launcher_path, const gchar *uri, GError **error)
{
	g_autoptr(GKeyFile) desktop = g_key_file_new();
	g_autoptr(GFile) file = NULL;
	g_autofree gchar *icon = NULL;
	g_autofree gchar *data = NULL;
	gsize length;

	g_return_val_if_fail(launcher_path != NULL, FALSE);

	if (uri == NULL) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"launcher '%s' names no site URL", launcher_path);
		return FALSE;
	}
	/* Read the launcher first: a broken one is not worth a download. */
	if (!g_key_file_load_from_file(desktop, launcher_path,
		G_KEY_FILE_KEEP_COMMENTS | G_KEY_FILE_KEEP_TRANSLATIONS, error))
		return FALSE;
	icon = gsurf_pwa_icon_path(launcher_path);
	if (!gsurf_pwa_fetch_favicon(uri, icon, error))
		return FALSE;
	g_key_file_set_string(desktop, "Desktop Entry", "Icon", icon);
	data = g_key_file_to_data(desktop, &length, error);
	if (data == NULL)
		return FALSE;
	file = g_file_new_for_path(launcher_path);
	if (!g_file_replace_contents(file, data, length, NULL, FALSE,
		G_FILE_CREATE_REPLACE_DESTINATION, NULL, NULL, error))
		return FALSE;
	if (g_chmod(launcher_path, 0644) != 0) {
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(errno),
			"Cannot make launcher '%s' readable: %s", launcher_path,
			g_strerror(errno));
		return FALSE;
	}
	return TRUE;
}
