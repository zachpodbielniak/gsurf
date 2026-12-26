/*
 * Native Gopher and Gemini transport, independent of GTK and WebKit.
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "gsurf-protocol.h"
#include <arpa/inet.h>
#include <errno.h>
#include <glib/gstdio.h>
#include <string.h>

#define RESPONSE_LIMIT (32 * 1024 * 1024)
#define HEADER_LIMIT (1027)
#define REQUEST_TIMEOUT (30)
/* One address of several, so a dead one leaves time for the next. */
#define ADDRESS_TIMEOUT (10)

/* Each worker owns a snapshot, never a view or other GTK object. */
typedef struct {
	gchar *uri;
	gchar *trust_directory;
	gchar *proxy_uri;
	GsurfProtocolFlags flags;
	GCancellable *caller_cancel;
	gulong cancel_handler;
	GSource *deadline;
} ProtocolRequest;

/* Release a completed response, including binary content. */
void
gsurf_protocol_response_free(GsurfProtocolResponse *response)
{
	if (response == NULL)
		return;
	g_clear_pointer(&response->body, g_bytes_unref);
	g_free(response->mime);
	g_free(response->meta);
	g_free(response->uri);
	g_free(response);
}

/* Release the worker's immutable request snapshot. */
static void
request_free(gpointer data)
{
	ProtocolRequest *request = data;
	if (request->caller_cancel != NULL) {
		g_cancellable_disconnect(request->caller_cancel, request->cancel_handler);
		g_object_unref(request->caller_cancel);
	}
	g_source_destroy(request->deadline);
	g_source_unref(request->deadline);
	g_free(request->uri);
	g_free(request->trust_directory);
	g_free(request->proxy_uri);
	g_free(request);
}

/* Parse without decoding the path until the Gopher type has been separated.
 * Fragments never travel on the wire; encoded CR/LF cannot inject requests. */
gchar *
gsurf_protocol_request(const gchar *uri, gchar **host, guint16 *port,
	gchar *item_type, gboolean *gemini, GError **error)
{
	g_autoptr(GUri) parsed = NULL;
	g_autofree gchar *selector = NULL;
	g_autofree gchar *wire_uri = NULL;
	const gchar *scheme, *path;
	gint parsed_port;

	parsed = g_uri_parse(uri, G_URI_FLAGS_ENCODED, error);
	if (parsed == NULL)
		return NULL;
	scheme = g_uri_get_scheme(parsed);
	if (scheme == NULL || (g_ascii_strcasecmp(scheme, "gopher") != 0 &&
	    g_ascii_strcasecmp(scheme, "gemini") != 0) ||
	    g_uri_get_host(parsed) == NULL || *g_uri_get_host(parsed) == '\0' ||
	    g_uri_get_userinfo(parsed) != NULL || strpbrk(uri, "\r\n\t ") != NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
			"Expected a gopher:// or gemini:// URI with a host and no userinfo or whitespace");
		return NULL;
	}
	*gemini = g_ascii_strcasecmp(scheme, "gemini") == 0;
	parsed_port = g_uri_get_port(parsed);
	if (parsed_port == 0) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Port zero is invalid");
		return NULL;
	}
	*port = (guint16)(parsed_port < 0 ? (*gemini ? 1965 : 70) : parsed_port);
	path = g_uri_get_path(parsed);
	*item_type = '1';
	if (*gemini) {
		wire_uri = g_uri_join(G_URI_FLAGS_ENCODED, "gemini", NULL,
			g_uri_get_host(parsed), parsed_port, *path != '\0' ? path : "/",
			g_uri_get_query(parsed), NULL);
		if (strlen(wire_uri) > 1024) {
			g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"Gemini request URI exceeds 1024 bytes");
			return NULL;
		}
	} else {
		if (*path == '/')
			path++;
		if (*path == '%') {
			g_autofree gchar *encoded_type = g_strndup(path, 3);
			g_autofree gchar *decoded_type = g_uri_unescape_string(encoded_type, NULL);
			if (decoded_type == NULL || strlen(decoded_type) != 1) {
				g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid Gopher item type");
				return NULL;
			}
			*item_type = *decoded_type;
			path += 3;
		} else if (*path != '\0')
			*item_type = *path++;
		if ((guchar)*item_type < 33 || *item_type == 127) {
			g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT, "Invalid Gopher item type");
			return NULL;
		}
		selector = g_uri_unescape_string(path, NULL);
		if (selector == NULL || g_uri_get_query(parsed) != NULL) {
			g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_ARGUMENT,
				"Invalid Gopher selector (use %09 before search terms; no CR, LF or NUL)");
			return NULL;
		}
		wire_uri = gsurf_gopher_request(selector, *item_type, error);
		if (wire_uri == NULL)
			return NULL;
		*host = g_strdup(g_uri_get_host(parsed));
		return g_steal_pointer(&wire_uri);
	}
	*host = g_strdup(g_uri_get_host(parsed));
	return g_strconcat(wire_uri, "\r\n", NULL);
}

