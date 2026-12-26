/*
 * gsurf-userscripts-private.h - The userscripts module's shared internals
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The module is split by concern:
 *   gsurf-userscripts-module.c   scripts on disk, injection into views,
 *                                page messages (the GM API's UI side),
 *                                commands, minibuffer lists, control
 *   gsurf-userscripts-net.c      GM_xmlhttpRequest and downloads (libsoup)
 *   gsurf-userscripts-install.c  install and update (fetch, @require and
 *                                @resource downloads, the confirmation)
 *   gsurf-userscripts-meta.c     metadata, URL rules, SRI, @connect (pure)
 *   gsurf-userscripts-store.c    values and the enabled state (pure)
 *   gsurf-userscripts-wrap.c     the page-side source of a script (pure)
 *   js/gm-runtime.js             the GM API in the page
 * Nothing here is installed or public.
 */

#ifndef GSURF_USERSCRIPTS_PRIVATE_H
#define GSURF_USERSCRIPTS_PRIVATE_H

#include <gsurf/gsurf.h>
#include <control/gsurf-control.h>
#include <json-glib/json-glib.h>
#include <libsoup/soup.h>

#include "gsurf-userscripts-meta.h"
#include "gsurf-userscripts-store.h"
#include "gsurf-userscripts-wrap.h"

G_BEGIN_DECLS

#define GSURF_TYPE_USERSCRIPTS_MODULE (gsurf_userscripts_module_get_type())
G_DECLARE_FINAL_TYPE(GsurfUserscriptsModule, gsurf_userscripts_module,
                     GSURF, USERSCRIPTS_MODULE, GsurfModule)

/* The largest script, @require or @resource download (5 MiB each) and all
 * of one script's downloads together (20 MiB). */
#define US_SCRIPT_MAX       (5 * 1024 * 1024)
#define US_DOWNLOADS_MAX    (20 * 1024 * 1024)

/* At most this many GM_xmlhttpRequests run at once per tab. */
#define US_XHR_PER_VIEW     16

/* One downloaded @resource, loaded. */
typedef struct {
	gchar  *name;
	gchar  *mime;
	GBytes *data;
} UsResource;

/* One script gsurf knows: a file in the scripts directory (managed) or a
 * config `global` / `rules` file (legacy, always on, never listed). */
typedef struct {
	gchar                 *id;        /* identity: see gsurf_userscript_id_for() */
	gchar                 *path;      /* the file */
	gchar                 *source;    /* its text */
	GsurfUserscriptMeta   *meta;      /* its metadata (has_block FALSE: legacy) */
	gboolean               legacy;    /* injected as is (no metadata block) */
	gchar                 *legacy_allow; /* a config rule's WebKit pattern */
	gboolean               managed;   /* in the scripts directory: listed, togglable */
	GPtrArray             *requires;  /* gchar*: the @require sources, in order */
	GPtrArray             *resources; /* UsResource* */
	gchar                 *problem;   /* why it cannot run (a missing @require) */
	gchar                 *world;     /* its isolated world, or NULL (page world) */
	gchar                 *handler;   /* its message handler (with @world) */
	gchar                 *delivery;  /* the page-side function replies go to */
	gchar                 *tag;       /* its tagged-script group in each view */
} UsScript;

/* One entry of a tab's `userscript-menu`. */
typedef struct {
	gchar *script_id;
	gchar *cid;
	gchar *caption;
} UsMenuEntry;

/* What the module keeps per tab. */
typedef struct {
	GsurfUserscriptsModule *self;
	GsurfView              *view;        /* weak */
	guint                   generation;  /* the scripts last applied */
	GPtrArray              *tags;        /* gchar*: tagged groups applied */
	GHashTable             *handlers;    /* handler names registered */
	GHashTable             *runs;        /* script id -> runs in this document */
	GPtrArray              *menu;        /* UsMenuEntry* */
	guint                   opened;      /* GM_openInTab in this document */
	gulong                  message_id;
} UsViewState;

typedef struct _UsInstallJob UsInstallJob;

struct _GsurfUserscriptsModule
{
	GsurfModule              parent_instance;

