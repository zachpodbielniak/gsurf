/*
 * gsurf-view-source-module.c - Show the original source of a page
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Registers the `view-source` command. It reads the original bytes of the
 * current page's main resource (gsurf_view_get_source_async(): the
 * response body, not the live DOM), renders them as a highlighted page
 * with line numbers (gsurf-view-source-render.c) and shows that page in a
 * new tab whose opener is the current view, so the tab tree shows it as
 * the page's child, or in place of the page (`new_tab: false`).
 *
 * The rendered page is loaded with gsurf_view_load_html() under a base
 * URI that is not the page's origin (about:blank#view-source), carries a strict
 * Content-Security-Policy and has no scripts, so nothing in the source
 * runs and no relative URL in it loads. Options: docs/view-source.org.
 */

#include <gsurf/gsurf.h>
#include <gmodule.h>

#include "gsurf-view-source-render.h"

/* The base URI of the rendered page: not the page's origin, so the
 * source's relative URLs resolve nowhere and it gets no origin's rights.
 * The fragment marks a source view in the address bar and sessions. */
#define SOURCE_BASE_URI "about:blank#view-source"

/* The defaults of `max_bytes` and `theme` (also in
 * src/config/modules/gsurf-view-source-config.c). */
#define DEFAULT_MAX_BYTES (8 * 1024 * 1024)
#define DEFAULT_THEME     "catppuccin-mocha"

#define GSURF_TYPE_VIEW_SOURCE_MODULE (gsurf_view_source_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfViewSourceModule, gsurf_view_source_module,
                     GSURF, VIEW_SOURCE_MODULE, GsurfModule)

struct _GsurfViewSourceModule
{
	GsurfModule           parent_instance;

	/* The validated options (configure()). */
	gboolean              new_tab;
	gsize                 max_bytes;
	gboolean              wrap;
	gboolean              line_numbers;
	GsurfViewSourceTheme  theme;
};

G_DEFINE_FINAL_TYPE(GsurfViewSourceModule, gsurf_view_source_module, GSURF_TYPE_MODULE)

/* ===================================================================
 * One request: from the command to the rendered page
 * =================================================================== */

/* What a view-source request needs once the bytes arrive. The options
 * are copied when the command runs, so a reconfigure (or the module
 * going away) in between changes nothing; the window and the view are
 * held weakly, since either may close while WebKit reads. */
typedef struct
{
	GWeakRef               window;
	GWeakRef               view;
	gchar                 *title;
	gchar                 *uri;
	gboolean               new_tab;
	GsurfViewSourceOptions options;
} SourceRequest;

static void
source_request_free(SourceRequest *request)
{
	g_weak_ref_clear(&request->window);
	g_weak_ref_clear(&request->view);
	g_free(request->title);
	g_free(request->uri);
	g_free(request);
}

G_DEFINE_AUTOPTR_CLEANUP_FUNC(SourceRequest, source_request_free)

/* Tell the user why there is no source to show: the echo area of
 * @window, and the log. */
static void
report(GsurfWindow *window, const gchar *message)
{
	g_autofree gchar *text = g_strdup_printf("view-source: %s", message);

	g_message("%s", text);
	if (window != NULL)
		gsurf_prompt_message(window, text);
}

/* Show @html in a new view whose opener is @opener (its tab-tree
 * parent), in @opener's container, active. Returns %FALSE when the view
 * could not be made. */
static gboolean
show_in_new_tab(GsurfWindow *window, GsurfView *opener, const gchar *html)
{
	GsurfConfig *config = gsurf_config_get_default();
	g_autoptr(GsurfView) view = NULL;
	const gchar *container;

	/* An explicit container (default included), so a containers
	 * new-tab policy does not move the source to a temporary one. */
	container = gsurf_view_get_container_id(opener);
	view = gsurf_view_new_full(opener, container != NULL ? container : GSURF_CONTAINER_DEFAULT,
		NULL, FALSE);
	if (view == NULL)
		return FALSE;
	if (config != NULL && config->settings != NULL)
		gsurf_view_apply_settings(view, config->settings);
	gsurf_window_add_view(window, view);
	gsurf_window_set_active_view(window, view);
	gsurf_view_load_html(view, html, SOURCE_BASE_URI);
	return TRUE;
}

/* The bytes arrived (or did not): render them and show the page. */
static void
on_source(GObject *source, GAsyncResult *result, gpointer user_data)
{
	g_autoptr(SourceRequest) request = user_data;
	g_autoptr(GsurfWindow) window = g_weak_ref_get(&request->window);
	g_autoptr(GsurfView) view = g_weak_ref_get(&request->view);
	g_autoptr(GError) error = NULL;
	g_autoptr(GBytes) bytes = NULL;
	g_autofree gchar *mime = NULL;
	g_autofree gchar *html = NULL;
	gconstpointer data;
	gsize length = 0;

	/* 1. The bytes. A view closed in the meantime has nowhere to show
	 *    them; a failure is reported. */
	bytes = gsurf_view_get_source_finish(GSURF_VIEW(source), result, &mime, &error);
	if (bytes == NULL) {
		if (!g_error_matches(error, G_IO_ERROR, G_IO_ERROR_CANCELLED))
			report(window, error->message);
		return;
	}
	if (view == NULL)
		return;

	/* 2. The page. */
	request->options.mime_type = mime;
	data = g_bytes_get_data(bytes, &length);
	html = gsurf_view_source_render(data, length, &request->options);

	/* 3. A child tab, or in place: without a window to add a tab to (an
	 *    embedder that has none), in place too. */
	if (request->new_tab && window != NULL) {
		if (!show_in_new_tab(window, view, html))
			report(window, "could not open a new tab");
		return;
	}
	gsurf_view_load_html(view, html, SOURCE_BASE_URI);
}