/* Accept the six status classes, including unknown class members. Header
 * input excludes CRLF; callers must enforce framing before reaching here. */
gboolean
gsurf_protocol_parse_header(const gchar *header, gint *status, gchar **meta,
	GError **error)
{
	gsize length;
	const gchar *p;

	length = strlen(header);
	if (length < 2 || length > HEADER_LIMIT || header[0] < '1' || header[0] > '6' ||
	    !g_ascii_isdigit(header[1]) ||
	    (length > 2 && header[2] != ' ') ||
	    (length == 2 && header[0] < '4') || !g_utf8_validate(header, -1, NULL))
		goto invalid;
	for (p = header; *p != '\0'; p = g_utf8_next_char(p)) {
		if (g_unichar_iscntrl(g_utf8_get_char(p)))
			goto invalid;
	}
	*status = (header[0] - '0') * 10 + header[1] - '0';
	*meta = g_strdup(length > 2 ? header + 3 : "");
	return TRUE;
invalid:
	g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		"Malformed Gemini response header (expected status and UTF-8 META, at most 1024 bytes)");
	return FALSE;
}

/* Self-signed certificates are normal on Gemini. Keep all other TLS checks,
 * including hostname and validity, then require a persistent certificate pin. */
static gboolean
accept_certificate(GTlsConnection *connection, GTlsCertificate *certificate,
	GTlsCertificateFlags errors, gpointer data)
{
	return (errors & ~G_TLS_CERTIFICATE_UNKNOWN_CA) == 0;
}

/* Where the pins of all persistent sessions are. */
static gchar *
default_trust_directory(void)
{
	return g_build_filename(g_get_user_data_dir(), "gsurf", "gemini", "certificates", NULL);
}

/* The pin file of @host and @port in @directory; @identity: its readable
 * name, "host:port". */
static gchar *
pin_path(const gchar *host, guint16 port, const gchar *directory, gchar **identity)
{
	g_autofree gchar *lower_host = g_ascii_strdown(host, -1);
	g_autofree gchar *name = g_strdup_printf("%s:%u", lower_host, port);
	g_autofree gchar *key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, name, -1);

	if (identity != NULL)
		*identity = g_steal_pointer(&name);
	return g_build_filename(directory, key, NULL);
}

gboolean
gsurf_protocol_has_pin(const gchar *uri, const gchar *directory)
{
	g_autofree gchar *wire = NULL;
	g_autofree gchar *host = NULL;
	g_autofree gchar *shared = NULL;
	g_autofree gchar *path = NULL;
	guint16 port = 0;
	gchar item_type = 0;
	gboolean gemini = FALSE;
	GStatBuf info;

	wire = gsurf_protocol_request(uri, &host, &port, &item_type, &gemini, NULL);
	if (wire == NULL || !gemini)
		return FALSE;
	shared = directory != NULL ? g_strdup(directory) : default_trust_directory();
	path = pin_path(host, port, shared, NULL);
	/* an empty file pins nothing (gsurf_protocol_check_pin()) */
	return g_stat(path, &info) == 0 && info.st_size > 0;
}

