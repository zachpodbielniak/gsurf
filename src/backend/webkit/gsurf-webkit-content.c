/*
 * gsurf-webkit-content.c - Shared WebKit user-content helpers
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */
#include "gsurf-webkit-content.h"
#include "core/gsurf-web-process.h"
#include "config/gsurf-config.h"
#include <string.h>

/* --- content-blocker ruleset cache ---
 *
 * Compiling a large ruleset (EasyList-sized) takes WebKit seconds. Each
 * identifier is therefore compiled once per process and the resulting
 * #WebKitUserContentFilter is added to every view that asks for it. A
 * sidecar file stores the checksum of the JSON last compiled under an
 * identifier, so an unchanged ruleset is loaded from WebKit's on-disk store
 * on the next launch instead of being compiled again. */

typedef struct {
	gchar                   *identifier;
	gchar                   *checksum;   /* SHA-256 of the JSON */
	GBytes                  *json;       /* kept until compilation finishes */
	WebKitUserContentFilter *filter;     /* ready filter, or NULL */
	gboolean                 compiling;
	gboolean                 failed;
	GPtrArray               *pending;    /* GWeakRef* to WebKitUserContentManager */
} FilterEntry;

static GHashTable                   *filter_cache;  /* identifier -> FilterEntry* (rc) */
static WebKitUserContentFilterStore *filter_store;

static void
weak_ref_free(gpointer data)
{
	g_weak_ref_clear(data);
	g_free(data);
}

static void
filter_entry_clear(gpointer data)
{
	FilterEntry *entry = data;

	g_free(entry->identifier);
	g_free(entry->checksum);
	g_clear_pointer(&entry->json, g_bytes_unref);
	g_clear_pointer(&entry->filter, webkit_user_content_filter_unref);
	g_clear_pointer(&entry->pending, g_ptr_array_unref);
}

static void
filter_entry_unref(gpointer data)
{
	g_rc_box_release_full(data, filter_entry_clear);
}

static gchar *
filter_cache_dir(void)
{
	return g_build_filename(g_get_user_cache_dir(), "gsurf", "filters", NULL);
}

static gchar *
filter_sidecar_path(const gchar *identifier)
{
	g_autofree gchar *dir = filter_cache_dir();
	g_autofree gchar *name = g_strconcat(identifier, ".gsurf-sha256", NULL);

	return g_build_filename(dir, name, NULL);
}

/* Remember which JSON produced the compiled file now in the store. */
static void
filter_write_sidecar(FilterEntry *entry)
{
	g_autofree gchar *path = filter_sidecar_path(entry->identifier);
	g_autoptr(GError) error = NULL;

	if (!g_file_set_contents(path, entry->checksum, -1, &error))
		g_debug("gsurf: content filter '%s': cannot record checksum: %s",
			entry->identifier, error->message);
}

/* Hand a finished (or failed) compilation to every view still waiting. */
static void
filter_entry_finish(FilterEntry *entry, WebKitUserContentFilter *filter)
{
	guint i;

	entry->compiling = FALSE;
	g_clear_pointer(&entry->json, g_bytes_unref);
	if (filter == NULL) {
		entry->failed = TRUE;
		g_ptr_array_set_size(entry->pending, 0);
		return;
	}
	entry->filter = webkit_user_content_filter_ref(filter);
	for (i = 0; i < entry->pending->len; i++) {
		g_autoptr(WebKitUserContentManager) ucm = g_weak_ref_get(g_ptr_array_index(entry->pending, i));

		if (ucm != NULL)
			webkit_user_content_manager_add_filter(ucm, entry->filter);
	}
	g_ptr_array_set_size(entry->pending, 0);
}

static void
on_filter_saved(GObject *source, GAsyncResult *res, gpointer data)
{
	FilterEntry *entry = data;
	WebKitUserContentFilter *filter;
	g_autoptr(GError) error = NULL;

	filter = webkit_user_content_filter_store_save_finish(
		WEBKIT_USER_CONTENT_FILTER_STORE(source), res, &error);
	if (filter != NULL) {
		filter_write_sidecar(entry);
	} else {
		g_warning("gsurf: content filter '%s': %s", entry->identifier,
			error != NULL ? error->message : "compilation failed");
	}
	filter_entry_finish(entry, filter);
	if (filter != NULL)
		webkit_user_content_filter_unref(filter);
	filter_entry_unref(entry);
}

static void
filter_compile(FilterEntry *entry)
{
	webkit_user_content_filter_store_save(filter_store, entry->identifier,
		entry->json, NULL, on_filter_saved, entry);
}

/* A cached compiled file whose checksum matched; fall back to compiling
 * when the store no longer has it (cache cleared, WebKit upgraded). */
