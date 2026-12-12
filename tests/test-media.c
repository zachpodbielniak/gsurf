/*
 * test-media.c - Mute, playing-audio and the media module, headless
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Without a toolkit or a web engine:
 *
 *  1. GsurfView:muted / :playing-audio: notified once per change, the
 *     toggle, the property interface, and a web process crash clearing
 *     playing-audio but keeping the tab's mute;
 *  2. the core command tab-mute-toggle on a view;
 *  3. the real media module (media.so) on a recording view: no script
 *     when every page is allowed, one document-start script carrying the
 *     policy and the sites with a policy otherwise, injected once per
 *     view; a second configure() replaces everything; bad input (an
 *     unknown policy, a site without or with a broken expression) is
 *     reported and skipped or replaced by the default;
 *  4. per-site muting: a matching commit mutes, leaving unmutes only the
 *     module's own mute, a mute the user made or changed is left alone.
 * The page-side enforcement runs in a real engine: test-media-webkit.c.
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

static GPtrArray *
scripts_of(GsurfView *view)
{
	return ((MediaView *)view)->scripts;
}

static void
count_notify(GObject *object, GParamSpec *pspec, gpointer user_data)
{
	(void)object;
	(void)pspec;
	(*(guint *)user_data)++;
}

/* --- The module --- */

static gchar *
module_so_path(void)
{
	g_autofree gchar *exe = g_file_read_link("/proc/self/exe", NULL);
	g_autofree gchar *dir = g_path_get_dirname(exe);

	return g_build_filename(dir, "modules", "media.so", NULL);
}

/* A manager with media.so configured from @yaml (a whole config), or NULL
 * (test skipped) when the module is not built. */
static GsurfModuleManager *
manager_with(const gchar *yaml, GsurfConfig **config_out)
{
	g_autofree gchar *so = module_so_path();
	g_autoptr(GError) error = NULL;
	GsurfConfig *config;
	GsurfModuleManager *manager;

	if (!g_file_test(so, G_FILE_TEST_EXISTS)) {
		g_test_skip("media.so is not built");
		return NULL;
	}
	config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(config, yaml, -1, &error));
	g_assert_no_error(error);
	manager = gsurf_module_manager_new();
	gsurf_module_manager_set_config(manager, config);
	g_assert_nonnull(gsurf_module_manager_load_module(manager, so, &error));
	g_assert_no_error(error);
	gsurf_module_manager_activate_all(manager);
	*config_out = config;
	return manager;
}

static GsurfModule *
module_of(GsurfModuleManager *manager)
{
	GsurfModule *module = gsurf_module_manager_get_module(manager, "media");

	g_assert_nonnull(module);
	return module;
}

/* The page script a view got (exactly one), without its "start:" mark. */
static const gchar *
only_script(GsurfView *view)
{
	GPtrArray *scripts = scripts_of(view);

	g_assert_cmpuint(scripts->len, ==, 1);
	g_assert_true(g_str_has_prefix(g_ptr_array_index(scripts, 0), "start:"));
	return (const gchar *)g_ptr_array_index(scripts, 0) + strlen("start:");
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

/* ------------------------------------------------------------------ */
/* 3. The page script                                                  */
/* ------------------------------------------------------------------ */

/* Every page allowed (the default, or every site allow): no script. */
static void
test_allow_injects_nothing(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) manager = manager_with(
		"modules:\n  media:\n    enabled: true\n    sites:\n"
		"      - {match: 'example', autoplay: allow}\n", &config);
	g_autoptr(GsurfView) view = new_view();

	if (manager == NULL)
		return;
	gsurf_module_manager_dispatch_inject_scripts(manager, view, NULL);
	g_assert_cmpuint(scripts_of(view)->len, ==, 0);
}

/* A policy to enforce: one document-start script per view, carrying the
 * default and only the sites that set a policy, in order. */