/* One exclusive file per canonical host/port avoids read-modify-write races.
 * A lock protects readers from seeing a partially written first-use pin in
 * this process; exclusive creation fails closed across processes. */
gboolean
gsurf_protocol_check_pin(GTlsCertificate *certificate, const gchar *host,
	guint16 port, const gchar *directory, GError **error)
{
	static GMutex pin_lock;
	g_autoptr(GByteArray) der = NULL;
	g_autofree gchar *identity = NULL;
	g_autofree gchar *fingerprint = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *saved = NULL;
	g_autoptr(GFile) file = NULL;
	g_autoptr(GFileOutputStream) output = NULL;
	g_autoptr(GError) local_error = NULL;
	gboolean success = FALSE;

	if (certificate != NULL)
		g_object_get(certificate, "certificate", &der, NULL);
	if (der == NULL) {
		g_set_error_literal(error, G_TLS_ERROR, G_TLS_ERROR_BAD_CERTIFICATE,
			"TLS backend did not provide a server certificate");
		return FALSE;
	}
	fingerprint = g_compute_checksum_for_data(G_CHECKSUM_SHA256, der->data, der->len);
	path = pin_path(host, port, directory, &identity);
	file = g_file_new_for_path(path);
	g_mutex_lock(&pin_lock);
	if (g_mkdir_with_parents(directory, 0700) != 0) {
		g_set_error(error, G_IO_ERROR, g_io_error_from_errno(errno),
			"Cannot create Gemini certificate directory: %s", g_strerror(errno));
		goto out;
	}
retry:
	output = g_file_create(file, G_FILE_CREATE_PRIVATE, NULL, &local_error);
	if (output != NULL) {
		success = g_output_stream_write_all(G_OUTPUT_STREAM(output), fingerprint,
			strlen(fingerprint), NULL, NULL, error) &&
			g_output_stream_close(G_OUTPUT_STREAM(output), NULL, error);
		/* A pin that could not be written whole must not stay: an empty
		 * or cut pin would mismatch every later visit for ever. */
		if (!success)
			g_file_delete(file, NULL, NULL);
	} else if (g_error_matches(local_error, G_IO_ERROR, G_IO_ERROR_EXISTS)) {
		if (!g_file_get_contents(path, &saved, NULL, error))
			goto out;
		/* An empty pin (left by an older gsurf whose write failed) pins
		 * nothing: this first use pins again. */
		if (*g_strstrip(saved) == '\0') {
			g_clear_pointer(&saved, g_free);
			g_clear_error(&local_error);
			g_clear_object(&output);
			if (g_file_delete(file, NULL, error))
				goto retry;
			goto out;
		}
		success = g_strcmp0(saved, fingerprint) == 0;
		if (!success)
			g_set_error(error, G_TLS_ERROR, G_TLS_ERROR_BAD_CERTIFICATE,
				"Gemini certificate changed for %s. Verify the change before removing pin %s",
				identity, path);
	} else {
		g_propagate_error(error, g_steal_pointer(&local_error));
	}
out:
	g_mutex_unlock(&pin_lock);
	return success;
}

/* Read a bounded CRLF-terminated header without buffering body bytes away. */
static gchar *
read_header(GInputStream *input, GCancellable *cancellable, GError **error)
{
	g_autoptr(GString) line = g_string_new(NULL);
	gchar byte;
	gssize size;

	while (line->len <= HEADER_LIMIT + 1) {
		size = g_input_stream_read(input, &byte, 1, cancellable, error);
		if (size < 0)
			return NULL;
		if (size == 0 || byte == '\0')
			break;
		if (byte == '\n') {
			if (line->len == 0 || line->str[line->len - 1] != '\r')
				break;
			g_string_truncate(line, line->len - 1);
			return g_string_free(g_steal_pointer(&line), FALSE);
		}
		g_string_append_c(line, byte);
	}
	g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA,
		"Truncated, oversized or non-CRLF Gemini header");
	return NULL;
}

