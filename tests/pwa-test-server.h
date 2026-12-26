/* SPDX-License-Identifier: AGPL-3.0-or-later */
/*
 * pwa-test-server.h - a local HTTP site for the PWA favicon tests
 *
 * Copyright (C) 2026 Zach Podbielniak
 *
 * A SoupServer on 127.0.0.1 in its own thread (gsurf_pwa_fetch_favicon()
 * blocks the test's thread), serving a few pages with icon links, a web
 * app manifest and generated PNG icons, so the favicon code is tested
 * without the network:
 *
 *   /               icon (404), apple-touch-icon 180 (with &amp; in its
 *                   query) and a manifest whose icon is 512x512
 *   /touch/         the 404 icon and the 180x180 apple-touch-icon only
 *   /plain/         no links; an undecodable icon; /favicon.ico (48x48)
 *   /empty/         200 with no body at all
 *   /hollow/        a link to a manifest that is 200 with no body
 *   /favicon.ico    48x48, or a redirect to /login (an HTML page) while
 *                   pwa_test_server_set_favicon(FALSE)
 */
#ifndef PWA_TEST_SERVER_H
#define PWA_TEST_SERVER_H

#include <gdk-pixbuf/gdk-pixbuf.h>
#include <libsoup/soup.h>
#include <string.h>

typedef struct {
	GThread      *thread;
	GMainContext *context;
	GMainLoop    *loop;
	GMutex        lock;
	GCond         ready;
	gchar        *base;
	gint          serve_favicon;
} PwaTestServer;

/* A solid square PNG of @size pixels. */
static GBytes *
pwa_test_png(gint size)
{
	g_autoptr(GdkPixbuf) pixbuf = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8,
		size, size);
	gchar *buffer = NULL;
	gsize length = 0;

	gdk_pixbuf_fill(pixbuf, 0x3366ccff);
	g_assert_true(gdk_pixbuf_save_to_buffer(pixbuf, &buffer, &length, "png",
		NULL, NULL));
	return g_bytes_new_take(buffer, length);
}

static void
pwa_test_reply(SoupServerMessage *msg, const gchar *type, GBytes *body)
{
	gsize length;
	gconstpointer data = g_bytes_get_data(body, &length);

	soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
	soup_server_message_set_response(msg, type, SOUP_MEMORY_COPY, data, length);
}

static void
pwa_test_text(SoupServerMessage *msg, const gchar *type, const gchar *text)
{
	g_autoptr(GBytes) body = g_bytes_new(text, strlen(text));

	pwa_test_reply(msg, type, body);
}

