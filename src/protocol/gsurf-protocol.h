/* SPDX-License-Identifier: AGPL-3.0-or-later */
#ifndef GSURF_PROTOCOL_H
#define GSURF_PROTOCOL_H

#include <gio/gio.h>

G_BEGIN_DECLS

/* Private Gopher+ helpers shared by the transport and script-free renderer. */
gchar *gsurf_gopher_request(const gchar *selector, gchar type, GError **error);
gchar *gsurf_gopher_command(const gchar *wire, gchar type);
gboolean gsurf_gopher_read(GInputStream *input, GByteArray *bytes,
	GCancellable *cancel, GError **error);
gchar *gsurf_gopher_uri(const gchar *uri, const gchar *command);
gchar *gsurf_gopher_attributes(const gchar *text, const gchar *uri);
gchar *gsurf_gopher_ask_uri(const gchar *uri, GError **error);

/* Private library contract shared by WebKit backends and hermetic tests.
 * A result owns its bytes and strings. Gemini status/meta are retained for
 * native input and redirect handling; Gopher content uses status 20. */
typedef struct {
	GBytes *body;
	gchar *mime;
	gchar *meta;
	gchar *uri;
	gint status;
	gboolean generated; /* gsurf rendered @body (menu, Gemtext, attributes) */
} GsurfProtocolResponse;

/* What a fetch may do, by who asked for it. No flag is the safe case: a web
 * page chose the address, so only the protocol's own port on a public host
 * is contacted, and never with a Gopher+ data block. */
typedef enum {
	GSURF_PROTOCOL_FROM_WEB  = 0,
	GSURF_PROTOCOL_FROM_USER = 1 << 0, /* any host and port */
	GSURF_PROTOCOL_FORM_DATA = 1 << 1  /* gsurf's own ASK form was submitted */
} GsurfProtocolFlags;

void gsurf_protocol_response_free(GsurfProtocolResponse *response);
G_DEFINE_AUTOPTR_CLEANUP_FUNC(GsurfProtocolResponse, gsurf_protocol_response_free)

/* Captures the thread-default context; all socket I/O runs on a GTask worker.
 * trust_directory is a private pin directory, or NULL for the user default.
 * proxy_uri overrides GIO's system proxy resolver; direct:// disables proxies.
 * flags say who asked for the address; refusals come back as errors.
 * Cancellation interrupts connects, handshakes, reads and writes. */
void gsurf_protocol_fetch_async(const gchar *uri, const gchar *trust_directory, const gchar *proxy_uri,
	GsurfProtocolFlags flags, GCancellable *cancellable, GAsyncReadyCallback callback, gpointer user_data);
GsurfProtocolResponse *gsurf_protocol_fetch_finish(GAsyncResult *result, GError **error);

/* Whether an address is no public Internet host: loopback, private,
 * link-local, multicast, reserved, or IPv6 carrying such an IPv4 address. */
gboolean gsurf_protocol_address_is_private(GInetAddress *address);

/* Whether a certificate is pinned for the gemini server of @uri in
 * @directory (NULL: the shared, persistent pins). */
gboolean gsurf_protocol_has_pin(const gchar *uri, const gchar *directory);

/* Pure parsers/renderers, also used by the transport regression suite. */
gchar *gsurf_protocol_request(const gchar *uri, gchar **host, guint16 *port,
	gchar *item_type, gboolean *gemini, GError **error);
gboolean gsurf_protocol_parse_header(const gchar *header, gint *status,
	gchar **meta, GError **error);
gchar *gsurf_protocol_render(const gchar *text, const gchar *uri, gboolean menu);
gchar *gsurf_protocol_input_page(const gchar *uri, const gchar *prompt, gboolean sensitive);
gchar *gsurf_protocol_message_page(const gchar *title, const gchar *message,
	const gchar *link);
gchar *gsurf_protocol_input_uri(const gchar *uri, GError **error);
gboolean gsurf_protocol_check_pin(GTlsCertificate *certificate,
	const gchar *host, guint16 port, const gchar *directory, GError **error);

G_END_DECLS
#endif