/* Preserve binary bodies, but remove dot framing and dot-stuffing from the
 * line-oriented Gopher text and menu formats. */
static gchar *
gopher_text(const gchar *data)
{
	g_auto(GStrv) lines = g_strsplit(data, "\n", -1);
	g_autoptr(GString) result = g_string_new(NULL);
	guint i;

	for (i = 0; lines[i] != NULL; i++) {
		gchar *line = lines[i];
		gsize length = strlen(line);
		if (length > 0 && line[length - 1] == '\r')
			line[--length] = '\0';
		if (g_str_equal(line, "."))
			break;
		if (g_str_has_prefix(line, ".."))
			line++;
		g_string_append(result, line);
		if (lines[i + 1] != NULL)
			g_string_append_c(result, '\n');
	}
	return g_string_free(g_steal_pointer(&result), FALSE);
}

/* Extract a quoted or unquoted charset parameter from a media type. */
static gchar *
content_charset(const gchar *mime)
{
	g_auto(GStrv) parameters = g_strsplit(mime, ";", -1);
	guint i;
	for (i = 1; parameters[i] != NULL; i++) {
		gchar *parameter = g_strstrip(parameters[i]);
		gchar *equal = strchr(parameter, '=');
		if (equal != NULL) {
			*equal++ = '\0';
			if (g_ascii_strcasecmp(g_strstrip(parameter), "charset") == 0) {
				gsize length;
				gchar *charset = g_strstrip(equal);
				length = strlen(charset);
				if (length >= 2 && *charset == '"' && charset[length - 1] == '"') {
					charset[length - 1] = '\0';
					charset++;
				}
				return g_strdup(charset);
			}
		}
	}
	return NULL;
}

/* Convert before applying Gemtext syntax, preserving the encoding contract. */
static gchar *
gemtext_decode(GByteArray *bytes, const gchar *mime, GError **error)
{
	g_autofree gchar *charset = content_charset(mime);
	g_autofree gchar *converted = NULL;
	gsize written = 0;
	converted = g_convert(bytes->len > 0 ? (const gchar *)bytes->data : "", bytes->len,
		"UTF-8", charset != NULL ? charset : "UTF-8", NULL, &written, error);
	/* Replace embedded NULs so C-string parsing cannot silently lose a tail. */
	return converted != NULL ? g_utf8_make_valid(converted, written) : NULL;
}

/* MIME parameters and optional whitespace do not change the media type. */
static gboolean
is_gemtext(const gchar *mime)
{
	g_autofree gchar *type = g_strndup(mime, strcspn(mime, ";"));
	return g_ascii_strcasecmp(g_strstrip(type), "text/gemini") == 0;
}

/* Whether the first @prefix bits of @bytes are those of @network. */
static gboolean
in_network(const guint8 *bytes, const guint8 *network, guint prefix)
{
	guint whole = prefix / 8, rest = prefix % 8;

	if (memcmp(bytes, network, whole) != 0)
		return FALSE;
	return rest == 0 || ((bytes[whole] ^ network[whole]) >> (8 - rest)) == 0;
}

/* The IPv4 blocks that are not public Internet hosts (RFC 6890 and
 * successors), including 100.64/10, which overlay networks use. */
static gboolean
ipv4_is_private(const guint8 *bytes)
{
	static const struct {
		guint8 network[4];
		guint  prefix;
	} blocks[] = {
		{ { 0, 0, 0, 0 }, 8 },      { { 10, 0, 0, 0 }, 8 },
		{ { 100, 64, 0, 0 }, 10 },  { { 127, 0, 0, 0 }, 8 },
		{ { 169, 254, 0, 0 }, 16 }, { { 172, 16, 0, 0 }, 12 },
		{ { 192, 0, 0, 0 }, 24 },   { { 192, 168, 0, 0 }, 16 },
		{ { 198, 18, 0, 0 }, 15 },  { { 224, 0, 0, 0 }, 3 }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(blocks); i++) {
		if (in_network(bytes, blocks[i].network, blocks[i].prefix))
			return TRUE;
	}
	return FALSE;
}

