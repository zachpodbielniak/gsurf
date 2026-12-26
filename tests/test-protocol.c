/* SPDX-License-Identifier: AGPL-3.0-or-later */
#include "protocol/gsurf-protocol.h"
#include "protocol-server.h"
#include <string.h>

/* Every async test iterates only a private thread-default context. */
typedef struct {
	GMainLoop *loop;
	GsurfProtocolResponse *response;
	GError *error;
} FetchResult;

/* Capture ownership on the initiating context, exactly once. */
static void
fetched(GObject *source, GAsyncResult *result, gpointer data)
{
	FetchResult *fetch = data;
	fetch->response = gsurf_protocol_fetch_finish(result, &fetch->error);
	g_main_loop_quit(fetch->loop);
}

/* A stalled fixture cancels the operation while its socket read is pending. */
static gboolean
cancel_fetch(gpointer data)
{
	g_cancellable_cancel(G_CANCELLABLE(data));
	return G_SOURCE_REMOVE;
}

/* Timeouts fail the test rather than quietly skipping incomplete results. */
static gboolean
fetch_timeout(gpointer data)
{
	g_error("Protocol fixture did not finish within ten seconds");
	return G_SOURCE_REMOVE;
}

/* Fetch with an isolated context and an optional cancellation deadline. */
static GsurfProtocolResponse *
fetch_uri_flags(const gchar *uri, const gchar *pins, GsurfProtocolFlags flags,
	gboolean cancel, GError **error)
{
	g_autoptr(GMainContext) context = g_main_context_new();
	g_autoptr(GMainLoop) loop = g_main_loop_new(context, FALSE);
	g_autoptr(GCancellable) cancellable = g_cancellable_new();
	g_autoptr(GSource) timeout = g_timeout_source_new_seconds(10);
	g_autoptr(GSource) cancellation = g_timeout_source_new(100);
	FetchResult result = { loop, NULL, NULL };
	g_source_set_callback(timeout, fetch_timeout, NULL, NULL);
	g_source_attach(timeout, context);
	if (cancel) {
		g_source_set_callback(cancellation, cancel_fetch, cancellable, NULL);
		g_source_attach(cancellation, context);
	}
	g_main_context_push_thread_default(context);
	gsurf_protocol_fetch_async(uri, pins, "direct://", flags, cancellable, fetched, &result);
	g_main_loop_run(loop);
	g_main_context_pop_thread_default(context);
	g_source_destroy(timeout);
	g_source_destroy(cancellation);
	if (result.error != NULL)
		g_propagate_error(error, result.error);
	return result.response;
}

/* The same, as asked for by the user with gsurf's own form. */
static GsurfProtocolResponse *
fetch_uri(const gchar *uri, const gchar *pins, gboolean cancel, GError **error)
{
	return fetch_uri_flags(uri, pins, GSURF_PROTOCOL_FROM_USER | GSURF_PROTOCOL_FORM_DATA,
		cancel, error);
}