static void
test_script(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) manager = manager_with(
		"modules:\n  media:\n    enabled: true\n    autoplay: no-sound\n    sites:\n"
		"      - {match: '^https://a\\.example/', autoplay: deny}\n"
		"      - {match: 'muted-only', muted: true}\n"
		"      - {match: 'b\\.example', autoplay: allow}\n", &config);
	g_autoptr(GsurfView) view = new_view();
	const gchar *script;

	if (manager == NULL)
		return;
	gsurf_module_manager_dispatch_inject_scripts(manager, view, NULL);
	gsurf_module_manager_dispatch_inject_scripts(manager, view, NULL);
	script = only_script(view);
	g_assert_nonnull(strstr(script, "HTMLMediaElement.prototype"));
	g_assert_nonnull(strstr(script, "NotAllowedError"));
	g_assert_nonnull(strstr(script, "userActivation"));
	/* The options, then the module's token and the script generation
	 * (0.11.0: a newer script for the view replaces it). */
	g_assert_nonnull(strstr(script,
		"({\"autoplay\":\"no-sound\",\"hosts\":[],\"sites\":["
		"{\"match\":\"^https://a\\\\.example/\",\"autoplay\":\"deny\"},"
		"{\"match\":\"b\\\\.example\",\"autoplay\":\"allow\"}]}, \""));
	g_assert_true(g_str_has_suffix(script, ");"));
}

/* A second configure() replaces the policy and the sites; views made
 * after it get the new script (or none), and a view that already has a
 * script gets the newer one too (since 0.11.0: it takes over at the
 * view's next load). */
static void
test_reconfigure(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) manager = manager_with(
		"modules:\n  media:\n    enabled: true\n    autoplay: deny\n", &config);
	g_autoptr(GsurfView) first = new_view();
	g_autoptr(GsurfView) second = new_view();
	g_autoptr(GsurfView) third = new_view();

	if (manager == NULL)
		return;
	gsurf_module_manager_dispatch_inject_scripts(manager, first, NULL);
	g_assert_nonnull(strstr(only_script(first),
		"({\"autoplay\":\"deny\",\"hosts\":[],\"sites\":[]}, \""));

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  media:\n    autoplay: allow\n    sites:\n"
		"      - {match: 'x', autoplay: no-sound}\n", -1, NULL));
	gsurf_module_configure(module_of(manager), config);
	gsurf_module_manager_dispatch_inject_scripts(manager, second, NULL);
	g_assert_nonnull(strstr(only_script(second),
		"({\"autoplay\":\"allow\",\"hosts\":[],"
		"\"sites\":[{\"match\":\"x\",\"autoplay\":\"no-sound\"}]}, \""));
	/* The first view got the newer script, after its own. */
	g_assert_cmpuint(scripts_of(first)->len, ==, 2);
	g_assert_nonnull(strstr(g_ptr_array_index(scripts_of(first), 1),
		"\"sites\":[{\"match\":\"x\",\"autoplay\":\"no-sound\"}]}"));

	g_assert_true(gsurf_config_load_from_data(config,
		"modules:\n  media:\n    sites: []\n", -1, NULL));
	gsurf_module_configure(module_of(manager), config);
	gsurf_module_manager_dispatch_inject_scripts(manager, third, NULL);
	g_assert_cmpuint(scripts_of(third)->len, ==, 0);
	/* Views with a script get an "allow" one that stands the old down. */
	g_assert_cmpuint(scripts_of(second)->len, ==, 2);
	g_assert_nonnull(strstr(g_ptr_array_index(scripts_of(second), 1),
		"({\"autoplay\":\"allow\",\"hosts\":[],\"sites\":[]}, \""));

	/* No config at all: allowed, nothing muted. */
	gsurf_module_configure(module_of(manager), NULL);
}

/* What a C config can get wrong: reported, then skipped or defaulted. */
static void
test_bad_input(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) manager = manager_with(
		"modules:\n  media:\n    enabled: true\n", &config);
	g_autoptr(GsurfView) view = new_view();
	GPtrArray *sites;

	if (manager == NULL)
		return;
	sites = config->modules.media.sites;
	GSURF_CONFIG_SET_STRING(config->modules.media.autoplay, "loud");
	g_ptr_array_add(sites, gsurf_media_config_site_new(NULL, "deny", FALSE));
	g_ptr_array_add(sites, gsurf_media_config_site_new("(unclosed", "deny", FALSE));
	g_ptr_array_add(sites, gsurf_media_config_site_new("ok\\.example", "silent", FALSE));
	g_ptr_array_add(sites, gsurf_media_config_site_new("deny\\.example", "deny", FALSE));

	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*media: autoplay \"loud\" is not allow, no-sound or deny; using allow*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*media: sites[0]: no \"match\" expression; skipped*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*media: sites[1]: \"(unclosed\" is not a regular expression*");
	g_test_expect_message(NULL, G_LOG_LEVEL_WARNING,
		"*media: sites[2] (ok\\.example): autoplay \"silent\" is not allow, no-sound or "
		"deny; using the default*");
	gsurf_module_configure(module_of(manager), config);
	g_test_assert_expected_messages();

	/* Left: the default allow, ok.example without a policy (so not in the
	 * script), and the deny site. */
	gsurf_module_manager_dispatch_inject_scripts(manager, view, NULL);
	g_assert_nonnull(strstr(only_script(view),
		"({\"autoplay\":\"allow\",\"hosts\":[],\"sites\":[{\"match\":\"deny\\\\.example\","
		"\"autoplay\":\"deny\"}]}, \""));
}

