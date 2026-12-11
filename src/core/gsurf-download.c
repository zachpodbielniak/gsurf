/*
 * gsurf-download.c - Backend-agnostic download data holder
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Every setter stores its value and, when the value really changed,
 * notifies the matching property, so an observer (the downloads module,
 * the backend that mirrors an engine download onto this object) can
 * follow a download with plain "notify::" handlers. The historical
 * signals (progress-changed, finished, failed) are kept as they were.
 */

#include "core/gsurf-download.h"

struct _GsurfDownload
{
	GObject parent_instance;

	gchar             *uri;
	gchar             *destination;
	gchar             *suggested_filename;
	gdouble            progress;
	guint64            received_bytes;
	guint64            total_bytes;
	GsurfDownloadState state;
};

enum {
	SIG_PROGRESS_CHANGED,
	SIG_FINISHED,
	SIG_FAILED,
	N_SIGNALS
};

enum {
	PROP_0,
	PROP_URI,
	PROP_DESTINATION,
	PROP_SUGGESTED_FILENAME,
	PROP_PROGRESS,
	PROP_RECEIVED_BYTES,
	PROP_TOTAL_BYTES,
	PROP_STATE,
	N_PROPS
};

static guint signals[N_SIGNALS];
static GParamSpec *props[N_PROPS];

G_DEFINE_ENUM_TYPE(GsurfDownloadState, gsurf_download_state,
	G_DEFINE_ENUM_VALUE(GSURF_DOWNLOAD_ACTIVE, "active"),
	G_DEFINE_ENUM_VALUE(GSURF_DOWNLOAD_FINISHED, "finished"),
	G_DEFINE_ENUM_VALUE(GSURF_DOWNLOAD_FAILED, "failed"),
	G_DEFINE_ENUM_VALUE(GSURF_DOWNLOAD_CANCELLED, "cancelled"))

G_DEFINE_FINAL_TYPE(GsurfDownload, gsurf_download, G_TYPE_OBJECT)

/*
 * replace_string:
 * @self: the download
 * @slot: the owned string to replace
 * @value: (nullable): the new value; it may alias *@slot
 * @prop: the property to notify
 *
 * Copies @value into @slot and notifies @prop when it changed. The copy
 * is made before the old string is freed, so a borrowed getter result
 * (or a substring of it) can be passed straight back in.
 */
static void
replace_string(GsurfDownload *self, gchar **slot, const gchar *value, guint prop)
{
	gchar *copy;

	if (g_strcmp0(*slot, value) == 0)
		return;
	copy = g_strdup(value);
	g_free(*slot);
	*slot = copy;
	g_object_notify_by_pspec(G_OBJECT(self), props[prop]);
}

const gchar *
gsurf_download_get_uri(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), NULL);
	return self->uri;
}

void
gsurf_download_set_uri(GsurfDownload *self, const gchar *uri)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));
	replace_string(self, &self->uri, uri, PROP_URI);
}

const gchar *
gsurf_download_get_destination(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), NULL);
	return self->destination;
}

void
gsurf_download_set_destination(GsurfDownload *self, const gchar *destination)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));
	replace_string(self, &self->destination, destination, PROP_DESTINATION);
}

const gchar *
gsurf_download_get_suggested_filename(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), NULL);
	return self->suggested_filename;
}

void
gsurf_download_set_suggested_filename(GsurfDownload *self,
	const gchar *suggested_filename)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));
	replace_string(self, &self->suggested_filename, suggested_filename,
		PROP_SUGGESTED_FILENAME);
}

gdouble
gsurf_download_get_progress(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), 0.0);
	return self->progress;
}

void
gsurf_download_set_progress(GsurfDownload *self, gdouble progress)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));

	/* progress-changed fires on every update, as it always has; the
	 * property only when the value moved. */
	progress = CLAMP(progress, 0.0, 1.0);
	if (self->progress != progress) {
		self->progress = progress;
		g_object_notify_by_pspec(G_OBJECT(self), props[PROP_PROGRESS]);
	}
	g_signal_emit(self, signals[SIG_PROGRESS_CHANGED], 0);
}

guint64
gsurf_download_get_received_bytes(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), 0);
	return self->received_bytes;
}