/* URI parsing preserves selector bytes and refuses request injection. */
static void
test_requests(void)
{
	const gchar *bad[] = { "https://example.org/", "gopher:///1", "gopher://u@host/",
		"gopher://host/0a%0Db", "gopher://host/0a%0Ab", "gopher://host/0a%00b",
		"gopher://host/1?q", "gemini://u@host/", "gemini://host:0/", "gemini://host/\r\nx", NULL };
	g_autofree gchar *host = NULL;
	g_autofree gchar *wire = NULL;
	gboolean gemini;
	gchar type;
	guint16 port;
	guint i;
	wire = gsurf_protocol_request("gopher://[::1]:7070/7search%09a%20b#local", &host, &port, &type, &gemini, NULL);
	g_assert_cmpstr(wire, ==, "search\ta b\r\n");
	g_assert_cmpstr(host, ==, "::1");
	g_assert_cmpuint(port, ==, 7070);
	g_assert_cmpint(type, ==, '7');
	g_assert_false(gemini);
	g_clear_pointer(&wire, g_free);
	g_clear_pointer(&host, g_free);
	wire = gsurf_protocol_request("GEMINI://example.org?q=a%20b#fragment", &host, &port, &type, &gemini, NULL);
	g_assert_cmpstr(wire, ==, "gemini://example.org/?q=a%20b\r\n");
	g_assert_cmpuint(port, ==, 1965);
	g_assert_true(gemini);
	for (i = 0; bad[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *bad_host = NULL;
		g_autofree gchar *result = gsurf_protocol_request(bad[i], &bad_host, &port, &type, &gemini, &error);
		g_assert_null(result);
		g_assert_nonnull(error);
	}
	{
		g_autofree gchar *path = g_strnfill(1024, 'x');
		g_autofree gchar *long_uri = g_strconcat("gemini://host/", path, NULL);
		g_clear_pointer(&wire, g_free);
		g_clear_pointer(&host, g_free);
		wire = gsurf_protocol_request(long_uri, &host, &port, &type, &gemini, NULL);
		g_assert_null(wire);
	}
}

/* Limit and status parsing tests include unknown-but-valid class members. */
static void
test_headers(void)
{
	const gchar *bad[] = { "", "2", "20", "20\ttext/gemini", "00 nope", "70 nope", "20 a\rb", "2x bad", "20 \xff", "20 \xc2\x85", NULL };
	gint status;
	g_autofree gchar *meta = NULL;
	g_autofree gchar *large = g_strnfill(1028, 'a');
	guint i;
	g_assert_true(gsurf_protocol_parse_header("29 text/gemini; lang=en", &status, &meta, NULL));
	g_assert_cmpint(status, ==, 29);
	g_assert_cmpstr(meta, ==, "text/gemini; lang=en");
	g_clear_pointer(&meta, g_free);
	g_assert_true(gsurf_protocol_parse_header("51", &status, &meta, NULL));
	g_assert_cmpstr(meta, ==, "");
	for (i = 0; bad[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		g_assert_false(gsurf_protocol_parse_header(bad[i], &status, &meta, &error));
		g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
	}
	memcpy(large, "20 ", 3);
	g_assert_false(gsurf_protocol_parse_header(large, &status, &meta, NULL));
}

/* Escaping, link resolution, literal preformatted markup and menu targets. */
static void
test_render(void)
{
	g_autofree gchar *html = gsurf_protocol_render(
		"#Title\n* one\n* two\n>quote\n```alt\n=>not a link\n<script>\n```\n"
		"=>../next?q=a&b Label <x>\n=>javascript:alert(1) Unsafe\n", "gemini://host/dir/page", FALSE);
	g_autofree gchar *menu = gsurf_protocol_render(
		"iWelcome <reader>\tfake\tfake\t0\n1Submenu\t/a ?b#c\tlocalhost\t70\n"
		"hWeb\tURL:https://example.org/?a&b\tunused\t70\n.\n", "gopher://host/", TRUE);
	g_assert_nonnull(strstr(html, "<h1>Title</h1>"));
	g_assert_nonnull(strstr(html, "<ul><li>one</li><li>two</li></ul>"));
	g_assert_nonnull(strstr(html, "<blockquote>quote</blockquote>"));
	g_assert_nonnull(strstr(html, "<pre>=&gt;not a link\n&lt;script&gt;"));
	g_assert_nonnull(strstr(html, "href=\"gemini://host/next?q=a&amp;b\""));
	g_assert_null(strstr(html, "href=\"javascript:"));
	g_assert_nonnull(strstr(menu, "Welcome &lt;reader&gt;"));
	g_assert_nonnull(strstr(menu, "gopher://localhost/1/a%20%3Fb%23c"));
	g_assert_nonnull(strstr(menu, "https://example.org/?a&amp;b"));
}

/* HTML form encoding must not leak field names or '+' into Gemini requests. */
static void
test_input(void)
{
	g_autofree gchar *gemini = gsurf_protocol_input_uri("gemini://host/search?gsurf-query=a+b%2Bc%26d", NULL);
	g_autofree gchar *gopher = gsurf_protocol_input_uri("gopher://host/7find?gsurf-query=one+two", NULL);
	g_autofree gchar *html = gsurf_protocol_input_page("gemini://host/", "Secret <value>", TRUE);
	g_assert_cmpstr(gemini, ==, "gemini://host/search?a%20b%2Bc%26d");
	g_assert_cmpstr(gopher, ==, "gopher://host/7find%09one%20two");
	g_assert_nonnull(strstr(html, "type='password'"));
	g_assert_nonnull(strstr(html, "Secret &lt;value&gt;"));
}

/* Loopback TCP verifies exact selector framing, binary data and dot-stuffing. */
static void
test_gopher(void)
{
	ProtocolServer server = { 0 };
	g_autofree gchar *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;
	const gchar *reply = "Hello\r\n..dot\r\n.\r\n";
	g_autofree gchar *body = NULL;
	protocol_server_start(&server, reply, strlen(reply), NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/0text#local", server.port);
	response = fetch_uri(uri, NULL, FALSE, &error);
	g_assert_no_error(error);
	g_assert_nonnull(response);
	protocol_server_stop(&server);
	g_assert_cmpstr(server.request, ==, "text\r\n");
	body = g_strndup(g_bytes_get_data(response->body, NULL), g_bytes_get_size(response->body));
	g_assert_cmpstr(body, ==, "Hello\n.dot\n");
	g_free(server.request);
}

/* Binary NULs and terminator-looking octets must survive unchanged. */
static void
test_binary(void)
{
	ProtocolServer server = { 0 };
	const gchar reply[] = { '\0', '\r', '\n', '.', '\r', '\n', '\xff' };
	g_autofree gchar *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;
	protocol_server_start(&server, reply, sizeof(reply), NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/9binary", server.port);
	response = fetch_uri(uri, NULL, FALSE, &error);
	g_assert_no_error(error);
	protocol_server_stop(&server);
	g_assert_cmpmem(g_bytes_get_data(response->body, NULL), g_bytes_get_size(response->body), reply, sizeof(reply));
	g_free(server.request);
}

/* TLS fixtures exercise first use, pin reuse, and changed-cert rejection. */
static void
test_gemini(void)
{
	g_autofree gchar *pins = g_dir_make_tmp("gsurf-protocol-pins-XXXXXX", NULL);
	guint16 port = 0;
	guint i;
	for (i = 0; i < 3; i++) {
		ProtocolServer server = { 0 };
		g_autofree gchar *uri = NULL;
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfProtocolResponse) response = NULL;
		const gchar *reply = "20 text/gemini\r\n# Capsule\n=> /next Next\n";
		server.port = port;
		protocol_server_start(&server, reply, strlen(reply), i == 2 ?
			"tests/fixtures/gemini-changed.pem" : "tests/fixtures/gemini-server.pem");
		port = server.port;
		uri = g_strdup_printf("gemini://127.0.0.1:%u/start#fragment", port);
		response = fetch_uri(uri, pins, FALSE, &error);
		protocol_server_stop(&server);
		if (i == 2) {
			g_assert_null(response);
			g_assert_error(error, G_TLS_ERROR, G_TLS_ERROR_BAD_CERTIFICATE);
			g_assert_nonnull(strstr(error->message, "certificate changed"));
		} else {
			g_autofree gchar *body = NULL;
			g_autofree gchar *expected = g_strdup_printf("gemini://127.0.0.1:%u/start\r\n", port);
			g_assert_no_error(error);
			g_assert_cmpstr(server.request, ==, expected);
			body = g_strndup(g_bytes_get_data(response->body, NULL), g_bytes_get_size(response->body));
			g_assert_nonnull(strstr(body, "<h1> Capsule</h1>"));
		}
		g_free(server.request);
	}
	protocol_remove_directory(pins);
}

/* An empty pin file (a first-use write that failed) is not a pin that
 * mismatches every certificate for ever: the next visit pins (#550). */
static void
test_gemini_empty_pin(void)
{
	g_autofree gchar *pins = g_dir_make_tmp("gsurf-protocol-empty-pin-XXXXXX", NULL);
	ProtocolServer server = { 0 };
	g_autofree gchar *uri = NULL;
	g_autofree gchar *identity = NULL;
	g_autofree gchar *key = NULL;
	g_autofree gchar *pin = NULL;
	g_autofree gchar *saved = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;
	const gchar *reply = "20 text/gemini\r\n# Capsule\n";

	protocol_server_start(&server, reply, strlen(reply), "tests/fixtures/gemini-server.pem");
	identity = g_strdup_printf("127.0.0.1:%u", server.port);
	key = g_compute_checksum_for_string(G_CHECKSUM_SHA256, identity, -1);
	pin = g_build_filename(pins, key, NULL);
	g_assert_true(g_file_set_contents(pin, "", 0, NULL));
	uri = g_strdup_printf("gemini://127.0.0.1:%u/", server.port);
	response = fetch_uri(uri, pins, FALSE, &error);
	protocol_server_stop(&server);
	g_assert_no_error(error);
	g_assert_nonnull(response);
	g_assert_true(g_file_get_contents(pin, &saved, NULL, NULL));
	g_assert_cmpuint(strlen(saved), ==, 64);   /* a SHA-256 in hex */
	g_free(server.request);
	protocol_remove_directory(pins);
}

/* Headers may terminate without a body; failures must be distinguishable
 * from valid input/redirect/error statuses. No external network is used. */
static void
test_gemini_statuses(void)
{
	const gchar *replies[] = { "10 Search\r\n", "11 Password\r\n", "30 ../next\r\n",
		"51 Missing\r\n", "60 Certificate\r\n", "20 text/gemini\n", "20 partial", NULL };
	const gint statuses[] = { 10, 11, 30, 51, 60 };
	g_autofree gchar *pins = g_dir_make_tmp("gsurf-protocol-status-XXXXXX", NULL);
	guint i;
	for (i = 0; replies[i] != NULL; i++) {
		ProtocolServer server = { 0 };
		g_autofree gchar *uri = NULL;
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfProtocolResponse) response = NULL;
		protocol_server_start(&server, replies[i], strlen(replies[i]), "tests/fixtures/gemini-server.pem");
		uri = g_strdup_printf("gemini://127.0.0.1:%u/", server.port);
		response = fetch_uri(uri, pins, FALSE, &error);
		protocol_server_stop(&server);
		if (i < G_N_ELEMENTS(statuses)) {
			g_assert_no_error(error);
			g_assert_cmpint(response->status, ==, statuses[i]);
		} else {
			g_assert_null(response);
			g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
		}
		g_free(server.request);
	}
	protocol_remove_directory(pins);
}

/* Cancelling a pending read must complete on the private context promptly. */
static void
test_cancellation(void)
{
	ProtocolServer server = { 0 };
	g_autofree gchar *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;
	server.stall = TRUE;
	protocol_server_start(&server, "", 0, NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/0wait", server.port);
	response = fetch_uri(uri, NULL, TRUE, &error);
	g_assert_null(response);
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
	protocol_server_stop(&server);
	g_free(server.request);
}

/* Empty pages and non-UTF-8 charsets must not crash or silently mojibake. */
static void
test_gemtext_charset(void)
{
	const gchar *replies[] = { "20 text/gemini\r\n", "20 text/gemini; charset=\"ISO-8859-1\"\r\n# caf\xe9\n",
		"20 text/gemini; charset=not-a-charset\r\n# bad\n", "20 text/plain\r\ncaf\xc3\xa9\n", NULL };
	g_autofree gchar *pins = g_dir_make_tmp("gsurf-protocol-charset-XXXXXX", NULL);
	guint i;
	for (i = 0; replies[i] != NULL; i++) {
		ProtocolServer server = { 0 };
		g_autofree gchar *uri = NULL;
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfProtocolResponse) response = NULL;
		protocol_server_start(&server, replies[i], strlen(replies[i]), "tests/fixtures/gemini-server.pem");
		uri = g_strdup_printf("gemini://127.0.0.1:%u/", server.port);
		response = fetch_uri(uri, pins, FALSE, &error);
		protocol_server_stop(&server);
		if (i == 2) {
			g_assert_null(response);
			g_assert_error(error, G_CONVERT_ERROR, G_CONVERT_ERROR_NO_CONVERSION);
		} else {
			g_autofree gchar *body = NULL;
			g_assert_no_error(error);
			g_assert_nonnull(response);
			body = g_strndup(g_bytes_get_data(response->body, NULL), g_bytes_get_size(response->body));
			g_assert_nonnull(strstr(body, i == 0 ? "</body></html>" : "caf\xc3\xa9"));
			if (i == 3)
				g_assert_cmpstr(response->mime, ==, "text/plain; charset=utf-8");
		}
		g_free(server.request);
	}
	protocol_remove_directory(pins);
}

/* The bounded transport must reject oversize data, not return partial bytes. */
static void
test_response_limit(void)
{
	ProtocolServer server = { 0 };
	g_autofree gchar *reply = g_malloc0(32 * 1024 * 1024 + 1);
	g_autofree gchar *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;
	server.fragment_size = 8192;
	protocol_server_start(&server, reply, 32 * 1024 * 1024 + 1, NULL);
	uri = g_strdup_printf("gopher://127.0.0.1:%u/9large", server.port);
	response = fetch_uri(uri, NULL, FALSE, &error);
	g_assert_null(response);
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NO_SPACE);
	protocol_server_stop(&server);
	g_free(server.request);
}

/* Register the hermetic protocol contract independently of display tests. */
/* Type-7 ASK submissions with an empty search slot carry answer data;
 * they must not loop back to the local ordinary search prompt. */
static void
test_plus_index_ask(void)
{
	ProtocolServer server = { 0 };
	g_autofree gchar *form = NULL;
	g_autofree gchar *uri = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;
	const gchar *expected = "index\t\t+\t1\r\n+-1\r\nanswer\r\n.\r\n";
	server.request_length = strlen(expected);
	protocol_server_start(&server, "+0\r\n", 4, NULL);
	form = g_strdup_printf("gopher://127.0.0.1:%u/7index%%09%%09%%3F?gsurf-ask-0-a=answer", server.port);
	uri = gsurf_protocol_input_uri(form, &error);
	g_assert_no_error(error);
	response = fetch_uri(uri, NULL, FALSE, &error);
	protocol_server_stop(&server);
	g_assert_no_error(error);
	g_assert_cmpint(response->status, ==, 20);
	g_assert_cmpstr(server.request, ==, expected);
	g_free(server.request);
}
/* Capability markers and directory attributes preserve endpoints, escape
 * metadata, and select MIME views without accidentally treating them as menus. */
static void
test_plus_metadata(void)
{
	g_autofree gchar *menu = gsurf_protocol_render(
		"0File\tdoc\thost\t70\t+\n0Form\task\thost\t70\t?\n"
		":Picture\tpic\thost\t70\t+\n", "gopher://host/", TRUE);
	g_autofree gchar *html = gsurf_gopher_attributes(
		"+INFO: 0File\tdoc\tother\t7070\t+\r\n+ABSTRACT:\r\n <script>\r\n"
		"+VIEWS:\r\n text/plain De_DE: <1k>\r\n+ASK:\r\n Ask: Value\r\n",
		"gopher://host/1dir%09%09$");
	g_autofree gchar *host = NULL;
	g_autofree gchar *wire = NULL;
	g_autofree gchar *root = gsurf_gopher_uri("gopher://host/", "+");
	gchar type;
	guint16 port;
	gboolean gemini;
	g_assert_nonnull(strstr(menu, "/0doc%09%09%2B"));
	g_assert_nonnull(strstr(menu, "/0ask%09%09%3F"));
	g_assert_nonnull(strstr(menu, "/%3Apic%09%09%21"));
	g_assert_nonnull(strstr(html, "&lt;script&gt;"));
	g_assert_null(strstr(html, "<script>"));
	g_assert_nonnull(strstr(html, "gopher://other:7070/0doc%09%09%2Btext/plain%20De_DE"));
	g_assert_null(strstr(html, "<form"));
	g_assert_cmpstr(root, ==, "gopher://host/1%09%09%2B");
	wire = gsurf_protocol_request("gopher://host/%3Apic%09%09%2Bimage/png", &host, &port, &type, &gemini, NULL);
	g_assert_cmpint(type, ==, ':');
	g_assert_cmpstr(wire, ==, "pic\t+image/png\r\n");
	g_clear_pointer(&wire, g_free);
	g_clear_pointer(&host, g_free);
	wire = gsurf_protocol_request("gopher://host/7find%09%09!+ABSTRACT", &host, &port, &type, &gemini, NULL);
	g_assert_cmpstr(wire, ==, "find\t\t!+ABSTRACT\r\n");
}

/* Positive-length and dot-framed responses must complete before EOF;
 * an incomplete plus header remains cancellable on the private context. */
static void
test_plus_lifecycle(void)
{
	const gchar *replies[] = { "+2\r\nOK", "+-1\r\nOK\r\n.\r\n", "+" };
	guint i;
	for (i = 0; i < G_N_ELEMENTS(replies); i++) {
		ProtocolServer server = { 0 };
		g_autofree gchar *uri = NULL;
		g_autoptr(GsurfProtocolResponse) response = NULL;
		g_autoptr(GError) error = NULL;
		server.hold_open = TRUE;
		protocol_server_start(&server, replies[i], strlen(replies[i]), NULL);
		uri = g_strdup_printf("gopher://127.0.0.1:%u/0text%%09%%09+", server.port);
		response = fetch_uri(uri, NULL, i == 2, &error);
		protocol_server_stop(&server);
		if (i == 2) {
			g_assert_null(response);
			g_assert_error(error, G_IO_ERROR, G_IO_ERROR_CANCELLED);
		} else {
			g_assert_no_error(error);
			g_assert_nonnull(response);
		}
		g_free(server.request);
	}
}
/* Gopher+ framing is independent of item type, and fixed/EOF bodies must
 * retain literal dots and binary NULs. Malformed blocks fail closed. */
static void
test_plus_framing(void)
{
	const gchar *replies[] = { "+3\r\na.bignored", "+-2\r\n.\r\n", "+-1\r\n..dot\r\n.\r\nignored",
		"+0\r\n", "+5\r\nshort", "+5\r\nno", "+-1\r\nno terminator", "+-3\r\n",
		"+33554433\r\n", "+999999999999999999999\r\n", "+3\nabc", "--1\r\n1 <admin>\r\nMissing\r\n.\r\n", NULL };
	const gchar *expected[] = { "a.b", ".\r\n", ".dot\r\n", "", "short" };
	guint i;
	for (i = 0; replies[i] != NULL; i++) {
		g_autoptr(GInputStream) input = g_memory_input_stream_new_from_data(replies[i], strlen(replies[i]), NULL);
		g_autoptr(GByteArray) bytes = g_byte_array_new();
		g_autoptr(GError) error = NULL;
		gboolean result = gsurf_gopher_read(input, bytes, NULL, &error);
		if (i < G_N_ELEMENTS(expected)) {
			g_assert_true(result);
			g_assert_no_error(error);
			g_assert_cmpmem(bytes->data, bytes->len, expected[i], strlen(expected[i]));
		} else {
			g_assert_false(result);
			g_assert_nonnull(error);
		}
	}
	{
		const gchar binary[] = "+4\r\n\0.\r\n";
		g_autoptr(GInputStream) input = g_memory_input_stream_new_from_data(binary, sizeof(binary) - 1, NULL);
		g_autoptr(GByteArray) bytes = g_byte_array_new();
		g_assert_true(gsurf_gopher_read(input, bytes, NULL, NULL));
		g_assert_cmpmem(bytes->data, bytes->len, binary + 4, 4);
	}
}

/* Exercise the real TCP worker, MIME selection, command positioning and
 * attribute rendering, including a plus search and an ordinary '+' file. */
static void
test_plus_transport(void)
{
	const gchar *paths[] = { "0doc%09%09+", "1dir%09%09+text/plain", "7find%09words%09+",
		"0doc%09%09!", "0plain", "0bad%09%09+", NULL };
	const gchar *replies[] = { "+3\r\n.\r\n", "+5\r\nplain", "+-1\r\niFound\tx\tx\t0\r\n.\r\n",
		"+-2\r\n+INFO: 0Doc\tdoc\tlocalhost\t70\t+\r\n+VIEWS:\r\n text/plain: <5k>\r\n",
		"+hello\r\n.\r\n", "+10\r\nshort" };
	const gchar *wires[] = { "doc\t+\r\n", "dir\t+text/plain\r\n", "find\twords\t+\r\n",
		"doc\t!\r\n", "plain\r\n", "bad\t+\r\n" };
	guint i;
	for (i = 0; paths[i] != NULL; i++) {
		ProtocolServer server = { 0 };
		g_autofree gchar *uri = NULL;
		g_autofree gchar *body = NULL;
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfProtocolResponse) response = NULL;
		protocol_server_start(&server, replies[i], strlen(replies[i]), NULL);
		uri = g_strdup_printf("gopher://127.0.0.1:%u/%s", server.port, paths[i]);
		response = fetch_uri(uri, NULL, FALSE, &error);
		protocol_server_stop(&server);
		g_assert_cmpstr(server.request, ==, wires[i]);
		g_free(server.request);
		if (i == 5) {
			g_assert_null(response);
			g_assert_error(error, G_IO_ERROR, G_IO_ERROR_INVALID_DATA);
			continue;
		}
		g_assert_no_error(error);
		body = g_strndup(g_bytes_get_data(response->body, NULL), g_bytes_get_size(response->body));
		if (i == 0)
			g_assert_cmpstr(body, ==, ".\r\n");
		if (i == 1) {
			g_assert_cmpstr(response->mime, ==, "text/plain");
			g_assert_cmpstr(body, ==, "plain");
		}
		if (i == 2)
			g_assert_nonnull(strstr(body, "Found"));
		if (i == 3)
			g_assert_nonnull(strstr(body, "%09%09%2Btext/plain"));
		if (i == 4)
			g_assert_cmpstr(body, ==, "+hello\n");
	}
}