gboolean
gsurf_protocol_address_is_private(GInetAddress *address)
{
	static const guint8 mapped[16] = { 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff };
	static const guint8 nat64[16] = { 0, 0x64, 0xff, 0x9b };
	static const guint8 global[16] = { 0x20 };
	static const guint8 sixtofour[16] = { 0x20, 0x02 };
	const guint8 *bytes = g_inet_address_to_bytes(address);

	if (g_inet_address_get_family(address) == G_SOCKET_FAMILY_IPV4)
		return ipv4_is_private(bytes);
	/* An IPv4 address inside an IPv6 one reaches that IPv4 host. */
	if (in_network(bytes, mapped, 96) || in_network(bytes, nat64, 96))
		return ipv4_is_private(bytes + 12);
	if (in_network(bytes, sixtofour, 16))
		return ipv4_is_private(bytes + 2);
	/* Only 2000::/3 is public; ::1, fc00::/7, fe80::/10, ff00::/8 and
	 * everything unassigned are not. */
	return !in_network(bytes, global, 3);
}

/* The checks on a web page's address that need no lookup. The name and
 * number checks also hold when a proxy resolves the host. */
static gboolean
check_web_target(const gchar *host, guint16 port, gboolean gemini, GError **error)
{
	g_autofree gchar *name = g_ascii_strdown(host, -1);
	g_autoptr(GInetAddress) address = NULL;
	struct in_addr number;
	gsize length = strlen(name);

	if (port != (gemini ? 1965 : 70)) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"A web page may only open the standard port %d. Open the address yourself to use port %u",
			gemini ? 1965 : 70, port);
		return FALSE;
	}
	if (length > 0 && name[length - 1] == '.')
		name[--length] = '\0';
	address = g_inet_address_new_from_string(name);
	/* inet_aton also reads the short and hexadecimal forms of IPv4 */
	if (address == NULL && inet_aton(name, &number) != 0)
		address = g_inet_address_new_from_bytes((const guint8 *)&number, G_SOCKET_FAMILY_IPV4);
	if (g_str_equal(name, "localhost") || g_str_has_suffix(name, ".localhost") ||
	    (address != NULL && gsurf_protocol_address_is_private(address))) {
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"A web page may not open the local or private host %s. Open the address yourself to allow it",
			host);
		return FALSE;
	}
	return TRUE;
}

/* Connect for a web page: every address the name resolves to is checked,
 * and the checked address itself is connected to, so a second lookup
 * cannot answer differently. A proxy resolves the name on its own side. */
static GSocketConnection *
connect_public(GSocketClient *client, GSocketConnectable *identity, const gchar *host,
	GProxyResolver *proxy, GCancellable *cancellable, GError **error)
{
	g_autoptr(GSocketAddressEnumerator) addresses = g_socket_connectable_proxy_enumerate(identity);
	g_autoptr(GError) last = NULL;
	gboolean refused = FALSE;

	if (proxy != NULL)
		g_object_set(addresses, "proxy-resolver", proxy, NULL);
	g_socket_client_set_timeout(client, ADDRESS_TIMEOUT);
	for (;;) {
		g_autoptr(GSocketAddress) address = NULL;
		g_autoptr(GError) failure = NULL;
		g_autoptr(GInetAddress) target = NULL;
		GSocketConnection *connection;
		gboolean proxied;

		address = g_socket_address_enumerator_next(addresses, cancellable, &failure);
		if (address == NULL) {
			if (failure != NULL) {
				g_clear_error(&last);
				last = g_steal_pointer(&failure);
			}
			break;
		}
		/* A proxy's own address may be private; what counts is the
		 * destination, which is a number when the proxy's protocol
		 * takes no names. */
		proxied = G_IS_PROXY_ADDRESS(address);
		if (proxied)
			target = g_inet_address_new_from_string(
				g_proxy_address_get_destination_hostname(G_PROXY_ADDRESS(address)));
		else if (G_IS_INET_SOCKET_ADDRESS(address))
			target = g_object_ref(g_inet_socket_address_get_address(G_INET_SOCKET_ADDRESS(address)));
		if (target != NULL ? gsurf_protocol_address_is_private(target) : !proxied) {
			refused = TRUE;
			continue;
		}
		/* A direct address is final: no second proxy lookup for it. */
		g_socket_client_set_enable_proxy(client, proxied);
		g_clear_error(&last);
		connection = g_socket_client_connect(client, G_SOCKET_CONNECTABLE(address),
			cancellable, &last);
		if (connection != NULL) {
			g_socket_set_timeout(g_socket_connection_get_socket(connection), REQUEST_TIMEOUT);
			return connection;
		}
		if (g_cancellable_is_cancelled(cancellable))
			break;
	}
	if (last != NULL)
		g_propagate_error(error, g_steal_pointer(&last));
	else if (refused)
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"A web page may not open %s: the name resolves to a local or private address. "
			"Open the address yourself to allow it", host);
	else
		g_set_error(error, G_IO_ERROR, G_IO_ERROR_HOST_NOT_FOUND, "No address found for %s", host);
	return NULL;
}