/* ------------------------------------------------------------------ */
/* 4. Per-site muting                                                  */
/* ------------------------------------------------------------------ */

static void
navigate(GsurfModuleManager *manager, GsurfView *view, const gchar *uri)
{
	gsurf_module_manager_dispatch_after_navigate(manager, view, uri);
}

static void
test_site_muting(void)
{
	g_autoptr(GsurfConfig) config = NULL;
	g_autoptr(GsurfModuleManager) manager = manager_with(
		"modules:\n  media:\n    enabled: true\n    sites:\n"
		"      - {match: '://loud\\.example/', muted: true}\n"
		"      - {match: '://quiet\\.example/', autoplay: deny}\n", &config);
	g_autoptr(GsurfView) view = new_view();
	g_autoptr(GsurfView) other = new_view();

	if (manager == NULL)
		return;

	/* 1. A matching commit mutes; another matching page keeps it; a page
	 *    no muted site matches unmutes (the module muted it). */
	navigate(manager, view, "https://loud.example/a");
	g_assert_true(gsurf_view_get_muted(view));
	navigate(manager, view, "https://loud.example/b");
	g_assert_true(gsurf_view_get_muted(view));
	navigate(manager, view, "https://quiet.example/");
	g_assert_false(gsurf_view_get_muted(view));

	/* 2. The user's own mute is never undone. */
	gsurf_view_set_muted(view, TRUE);
	navigate(manager, view, "https://loud.example/");
	navigate(manager, view, "https://elsewhere.example/");
	g_assert_true(gsurf_view_get_muted(view));
	gsurf_view_set_muted(view, FALSE);

	/* 3. The module muted it, then the user unmuted and muted again: the
	 *    mute is the user's now. */
	navigate(manager, view, "https://loud.example/");
	g_assert_true(gsurf_view_get_muted(view));
	g_assert_false(gsurf_view_toggle_muted(view));
	g_assert_true(gsurf_view_toggle_muted(view));
	navigate(manager, view, "https://elsewhere.example/");
	g_assert_true(gsurf_view_get_muted(view));
	gsurf_view_set_muted(view, FALSE);

	/* 4. The user unmuted a module-muted tab: the next matching page mutes
	 *    it again (a new page), and leaving unmutes. */
	navigate(manager, view, "https://loud.example/");
	gsurf_view_set_muted(view, FALSE);
	navigate(manager, view, "https://loud.example/next");
	g_assert_true(gsurf_view_get_muted(view));
	navigate(manager, view, "https://elsewhere.example/");
	g_assert_false(gsurf_view_get_muted(view));

	/* 5. Views are independent; a NULL URI changes nothing. */
	navigate(manager, other, NULL);
	g_assert_false(gsurf_view_get_muted(other));
	navigate(manager, other, "http://loud.example/");
	g_assert_true(gsurf_view_get_muted(other));
	g_assert_false(gsurf_view_get_muted(view));
}

int
main(int argc, char **argv)
{
	g_test_init(&argc, &argv, NULL);

	g_test_add_func("/gsurf/media/view-properties", test_view_properties);
	g_test_add_func("/gsurf/media/command", test_command);
	g_test_add_func("/gsurf/media/module/allow-injects-nothing", test_allow_injects_nothing);
	g_test_add_func("/gsurf/media/module/script", test_script);
	g_test_add_func("/gsurf/media/module/reconfigure", test_reconfigure);
	g_test_add_func("/gsurf/media/module/bad-input", test_bad_input);
	g_test_add_func("/gsurf/media/module/site-muting", test_site_muting);
	return g_test_run();
}
