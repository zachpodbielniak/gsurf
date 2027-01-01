/*
 * gsurf-control-network.c - Hiding credentials in network events
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A subscriber to the "network" topic that did not ask for secrets gets
 * every event with its credentials replaced by REDACTED: the values of
 * headers, query parameters and cookies whose name says they are one, a
 * URL's password, and anything shaped like a JSON Web Token wherever it
 * stands. It is a list of names and shapes, not a proof: a token in a
 * URL's path, or under a name that does not say so, stays.
 */

#include "control/gsurf-control-private.h"

#include <string.h>

#define REDACTED "[redacted]"

/* Names of headers and parameters that hold a credential when they
 * contain one of these (compared in lower case, '_' as '-'). */
static const gchar *const secret_words[] = {
	"auth", "token", "secret", "session", "cookie", "password", "passwd", "credential",
	"signature", "api-key", "apikey", "csrf", "xsrf", "jwt", "assertion", NULL
};

/* ... or are exactly one of these. */
static const gchar *const secret_names[] = {
	"key", "sig", "code", "pass", "pwd", "sid", "otp", "pin", "state", "nonce", NULL
};

/* ... but not these, which say how to sign in and hold nothing. */
static const gchar *const public_names[] = {
	"www-authenticate", "proxy-authenticate", ":authority", "authority", "author", NULL
};

static gboolean
name_is_secret(const gchar *name)
{
	g_autofree gchar *lower = g_ascii_strdown(name, -1);
	guint i;

	g_strdelimit(lower, "_", '-');
	if (g_strv_contains(public_names, lower))
		return FALSE;
	if (g_strv_contains(secret_names, lower) || g_str_has_suffix(lower, "-key"))
		return TRUE;
	for (i = 0; secret_words[i] != NULL; i++)
		if (strstr(lower, secret_words[i]) != NULL)
			return TRUE;
	return FALSE;
}

/* JSON Web Tokens in @text, wherever they are. */
static gchar *
redact_tokens(const gchar *text)
{
	static GRegex *jwt = NULL;
	gchar *out;

	if (jwt == NULL)
		jwt = g_regex_new("eyJ[A-Za-z0-9_-]+\\.[A-Za-z0-9_-]+(\\.[A-Za-z0-9_-]*)?",
			G_REGEX_OPTIMIZE, 0, NULL);
	out = g_regex_replace_literal(jwt, text, -1, 0, REDACTED, 0, NULL);
	return out != NULL ? out : g_strdup(REDACTED);
}

/* "a=1&token=x" with the secret values replaced; also a fragment, which
 * an OAuth answer carries its token in. */
static void
append_query(GString *out, const gchar *query, gsize length)
{
	g_autofree gchar *copy = g_strndup(query, length);
	g_auto(GStrv) pairs = g_strsplit(copy, "&", -1);
	guint i;

	for (i = 0; pairs[i] != NULL; i++) {
		gchar *eq = strchr(pairs[i], '=');
		g_autofree gchar *name = eq != NULL ? g_strndup(pairs[i], (gsize)(eq - pairs[i])) : NULL;
		g_autofree gchar *plain = name != NULL ? g_uri_unescape_string(name, NULL) : NULL;

		if (i > 0)
			g_string_append_c(out, '&');
		if (eq != NULL && eq[1] != '\0' && name_is_secret(plain != NULL ? plain : name))
			g_string_append_printf(out, "%s=" REDACTED, name);
		else
			g_string_append(out, pairs[i]);
	}
}

gchar *
gsurf_control_redact_uri(const gchar *uri)
{
	g_autoptr(GString) out = NULL;
	const gchar *rest = uri;
	const gchar *authority;
	const gchar *fragment;
	const gchar *query;
	gsize n;

	if (uri == NULL)
		return NULL;
	out = g_string_new(NULL);

	/* 1. user:password@ in the authority. */
	authority = strstr(uri, "://");
	if (authority != NULL) {
		gsize length;
		const gchar *at;

		authority += 3;
		length = strcspn(authority, "/?#");
		at = g_strrstr_len(authority, (gssize)length, "@");
		if (at != NULL) {
			const gchar *colon = memchr(authority, ':', (gsize)(at - authority));
			const gchar *end = colon != NULL ? colon : at;

			g_string_append_len(out, uri, end - uri);
			if (colon != NULL)
				g_string_append(out, ":" REDACTED);
			rest = at;
		}
	}

	/* 2. The path as it is, then the query and the fragment. */
	n = strcspn(rest, "?#");
	g_string_append_len(out, rest, (gssize)n);
	query = rest[n] == '?' ? rest + n + 1 : NULL;
	fragment = strchr(rest + n, '#');
	if (query != NULL) {
		g_string_append_c(out, '?');
		append_query(out, query, fragment != NULL ? (gsize)(fragment - query) : strlen(query));
	}
	if (fragment != NULL) {
		g_string_append_c(out, '#');
		append_query(out, fragment + 1, strlen(fragment + 1));
	}
	return redact_tokens(out->str);
}

/* A header's value: "Bearer [redacted]" keeps the scheme. */
static gchar *
redact_header(const gchar *name, const gchar *value)
{
	if (name_is_secret(name)) {
		const gchar *space = strchr(value, ' ');

		if (g_str_has_suffix(name, "uthorization") && space != NULL)
			return g_strdup_printf("%.*s " REDACTED, (gint)(space - value), value);
		return g_strdup(REDACTED);
	}
	/* Location, Referer and the like hold addresses. */
	if (strstr(value, "://") != NULL || g_ascii_strcasecmp(name, "location") == 0)
		return gsurf_control_redact_uri(value);
	return redact_tokens(value);
}

static void
redact_member(JsonObject *object, const gchar *name, const gchar *value, gchar *(*how)(const gchar *))
{
	g_autofree gchar *safe = how(value);

	json_object_set_string_member(object, name, safe);
}

void
gsurf_control_redact_network(JsonObject *data)
{
	static const gchar *const uris[] = { "uri", "to", "page", NULL };
	JsonNode *node;
	guint i;

	/* 1. The addresses. */
	for (i = 0; uris[i] != NULL; i++) {
		node = json_object_get_member(data, uris[i]);
		if (node != NULL && JSON_NODE_HOLDS_VALUE(node) &&
		    json_node_get_value_type(node) == G_TYPE_STRING)
			redact_member(data, uris[i], json_node_get_string(node), gsurf_control_redact_uri);
	}

	/* 2. The headers. */
	node = json_object_get_member(data, "headers");
	if (node != NULL && JSON_NODE_HOLDS_OBJECT(node)) {
		JsonObject *headers = json_node_get_object(node);
		g_autoptr(GList) names = json_object_get_members(headers);
		GList *l;

		for (l = names; l != NULL; l = l->next) {
			g_autofree gchar *safe = redact_header(l->data,
				json_object_get_string_member(headers, l->data));

			json_object_set_string_member(headers, l->data, safe);
		}
	}

	/* 3. Every cookie's value: any of them may be the session. */
	node = json_object_get_member(data, "cookies");
	if (node != NULL && JSON_NODE_HOLDS_ARRAY(node)) {
		JsonArray *cookies = json_node_get_array(node);

		for (i = 0; i < json_array_get_length(cookies); i++)
			json_object_set_string_member(json_array_get_object_element(cookies, i),
				"value", REDACTED);
	}

	/* 4. A body may hold anything, so it never goes out like this. */
	json_object_remove_member(data, "request_body");
	json_object_remove_member(data, "response_body");
}
