/*
 * gsurf-prompt-provider.c - Who shows minibuffer requests
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "interfaces/gsurf-prompt-provider.h"

G_DEFINE_INTERFACE(GsurfPromptProvider, gsurf_prompt_provider, G_TYPE_OBJECT)

static void
gsurf_prompt_provider_default_init(GsurfPromptProviderInterface *iface)
{
	(void)iface;
}

gboolean
gsurf_prompt_provider_read(GsurfPromptProvider *self, GsurfWindow *window,
                           GsurfPromptRequest *request)
{
	GsurfPromptProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_PROMPT_PROVIDER(self), FALSE);

	iface = GSURF_PROMPT_PROVIDER_GET_IFACE(self);
	return iface->read != NULL && iface->read(self, window, request);
}

gboolean
gsurf_prompt_provider_echo(GsurfPromptProvider *self, GsurfWindow *window,
                           const gchar *sequence, GPtrArray *continuations)
{
	GsurfPromptProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_PROMPT_PROVIDER(self), FALSE);

	iface = GSURF_PROMPT_PROVIDER_GET_IFACE(self);
	return iface->echo != NULL && iface->echo(self, window, sequence, continuations);
}

gboolean
gsurf_prompt_provider_message(GsurfPromptProvider *self, GsurfWindow *window, const gchar *text)
{
	GsurfPromptProviderInterface *iface;

	g_return_val_if_fail(GSURF_IS_PROMPT_PROVIDER(self), FALSE);

	iface = GSURF_PROMPT_PROVIDER_GET_IFACE(self);
	return iface->message != NULL && iface->message(self, window, text);
}