void
gsurf_download_set_received_bytes(GsurfDownload *self, guint64 received_bytes)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));

	if (self->received_bytes == received_bytes)
		return;
	self->received_bytes = received_bytes;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_RECEIVED_BYTES]);
}

guint64
gsurf_download_get_total_bytes(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), 0);
	return self->total_bytes;
}

void
gsurf_download_set_total_bytes(GsurfDownload *self, guint64 total_bytes)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));

	if (self->total_bytes == total_bytes)
		return;
	self->total_bytes = total_bytes;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_TOTAL_BYTES]);
}

GsurfDownloadState
gsurf_download_get_state(GsurfDownload *self)
{
	g_return_val_if_fail(GSURF_IS_DOWNLOAD(self), GSURF_DOWNLOAD_ACTIVE);
	return self->state;
}

void
gsurf_download_set_state(GsurfDownload *self, GsurfDownloadState state)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));

	if (self->state == state)
		return;
	self->state = state;
	g_object_notify_by_pspec(G_OBJECT(self), props[PROP_STATE]);

	if (state == GSURF_DOWNLOAD_FINISHED)
		g_signal_emit(self, signals[SIG_FINISHED], 0);
	else if (state == GSURF_DOWNLOAD_FAILED)
		g_signal_emit(self, signals[SIG_FAILED], 0, NULL);
}

void
gsurf_download_cancel(GsurfDownload *self)
{
	g_return_if_fail(GSURF_IS_DOWNLOAD(self));

	/* Only a running download can be cancelled; a finished or failed one
	 * keeps its state. The notify::state this sends is what the backend
	 * that mirrors an engine download listens to: it stops the transfer. */
	if (self->state != GSURF_DOWNLOAD_ACTIVE)
		return;
	gsurf_download_set_state(self, GSURF_DOWNLOAD_CANCELLED);
}

