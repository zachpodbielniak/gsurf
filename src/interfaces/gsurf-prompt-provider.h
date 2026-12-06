/*
 * gsurf-prompt-provider.h - Who shows minibuffer requests
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A #GsurfPromptProvider shows minibuffer requests, the echo area of a
 * half-typed key sequence and messages. gsurf_prompt_read() asks the
 * embedder's provider (gsurf_prompt_set_provider()), then active modules
 * implementing this interface in priority order, then the core
 * minibuffer. Each vfunc returns %TRUE when it took the call; %FALSE (or
 * a %NULL vfunc) passes it on. See docs/minibuffer.org.
 */

#ifndef GSURF_PROMPT_PROVIDER_H
#define GSURF_PROMPT_PROVIDER_H

#include <glib-object.h>

#include "core/gsurf-prompt.h"

G_BEGIN_DECLS

#define GSURF_TYPE_PROMPT_PROVIDER (gsurf_prompt_provider_get_type())

G_DECLARE_INTERFACE(GsurfPromptProvider, gsurf_prompt_provider, GSURF, PROMPT_PROVIDER, GObject)

/**
 * GsurfPromptProviderInterface:
 * @parent_iface: the parent interface
 * @read: show @request in @window; answer it later with
 *   gsurf_prompt_request_finish() or gsurf_prompt_request_cancel()
 * @echo: show (or, with @sequence %NULL, close) the echo area
 * @message: show a short message
 *
 * The provider vtable.
 */
struct _GsurfPromptProviderInterface
{
	GTypeInterface parent_iface;

	gboolean (*read)    (GsurfPromptProvider *self, GsurfWindow *window,
	                     GsurfPromptRequest *request);
	gboolean (*echo)    (GsurfPromptProvider *self, GsurfWindow *window,
	                     const gchar *sequence, GPtrArray *continuations);
	gboolean (*message) (GsurfPromptProvider *self, GsurfWindow *window, const gchar *text);
};

/**
 * gsurf_prompt_provider_read:
 * @self: a #GsurfPromptProvider
 * @window: (nullable): the window
 * @request: the request
 *
 * Returns: whether @self took the request
 */
gboolean gsurf_prompt_provider_read(GsurfPromptProvider *self, GsurfWindow *window,
                                    GsurfPromptRequest *request);

/**
 * gsurf_prompt_provider_echo:
 * @self: a #GsurfPromptProvider
 * @window: (nullable): the window
 * @sequence: (nullable): the keys so far, %NULL to close
 * @continuations: (nullable) (element-type GsurfKeymapEntry): what may follow
 *
 * Returns: whether @self showed it
 */
gboolean gsurf_prompt_provider_echo(GsurfPromptProvider *self, GsurfWindow *window,
                                    const gchar *sequence, GPtrArray *continuations);

/**
 * gsurf_prompt_provider_message:
 * @self: a #GsurfPromptProvider
 * @window: (nullable): the window
 * @text: the message
 *
 * Returns: whether @self showed it
 */
gboolean gsurf_prompt_provider_message(GsurfPromptProvider *self, GsurfWindow *window,
                                       const gchar *text);

G_END_DECLS

#endif /* GSURF_PROMPT_PROVIDER_H */