	/* Configuration. */
	gboolean                 at_end;
	gchar                   *global;
	GPtrArray               *config_rules;   /* GsurfUserscriptsConfigRule* (copies) */
	gchar                   *dir;            /* the scripts directory, absolute */
	gboolean                 dir_configured; /* `dir` set: every *.js runs */
	gboolean                 gm_api;
	gboolean                 install_from_links;
	gsize                    xhr_max_bytes;
	guint                    xhr_timeout;    /* seconds */
	gsize                    values_max_bytes;
	gchar                   *data_dir;       /* $XDG_DATA_HOME/gsurf/userscripts */

	/* Scripts. */
	GPtrArray               *scripts;        /* UsScript* */
	GHashTable              *by_handler;     /* handler name -> UsScript* */
	GsurfUserscriptState    *state;
	GHashTable              *values;         /* id -> GsurfUserscriptValues* (kept
	                                          * across reloads) */
	guint                    save_id;        /* debounced values save */
	guint                    generation;     /* bumped by every change */
	GFileMonitor            *monitor;
	guint                    reload_id;      /* debounced monitor reload */
	gboolean                 active;

	/* Tabs. */
	GHashTable              *views;          /* GsurfView* -> UsViewState* */

	/* GM_xmlhttpRequest. */
	GHashTable              *sessions;       /* proxy key -> SoupSession */
	GPtrArray               *xhrs;           /* UsXhr* (gsurf-userscripts-net.c) */

	/* The minibuffer. */
	GsurfPromptRequest      *list_request;   /* the open `userscripts` list */
	gchar                   *delete_armed;   /* x pressed once on this id */
	gint64                   delete_armed_at;
	UsInstallJob            *install;        /* the install waiting for y/n */
	gpointer                 update_run;     /* the userscripts-update run in progress */
};

/* gsurf-userscripts-module.c */
UsScript    *gsurf_us_find_script(GsurfUserscriptsModule *self, const gchar *id);
void         gsurf_us_reload(GsurfUserscriptsModule *self);
gchar       *gsurf_us_confined_path(GsurfUserscriptsModule *self, const gchar *written);
gchar       *gsurf_us_script_data_dir(GsurfUserscriptsModule *self, const gchar *id);
gchar       *gsurf_us_stored_name(const gchar *written);
void         gsurf_us_deliver(GsurfUserscriptsModule *self, GsurfView *view, UsScript *script,
                              const gchar *json);
GsurfWindow *gsurf_us_window_for_view(GsurfView *view);
void         gsurf_us_message(GsurfView *view, const gchar *format, ...) G_GNUC_PRINTF(2, 3);

/* gsurf-userscripts-net.c */
SoupSession *gsurf_us_session_for(GsurfUserscriptsModule *self, GsurfView *view);
void         gsurf_us_xhr_start(GsurfUserscriptsModule *self, GsurfView *view,
                                UsScript *script, JsonObject *request);
void         gsurf_us_xhr_abort(GsurfUserscriptsModule *self, GsurfView *view,
                                UsScript *script, const gchar *rid);
void         gsurf_us_xhr_cancel_view(GsurfUserscriptsModule *self, GsurfView *view);
void         gsurf_us_xhr_cancel_all(GsurfUserscriptsModule *self);
void         gsurf_us_fetch_async(GsurfUserscriptsModule *self, const gchar *uri, gsize max,
                                  GCancellable *cancellable, GAsyncReadyCallback callback,
                                  gpointer user_data);
GBytes      *gsurf_us_fetch_finish(GAsyncResult *result, gchar **mime, GError **error);

/* gsurf-userscripts-install.c */
void         gsurf_us_install(GsurfUserscriptsModule *self, GsurfWindow *window,
                              const gchar *source, gboolean confirm,
                              GsurfControlInvocation *invocation);
void         gsurf_us_update(GsurfUserscriptsModule *self, GsurfWindow *window,
                             const gchar *id, gboolean confirm);
void         gsurf_us_install_cancel(GsurfUserscriptsModule *self);
void         gsurf_us_update_stop(GsurfUserscriptsModule *self);
gboolean     gsurf_us_install_is_user_js(const gchar *uri);
JsonNode    *gsurf_us_script_json(GsurfUserscriptsModule *self, UsScript *script,
                                  GsurfView *view);

G_END_DECLS

#endif /* GSURF_USERSCRIPTS_PRIVATE_H */
