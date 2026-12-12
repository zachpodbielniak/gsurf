/*
 * gsurf-userscripts-wrap.c - A user script's page-side source
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * See the header. Compiled into the module and, through an #include,
 * into tests/test-userscripts.c.
 */

#include "gsurf-userscripts-wrap.h"

#include <json-glib/json-glib.h>
#include <string.h>

/* The script's parameters, in the order the runtime passes them
 * (cfg.names): every GM name a script may use. */
static const gchar *const api_names[] = {
	"GM_info", "GM", "unsafeWindow",
	"GM_getValue", "GM_setValue", "GM_deleteValue", "GM_listValues",
	"GM_addValueChangeListener", "GM_removeValueChangeListener",
	"GM_addStyle", "GM_addElement", "GM_setClipboard", "GM_openInTab",
	"GM_notification", "GM_registerMenuCommand", "GM_unregisterMenuCommand",
	"GM_getResourceText", "GM_getResourceURL", "GM_log", "GM_xmlhttpRequest",
	NULL
};

const gchar *const *
gsurf_userscript_wrap_api_names(void)
{
	return api_names;
}

gchar **
gsurf_userscript_grant_names(const GsurfUserscriptMeta *meta)
{
	g_autoptr(GStrvBuilder) b = g_strv_builder_new();
	guint i;

	g_return_val_if_fail(meta != NULL, NULL);

	for (i = 0; i < meta->grant->len; i++) {
		const gchar *grant = g_ptr_array_index(meta->grant, i);

		if (strcmp(grant, "none") == 0)
			continue;
		if (g_str_has_prefix(grant, "GM_") || g_str_has_prefix(grant, "GM."))
			grant += 3;
		g_strv_builder_add(b, grant);
	}
	return g_strv_builder_end(b);
}

/* A list of strings as a JSON array member. */
static void
add_strings(JsonBuilder *b, const gchar *member, GPtrArray *list)
{
	guint i;

	json_builder_set_member_name(b, member);
	json_builder_begin_array(b);
	for (i = 0; list != NULL && i < list->len; i++)
		json_builder_add_string_value(b, g_ptr_array_index(list, i));
	json_builder_end_array(b);
}

static void
add_string_or_null(JsonBuilder *b, const gchar *member, const gchar *value)
{
	json_builder_set_member_name(b, member);
	if (value != NULL)
		json_builder_add_string_value(b, value);
	else
		json_builder_add_null_value(b);
}

static const gchar *
run_at_name(GsurfUserscriptRunAt run_at)
{
	switch (run_at) {
	case GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START:
		return "document-start";
	case GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE:
		return "document-idle";
	case GSURF_USERSCRIPT_RUN_AT_CONTEXT_MENU:
		return "context-menu";
	case GSURF_USERSCRIPT_RUN_AT_DOCUMENT_END:
	default:
		return "document-end";
	}
}

/* GM_info, as Tampermonkey and Violentmonkey shape it (the common part). */
static void
add_info(JsonBuilder *b, const GsurfUserscriptWrapInput *in)
{
	const GsurfUserscriptMeta *m = in->meta;
	guint i;

	json_builder_set_member_name(b, "info");
	json_builder_begin_object(b);
	json_builder_set_member_name(b, "script");
	json_builder_begin_object(b);
	add_string_or_null(b, "name", m->name);
	add_string_or_null(b, "namespace", m->namespace_);
	add_string_or_null(b, "version", m->version);
	add_string_or_null(b, "description", m->description);
	add_string_or_null(b, "author", m->author);
	add_string_or_null(b, "homepage", m->homepage);
	add_string_or_null(b, "icon", m->icon);
	add_string_or_null(b, "updateURL", m->update_url);
	add_string_or_null(b, "downloadURL", m->download_url);
	add_strings(b, "matches", m->match);
	add_strings(b, "excludeMatches", m->exclude_match);
	add_strings(b, "includes", m->include);
	add_strings(b, "excludes", m->exclude);
	add_strings(b, "grant", m->grant);
	add_strings(b, "connects", m->connect);
	add_strings(b, "requires", m->require);
	json_builder_set_member_name(b, "resources");
	json_builder_begin_array(b);
	for (i = 0; i < m->resource->len; i++) {
		GsurfUserscriptResource *r = g_ptr_array_index(m->resource, i);

		json_builder_begin_object(b);
		add_string_or_null(b, "name", r->name);
		add_string_or_null(b, "url", r->url);
		json_builder_end_object(b);
	}
	json_builder_end_array(b);
	json_builder_set_member_name(b, "run-at");
	json_builder_add_string_value(b, run_at_name(m->run_at));
	json_builder_set_member_name(b, "noframes");
	json_builder_add_boolean_value(b, m->noframes);
	json_builder_end_object(b);
	add_string_or_null(b, "scriptMetaStr", m->block_text);
	add_string_or_null(b, "uuid", in->id);
	json_builder_set_member_name(b, "scriptHandler");
	json_builder_add_string_value(b, "gsurf");
	add_string_or_null(b, "version", in->version);
	json_builder_set_member_name(b, "injectInto");
	json_builder_add_string_value(b, in->handler != NULL ? "content" : "page");
	json_builder_set_member_name(b, "isIncognito");
	json_builder_add_boolean_value(b, FALSE);
	json_builder_end_object(b);
}

