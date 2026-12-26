/*
 * gsurf-sync-wait.h - a bounded nested main loop around one async view call
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Some module entry points must answer synchronously (an MCP tool, a key
 * handler) but ask the page something asynchronously. They spin a nested
 * main loop until the answer arrives. Two things make that safe:
 *
 *   - the view is kept alive for the wait (gsurf_sync_wait_begin() takes
 *     a reference): another source dispatched by the nested loop may
 *     close the tab, and the callback still gets a valid view;
 *   - the wait is bounded: after @timeout_sec seconds the call's
 *     #GCancellable is cancelled, so a page that never answers (or a web
 *     process that went away without one) ends the wait with
 *     G_IO_ERROR_CANCELLED instead of hanging the browser.
 *
 * Usage:
 *
 *   GsurfSyncWait w;
 *   gsurf_sync_wait_begin(&w, view);
 *   gsurf_view_run_javascript_async(w.view, js, w.cancellable, done, &ctx);
 *   gsurf_sync_wait_run(&w, GSURF_SYNC_WAIT_SECONDS);   (done() calls
 *   gsurf_sync_wait_quit(&w))
 *   gsurf_sync_wait_end(&w);
 *
 * The async call must be given w.cancellable and must call its callback
 * exactly once (every GTask-based gsurf view call does, cancelled or not).
 */
#ifndef GSURF_SYNC_WAIT_H
#define GSURF_SYNC_WAIT_H

#include <gsurf/gsurf.h>

G_BEGIN_DECLS

/* How long a module waits for a page's answer before giving up. */
#define GSURF_SYNC_WAIT_SECONDS (30)

typedef struct {
	GMainLoop    *loop;
	GCancellable *cancellable;
	GsurfView    *view;    /* a reference for the wait */
	guint         timer;   /* the timeout source, 0 once it fired */
} GsurfSyncWait;

/* The timeout: cancel the call; its callback then ends the loop. */
static gboolean
gsurf_sync_wait_expired(gpointer data)
{
	GsurfSyncWait *w = data;

	w->timer = 0;
	g_cancellable_cancel(w->cancellable);
	return G_SOURCE_REMOVE;
}

/* Prepares @w for one call on @view (which it keeps alive). */
static inline void
gsurf_sync_wait_begin(GsurfSyncWait *w, GsurfView *view)
{
	w->loop = g_main_loop_new(NULL, FALSE);
	w->cancellable = g_cancellable_new();
	w->view = view != NULL ? g_object_ref(view) : NULL;
	w->timer = 0;
}

/* Spins until gsurf_sync_wait_quit(); cancels the call after
 * @timeout_sec seconds. */
static inline void
gsurf_sync_wait_run(GsurfSyncWait *w, guint timeout_sec)
{
	guint remote = gsurf_remote_suspend();   /* the user types meanwhile */

	w->timer = g_timeout_add_seconds(timeout_sec, gsurf_sync_wait_expired, w);
	g_main_loop_run(w->loop);
	gsurf_remote_resume(remote);
	if (w->timer != 0) {
		g_source_remove(w->timer);
		w->timer = 0;
	}
}

/* From the call's callback: the answer is in. */
static inline void
gsurf_sync_wait_quit(GsurfSyncWait *w)
{
	g_main_loop_quit(w->loop);
}

/* Releases the loop, the cancellable and the view. */
static inline void
gsurf_sync_wait_end(GsurfSyncWait *w)
{
	g_clear_pointer(&w->loop, g_main_loop_unref);
	g_clear_object(&w->cancellable);
	g_clear_object(&w->view);
}

G_END_DECLS

#endif /* GSURF_SYNC_WAIT_H */
