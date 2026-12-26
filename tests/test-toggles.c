/*
 * test-toggles.c - the toggles module, headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Loads the real toggles.so: a key flips a setting and the view gets
 * its settings as a navigation would compose them -- the flipped
 * defaults, then its site's own choices (#559: the raw defaults were
 * pushed, so a site's JavaScript-off choice was lost until the next
 * navigation).
 */

#include <gsurf.h>
#include <gdk/gdk.h>
#include <glib/gstdio.h>

#include "test-util.h"

/* A view that keeps the last settings applied to it. */
typedef struct { GsurfView parent; GsurfSettings *applied; } SettingsView;
typedef struct { GsurfViewClass parent; } SettingsViewClass;

GType settings_view_get_type(void);
G_DEFINE_TYPE(SettingsView, settings_view, GSURF_TYPE_VIEW)

static const gchar *
settings_view_get_uri(GsurfView *view)
{
	(void)view;
	return "https://site.example/page";
}

static void
settings_view_apply_settings(GsurfView *view, GsurfSettings *settings)
{
	SettingsView *self = (SettingsView *)view;

	g_clear_object(&self->applied);
	self->applied = gsurf_settings_copy(settings);
}

static void
settings_view_finalize(GObject *object)
{
	g_clear_object(&((SettingsView *)object)->applied);
	G_OBJECT_CLASS(settings_view_parent_class)->finalize(object);
}

static void
settings_view_class_init(SettingsViewClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = settings_view_finalize;
	GSURF_VIEW_CLASS(klass)->get_uri = settings_view_get_uri;
	GSURF_VIEW_CLASS(klass)->apply_settings = settings_view_apply_settings;
}

static void settings_view_init(SettingsView *self) { self->applied = NULL; }

static gchar *
module_so_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);

	return g_build_filename(dir, "modules", "toggles.so", NULL);
}

static void
test_keeps_site_choices(void)
{
	g_autofree gchar *so = module_so_path();
	g_autofree gchar *dir = g_dir_make_tmp("gsurf-toggles-XXXXXX", NULL);
	g_autofree gchar *path = g_build_filename(dir, "site-settings.yaml", NULL);
	g_autoptr(GsurfSiteSettings) store = gsurf_site_settings_new(path);
	g_autoptr(GsurfConfig) config = gsurf_config_new();
	g_autoptr(GsurfModuleManager) mgr = NULL;
	g_autoptr(GsurfView) view = g_object_new(settings_view_get_type(), NULL);
	SettingsView *rec = (SettingsView *)view;
	g_autoptr(GError) error = NULL;
	gboolean images;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("toggles.so not built");
		return;
	}
	/* the site's own choice: no JavaScript there */
	g_assert_true(gsurf_site_settings_set(store, "site.example", "javascript", "off", &error));
	g_assert_no_error(error);
	gsurf_site_settings_set_default(store);

	config->modules.toggles.enabled = TRUE;
	g_hash_table_replace(config->modules.toggles.keys, g_strdup("images"), g_strdup("Ctrl+i"));
	gsurf_config_set_default(config);
	g_assert_true(config->settings->javascript);
	images = config->settings->images;
	mgr = gsurf_module_manager_new();
	gsurf_module_manager_set_config(mgr, config);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(mgr);

	g_assert_true(gsurf_module_manager_dispatch_key_event(mgr, view, GDK_KEY_i, 0,
		GSURF_MOD_CTRL, GSURF_MODE_NORMAL));
	g_assert_nonnull(rec->applied);
	g_assert_true(rec->applied->images != images);   /* flipped */
	g_assert_false(rec->applied->javascript);          /* the site's choice kept */

	/* the core command does the same, and so does re-applying */
	images = config->settings->images;
	g_clear_object(&rec->applied);
	g_assert_true(gsurf_module_manager_execute_command(mgr, NULL, view,
		"toggle-setting images", &error));
	g_assert_no_error(error);
	g_assert_nonnull(rec->applied);
	g_assert_true(rec->applied->images != images);
	g_assert_false(rec->applied->javascript);
	g_clear_object(&rec->applied);
	gsurf_view_reapply_settings(view);
	g_assert_false(rec->applied->javascript);

	gsurf_config_set_default(NULL);
	gsurf_site_settings_set_default(NULL);
	g_clear_object(&mgr);
	g_unlink(path);
	g_rmdir(dir);
}

int
main(int argc, char *argv[])
{
	g_test_init(&argc, &argv, G_TEST_OPTION_ISOLATE_DIRS, NULL);
	g_test_add_func("/gsurf/toggles/keeps-site-choices", test_keeps_site_choices);
	return g_test_run();
}