/* Fetch one response. Redirects remain visible links: no invisible
 * cross-protocol requests and no redirect loop can consume worker threads. */
static void
fetch_worker(GTask *task, gpointer source, gpointer task_data, GCancellable *cancellable)
{
	ProtocolRequest *request = task_data;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *host = NULL;
	g_autofree gchar *wire = NULL;
	g_autofree gchar *header = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *rendered = NULL;
	g_autofree gchar *command = NULL;
	g_autoptr(GSocketClient) client = g_socket_client_new();
	g_autoptr(GSocketConnection) socket = NULL;
	g_autoptr(GProxyResolver) proxy = NULL;
	g_autoptr(GIOStream) tls = NULL;
	g_autoptr(GSocketConnectable) identity = NULL;
	g_autoptr(GByteArray) bytes = g_byte_array_new();
	g_autoptr(GsurfProtocolResponse) response = g_new0(GsurfProtocolResponse, 1);
	GIOStream *stream;
	GInputStream *input;
	guint16 port;
	gchar item_type;
	gboolean gemini;
	gboolean menu = FALSE, attributes = FALSE;
	guchar buffer[8192];
	gssize count;

	wire = gsurf_protocol_request(request->uri, &host, &port, &item_type, &gemini, &error);
	if (wire == NULL)
		goto fail;
	/* Only a data block makes a request longer than its one line. The
	 * block is many lines of the address's choosing, so an address alone
	 * never sends one, wherever it came from. */
	if (!(request->flags & GSURF_PROTOCOL_FORM_DATA) && strchr(wire, '\n')[1] != '\0') {
		g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED,
			"Gopher+ form answers are only sent by submitting the form. Open the form's own address in a new tab and fill it in there");
		goto fail;
	}
	if (!(request->flags & GSURF_PROTOCOL_FROM_USER) &&
	    !check_web_target(host, port, gemini, &error))
		goto fail;
	response->uri = g_strdup(request->uri);
	response->status = 20;
	if (!gemini) {
		command = gsurf_gopher_command(wire, item_type);
		attributes = command != NULL && (*command == '!' || *command == '$');
		menu = item_type == '1' || item_type == '7';
	}
	/* Type 7 without search terms is a local input page, not a request. */
	if (!gemini && item_type == '7' && !attributes &&
	    strstr(wire, "\t1\r\n") == NULL &&
	    (strchr(wire, '\t') == NULL || strchr(wire, '\t')[1] == '\t')) {
		response->status = 10;
		response->meta = g_strdup("Search this Gopher index");
		goto done;
	}
	g_socket_client_set_timeout(client, REQUEST_TIMEOUT);
	if (request->proxy_uri != NULL && *request->proxy_uri != '\0') {
		proxy = g_simple_proxy_resolver_new(request->proxy_uri, NULL);
		g_socket_client_set_proxy_resolver(client, proxy);
	}
	identity = g_network_address_new(host, port);
	socket = request->flags & GSURF_PROTOCOL_FROM_USER ?
		g_socket_client_connect(client, identity, cancellable, &error) :
		connect_public(client, identity, host, proxy, cancellable, &error);
	if (socket == NULL)
		goto fail;
	stream = G_IO_STREAM(socket);
	if (gemini) {
		tls = g_tls_client_connection_new(stream, identity, &error);
		if (tls == NULL)
			goto fail;
		g_signal_connect(tls, "accept-certificate", G_CALLBACK(accept_certificate), NULL);
		if (!g_tls_connection_handshake(G_TLS_CONNECTION(tls), cancellable, &error))
			goto fail;
		if (g_tls_connection_get_protocol_version(G_TLS_CONNECTION(tls)) < G_TLS_PROTOCOL_VERSION_TLS_1_2) {
			g_set_error_literal(&error, G_TLS_ERROR, G_TLS_ERROR_HANDSHAKE,
				"Gemini requires TLS 1.2 or newer");
			goto fail;
		}
		if (!gsurf_protocol_check_pin(g_tls_connection_get_peer_certificate(G_TLS_CONNECTION(tls)),
			    host, port, request->trust_directory, &error))
			goto fail;
		stream = tls;
	}
	if (!g_output_stream_write_all(g_io_stream_get_output_stream(stream), wire,
	    strlen(wire), NULL, cancellable, &error))
		goto fail;
	input = g_io_stream_get_input_stream(stream);
	if (gemini) {
		header = read_header(input, cancellable, &error);
		if (header == NULL || !gsurf_protocol_parse_header(header,
		    &response->status, &response->meta, &error))
			goto fail;
		if (response->status / 10 != 2)
			goto done;
		response->mime = g_strdup(*response->meta != '\0' ? response->meta : "text/gemini; charset=utf-8");
		if (g_ascii_strncasecmp(response->mime, "text/", 5) == 0) {
			g_autofree gchar *charset = content_charset(response->mime);
			if (charset == NULL) {
				gchar *with_charset = g_strconcat(response->mime, "; charset=utf-8", NULL);
				g_free(response->mime);
				response->mime = with_charset;
			}
		}
	} else {
		switch (item_type) {
		case '0': response->mime = g_strdup("text/plain; charset=utf-8"); break;
		case '1': case '7': response->mime = g_strdup("text/html; charset=utf-8"); break;
		case 'g': response->mime = g_strdup("image/gif"); break;
		case 'h': response->mime = g_strdup("text/html; charset=utf-8"); break;
		default: response->mime = g_strdup("application/octet-stream"); break;
		}
		if (command != NULL && *command == '+' && command[1] != '\0') {
			g_free(response->mime);
			response->mime = g_strndup(command + 1, strcspn(command + 1, " "));
			menu = g_ascii_strcasecmp(response->mime, "application/gopher-menu") == 0;
			if (strchr(response->mime, '/') == NULL) {
				g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED,
					"Gopher+ view is not a MIME media type");
				goto fail;
			}
		}
	}
	count = 0;
	if (command != NULL && !gsurf_gopher_read(input, bytes, cancellable, &error))
		goto fail;
	while (command == NULL && (count = g_input_stream_read(input, buffer, sizeof(buffer), cancellable, &error)) > 0) {
		if (bytes->len + count > RESPONSE_LIMIT) {
			g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_NO_SPACE,
				"Protocol response exceeds the 32 MiB limit");
			goto fail;
		}
		g_byte_array_append(bytes, buffer, (guint)count);
	}
	if (count < 0)
		goto fail;
	if (attributes) {
		g_autofree gchar *valid = g_utf8_make_valid(bytes->len ? (const gchar *)bytes->data : "", bytes->len);
		rendered = gsurf_gopher_attributes(valid, request->uri);
		g_free(response->mime);
		response->mime = g_strdup("text/html; charset=utf-8");
		response->body = g_bytes_new(rendered, strlen(rendered));
		response->generated = TRUE;
	} else if ((!gemini && (menu || (command == NULL && item_type == '0'))) ||
	    (gemini && is_gemtext(response->mime))) {
		g_autofree gchar *valid = gemini ? gemtext_decode(bytes, response->mime, &error) :
			g_utf8_make_valid(bytes->len > 0 ? (const gchar *)bytes->data : "", bytes->len);
		if (valid == NULL)
			goto fail;
		text = gemini || command != NULL ? g_strdup(valid) : gopher_text(valid);
		if (gemini || menu) {
			rendered = gsurf_protocol_render(text, request->uri, !gemini);
			g_free(response->mime);
			response->mime = g_strdup("text/html; charset=utf-8");
			response->generated = TRUE;
		} else {
			rendered = g_strdup(text);
		}
		response->body = g_bytes_new(rendered, strlen(rendered));
	} else {
		if (!gemini && item_type == 'I' && command == NULL) {
			g_autofree gchar *content_type = g_content_type_guess(NULL, bytes->data, bytes->len, NULL);
			g_free(response->mime);
			response->mime = g_content_type_get_mime_type(content_type);
		}
		response->body = g_byte_array_free_to_bytes(g_steal_pointer(&bytes));
	}