static void
on_filter_loaded(GObject *source, GAsyncResult *res, gpointer data)
{
	FilterEntry *entry = data;
	WebKitUserContentFilter *filter;

	filter = webkit_user_content_filter_store_load_finish(
		WEBKIT_USER_CONTENT_FILTER_STORE(source), res, NULL);
	if (filter == NULL) {
		filter_compile(entry);
		return;
	}
	filter_entry_finish(entry, filter);
	webkit_user_content_filter_unref(filter);
	filter_entry_unref(entry);
}

void
gsurf_webkit_content_add_filter(WebKitWebView *view, const gchar *identifier,
                                const gchar *json_rules)
{
	WebKitUserContentManager *ucm;
	g_autofree gchar *checksum = NULL;
	g_autofree gchar *sidecar = NULL;
	g_autofree gchar *previous = NULL;
	FilterEntry *entry;
	GWeakRef *weak;

	g_return_if_fail(WEBKIT_IS_WEB_VIEW(view));
	g_return_if_fail(identifier != NULL);

	ucm = webkit_web_view_get_user_content_manager(view);

	/* NULL rules: take the filter off this view, and off the list of
	 * views waiting for its compilation. */
	if (json_rules == NULL) {
		entry = filter_cache != NULL ? g_hash_table_lookup(filter_cache, identifier) : NULL;
		if (entry != NULL && entry->pending != NULL) {
			guint i = 0;

			while (i < entry->pending->len) {
				g_autoptr(WebKitUserContentManager) waiting =
					g_weak_ref_get(g_ptr_array_index(entry->pending, i));

				if (waiting == ucm)
					g_ptr_array_remove_index(entry->pending, i);
				else
					i++;
			}
		}
		webkit_user_content_manager_remove_filter_by_id(ucm, identifier);
		return;
	}

	if (filter_cache == NULL) {
		g_autofree gchar *dir = filter_cache_dir();

		g_mkdir_with_parents(dir, 0755);
		filter_cache = g_hash_table_new_full(g_str_hash, g_str_equal, NULL,
			filter_entry_unref);
		filter_store = webkit_user_content_filter_store_new(dir);
	}

	/* Same identifier and same rules: reuse the compiled filter, or queue
	 * behind the compilation already in flight. */
	checksum = g_compute_checksum_for_string(G_CHECKSUM_SHA256, json_rules, -1);
	entry = g_hash_table_lookup(filter_cache, identifier);
	if (entry != NULL && g_str_equal(entry->checksum, checksum)) {
		if (entry->filter != NULL) {
			webkit_user_content_manager_add_filter(ucm, entry->filter);
		} else if (entry->compiling) {
			weak = g_new0(GWeakRef, 1);
			g_weak_ref_init(weak, ucm);
			g_ptr_array_add(entry->pending, weak);
		}
		return;
	}

	/* New or changed ruleset. The entry is reference counted because a
	 * replaced entry may still have a compilation in flight. */
	entry = g_rc_box_new0(FilterEntry);
	entry->identifier = g_strdup(identifier);
	entry->checksum = g_steal_pointer(&checksum);
	entry->json = g_bytes_new(json_rules, strlen(json_rules));
	entry->pending = g_ptr_array_new_with_free_func(weak_ref_free);
	entry->compiling = TRUE;
	weak = g_new0(GWeakRef, 1);
	g_weak_ref_init(weak, ucm);
	g_ptr_array_add(entry->pending, weak);
	g_hash_table_replace(filter_cache, entry->identifier, g_rc_box_acquire(entry));

	sidecar = filter_sidecar_path(identifier);
	if (g_file_get_contents(sidecar, &previous, NULL, NULL) &&
	    g_str_equal(g_strstrip(previous), entry->checksum))
		webkit_user_content_filter_store_load(filter_store, identifier, NULL,
			on_filter_loaded, entry);
	else
		filter_compile(entry);
}

/* --- web-process extensions and the sandbox --- */

/* Paths the WebKit sandbox already exposes read-only to every web
 * process; only other locations need adding. */
static gboolean
is_system_path(const gchar *path)
{
	static const gchar *const system[] = { "/usr/", "/lib/", "/lib64/", "/app/", NULL };
	guint i;

	for (i = 0; system[i] != NULL; i++)
		if (g_str_has_prefix(path, system[i]))
			return TRUE;
	return FALSE;
}

/* Whether @context's web processes run in WebKit's sandbox. WebKitGTK 6
 * always sandboxes them; WebKitGTK 4.1 does when gsurf turned it on in
 * apply_sandbox(). */
static gboolean
context_is_sandboxed(WebKitWebContext *context)
{
#ifdef GSURF_BACKEND_GTK4
	(void)context;
	return TRUE;
#else
	return webkit_web_context_get_sandbox_enabled(context);
#endif
}