static void
gsurf_download_get_property(GObject *object, guint prop_id, GValue *value,
                            GParamSpec *pspec)
{
	GsurfDownload *self = GSURF_DOWNLOAD(object);

	switch (prop_id) {
	case PROP_URI:
		g_value_set_string(value, self->uri);
		break;
	case PROP_DESTINATION:
		g_value_set_string(value, self->destination);
		break;
	case PROP_SUGGESTED_FILENAME:
		g_value_set_string(value, self->suggested_filename);
		break;
	case PROP_PROGRESS:
		g_value_set_double(value, self->progress);
		break;
	case PROP_RECEIVED_BYTES:
		g_value_set_uint64(value, self->received_bytes);
		break;
	case PROP_TOTAL_BYTES:
		g_value_set_uint64(value, self->total_bytes);
		break;
	case PROP_STATE:
		g_value_set_enum(value, self->state);
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
gsurf_download_set_property(GObject *object, guint prop_id, const GValue *value,
                            GParamSpec *pspec)
{
	GsurfDownload *self = GSURF_DOWNLOAD(object);

	switch (prop_id) {
	case PROP_URI:
		gsurf_download_set_uri(self, g_value_get_string(value));
		break;
	case PROP_DESTINATION:
		gsurf_download_set_destination(self, g_value_get_string(value));
		break;
	case PROP_SUGGESTED_FILENAME:
		gsurf_download_set_suggested_filename(self, g_value_get_string(value));
		break;
	case PROP_PROGRESS:
		gsurf_download_set_progress(self, g_value_get_double(value));
		break;
	case PROP_RECEIVED_BYTES:
		gsurf_download_set_received_bytes(self, g_value_get_uint64(value));
		break;
	case PROP_TOTAL_BYTES:
		gsurf_download_set_total_bytes(self, g_value_get_uint64(value));
		break;
	case PROP_STATE:
		gsurf_download_set_state(self, (GsurfDownloadState)g_value_get_enum(value));
		break;
	default:
		G_OBJECT_WARN_INVALID_PROPERTY_ID(object, prop_id, pspec);
		break;
	}
}

static void
gsurf_download_finalize(GObject *object)
{
	GsurfDownload *self = GSURF_DOWNLOAD(object);

	g_clear_pointer(&self->uri, g_free);
	g_clear_pointer(&self->destination, g_free);
	g_clear_pointer(&self->suggested_filename, g_free);

	G_OBJECT_CLASS(gsurf_download_parent_class)->finalize(object);
}

static void
gsurf_download_class_init(GsurfDownloadClass *klass)
{
	GObjectClass *object_class = G_OBJECT_CLASS(klass);
	const GParamFlags flags = G_PARAM_READWRITE | G_PARAM_EXPLICIT_NOTIFY |
		G_PARAM_STATIC_STRINGS;

	object_class->finalize = gsurf_download_finalize;
	object_class->get_property = gsurf_download_get_property;
	object_class->set_property = gsurf_download_set_property;

	/**
	 * GsurfDownload:uri:
	 *
	 * The source URI. Since: 0.9.0
	 */
	props[PROP_URI] = g_param_spec_string("uri", NULL, NULL, NULL, flags);
	/**
	 * GsurfDownload:destination:
	 *
	 * The destination path, once known. Since: 0.9.0
	 */
	props[PROP_DESTINATION] = g_param_spec_string("destination", NULL, NULL, NULL, flags);
	/**
	 * GsurfDownload:suggested-filename:
	 *
	 * The file name the server suggested. Since: 0.9.0
	 */
	props[PROP_SUGGESTED_FILENAME] = g_param_spec_string("suggested-filename", NULL, NULL,
		NULL, flags);
	/**
	 * GsurfDownload:progress:
	 *
	 * The estimated progress, 0.0 to 1.0. Since: 0.9.0
	 */
	props[PROP_PROGRESS] = g_param_spec_double("progress", NULL, NULL, 0.0, 1.0, 0.0, flags);
	/**
	 * GsurfDownload:received-bytes:
	 *
	 * The bytes received so far. Since: 0.9.0
	 */
	props[PROP_RECEIVED_BYTES] = g_param_spec_uint64("received-bytes", NULL, NULL,
		0, G_MAXUINT64, 0, flags);
	/**
	 * GsurfDownload:total-bytes:
	 *
	 * The expected size in bytes, 0 when unknown. Since: 0.9.0
	 */
	props[PROP_TOTAL_BYTES] = g_param_spec_uint64("total-bytes", NULL, NULL,
		0, G_MAXUINT64, 0, flags);
	/**
	 * GsurfDownload:state:
	 *
	 * The #GsurfDownloadState. Since: 0.9.0
	 */
	props[PROP_STATE] = g_param_spec_enum("state", NULL, NULL, GSURF_TYPE_DOWNLOAD_STATE,
		GSURF_DOWNLOAD_ACTIVE, flags);
	g_object_class_install_properties(object_class, N_PROPS, props);

	/**
	 * GsurfDownload::progress-changed:
	 * @self: the #GsurfDownload
	 *
	 * Emitted when the download progress is updated.
	 */
	signals[SIG_PROGRESS_CHANGED] = g_signal_new(
		"progress-changed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 0);

	/**
	 * GsurfDownload::finished:
	 * @self: the #GsurfDownload
	 *
	 * Emitted when the download completes successfully.
	 */
	signals[SIG_FINISHED] = g_signal_new(
		"finished", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 0);

	/**
	 * GsurfDownload::failed:
	 * @self: the #GsurfDownload
	 * @message: (nullable): a human-readable failure message
	 *
	 * Emitted when the download fails.
	 */
	signals[SIG_FAILED] = g_signal_new(
		"failed", G_TYPE_FROM_CLASS(klass),
		G_SIGNAL_RUN_LAST, 0, NULL, NULL, NULL,
		G_TYPE_NONE, 1, G_TYPE_STRING);
}

static void
gsurf_download_init(GsurfDownload *self)
{
	self->uri = NULL;
	self->destination = NULL;
	self->suggested_filename = NULL;
	self->progress = 0.0;
	self->received_bytes = 0;
	self->total_bytes = 0;
	self->state = GSURF_DOWNLOAD_ACTIVE;
}

GsurfDownload *
gsurf_download_new(const gchar *uri)
{
	GsurfDownload *self = g_object_new(GSURF_TYPE_DOWNLOAD, NULL);

	self->uri = g_strdup(uri);
	return self;
}
