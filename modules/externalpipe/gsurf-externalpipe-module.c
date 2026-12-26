/*
 * gsurf-externalpipe-module.c - Pipe page content to external commands
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Implements #GsurfInputHandler: configurable keys feed the page HTML,
 * text, selection, or URI to a shell command (link extraction, editing).
 * Ports surf's externalpipe patch.
 */

#include <gsurf/gsurf.h>
#include <glib/gstdio.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include "modules/include/gsurf-sync-wait.h"
#include <gmodule.h>
#include <gio/gio.h>
#include <unistd.h>

#define GSURF_TYPE_EXTERNALPIPE_MODULE (gsurf_externalpipe_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfExternalpipeModule, gsurf_externalpipe_module,
                     GSURF, EXTERNALPIPE_MODULE, GsurfModule)

typedef struct { gchar *key; gchar *command; gchar *input; } PipeCmd;

struct _GsurfExternalpipeModule
{
	GsurfModule parent_instance;
	GPtrArray *commands;  /* PipeCmd* */
};

static void gsurf_externalpipe_input_init(GsurfInputHandlerInterface *iface);
static void gsurf_externalpipe_keybind_init(GsurfKeybindProviderInterface *iface);

G_DEFINE_FINAL_TYPE_WITH_CODE(GsurfExternalpipeModule, gsurf_externalpipe_module,
	GSURF_TYPE_MODULE,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_INPUT_HANDLER, gsurf_externalpipe_input_init)
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_KEYBIND_PROVIDER, gsurf_externalpipe_keybind_init))

/* --- synchronous JS via a nested main loop --- */
typedef struct { GsurfSyncWait w; gchar *result; } JsCtx;

static void
js_done(GObject *src, GAsyncResult *res, gpointer data)
{
	JsCtx *c = data;
	c->result = gsurf_view_run_javascript_finish(c->w.view, res, NULL);
	gsurf_sync_wait_quit(&c->w);
}

static gchar *
run_js_sync(GsurfView *view, const gchar *script)
{
	JsCtx c = { 0 };

	/* the view kept alive, the wait bounded (gsurf-sync-wait.h) */
	gsurf_sync_wait_begin(&c.w, view);
	gsurf_view_run_javascript_async(c.w.view, script, c.w.cancellable, js_done, &c);
	gsurf_sync_wait_run(&c.w, GSURF_SYNC_WAIT_SECONDS);
	gsurf_sync_wait_end(&c.w);
	return c.result;
}

static void
pipe_to_command(const gchar *command, const gchar *data)
{
	g_autofree gchar *tmpl = g_build_filename(g_get_tmp_dir(), "gsurf-pipe-XXXXXX", NULL);
	g_autoptr(GError) error = NULL;
	gint fd;
	/* A shell of its own runs the command with the file as its standard
	 * input, so the whole command line has it: "a < file" around the text
	 * would feed only the last program of "a | b". The outer one removes
	 * the file, whatever the command did. */
	gchar *argv[] = { "sh", "-c", "sh -c \"$1\" < \"$2\"; rm -f \"$2\"", "gsurf-pipe",
		(gchar *)command, tmpl, NULL };

	const gchar *text = data != NULL ? data : "";
	gsize len = strlen(text);
	gsize done = 0;

	/* The page's text goes into the file g_mkstemp() made, through its
	 * descriptor: it stays 0600 (g_file_set_contents() replaced it with a
	 * new file of the default mode, readable by others), and any failure
	 * removes it again. */
	fd = g_mkstemp_full(tmpl, O_RDWR | O_CLOEXEC, 0600);
	if (fd < 0) {
		g_warning("gsurf externalpipe: cannot create a temporary file: %s",
			g_strerror(errno));
		return;
	}
	while (done < len) {
		ssize_t n = write(fd, text + done, len - done);

		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			g_warning("gsurf externalpipe: cannot write %s: %s", tmpl,
				n < 0 ? g_strerror(errno) : "short write");
			close(fd);
			g_unlink(tmpl);
			return;
		}
		done += (gsize)n;
	}
	if (close(fd) != 0) {
		g_warning("gsurf externalpipe: cannot write %s: %s", tmpl, g_strerror(errno));
		g_unlink(tmpl);
		return;
	}

	if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_SEARCH_PATH, NULL, NULL, NULL, &error)) {
		g_warning("gsurf externalpipe: %s", error->message);
		g_unlink(tmpl);
	}
}

static gboolean
gsurf_externalpipe_handle_key_event(GsurfInputHandler *handler, GsurfView *view,
                                    guint keyval, guint keycode, guint state, GsurfModePolicy mode)
{
	GsurfExternalpipeModule *self = GSURF_EXTERNALPIPE_MODULE(handler);
	guint i;

	if (view == NULL)
		return FALSE;

	for (i = 0; i < self->commands->len; i++) {
		PipeCmd *pc = g_ptr_array_index(self->commands, i);
		g_autofree gchar *command = NULL;
		g_autofree gchar *data = NULL;

		if (pc->key == NULL || !gsurf_keys_match(keyval, state, pc->key))
			continue;

		/* A config reload during the page's answer frees @pc. */
		command = g_strdup(pc->command);
		if (g_strcmp0(pc->input, "uri") == 0)
			data = g_strdup(gsurf_view_get_uri(view));
		else if (g_strcmp0(pc->input, "text") == 0)
			data = run_js_sync(view, "document.body?document.body.innerText:''");
		else if (g_strcmp0(pc->input, "selection") == 0)
			data = run_js_sync(view, "window.getSelection().toString()");
		else /* html */
			data = run_js_sync(view, "document.documentElement.outerHTML");

		pipe_to_command(command, data);
		return TRUE;
	}
	return FALSE;
}