/* URI and form round trips retain search slots and dot-stuff answers, while
 * injection outside the explicitly framed ASK payload remains prohibited. */
static void
test_plus_forms(void)
{
	g_autofree gchar *root = gsurf_gopher_request("", '1', NULL);
	g_autofree gchar *uri = gsurf_protocol_input_uri("gopher://host/0ask%09%09%3F?gsurf-ask-0-a=A%26B&gsurf-ask-1-l=.%0D%0Atwo", NULL);
	g_autofree gchar *wire = NULL;
	g_autofree gchar *host = NULL;
	g_autofree gchar *search = gsurf_protocol_input_uri("gopher://host/7find%09%09%2B?gsurf-query=words", NULL);
	g_autofree gchar *html = gsurf_gopher_attributes("+ASK:\n Ask: Name\tDefault\n AskP: Secret\n AskL: Details\n Choose: Color\tRed\tBlue\n Select: Flag:1\n", "gopher://host/0ask%09%09%3F");
	gboolean gemini;
	gchar type;
	guint16 port;
	const gchar *bad[] = { "x\t\t+\t1\r\n+-1\r\n.\r\nINJECT\r\n.\r\n",
		"x\t\t+\t1\r\n+-1\r\na\nb\r\n.\r\n", "x\r\nother", "x\t\t+\t1", NULL };
	guint i;
	g_assert_cmpstr(root, ==, "\r\n");
	{
		g_autofree gchar *empty_uri = gsurf_protocol_input_uri(
			"gopher://host/0ask%09%09%3F?gsurf-ask-0-a=&gsurf-ask-1-a=next&gsurf-ask-2-l=", NULL);
		g_autofree gchar *empty_host = NULL;
		g_autofree gchar *empty_wire = gsurf_protocol_request(empty_uri, &empty_host, &port, &type, &gemini, NULL);
		g_autofree gchar *empty_html = gsurf_gopher_attributes("+INFO: \n+INFO: i\n+ASK:\n Ask:\n", "gopher://host/0ask");
		g_assert_cmpstr(empty_wire, ==, "ask\t+\t1\r\n+-1\r\n\r\nnext\r\n0\r\n.\r\n");
		g_assert_nonnull(strstr(empty_html, "<button>Submit</button>"));
	}
	g_assert_nonnull(uri);
	wire = gsurf_protocol_request(uri, &host, &port, &type, &gemini, NULL);
	g_assert_cmpstr(wire, ==, "ask\t+\t1\r\n+-1\r\nA&B\r\n2\r\n..\r\ntwo\r\n.\r\n");
	g_assert_cmpstr(search, ==, "gopher://host/7find%09words%09%2B");
	g_assert_nonnull(strstr(html, "type='password'"));
	g_assert_nonnull(strstr(html, "<textarea"));
	g_assert_nonnull(strstr(html, "value=\"Blue\""));
	g_assert_nonnull(strstr(html, "<button>Submit</button>"));
	for (i = 0; bad[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		g_autofree gchar *result = gsurf_gopher_request(bad[i], '0', &error);
		g_assert_null(result);
		g_assert_nonnull(error);
	}
	g_clear_pointer(&html, g_free);
	html = gsurf_gopher_attributes("+ASK:\n ChooseF: File\n", "gopher://host/0ask");
	g_assert_null(strstr(html, "<button>Submit</button>"));
}

/* A resolver that gives every name the addresses of the test. */
typedef struct { GResolver parent; const gchar *const *answers; guint lookups; } FixedResolver;
typedef struct { GResolverClass parent; } FixedResolverClass;
static GType fixed_resolver_get_type(void);
G_DEFINE_TYPE(FixedResolver, fixed_resolver, G_TYPE_RESOLVER)

static GList *
fixed_resolver_lookup(GResolver *resolver, const gchar *hostname, GCancellable *cancellable,
	GError **error)
{
	FixedResolver *self = (FixedResolver *)resolver;
	GList *result = NULL;
	guint i;

	self->lookups++;
	for (i = 0; self->answers[i] != NULL; i++)
		result = g_list_append(result, g_inet_address_new_from_string(self->answers[i]));
	return result;
}

static GList *
fixed_resolver_lookup_with_flags(GResolver *resolver, const gchar *hostname,
	GResolverNameLookupFlags flags, GCancellable *cancellable, GError **error)
{
	return fixed_resolver_lookup(resolver, hostname, cancellable, error);
}

static void
fixed_resolver_class_init(FixedResolverClass *klass)
{
	GResolverClass *resolver_class = G_RESOLVER_CLASS(klass);

	resolver_class->lookup_by_name = fixed_resolver_lookup;
	resolver_class->lookup_by_name_with_flags = fixed_resolver_lookup_with_flags;
}

static void
fixed_resolver_init(FixedResolver *self)
{
}

/* Which addresses a web page may not reach, IPv4 inside IPv6 included. */
static void
test_private_addresses(void)
{
	const gchar *private_hosts[] = { "0.0.0.0", "10.1.2.3", "100.64.0.1", "100.127.255.255",
		"127.0.0.1", "127.255.0.1", "169.254.169.254", "172.16.0.1", "172.31.255.1",
		"192.168.1.1", "198.19.0.1", "224.0.0.1", "255.255.255.255", "::", "::1",
		"::ffff:127.0.0.1", "::127.0.0.1", "64:ff9b::7f00:1", "2002:7f00:1::1",
		"2002:c0a8:101::1", "fc00::1", "fd12::1", "fe80::1", "fec0::1", "ff02::1", NULL };
	const gchar *public_hosts[] = { "1.1.1.1", "9.255.255.255", "11.0.0.1", "100.63.255.255",
		"100.128.0.1", "172.15.0.1", "172.32.0.1", "192.167.1.1", "198.17.0.1",
		"198.20.0.1", "223.255.255.1", "::ffff:1.1.1.1", "2002:101:101::1",
		"2606:4700:4700::1111", NULL };
	guint i;

	for (i = 0; private_hosts[i] != NULL; i++) {
		g_autoptr(GInetAddress) address = g_inet_address_new_from_string(private_hosts[i]);

		g_test_message("%s", private_hosts[i]);
		g_assert_true(gsurf_protocol_address_is_private(address));
	}
	for (i = 0; public_hosts[i] != NULL; i++) {
		g_autoptr(GInetAddress) address = g_inet_address_new_from_string(public_hosts[i]);

		g_test_message("%s", public_hosts[i]);
		g_assert_false(gsurf_protocol_address_is_private(address));
	}
}

/* An address a web page chose: only the standard port, no local host in any
 * spelling, no name that resolves to one, and no data block. */
static void
test_web_origin(void)
{
	const gchar *const local[] = { "127.0.0.1", "192.168.1.1", "::1", NULL };
	const gchar *uris[] = { "gopher://example.org:6379/0x", "gopher://example.org:1965/0x",
		"gemini://example.org:70/", "gopher://localhost/0x", "gopher://LOCALHOST./0x",
		"gopher://a.localhost/0x", "gopher://127.0.0.1/0x", "gopher://127.1/0x",
		"gopher://2130706433/0x", "gopher://0x7f.1/0x", "gopher://local%68ost/0x",
		"gopher://[::1]/0x", "gopher://[::ffff:127.0.0.1]/0x", "gemini://192.168.1.1/",
		"gopher://rebound.example/0x", "gemini://rebound.example/", NULL };
	g_autoptr(GResolver) previous = g_resolver_get_default();
	FixedResolver *resolver = g_object_new(fixed_resolver_get_type(), NULL);
	guint i;

	resolver->answers = local;
	g_resolver_set_default(G_RESOLVER(resolver));
	for (i = 0; uris[i] != NULL; i++) {
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfProtocolResponse) response = fetch_uri_flags(uris[i], NULL,
			GSURF_PROTOCOL_FROM_WEB, FALSE, &error);

		g_test_message("%s", uris[i]);
		g_assert_null(response);
		g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
	}
	/* Only the two names were looked up, each once. */
	g_assert_cmpuint(resolver->lookups, ==, 2);
	g_resolver_set_default(previous);
	g_object_unref(resolver);
}