static void
pwa_test_handler(SoupServer *server, SoupServerMessage *msg, const gchar *path,
                 GHashTable *query, gpointer data)
{
	PwaTestServer *self = data;

	if (g_strcmp0(path, "/") == 0) {
		pwa_test_text(msg, "text/html",
			"<!doctype html><html><head>\n"
			"<LINK REL=\"icon\" href=\"/missing.ico\">\n"
			"<link rel='apple-touch-icon' sizes='180x180' href='/touch.png?a=1&amp;b=2'>\n"
			"<link href=\"/app.webmanifest\" rel=\"manifest\">\n"
			"</head><body>home</body></html>");
	} else if (g_strcmp0(path, "/touch/") == 0) {
		pwa_test_text(msg, "text/html",
			"<html><head><link rel=\"shortcut icon\" href=\"../missing.ico\">"
			"<link rel=\"apple-touch-icon\" href=\"/touch.png?a=1&amp;b=2\">"
			"</head></html>");
	} else if (g_strcmp0(path, "/plain/") == 0) {
		pwa_test_text(msg, "text/html",
			"<html><head><link rel=\"icon\" sizes=\"64x64\" href=\"garbage.png\">"
			"</head><body>no icons here</body></html>");
	} else if (g_strcmp0(path, "/empty/") == 0 ||
	           g_strcmp0(path, "/empty.webmanifest") == 0) {
		soup_server_message_set_status(msg, SOUP_STATUS_OK, NULL);
	} else if (g_strcmp0(path, "/hollow/") == 0) {
		pwa_test_text(msg, "text/html",
			"<html><head><link rel=\"manifest\" href=\"/empty.webmanifest\"></head></html>");
	} else if (g_strcmp0(path, "/plain/garbage.png") == 0) {
		pwa_test_text(msg, "image/png", "this is not a PNG");
	} else if (g_strcmp0(path, "/app.webmanifest") == 0) {
		pwa_test_text(msg, "application/manifest+json",
			"{\"name\":\"t\",\"icons\":["
			"{\"src\":\"mask.png\",\"sizes\":\"1024x1024\",\"purpose\":\"maskable\"},"
			"{\"src\":\"big.png\",\"sizes\":\"512x512\",\"type\":\"image/png\"}]}");
	} else if (g_strcmp0(path, "/big.png") == 0) {
		g_autoptr(GBytes) png = pwa_test_png(512);

		pwa_test_reply(msg, "image/png", png);
	} else if (g_strcmp0(path, "/touch.png") == 0) {
		/* The &amp; in the link must have been decoded. */
		if (query == NULL || g_strcmp0(g_hash_table_lookup(query, "b"), "2") != 0) {
			soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
		} else {
			g_autoptr(GBytes) png = pwa_test_png(180);

			pwa_test_reply(msg, "image/png", png);
		}
	} else if (g_strcmp0(path, "/favicon.ico") == 0) {
		if (g_atomic_int_get(&self->serve_favicon)) {
			g_autoptr(GBytes) png = pwa_test_png(48);

			pwa_test_reply(msg, "image/x-icon", png);
		} else {
			soup_server_message_set_redirect(msg, SOUP_STATUS_FOUND, "/login");
		}
	} else if (g_strcmp0(path, "/login") == 0) {
		pwa_test_text(msg, "text/html", "<html><body>log in</body></html>");
	} else {
		soup_server_message_set_status(msg, SOUP_STATUS_NOT_FOUND, NULL);
	}
}

static gpointer
pwa_test_thread(gpointer data)
{
	PwaTestServer *self = data;
	g_autoptr(SoupServer) server = NULL;
	g_autoptr(GError) error = NULL;
	GSList *uris;

	g_main_context_push_thread_default(self->context);
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, pwa_test_handler, self, NULL);
	g_assert_true(soup_server_listen_local(server, 0, SOUP_SERVER_LISTEN_IPV4_ONLY,
		&error));
	g_assert_no_error(error);
	uris = soup_server_get_uris(server);
	g_mutex_lock(&self->lock);
	self->base = g_uri_to_string(uris->data);
	g_cond_signal(&self->ready);
	g_mutex_unlock(&self->lock);
	g_slist_free_full(uris, (GDestroyNotify)g_uri_unref);

	g_main_loop_run(self->loop);
	soup_server_disconnect(server);
	g_main_context_pop_thread_default(self->context);
	return NULL;
}

/* Start the site; its base URL ("http://127.0.0.1:PORT/") is self->base. */
static PwaTestServer *
pwa_test_server_start(void)
{
	PwaTestServer *self = g_new0(PwaTestServer, 1);

	g_mutex_init(&self->lock);
	g_cond_init(&self->ready);
	self->serve_favicon = TRUE;
	self->context = g_main_context_new();
	self->loop = g_main_loop_new(self->context, FALSE);
	g_mutex_lock(&self->lock);
	self->thread = g_thread_new("pwa-test-server", pwa_test_thread, self);
	while (self->base == NULL)
		g_cond_wait(&self->ready, &self->lock);
	g_mutex_unlock(&self->lock);
	return self;
}

static void
pwa_test_server_set_favicon(PwaTestServer *self, gboolean serve)
{
	g_atomic_int_set(&self->serve_favicon, serve);
}

/* self->base joined with @path (no leading '/'). */
static gchar *
pwa_test_server_url(PwaTestServer *self, const gchar *path)
{
	return g_strconcat(self->base, path, NULL);
}

static void
pwa_test_server_stop(PwaTestServer *self)
{
	g_main_loop_quit(self->loop);
	g_thread_join(self->thread);
	g_main_loop_unref(self->loop);
	g_main_context_unref(self->context);
	g_mutex_clear(&self->lock);
	g_cond_clear(&self->ready);
	g_free(self->base);
	g_free(self);
}

#endif /* PWA_TEST_SERVER_H */
