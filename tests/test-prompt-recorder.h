/*
 * test-prompt-recorder.h - A prompt provider that keeps what was asked
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Shared by the suites whose module asks in gsurf's prompt. Set with
 * gsurf_prompt_set_provider() it takes every request (as an embedder's
 * minibuffer does) and keeps the last one, for the test to answer.
 */

#ifndef TEST_PROMPT_RECORDER_H
#define TEST_PROMPT_RECORDER_H

#include <gsurf.h>

typedef struct {
	GObject             parent;
	GsurfPromptRequest *request;   /* the last one asked */
	guint               asked;     /* how many were */
} PromptRecorder;
typedef struct { GObjectClass parent; } PromptRecorderClass;

static GType prompt_recorder_get_type(void);
static void prompt_recorder_iface_init(GsurfPromptProviderInterface *iface);
G_DEFINE_TYPE_WITH_CODE(PromptRecorder, prompt_recorder, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, prompt_recorder_iface_init))

static gboolean
prompt_recorder_read(GsurfPromptProvider *provider, GsurfWindow *window,
                     GsurfPromptRequest *request)
{
	PromptRecorder *self = (PromptRecorder *)provider;

	(void)window;
	g_set_object(&self->request, request);
	self->asked++;
	return TRUE;
}

static void
prompt_recorder_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->read = prompt_recorder_read;
}

static void
prompt_recorder_dispose(GObject *object)
{
	g_clear_object(&((PromptRecorder *)object)->request);
	G_OBJECT_CLASS(prompt_recorder_parent_class)->dispose(object);
}

static void
prompt_recorder_class_init(PromptRecorderClass *klass)
{
	G_OBJECT_CLASS(klass)->dispose = prompt_recorder_dispose;
}

static void
prompt_recorder_init(PromptRecorder *self)
{
	(void)self;
}

/* Makes a recorder and sets it as the provider. */
static PromptRecorder *
prompt_recorder_start(void)
{
	PromptRecorder *self = g_object_new(prompt_recorder_get_type(), NULL);

	gsurf_prompt_set_provider(G_OBJECT(self));
	return self;
}

static void
prompt_recorder_stop(PromptRecorder *self)
{
	gsurf_prompt_set_provider(NULL);
	g_object_unref(self);
}

#endif /* TEST_PROMPT_RECORDER_H */