static void
gsurf_externalpipe_input_init(GsurfInputHandlerInterface *iface)
{
	iface->handle_key_event = gsurf_externalpipe_handle_key_event;
}

static void
gsurf_externalpipe_list_keybinds(GsurfKeybindProvider *provider, GPtrArray *entries)
{
	GsurfExternalpipeModule *self = GSURF_EXTERNALPIPE_MODULE(provider);
	guint i;

	for (i = 0; i < self->commands->len; i++) {
		PipeCmd *pc = g_ptr_array_index(self->commands, i);
		g_autofree gchar *desc = g_strdup_printf("Pipe page %s to an external command",
			pc->input != NULL ? pc->input : "html");

		gsurf_keybind_help_append(entries, pc->key, desc, "externalpipe",
			pc->input != NULL ? pc->input : "html");
	}
}

static void
gsurf_externalpipe_keybind_init(GsurfKeybindProviderInterface *iface)
{
	iface->list_keybinds = gsurf_externalpipe_list_keybinds;
}

static const gchar *gsurf_externalpipe_get_name(GsurfModule *m) { return "externalpipe"; }
static const gchar *gsurf_externalpipe_get_description(GsurfModule *m)
{
	return "Pipe page HTML/text/selection/URI to external commands";
}

static void
pipe_cmd_free(gpointer p)
{
	PipeCmd *c = p;
	g_free(c->key);
	g_free(c->command);
	g_free(c->input);
	g_free(c);
}

/* TRUE for an `input` the module knows; %NULL and "" mean "html". */
static gboolean
input_is_known(const gchar *input)
{
	return input == NULL || *input == '\0' || g_strcmp0(input, "html") == 0 ||
		g_strcmp0(input, "text") == 0 || g_strcmp0(input, "uri") == 0 ||
		g_strcmp0(input, "selection") == 0;
}

/**
 * gsurf_externalpipe_configure:
 * @module: the module
 * @config_ptr: (nullable): the #GsurfConfig
 *
 * Takes the typed options (config->modules.externalpipe,
 * #GsurfExternalpipeConfig), from YAML or a C config alike, replacing
 * every command. An entry without a key or a command is reported and
 * skipped; an unknown `input` is reported and pipes the HTML. Without a
 * config there is no command.
 */
static void
gsurf_externalpipe_configure(GsurfModule *module, gpointer config_ptr)
{
	GsurfExternalpipeModule *self = GSURF_EXTERNALPIPE_MODULE(module);
	GsurfConfig *config = config_ptr;
	GPtrArray *commands = (config != NULL) ? config->modules.externalpipe.commands : NULL;
	guint i;

	/* configure() receives a complete snapshot: commands a previous
	 * configuration bound do not survive it. */
	g_ptr_array_set_size(self->commands, 0);
	for (i = 0; commands != NULL && i < commands->len; i++) {
		const GsurfExternalpipeConfigCommand *entry = g_ptr_array_index(commands, i);
		PipeCmd *pc;

		if (entry == NULL || entry->key == NULL || *entry->key == '\0' ||
		    entry->command == NULL || *entry->command == '\0') {
			g_warning("gsurf externalpipe: commands[%u] needs a key and a command; ignored", i);
			continue;
		}
		pc = g_new0(PipeCmd, 1);
		pc->key = g_strdup(entry->key);
		pc->command = g_strdup(entry->command);
		if (!input_is_known(entry->input))
			g_warning("gsurf externalpipe: commands[%u]: unknown input '%s' (want html, "
				"text, uri or selection); using html", i, entry->input);
		else if (entry->input != NULL && *entry->input != '\0')
			pc->input = g_strdup(entry->input);
		g_ptr_array_add(self->commands, pc);
	}
}

static gboolean gsurf_externalpipe_activate(GsurfModule *m) { return TRUE; }

static void
gsurf_externalpipe_module_finalize(GObject *object)
{
	GsurfExternalpipeModule *self = GSURF_EXTERNALPIPE_MODULE(object);
	g_clear_pointer(&self->commands, g_ptr_array_unref);
	G_OBJECT_CLASS(gsurf_externalpipe_module_parent_class)->finalize(object);
}

static void
gsurf_externalpipe_module_class_init(GsurfExternalpipeModuleClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	GsurfModuleClass *module_class = GSURF_MODULE_CLASS(klass);

	object_class->finalize = gsurf_externalpipe_module_finalize;
	module_class->activate = gsurf_externalpipe_activate;
	module_class->get_name = gsurf_externalpipe_get_name;
	module_class->get_description = gsurf_externalpipe_get_description;
	module_class->configure = gsurf_externalpipe_configure;
}

static void
gsurf_externalpipe_module_init(GsurfExternalpipeModule *self)
{
	self->commands = g_ptr_array_new_with_free_func(pipe_cmd_free);
}

G_MODULE_EXPORT GType
gsurf_module_register(void)
{
	return GSURF_TYPE_EXTERNALPIPE_MODULE;
}
