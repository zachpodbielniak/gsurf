/*
 * gsurf-control-private.h - Shared internals of the control server parts
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Not installed and not scanned for the GIR: the server
 * (gsurf-control-server.c) and the core method set
 * (gsurf-control-methods.c) share these.
 */

#ifndef GSURF_CONTROL_PRIVATE_H
#define GSURF_CONTROL_PRIVATE_H

#include "gsurf.h"
#include "control/gsurf-control-server.h"

G_BEGIN_DECLS

/* Registers the core methods (instance.info, open, views.*, ...). */
G_GNUC_INTERNAL void         gsurf_control_methods_register(GsurfControlServer *server);

/* The window the methods act on: the application's active window. */
G_GNUC_INTERNAL GsurfWindow *gsurf_control_server_get_window(GsurfControlServer *self);

/* A JSON value for a YAML node (mappings, sequences and scalars; scalars
 * become booleans, integers or numbers when they read as such). */
G_GNUC_INTERNAL JsonNode    *gsurf_control_yaml_to_json(gpointer yaml_node);

/* --- what gsurf-control-automation.c shares with the other methods --- */

typedef void (*GsurfControlHandler) (GsurfControlServer *server, GsurfControlInvocation *inv,
                                     gpointer data);

/* Registers page.wait, page.request, page.select, page.check,
 * page.upload and cookies.list. */
G_GNUC_INTERNAL void         gsurf_control_automation_register(GsurfControlServer *server);

/* page.eval with 'await': answers @inv with what @script comes to. */
G_GNUC_INTERNAL void         gsurf_control_eval_await(GsurfControlInvocation *inv,
                                                      GsurfView *view, const gchar *frame,
                                                      const gchar *script, JsonObject *args);

/* Optional parameters. When one is absent a string is NULL; a boolean or
 * a number keeps the value it had. */
G_GNUC_INTERNAL gboolean     gsurf_control_arg_string(JsonObject *params, const gchar *name,
                                                      const gchar **out, GError **error);
G_GNUC_INTERNAL gboolean     gsurf_control_arg_bool(JsonObject *params, const gchar *name,
                                                    gboolean *out, GError **error);
G_GNUC_INTERNAL gboolean     gsurf_control_arg_double(JsonObject *params, const gchar *name,
                                                      gdouble *out, GError **error);

/* The view ('view'/'index') and, unless @frame is NULL, the frame of a
 * page method; kiosk mode refuses @driving when that is not NULL. */
G_GNUC_INTERNAL GsurfView   *gsurf_control_page(GsurfControlServer *server, JsonObject *params,
                                                gchar **frame, const gchar *driving,
                                                GError **error);

/* TRUE when the view is discarded: @method runs again once it is back. */
G_GNUC_INTERNAL gboolean     gsurf_control_wake_then(GsurfControlServer *server,
                                                     GsurfControlInvocation *inv, gpointer data,
                                                     GsurfControlHandler method);

/* TRUE with @error set when a secret hold refuses @what. */
G_GNUC_INTERNAL gboolean     gsurf_control_hold_refuses(GsurfView *view, const gchar *what,
                                                        GError **error);

/* Answers @inv with a script's @error. */
G_GNUC_INTERNAL void         gsurf_control_fail_script(GsurfControlInvocation *inv,
                                                       const GError *error);

/* --- network events (gsurf-control-network.c) --- */

/* @uri with its password, secret query values and tokens replaced. */
G_GNUC_INTERNAL gchar       *gsurf_control_redact_uri(const gchar *uri);

/* Hides the credentials in a network event's data, in place. */
G_GNUC_INTERNAL void         gsurf_control_redact_network(JsonObject *data);

/* Whether the client that made this call is gone for good: nobody reads
 * the answer, so a call that waits may stop. */
G_GNUC_INTERNAL gboolean     gsurf_control_invocation_is_abandoned(GsurfControlInvocation *self);

G_END_DECLS

#endif /* GSURF_CONTROL_PRIVATE_H */