/* The embedded resources: text and/or a data: URL, as granted. */
static void
add_resources(JsonBuilder *b, const GsurfUserscriptWrapInput *in, gboolean text, gboolean url)
{
	guint i;

	json_builder_set_member_name(b, "res");
	json_builder_begin_object(b);
	for (i = 0; (text || url) && in->resources != NULL && i < in->resources->len; i++) {
		GsurfUserscriptWrapResource *r = g_ptr_array_index(in->resources, i);
		gsize size = 0;
		const gchar *bytes = g_bytes_get_data(r->data, &size);

		json_builder_set_member_name(b, r->name);
		json_builder_begin_object(b);
		if (text) {
			g_autofree gchar *valid = g_utf8_make_valid(bytes != NULL ? bytes : "",
				(gssize)size);

			json_builder_set_member_name(b, "text");
			json_builder_add_string_value(b, valid);
		}
		if (url) {
			g_autofree gchar *b64 = g_base64_encode((const guchar *)bytes, size);
			g_autofree gchar *data_url = g_strdup_printf("data:%s;base64,%s",
				r->mime != NULL ? r->mime : "application/octet-stream", b64);

			json_builder_set_member_name(b, "url");
			json_builder_add_string_value(b, data_url);
		}
		json_builder_end_object(b);
	}
	json_builder_end_object(b);
}

gchar *
gsurf_userscript_wrap(const GsurfUserscriptWrapInput *in)
{
	g_autoptr(JsonBuilder) b = json_builder_new();
	g_autoptr(JsonNode) root = NULL;
	g_autofree gchar *cfg = NULL;
	g_autofree gchar *patterns = NULL;
	g_auto(GStrv) grants = NULL;
	gboolean gm;
	GString *out;
	guint i;

	g_return_val_if_fail(in != NULL && in->meta != NULL && in->source != NULL, NULL);
	g_return_val_if_fail(in->runtime_js != NULL, NULL);

	gm = in->handler != NULL;
	grants = gsurf_userscript_grant_names(in->meta);

	/* 1. The configuration (everything the runtime knows). */
	json_builder_begin_object(b);
	add_string_or_null(b, "id", in->id);
	add_string_or_null(b, "name", in->meta->name != NULL ? in->meta->name : in->id);
	add_string_or_null(b, "h", in->handler);
	add_string_or_null(b, "d", in->delivery);
	json_builder_set_member_name(b, "names");
	json_builder_begin_array(b);
	for (i = 0; api_names[i] != NULL; i++)
		json_builder_add_string_value(b, api_names[i]);
	json_builder_end_array(b);
	json_builder_set_member_name(b, "grants");
	json_builder_begin_array(b);
	for (i = 0; gm && grants[i] != NULL; i++)
		json_builder_add_string_value(b, grants[i]);
	json_builder_end_array(b);
	add_info(b, in);
	add_resources(b, in,
		gm && gsurf_userscript_meta_has_grant(in->meta, "GM_getResourceText"),
		gm && (gsurf_userscript_meta_has_grant(in->meta, "GM_getResourceURL") ||
		       gsurf_userscript_meta_has_grant(in->meta, "GM.getResourceUrl")));
	json_builder_set_member_name(b, "at");
	json_builder_add_string_value(b, in->now ? "now"
		: in->meta->run_at == GSURF_USERSCRIPT_RUN_AT_DOCUMENT_IDLE ? "idle"
		: in->meta->run_at == GSURF_USERSCRIPT_RUN_AT_DOCUMENT_START ? "start" : "end");
	json_builder_set_member_name(b, "top");
	json_builder_add_boolean_value(b, in->meta->noframes);
	json_builder_end_object(b);
	root = json_builder_get_root(b);
	cfg = json_to_string(root, FALSE);

	/* 2. The two members that are JSON already: spliced in after "{"
	 *    (the object above is never empty). */
	patterns = gsurf_userscript_meta_patterns_json(in->meta);
	out = g_string_new("(function () {\nvar rt = ");
	g_string_append(out, in->runtime_js);
	g_string_append(out, ";\nrt({\"p\":");
	g_string_append(out, patterns);
	g_string_append(out, ",\"values\":");
	g_string_append(out, gm && in->values_json != NULL ? in->values_json : "{}");
	g_string_append_c(out, ',');
	g_string_append(out, cfg + 1);

	/* 3. The script: its @require sources, then itself, in one function
	 *    whose parameters are the API (sloppy mode, as in other
	 *    managers; newlines keep a trailing // comment from eating the
	 *    closing brace). */
	g_string_append(out, ", function (");
	for (i = 0; api_names[i] != NULL; i++)
		g_string_append_printf(out, "%s%s", i > 0 ? ", " : "", api_names[i]);
	g_string_append(out, ") {\n");
	for (i = 0; in->requires != NULL && i < in->requires->len; i++) {
		g_string_append(out, g_ptr_array_index(in->requires, i));
		g_string_append(out, "\n;\n");
	}
	g_string_append(out, in->source);
	g_string_append(out, "\n});\n})();\n//# sourceURL=gsurf-userscript:///");
	g_string_append(out, in->id);
	g_string_append(out, ".user.js\n");
	return g_string_free(out, FALSE);
}