done:
	if (g_cancellable_set_error_if_cancelled(cancellable, &error))
		goto fail;
	g_source_destroy(request->deadline);
	g_task_return_pointer(task, g_steal_pointer(&response), (GDestroyNotify)gsurf_protocol_response_free);
	return;
fail:
	g_source_destroy(request->deadline);
	if (g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED) &&
	    (request->caller_cancel == NULL || !g_cancellable_is_cancelled(request->caller_cancel))) {
		g_clear_error(&error);
		g_set_error_literal(&error, G_IO_ERROR, G_IO_ERROR_TIMED_OUT,
			"Protocol request exceeded its 30-second deadline");
	}
	g_task_return_error(task, g_steal_pointer(&error));
}

/* Forward caller cancellation without ever cancelling caller-owned objects
 * when our independent total deadline expires. */
static void
forward_cancel(GCancellable *caller, gpointer data)
{
	g_cancellable_cancel(G_CANCELLABLE(data));
}

/* Bound DNS, slow-drip responses and TLS handshakes as one transaction. */
static gboolean
request_expired(gpointer data)
{
	g_cancellable_cancel(G_CANCELLABLE(data));
	return G_SOURCE_REMOVE;
}

/* Start isolated worker I/O and deliver completion on the caller's context. */
void
gsurf_protocol_fetch_async(const gchar *uri, const gchar *trust_directory, const gchar *proxy_uri,
	GsurfProtocolFlags flags, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data)
{
	g_autoptr(GCancellable) internal_cancel = g_cancellable_new();
	g_autoptr(GTask) task = g_task_new(NULL, internal_cancel, callback, user_data);
	ProtocolRequest *request = g_new0(ProtocolRequest, 1);
	request->uri = g_strdup(uri);
	request->proxy_uri = g_strdup(proxy_uri);
	request->flags = flags;
	request->trust_directory = trust_directory != NULL ? g_strdup(trust_directory) :
		default_trust_directory();
	if (cancellable != NULL) {
		request->caller_cancel = g_object_ref(cancellable);
		request->cancel_handler = g_cancellable_connect(cancellable, G_CALLBACK(forward_cancel),
			g_object_ref(internal_cancel), g_object_unref);
	}
	request->deadline = g_timeout_source_new_seconds(REQUEST_TIMEOUT);
	g_source_set_callback(request->deadline, request_expired, g_object_ref(internal_cancel), g_object_unref);
	g_source_attach(request->deadline, g_task_get_context(task));
	/* Worker classifies timeout separately from caller cancellation. */
	g_task_set_check_cancellable(task, FALSE);
	g_task_set_task_data(task, request, request_free);
	g_task_run_in_thread(task, fetch_worker);
}

/* Transfer the response to the owner; GTask also propagates cancellation. */
GsurfProtocolResponse *
gsurf_protocol_fetch_finish(GAsyncResult *result, GError **error)
{
	return g_task_propagate_pointer(G_TASK(result), error);
}
