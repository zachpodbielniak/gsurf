/*
 * test-control-network.c - Hiding credentials in network events
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * gsurf-control-network.c is internal to the library, so it is compiled
 * in: addresses, headers, cookies and bodies with secrets in every place
 * the redaction knows, and ordinary values, which must stay readable.
 */

#include "../src/control/gsurf-control-network.c"

#define JWT "eyJhbGciOiJub25lIn0.eyJzdWIiOiJ6YWNoIn0.c2ln"

static void
test_uri(void)
{
	static const gchar *const cases[][2] = {
		{ "https://example.org/a/b?page=2&q=token#top", "https://example.org/a/b?page=2&q=token#top" },
		{ "https://me:pw@example.org/", "https://me:" REDACTED "@example.org/" },
		{ "https://me@example.org/x@y?z=@", "https://me@example.org/x@y?z=@" },
		{ "https://e.org/?access_token=abc&x=1", "https://e.org/?access_token=" REDACTED "&x=1" },
		{ "https://e.org/?X-Amz-Signature=ab", "https://e.org/?X-Amz-Signature=" REDACTED },
		{ "https://e.org/?api%5Fkey=ab&key=cd", "https://e.org/?api%5Fkey=" REDACTED "&key=" REDACTED },
		{ "https://e.org/cb#id_token=ab&n=1", "https://e.org/cb#id_token=" REDACTED "&n=1" },
		{ "https://e.org/?code=&keyword=dog", "https://e.org/?code=&keyword=dog" },
		{ "https://e.org/t/" JWT "/x", "https://e.org/t/" REDACTED "/x" },
		{ "/login?next=/home&sid=9", "/login?next=/home&sid=" REDACTED },
		{ "data:text/plain,hello", "data:text/plain,hello" },
		{ "", "" }
	};
	guint i;

	for (i = 0; i < G_N_ELEMENTS(cases); i++) {
		g_autofree gchar *safe = gsurf_control_redact_uri(cases[i][0]);

		g_assert_cmpstr(safe, ==, cases[i][1]);
	}
	g_assert_null(gsurf_control_redact_uri(NULL));
}

static void
test_event(void)
{
	static const gchar *const headers[][3] = {
		/* name, value, redacted value */
		{ "Authorization", "Bearer abc", "Bearer " REDACTED },
		{ "authorization", "abc", REDACTED },
		{ "Proxy-Authorization", "Basic abc", "Basic " REDACTED },
		{ "Cookie", "a=b", REDACTED },
		{ "Set-Cookie", "a=b; Path=/", REDACTED },
		{ "X-Api-Key", "abc", REDACTED },
		{ "x-goog-apikey", "abc", REDACTED },
		{ "X-CSRF-Token", "abc", REDACTED },
		{ "X-Session-Id", "abc", REDACTED },
		{ "Referer", "https://e.org/?token=abc", "https://e.org/?token=" REDACTED },
		{ "Location", "/cb?code=abc", "/cb?code=" REDACTED },
		{ "X-Custom", JWT, REDACTED },
		{ "WWW-Authenticate", "Bearer realm=\"x\"", "Bearer realm=\"x\"" },
		{ "Content-Type", "text/html", "text/html" },
		{ "Accept", "*/*", "*/*" }
	};
	JsonObject *data = json_object_new();
	JsonObject *in = json_object_new();
	JsonArray *cookies = json_array_new();
	JsonObject *cookie = json_object_new();
	guint i;

	for (i = 0; i < G_N_ELEMENTS(headers); i++)
		json_object_set_string_member(in, headers[i][0], headers[i][1]);
	json_object_set_string_member(cookie, "name", "theme");
	json_object_set_string_member(cookie, "value", "dark");
	json_array_add_object_element(cookies, cookie);
	json_object_set_object_member(data, "headers", in);
	json_object_set_array_member(data, "cookies", cookies);
	json_object_set_string_member(data, "uri", "https://e.org/?token=abc");
	json_object_set_string_member(data, "to", "https://e.org/?token=abc");
	json_object_set_string_member(data, "page", "https://e.org/?token=abc");
	json_object_set_string_member(data, "request_body", "abc");
	json_object_set_string_member(data, "response_body", "abc");

	gsurf_control_redact_network(data);
	for (i = 0; i < G_N_ELEMENTS(headers); i++)
		g_assert_cmpstr(json_object_get_string_member(in, headers[i][0]), ==, headers[i][2]);
	g_assert_cmpstr(json_object_get_string_member(cookie, "name"), ==, "theme");
	g_assert_cmpstr(json_object_get_string_member(cookie, "value"), ==, REDACTED);
	g_assert_cmpstr(json_object_get_string_member(data, "uri"), ==,
		"https://e.org/?token=" REDACTED);
	g_assert_cmpstr(json_object_get_string_member(data, "to"), ==,
		"https://e.org/?token=" REDACTED);
	g_assert_cmpstr(json_object_get_string_member(data, "page"), ==,
		"https://e.org/?token=" REDACTED);
	g_assert_false(json_object_has_member(data, "request_body"));
	g_assert_false(json_object_has_member(data, "response_body"));
	json_object_unref(data);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/control/network/uri", test_uri);
	g_test_add_func("/gsurf/control/network/event", test_event);
	return g_test_run();
}
