/*
 * test-media.c - Mute and playing-audio, headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Without a toolkit or a web engine:
 *
 *  1. GsurfView:muted / :playing-audio: notified once per change, the
 *     toggle, the property interface, and a web process crash clearing
 *     playing-audio but keeping the tab's mute;
 *  2. the core command tab-mute-toggle on a view.
 */

#include <gsurf.h>
#include <string.h>

/* --- A headless view that records its user scripts --- */

typedef struct {
	GsurfView  parent;
	GPtrArray *scripts;   /* gchar*: "start:" / "end:" + source */
} MediaView;
typedef struct { GsurfViewClass parent; } MediaViewClass;

GType media_view_get_type(void);
G_DEFINE_TYPE(MediaView, media_view, GSURF_TYPE_VIEW)

static void
media_view_add_user_script_full(GsurfView *view, const gchar *source, gboolean at_end,
                                const gchar *const *allow)
{
	MediaView *self = (MediaView *)view;

	(void)allow;
	g_ptr_array_add(self->scripts, g_strconcat(at_end ? "end:" : "start:", source, NULL));
}

static void
media_view_finalize(GObject *object)
{
	g_ptr_array_unref(((MediaView *)object)->scripts);
	G_OBJECT_CLASS(media_view_parent_class)->finalize(object);
}

static void
media_view_class_init(MediaViewClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = media_view_finalize;
	GSURF_VIEW_CLASS(klass)->add_user_script_full = media_view_add_user_script_full;
}

static void
media_view_init(MediaView *self)
{
	self->scripts = g_ptr_array_new_with_free_func(g_free);
}

static GsurfView *
new_view(void)
{
	return g_object_new(media_view_get_type(), NULL);
}

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	(void)object;
	(void)pspec;
	(*(guint *)user_data)++;
}

/* ------------------------------------------------------------------ */
/* 1-2. The view                                                       */
/* ------------------------------------------------------------------ */

static void
test_view_properties(void)
{
	g_autoptr(GsurfView) view = new_view();
	guint muted_notifies = 0;
	guint playing_notifies = 0;
	gboolean value = TRUE;

	g_signal_connect(view, "notify::muted", G_CALLBACK(count_notify), &muted_notifies);
	g_signal_connect(view, "notify::playing-audio", G_CALLBACK(count_notify),
		&playing_notifies);

	/* Defaults. */
	g_assert_false(gsurf_view_get_muted(view));
	g_assert_false(gsurf_view_get_playing_audio(view));

	/* muted: a notify only on a change, through every setter. */
	gsurf_view_set_muted(view, FALSE);
	g_assert_cmpuint(muted_notifies, ==, 0);
	gsurf_view_set_muted(view, TRUE);
	gsurf_view_set_muted(view, 42);              /* any true value is TRUE */
	g_assert_cmpuint(muted_notifies, ==, 1);
	g_object_get(view, "muted", &value, NULL);
	g_assert_true(value);
	g_object_set(view, "muted", FALSE, NULL);
	g_assert_false(gsurf_view_get_muted(view));
	g_assert_cmpuint(muted_notifies, ==, 2);
	g_assert_true(gsurf_view_toggle_muted(view));
	g_assert_false(gsurf_view_toggle_muted(view));
	g_assert_cmpuint(muted_notifies, ==, 4);

	/* playing-audio: read-only to the property system, set by backends. */
	gsurf_view_set_playing_audio(view, TRUE);
	gsurf_view_set_playing_audio(view, TRUE);
	g_assert_cmpuint(playing_notifies, ==, 1);
	g_object_get(view, "playing-audio", &value, NULL);
	g_assert_true(value);
	g_assert_false(g_object_class_find_property(G_OBJECT_GET_CLASS(view),
		"playing-audio")->flags & G_PARAM_WRITABLE);

	/* A crash: the sound is gone, the tab's mute stays. */
	gsurf_view_set_muted(view, TRUE);
	gsurf_view_emit_web_process_terminated(view);
	g_assert_false(gsurf_view_get_playing_audio(view));
	g_assert_true(gsurf_view_get_muted(view));
	g_assert_cmpuint(playing_notifies, ==, 2);
	g_assert_cmpuint(muted_notifies, ==, 5);
}

/* tab-mute-toggle flips the view it is run on; it needs one. */
static void
test_command(void)
{
	g_autoptr(GsurfModuleManager) manager = gsurf_module_manager_new();
	g_autoptr(GsurfView) view = new_view();
	g_autoptr(GError) error = NULL;

	g_assert_true(gsurf_module_manager_execute_command(manager, NULL, view, "tab-mute-toggle",
		&error));
	g_assert_no_error(error);
	g_assert_true(gsurf_view_get_muted(view));
	g_assert_true(gsurf_module_manager_execute_command(manager, NULL, view, "tab-mute-toggle",
		&error));
	g_assert_false(gsurf_view_get_muted(view));
	g_assert_false(gsurf_module_manager_execute_command(manager, NULL, NULL, "tab-mute-toggle",
		&error));
	g_assert_error(error, G_IO_ERROR, G_IO_ERROR_NOT_FOUND);
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/media/view-properties", test_view_properties);
	g_test_add_func("/gsurf/media/command", test_command);
	return g_test_run();
}