/* The user reaches a local server on any port, but a data block takes the
 * form: an address that carries one is refused before connecting. */
static void
test_form_data_flag(void)
{
	ProtocolServer server = { 0 };
	g_autofree gchar *form = NULL;
	g_autofree gchar *ask = NULL;
	g_autofree gchar *plain = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GsurfProtocolResponse) response = NULL;

	protocol_server_start(&server, "hello", 5, NULL);
	form = g_strdup_printf("gopher://127.0.0.1:%u/0ask%%09%%09%%3F?gsurf-ask-0-a=x", server.port);
	ask = gsurf_protocol_input_uri(form, &error);
	g_assert_no_error(error);
	response = fetch_uri_flags(ask, NULL, GSURF_PROTOCOL_FROM_USER, FALSE, &error);
	g_assert_null(response);
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_PERMISSION_DENIED);
	g_clear_error(&error);

	/* The listener's one connection is still there for this. */
	plain = g_strdup_printf("gopher://127.0.0.1:%u/0x", server.port);
	response = fetch_uri_flags(plain, NULL, GSURF_PROTOCOL_FROM_USER, FALSE, &error);
	protocol_server_stop(&server);
	g_assert_no_error(error);
	g_assert_nonnull(response);
	g_assert_false(response->generated);
	g_assert_cmpstr(server.request, ==, "x\r\n");
	g_free(server.request);
}
int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/protocol/private-addresses", test_private_addresses);
	g_test_add_func("/protocol/web-origin", test_web_origin);
	g_test_add_func("/protocol/form-data-flag", test_form_data_flag);
	g_test_add_func("/protocol/plus-index-ask", test_plus_index_ask);
	g_test_add_func("/protocol/plus-metadata", test_plus_metadata);
	g_test_add_func("/protocol/plus-lifecycle", test_plus_lifecycle);
	g_test_add_func("/protocol/plus-framing", test_plus_framing);
	g_test_add_func("/protocol/plus-transport", test_plus_transport);
	g_test_add_func("/protocol/plus-forms", test_plus_forms);
	g_test_add_func("/protocol/requests", test_requests);
	g_test_add_func("/protocol/headers", test_headers);
	g_test_add_func("/protocol/render", test_render);
	g_test_add_func("/protocol/input", test_input);
	g_test_add_func("/protocol/gopher", test_gopher);
	g_test_add_func("/protocol/binary", test_binary);
	g_test_add_func("/protocol/gemini", test_gemini);
	g_test_add_func("/protocol/gemini-empty-pin", test_gemini_empty_pin);
	g_test_add_func("/protocol/gemini-statuses", test_gemini_statuses);
	g_test_add_func("/protocol/cancellation", test_cancellation);
	g_test_add_func("/protocol/gemtext-charset", test_gemtext_charset);
	g_test_add_func("/protocol/response-limit", test_response_limit);
	return g_test_run();
}