/* view-source: show the current page's original source. */
static gboolean
cmd_view_source(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer user_data,
                GError **error)
{
	GsurfViewSourceModule *self = GSURF_VIEW_SOURCE_MODULE(user_data);
	SourceRequest *request;

	(void)args;
	if (view == NULL) {
		g_set_error_literal(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND,
			"view-source: there is no page");
		return FALSE;
	}

	/* The request: weak window and view, the options as they are now,
	 * and the page's title and URI as the user sees them. */
	request = g_new0(SourceRequest, 1);
	if (window == NULL)
		window = gsurf_module_manager_get_active_window(gsurf_module_manager_get_default());
	g_weak_ref_init(&request->window, window);
	g_weak_ref_init(&request->view, view);
	request->title = g_strdup(gsurf_view_get_title(view));
	request->uri = g_strdup(gsurf_view_get_uri(view));
	request->new_tab = self->new_tab;
	request->options.title = request->title;
	request->options.uri = request->uri;
	request->options.max_bytes = self->max_bytes;
	request->options.wrap = self->wrap;
	request->options.line_numbers = self->line_numbers;
	request->options.theme = self->theme;

	gsurf_view_get_source_async(view, NULL, on_source, request);
	return TRUE;
}

/* ===================================================================
 * GsurfModule
 * =================================================================== */

static const gchar *
gsurf_view_source_get_name(GsurfModule *module)
{
	return "view_source";
}

static const gchar *
gsurf_view_source_get_description(GsurfModule *module)
{
	return "Show a page's original source, highlighted, in a child tab";
}

/* Back to the defaults (no config, or before applying one). */
static void
set_defaults(GsurfViewSourceModule *self)
{
	self->new_tab = TRUE;
	self->max_bytes = DEFAULT_MAX_BYTES;
	self->wrap = TRUE;
	self->line_numbers = TRUE;
	self->theme = GSURF_VIEW_SOURCE_THEME_MOCHA;
}

/**
 * gsurf_view_source_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.view_source,
 * #GsurfViewSourceConfig), from YAML or a C config alike, replacing
 * every earlier value. An unknown `theme` or a `max_bytes` below 1 is
 * reported and that option keeps its default. Without a config every
 * option is its default.
 */
static void
gsurf_view_source_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfViewSourceModule *self = GSURF_VIEW_SOURCE_MODULE(module);
	GsurfConfig *config = config_ptr;
	const GsurfViewSourceConfig *options;

	set_defaults(self);
	if (config == NULL)
		return;
	options = &config->modules.view_source;

	/* 1. Plain switches. */
	self->new_tab = options->new_tab;
	self->wrap = options->wrap;
	self->line_numbers = options->line_numbers;

	/* 2. The byte cap must be positive. */
	if (options->max_bytes > 0)
		self->max_bytes = (gsize)options->max_bytes;
	else
		g_warning("modules.view_source.max_bytes: %d is not a positive number of bytes; "
			"using %d", options->max_bytes, DEFAULT_MAX_BYTES);

	/* 3. The theme; NULL and "" are the default. */
	if (options->theme != NULL && *options->theme != '\0' &&
	    !gsurf_view_source_theme_from_name(options->theme, &self->theme))
		g_warning("modules.view_source.theme: unknown theme '%s' (expected "
			"catppuccin-mocha or catppuccin-latte); using " DEFAULT_THEME, options->theme);
}

static gboolean
gsurf_view_source_activate(GsurfModule *module)
{
	gsurf_module_manager_register_command(gsurf_module_manager_get_default(), "view-source",
		"Show this page's original source (highlighted, in a child tab)",
		GSURF_COMMAND_NONE, cmd_view_source, module, NULL);
	return TRUE;
}

static void
gsurf_view_source_deactivate(GsurfModule *module)
{
	(void)module;
	gsurf_module_manager_unregister_command(gsurf_module_manager_get_default(), "view-source");
}

static void
gsurf_view_source_module_class_init(GsurfViewSourceModuleClass *klass)
{
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	module_class->activate = gsurf_view_source_activate;
	module_class->deactivate = gsurf_view_source_deactivate;
	module_class->get_name = gsurf_view_source_get_name;
	module_class->get_description = gsurf_view_source_get_description;
	module_class->configure = gsurf_view_source_configure;
}

static void
gsurf_view_source_module_init(GsurfViewSourceModule *self)
{
	set_defaults(self);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_VIEW_SOURCE_MODULE;
}