static void
on_initialize_extensions(WebKitWebContext *context, gpointer user_data)
{
	g_autofree gchar *dir = NULL;
	g_autoptr(GVariant) data = NULL;

	(void)user_data;
	/* A sandboxed web process sees only system paths and what its
	 * context exposed (apply_sandbox()): it loads copies from the
	 * per-process directory given to the sandbox. An unsandboxed one
	 * (GTK3 with browser.sandbox: false) loads the extensions where they
	 * are, or through the links of the same directory. */
	if (context_is_sandboxed(context))
		dir = gsurf_web_process_extension_build_copy_directory();
	else
		dir = gsurf_web_process_extension_get_directory();
	if (dir == NULL)
		return;
	data = gsurf_web_process_extension_get_user_data();
#ifdef GSURF_BACKEND_GTK4
	webkit_web_context_set_web_process_extensions_directory(context, dir);
	webkit_web_context_set_web_process_extensions_initialization_user_data(context, data);
#else
	webkit_web_context_set_web_extensions_directory(context, dir);
	webkit_web_context_set_web_extensions_initialization_user_data(context, data);
#endif
}

/* Set up @context's web-process sandbox. A sandboxed web process sees
 * only system paths and the paths its context was given: extensions in
 * a build tree, under $HOME or behind links in $XDG_RUNTIME_DIR are
 * invisible to it and silently never load (https-only, adblock
 * scriptlets, frames). The extensions are therefore copied into one
 * directory per gsurf process (on_initialize_extensions), whose fixed
 * path -- and nothing else -- is given to the sandbox here, read-only.
 *
 * Both the switch (WebKitGTK 4.1) and the path must be set before the
 * context's first subprocess: giving a path later is fatal. The callers
 * therefore attach a context on its very first use, before any session
 * policy, preparation or view can start one.
 *
 * Where the sandbox cannot start, WebKit would end the process with the
 * first page, so that is tried before (since 0.11.6): WebKitGTK 4.1 then
 * runs without it, and WebKitGTK 6, which has no switch, gets a line on
 * stderr that explains the abort to come. */
static void
apply_sandbox(WebKitWebContext *context)
{
	GsurfConfig *cfg = gsurf_config_get_default();
	gboolean wanted = cfg != NULL ? cfg->sandbox : TRUE;
	g_autofree gchar *dir = NULL;

#ifdef GSURF_BACKEND_GTK4
	/* WebKitGTK 6 has no switch: say so once, then sandbox anyway. */
	if (!wanted) {
		static gsize warned = 0;

		if (g_once_init_enter(&warned)) {
			g_message("gsurf: browser.sandbox: false is ignored: WebKitGTK 6 "
				"always runs web processes in its sandbox");
			g_once_init_leave(&warned, 1);
		}
	}
	if (!gsurf_web_process_sandbox_can_start()) {
		static gsize explained = 0;

		if (g_once_init_enter(&explained)) {
			g_message("gsurf: WebKit's sandbox cannot start on this system "
				"(bubblewrap, xdg-dbus-proxy or the session bus's "
				"directory), and WebKitGTK 6 cannot run without it: "
				"expect it to end gsurf with the first page");
			g_once_init_leave(&explained, 1);
		}
	}
#else
	if (wanted && !gsurf_web_process_sandbox_can_start()) {
		static gsize warned = 0;

		wanted = FALSE;
		if (g_once_init_enter(&warned)) {
			g_message("gsurf: WebKit's sandbox cannot start on this system "
				"(bubblewrap, xdg-dbus-proxy or the session bus's "
				"directory): pages run without it");
			g_once_init_leave(&warned, 1);
		}
	}
	/* WebKitGTK 4.1 sandboxes nothing unless asked, per context: the
	 * default one and each container's (persistent or ephemeral). */
	webkit_web_context_set_sandbox_enabled(context, wanted);
	if (!wanted)
		return;
#endif
	dir = gsurf_web_process_extension_get_link_directory();
	if (dir != NULL && !is_system_path(dir))
		webkit_web_context_add_path_to_sandbox(context, dir, TRUE);
}

void
gsurf_webkit_content_attach_context(WebKitWebContext *context)
{
	g_return_if_fail(WEBKIT_IS_WEB_CONTEXT(context));

	if (g_object_get_data(G_OBJECT(context), "gsurf-web-process-attached") != NULL)
		return;
	g_object_set_data(G_OBJECT(context), "gsurf-web-process-attached", GINT_TO_POINTER(1));
	apply_sandbox(context);
#ifdef GSURF_BACKEND_GTK4
	g_signal_connect(context, "initialize-web-process-extensions",
		G_CALLBACK(on_initialize_extensions), NULL);
#else
	g_signal_connect(context, "initialize-web-extensions",
		G_CALLBACK(on_initialize_extensions), NULL);
#endif
}
