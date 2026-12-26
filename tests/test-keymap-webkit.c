/*
 * test-keymap-webkit.c - Keymap profiles and the minibuffer in a real window
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A real backend window (GTK3 or GTK4) with WebKit views on loopback
 * pages, the real modal.so, minibuffer.so and wmux.so, and keys sent
 * through the backend's own key handling into a copy of the gsurf
 * binary's routing (main.c is not linked into tests): the minibuffer
 * first, then the keymap profile, then the modules, then the core keys.
 *
 * Every profile is driven with its own keys (a table row per profile):
 *   - the echo area: after each key of a prefix the minibuffer shows the
 *     keys so far and the continuations (which-key); ESC quits;
 *   - find-file: the prompt opens, typing a URL and RET loads it;
 *   - switch-buffer: the prompt lists the tabs, typing filters, RET
 *     switches;
 *   - kill-buffer: RET closes the current tab;
 *   - list-buffers: d marks, x kills, q closes;
 *   - M-x: a command with an argument asks twice and runs;
 *   - save-page writes an MHTML file; print-pdf writes a PDF (%PDF);
 *     print opens the print dialog (closed by the test);
 *   - typing in a page field: global chords still work, bare keys go
 *     to the field.
 * The default profile binds none of these: its row checks that its keys
 * are left alone and drives the same minibuffer through the actions.
 *
 * Then the minibuffer module's widgets in szzl's layout (the status line,
 * the hint line with the keys that may follow, every match row visible),
 * the HTML overlay (no renderer claims the window: the core draws
 * into the page), and wmux under profiles: emacs moves the prefix to
 * C-z, doom keeps C-b, and switch-buffer selects another wmux window.
 *
 * Runs only with GSURF_TEST_GUI=1 (make test-gui), on both toolkits.
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "core/gsurf-commands.h"
#include "test-util.h"
#include "webkit-test-util.h"

#ifdef GSURF_BACKEND_GTK4
#define ALT_MASK GDK_ALT_MASK
#else
#define ALT_MASK GDK_MOD1_MASK
#endif

/* ================================================================== */
/* Pages                                                               */
/* ================================================================== */

static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	g_autofree gchar *body = NULL;

	(void)server;
	(void)query;
	(void)data;
	if (g_str_equal(path, "/field"))
		body = g_strdup("<!doctype html><title>field</title><input id=f>");
	else
		body = g_strdup_printf("<!doctype html><title>page%s</title><h1>%s</h1>", path, path);
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_COPY, body, strlen(body));
}

/* ================================================================== */
/* The harness                                                         */
/* ================================================================== */

typedef struct {
	GsurfConfig      *config;
	GsurfApplication *app;
	GsurfWindow      *window;
	GtkWidget        *toplevel;
	gchar            *base;      /* http://127.0.0.1:PORT */
	gchar            *tmp;       /* a scratch directory */
	GsurfModule      *minibuffer;
	GsurfModule      *wmux;
	guint             quits;
} H;

static H h;

static GsurfModuleManager *
mgr(void)
{
	return gsurf_module_manager_get_default();
}

static GsurfKeymapManager *
km(void)
{
	return gsurf_keymap_manager_get_default();
}

static GsurfMinibuffer *
mb(void)
{
	return gsurf_minibuffer_get_for_window(h.window);
}

static void wire_view(GsurfView *view);

/* A new tab on @uri, made the active one unless @background. */
static GsurfView *
add_tab(const gchar *path, gboolean background)
{
	GsurfView *view = gsurf_view_new();
	g_autofree gchar *uri = g_strconcat(h.base, path, NULL);

	gsurf_window_add_view(h.window, view);
	wire_view(view);
	if (!background)
		gsurf_window_set_active_view(h.window, view);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);
	g_object_unref(view);
	return view;
}

/* The host's new-view handler (find-file-new-tab). */
static gboolean
on_new_view_requested(GsurfView *view, const gchar *uri, gboolean background, gpointer data)
{
	GsurfView *tab = gsurf_view_new();

	(void)view;
	(void)data;
	gsurf_window_add_view(h.window, tab);
	wire_view(tab);
	if (!background)
		gsurf_window_set_active_view(h.window, tab);
	gsurf_view_load_uri(tab, uri);
	g_object_unref(tab);
	return TRUE;
}

static void
wire_view(GsurfView *view)
{
	g_signal_connect(view, "new-view-requested", G_CALLBACK(on_new_view_requested), NULL);
}

/* A copy of the gsurf binary's executor for the actions these tests use;
 * the rest goes to the modules, then the core minibuffer actions. */
static gboolean
executor(GsurfWindow *window, GsurfView *view, GsurfAction action, gpointer data)
{
	(void)data;
	switch (action) {
	case GSURF_ACTION_QUIT:
		h.quits++;
		return TRUE;
	case GSURF_ACTION_RELOAD:
		gsurf_view_reload(view, FALSE);
		return TRUE;
	case GSURF_ACTION_KEYBOARD_QUIT:
		gsurf_keymap_manager_cancel(km());
		gsurf_keymap_manager_show_message(km(), window, "Quit");
		return TRUE;
	case GSURF_ACTION_KEYMAP_PROFILE_NEXT:
		gsurf_keymap_manager_cycle_profile(km());
		return TRUE;
	default:
		return gsurf_module_manager_dispatch_action(mgr(), view, action) ||
		       gsurf_commands_perform_action(window, view, action);
	}
}

/* A copy of main.c's on_key_press: the minibuffer, the keymap profile,
 * the modules, then nothing else these tests need. */
static gboolean
on_key_press(GsurfWindow *window, guint keyval, guint keycode, guint state, gpointer data)
{
	GsurfView *view = gsurf_window_get_active_view(window);
	gboolean has_mod = (state & (GSURF_MOD_CTRL | GSURF_MOD_ALT | GSURF_MOD_SUPER)) != 0;
	gboolean is_escape = (keyval == GDK_KEY_Escape);
	GsurfModePolicy mode = gsurf_module_manager_get_mode(mgr());
	gboolean typing;

	(void)data;
	if (gsurf_minibuffer_handle_key(gsurf_minibuffer_get_for_window(window), keyval, state))
		return TRUE;
	typing = gsurf_module_manager_is_typing(mgr(), view) && !has_mod && !is_escape;
	if (gsurf_keymap_manager_is_pending(km()) ||
	    (!gsurf_window_get_key_grab(window) && mode != GSURF_MODE_FOLLOW &&
	     mode != GSURF_MODE_FIND)) {
		GsurfKeymapFeed fed = gsurf_keymap_manager_feed_key(km(), window, view, keyval,
			state, gsurf_module_manager_is_typing(mgr(), view));

		/* As the binary: a passthrough prefix reaches the page too. */
		if (fed == GSURF_KEYMAP_FEED_PENDING_PASS)
			return FALSE;
		if (fed != GSURF_KEYMAP_FEED_NONE)
			return TRUE;
	}
	if (typing && !gsurf_window_get_key_grab(window))
		return FALSE;
	return gsurf_module_manager_dispatch_key_event(mgr(), view, keyval, keycode, state,
		GSURF_MODE_NORMAL);
}

/* One key, as canonical text ("C-x", "RET", "a"), through the backend. */
static void
press(const gchar *key)
{
	guint keyval = 0, mods = 0;
	GdkModifierType gdk_mods = 0;

	g_assert_true(gsurf_keyseq_key_to_event(key, &keyval, &mods));
	if (mods & GSURF_MOD_CTRL)  gdk_mods |= GDK_CONTROL_MASK;
	if (mods & GSURF_MOD_ALT)   gdk_mods |= ALT_MASK;
	if (mods & GSURF_MOD_SHIFT) gdk_mods |= GDK_SHIFT_MASK;
	if (mods & GSURF_MOD_SUPER) gdk_mods |= GDK_SUPER_MASK;
#ifdef GSURF_BACKEND_GTK4
	{
		g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(h.toplevel);
		GtkEventController *found = NULL;
		gboolean handled = FALSE;
		guint i;

		for (i = 0; i < g_list_model_get_n_items(controllers) && found == NULL; i++) {
			g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);

			if (GTK_IS_EVENT_CONTROLLER_KEY(c) &&
			    gtk_event_controller_get_propagation_phase(c) == GTK_PHASE_CAPTURE)
				found = c;
		}
		g_assert_nonnull(found);
		g_signal_emit_by_name(found, "key-pressed", keyval, 0u, gdk_mods, &handled);
	}
#else
	{
		GdkEvent *event = gdk_event_new(GDK_KEY_PRESS);
		GdkDisplay *display = gtk_widget_get_display(h.toplevel);
		GdkKeymapKey *keys = NULL;
		gint n_keys = 0;
		gunichar ch = gdk_keyval_to_unicode(keyval);
		gchar text[8] = { 0 };

		if (ch != 0 && (gdk_mods & GDK_CONTROL_MASK) == 0)
			g_unichar_to_utf8(ch, text);
		event->key.window = g_object_ref(gtk_widget_get_window(h.toplevel));
		event->key.send_event = TRUE;
		event->key.time = GDK_CURRENT_TIME;
		event->key.keyval = keyval;
		event->key.state = gdk_mods;
		event->key.string = g_strdup(text);
		event->key.length = (gint)strlen(text);
		if (gdk_keymap_get_entries_for_keyval(gdk_keymap_get_for_display(display),
				keyval, &keys, &n_keys) && n_keys > 0)
			event->key.hardware_keycode = (guint16)keys[0].keycode;
		g_free(keys);
		gdk_event_set_device(event,
			gdk_seat_get_keyboard(gdk_display_get_default_seat(display)));
		gtk_widget_event(h.toplevel, event);
		gdk_event_free(event);
	}
#endif
	gsurf_webkit_test_spin(20);
}

/* Every key of @sequence ("C-x C-f", "SPC b b"). */
static void
press_keys(const gchar *sequence)
{
	g_auto(GStrv) keys = gsurf_keyseq_parse(sequence, NULL);
	guint i;

	g_assert_nonnull(keys);
	for (i = 0; keys[i] != NULL; i++)
		press(keys[i]);
}

/* Type @text into the minibuffer, one character at a time. */
static void
type_text(const gchar *text)
{
	const gchar *p;

	for (p = text; *p != '\0'; p = g_utf8_next_char(p)) {
		gchar one[8] = { 0 };

		g_unichar_to_utf8(g_utf8_get_char(p), one);
		press(g_strcmp0(one, " ") == 0 ? "SPC" : one);
	}
}

static void
spin_until(gboolean (*done)(gpointer), gpointer data, const gchar *what)
{
	guint i;

	for (i = 0; i < 400; i++) {
		if (done(data))
			return;
		gsurf_webkit_test_spin(25);
	}
	g_error("timed out waiting for %s", what);
}

static gboolean
file_ready(gpointer data)
{
	GStatBuf st;

	return g_stat(data, &st) == 0 && st.st_size > 0;
}

static GsurfMinibufferState
state(void)
{
	return gsurf_minibuffer_get_state(mb());
}

static GsurfPromptCategory
category(void)
{
	GsurfPromptRequest *req = gsurf_minibuffer_get_request(mb());

	g_assert_nonnull(req);
	return gsurf_prompt_request_get_category(req);
}

/* Whether which-key lists @key. */
static gboolean
echo_lists(const gchar *key)
{
	GPtrArray *entries = gsurf_minibuffer_get_echo_entries(mb());
	guint i;

	for (i = 0; entries != NULL && i < entries->len; i++)
		if (g_strcmp0(((GsurfKeymapEntry *)g_ptr_array_index(entries, i))->key, key) == 0)
			return TRUE;
	return FALSE;
}

/* Back to two tabs, /one active, nothing pending or open. */
static void
reset(const gchar *profile)
{
	GsurfView *one;

	gsurf_keymap_manager_cancel(km());
	gsurf_minibuffer_cancel(mb());
	g_assert_true(gsurf_keymap_manager_set_profile(km(), profile, NULL));
	while (gsurf_window_get_n_views(h.window) > 1)
		gsurf_window_remove_view(h.window,
			gsurf_window_get_nth_view(h.window, gsurf_window_get_n_views(h.window) - 1));
	one = gsurf_window_get_nth_view(h.window, 0);
	{
		g_autofree gchar *uri = g_strconcat(h.base, "/one", NULL);

		if (g_strcmp0(gsurf_view_get_uri(one), uri) != 0)
			gsurf_webkit_test_load(gsurf_webkit_test_native(one), uri);
	}
	add_tab("/two", TRUE);
	gsurf_window_set_active_view(h.window, one);
	gsurf_webkit_test_spin(50);
}

static void
harness(void)
{
	static gboolean ready = FALSE;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *modal = gsurf_webkit_test_module_path("modal");
	g_autofree gchar *minibuffer = gsurf_webkit_test_module_path("minibuffer");
	g_autofree gchar *wmux = gsurf_webkit_test_module_path("wmux");
	SoupServer *server;
	GsurfView *first;

	if (ready)
		return;
	ready = TRUE;
	server = soup_server_new(NULL, NULL);
	soup_server_add_handler(server, NULL, serve, NULL, NULL);
	h.base = g_strdup_printf("http://127.0.0.1:%u", gsurf_webkit_test_listen(server));
	h.tmp = g_dir_make_tmp("gsurf-keymap-webkit-XXXXXX", &error);
	g_assert_no_error(error);

	/* The binary's wiring: config, app, manager, modules, executor. */
	h.config = gsurf_config_new();
	g_assert_true(gsurf_config_load_from_data(h.config,
		"modules:\n"
		"  modal: { enabled: true }\n"
		"  minibuffer: { enabled: true }\n"
		"  wmux: { enabled: false }\n", -1, &error));
	g_assert_no_error(error);
	gsurf_config_set_default(h.config);
	gsurf_keymap_manager_load_config(km(), h.config);
	h.app = gsurf_application_new(h.config);
	gsurf_module_manager_set_application(mgr(), h.app);
	gsurf_module_manager_set_config(mgr(), h.config);
	gsurf_module_manager_set_action_executor(mgr(), executor, NULL, NULL);
	g_assert_nonnull(gsurf_module_manager_load_module(mgr(), modal, &error));
	h.minibuffer = gsurf_module_manager_load_module(mgr(), minibuffer, &error);
	g_assert_no_error(error);
	h.wmux = gsurf_module_manager_load_module(mgr(), wmux, &error);
	g_assert_no_error(error);

	h.window = gsurf_window_new();
	g_signal_connect(h.window, "key-press", G_CALLBACK(on_key_press), NULL);
	first = gsurf_view_new();
	gsurf_window_add_view(h.window, first);
	wire_view(first);
	g_object_unref(first);
	gsurf_application_add_window(h.app, h.window);
	gsurf_module_manager_activate_all(mgr());
	gsurf_window_present(h.window);
	h.toplevel = gsurf_window_get_native_widget(h.window);
	g_assert_true(gsurf_module_is_active(h.minibuffer));
	g_assert_true(gsurf_minibuffer_get_claimed(mb()));
}

/* ================================================================== */
/* Per profile                                                         */
/* ================================================================== */

typedef struct {
	const gchar *profile;
	const gchar *echo;          /* a prefix to type, key by key */
	const gchar *echo_lists;    /* a key which-key lists after it */
	const gchar *find_file;     /* NULL: the profile binds none */
	const gchar *switch_buffer;
	const gchar *kill_buffer;
	const gchar *list_buffers;
	const gchar *mx;
	const gchar *save_page;
	const gchar *print_pdf;
	const gchar *print;
	const gchar *typing_chord;  /* works in a focused field */
} Row;

static const Row rows[] = {
	{ "default", NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL, NULL },
	{ "vim", "y", "y", "o", "b", NULL, "B", ":", NULL, NULL, NULL, NULL },
	{ "doom", "SPC b", "b", "C-x C-f", "SPC b b", "C-x k", "SPC b i", "M-x", "C-x C-s",
	  "C-x C-p", "C-x C-P", "C-x C-f" },
	{ "emacs", "C-x 5", "2", "C-x C-f", "C-x b", "C-x k", "C-x C-b", "M-x", "C-x C-s",
	  "C-x C-p", "C-x C-P", "M-x" },
};

/* Open a prompt with @keys, or (for a profile without them) by action. */
static void
open_with(const gchar *keys, GsurfAction action)
{
	if (keys != NULL)
		press_keys(keys);
	else
		g_assert_true(gsurf_module_manager_execute_action(mgr(), h.window, NULL, action, NULL));
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
}

static void
check_echo(const Row *row)
{
	g_auto(GStrv) keys = NULL;
	g_autoptr(GString) so_far = g_string_new(NULL);
	guint i;

	if (row->echo == NULL) {
		/* The default profile takes no sequence: C-x is not pending. */
		press_keys("C-x");
		g_assert_false(gsurf_keymap_manager_is_pending(km()));
		g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_ECHO);
		return;
	}
	/* After each key: the keys so far, and continuations. */
	keys = gsurf_keyseq_parse(row->echo, NULL);
	for (i = 0; keys[i] != NULL; i++) {
		if (i > 0)
			g_string_append_c(so_far, ' ');
		g_string_append(so_far, keys[i]);
		press(keys[i]);
		g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_ECHO);
		g_assert_cmpstr(gsurf_minibuffer_get_echo_sequence(mb()), ==, so_far->str);
		g_assert_nonnull(gsurf_minibuffer_get_echo_entries(mb()));
		g_assert_cmpuint(gsurf_minibuffer_get_echo_entries(mb())->len, >, 0);
	}
	g_assert_true(echo_lists(row->echo_lists));
	press("ESC");
	g_assert_false(gsurf_keymap_manager_is_pending(km()));
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_MESSAGE);
	g_assert_cmpstr(gsurf_minibuffer_get_message(mb()), ==, "Quit");
}

static GsurfView *view_on;

/* Whether view_on finished loading @data. */
static gboolean
view_shows(gpointer data)
{
	return g_strcmp0(gsurf_view_get_uri(view_on), data) == 0 &&
	       gsurf_view_get_estimated_load_progress(view_on) >= 1.0;
}

static void
check_find_file(const Row *row)
{
	g_autofree gchar *uri = g_strconcat(h.base, "/three", NULL);
	GsurfView *view = gsurf_window_get_active_view(h.window);

	open_with(row->find_file, GSURF_ACTION_FIND_FILE);
	g_assert_cmpint(category(), ==, GSURF_PROMPT_CATEGORY_URL);
	type_text(uri);
	g_assert_cmpstr(gsurf_minibuffer_get_input(mb()), ==, uri);
	press("RET");
	g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_PROMPT);
	/* The loopback load may be done before a wait could start: poll. */
	view_on = view;
	spin_until(view_shows, uri, "find-file's page");
}

static void
check_switch_buffer(const Row *row)
{
	GsurfView *two = gsurf_window_get_nth_view(h.window, 1);

	open_with(row->switch_buffer, GSURF_ACTION_SWITCH_BUFFER);
	g_assert_cmpint(category(), ==, GSURF_PROMPT_CATEGORY_BUFFER);
	g_assert_cmpuint(gsurf_minibuffer_get_matches(mb())->len, ==, 2);
	type_text("two");
	g_assert_cmpuint(gsurf_minibuffer_get_matches(mb())->len, ==, 1);
	press("RET");
	g_assert_true(gsurf_window_get_active_view(h.window) == two);
}

static void
check_kill_buffer(const Row *row)
{
	GsurfView *active = gsurf_window_get_active_view(h.window);
	g_autoptr(GsurfView) keep = g_object_ref(active);
	GsurfPromptCandidate *selected;
	g_autofree gchar *id = g_strdup_printf("%" G_GUINT64_FORMAT, gsurf_view_get_id(active));

	open_with(row->kill_buffer, GSURF_ACTION_KILL_BUFFER);
	/* The default is the current tab. */
	selected = g_ptr_array_index(gsurf_minibuffer_get_matches(mb()),
		gsurf_minibuffer_get_selected(mb()));
	g_assert_cmpstr(selected->value, ==, id);
	press("RET");
	g_assert_cmpuint(gsurf_window_get_n_views(h.window), ==, 1);
	g_assert_true(gsurf_window_get_nth_view(h.window, 0) != active);
}

static void
check_list_buffers(const Row *row)
{
	add_tab("/four", TRUE);
	g_assert_cmpuint(gsurf_window_get_n_views(h.window), ==, 3);
	open_with(row->list_buffers, GSURF_ACTION_LIST_BUFFERS);
	g_assert_true(gsurf_prompt_request_get_list_mode(gsurf_minibuffer_get_request(mb())));
	g_assert_cmpuint(gsurf_minibuffer_get_matches(mb())->len, ==, 3);
	/* The current tab is selected: move to the next, mark two, kill. */
	g_assert_cmpint(gsurf_minibuffer_get_selected(mb()), ==, 0);
	press("n");
	press("d");
	press("d");
	g_assert_true(gsurf_minibuffer_is_marked(mb(), 1));
	g_assert_true(gsurf_minibuffer_is_marked(mb(), 2));
	g_assert_false(gsurf_minibuffer_is_marked(mb(), 0));
	press("x");
	g_assert_cmpuint(gsurf_window_get_n_views(h.window), ==, 1);
	g_assert_cmpuint(gsurf_minibuffer_get_matches(mb())->len, ==, 1);
	press("q");
	g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_PROMPT);
}

/* M-x keymap-profile RET <profile> RET: two prompts, then the switch. */
static void
check_mx(const Row *row)
{
	const gchar *other = g_strcmp0(row->profile, "vim") == 0 ? "emacs" : "vim";

	open_with(row->mx, GSURF_ACTION_EXECUTE_COMMAND);
	g_assert_cmpint(category(), ==, GSURF_PROMPT_CATEGORY_COMMAND);
	type_text("keymap-profile");
	press("RET");
	/* The command needs an argument: a second prompt, with profiles. */
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
	g_assert_cmpstr(gsurf_prompt_request_get_prompt(gsurf_minibuffer_get_request(mb())), ==,
		"keymap-profile: ");
	type_text(other);
	press("RET");
	g_assert_cmpstr(gsurf_keymap_manager_get_profile(km()), ==, other);
	gsurf_keymap_manager_set_profile(km(), row->profile, NULL);
}

static void
check_export(const Row *row)
{
	g_autofree gchar *mhtml = g_build_filename(h.tmp, "page.mhtml", NULL);
	g_autofree gchar *pdf = g_build_filename(h.tmp, "page.pdf", NULL);
	g_autofree gchar *data = NULL;

	g_remove(mhtml);
	g_remove(pdf);

	/* save-page: a default file is offered; C-u clears it. */
	open_with(row->save_page, GSURF_ACTION_SAVE_PAGE);
	g_assert_cmpint(category(), ==, GSURF_PROMPT_CATEGORY_FILE);
	g_assert_true(g_str_has_suffix(gsurf_minibuffer_get_input(mb()), ".mhtml"));
	press("C-u");
	type_text(mhtml);
	press("M-RET");
	spin_until(file_ready, mhtml, "the MHTML file");
	g_assert_true(g_file_get_contents(mhtml, &data, NULL, NULL));
	g_assert_nonnull(strstr(data, "MIME-Version"));
	g_clear_pointer(&data, g_free);

	/* print-pdf */
	open_with(row->print_pdf, GSURF_ACTION_PRINT_PDF);
	g_assert_true(g_str_has_suffix(gsurf_minibuffer_get_input(mb()), ".pdf"));
	press("C-u");
	type_text(pdf);
	press("M-RET");
	spin_until(file_ready, pdf, "the PDF file");
	g_assert_true(g_file_get_contents(pdf, &data, NULL, NULL));
	g_assert_true(g_str_has_prefix(data, "%PDF"));
}

/* Opens save-page and answers it with @file as typed. */
static void
save_page_to(const gchar *file)
{
	open_with(NULL, GSURF_ACTION_SAVE_PAGE);
	press("C-u");
	type_text(file);
	press("RET");
}

/* save-page: RET writes the typed name though another file matches it,
 * and an existing file is only replaced after a "yes". */
static void
test_save_overwrite(void)
{
	g_autofree gchar *other = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *data = NULL;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("doom");
	other = g_build_filename(h.tmp, "report-final.mhtml", NULL);
	file = g_build_filename(h.tmp, "report.mhtml", NULL);
	g_remove(file);
	g_assert_true(g_file_set_contents(other, "mine", -1, NULL));

	/* 1. The new name, not the file it matches. */
	save_page_to(file);
	spin_until(file_ready, file, "the saved page");
	g_assert_true(g_file_get_contents(other, &data, NULL, NULL));
	g_assert_cmpstr(data, ==, "mine");
	g_clear_pointer(&data, g_free);

	/* 2. An existing file asks; RET alone, C-g and "no" keep it. */
	{
		const gchar *no[] = { "RET", "C-g", "n" };
		guint i;

		for (i = 0; i < G_N_ELEMENTS(no); i++) {
			save_page_to(other);
			g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
			g_assert_nonnull(strstr(gsurf_prompt_request_get_prompt(
				gsurf_minibuffer_get_request(mb())), "exists; overwrite it?"));
			press(no[i]);
			if (g_strcmp0(no[i], "n") == 0)
				press("RET");
			gsurf_webkit_test_spin(200);
			g_assert_true(g_file_get_contents(other, &data, NULL, NULL));
			g_assert_cmpstr(data, ==, "mine");
			g_clear_pointer(&data, g_free);
		}
	}

	/* 3. "y" and RET replace it. */
	save_page_to(other);
	press("y");
	press("RET");
	{
		guint i;

		for (i = 0; i < 400; i++) {
			g_clear_pointer(&data, g_free);
			if (g_file_get_contents(other, &data, NULL, NULL) &&
			    strstr(data, "MIME-Version") != NULL)
				break;
			gsurf_webkit_test_spin(25);
		}
		g_assert_nonnull(strstr(data, "MIME-Version"));
	}

	/* 4. A directory is never a file to write. */
	save_page_to(h.tmp);
	g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_PROMPT);
	g_assert_nonnull(strstr(gsurf_minibuffer_get_message(mb()), "is a directory"));
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

/* The print dialog's toplevel, cancelled by a timeout while the dialog's
 * own loop runs. */
static gboolean dialog_seen;

static gboolean
close_print_dialog(gpointer data)
{
	(void)data;
#ifdef GSURF_BACKEND_GTK4
	{
		GListModel *tops = gtk_window_get_toplevels();
		guint i;

		for (i = 0; i < g_list_model_get_n_items(tops); i++) {
			g_autoptr(GtkWindow) w = g_list_model_get_item(tops, i);

			if (g_str_has_prefix(G_OBJECT_TYPE_NAME(w), "GtkPrint")) {
				dialog_seen = TRUE;
				/* Cancel: the dialog's owner (WebKit) destroys it. */
				g_signal_emit_by_name(w, "response", GTK_RESPONSE_CANCEL);
				return G_SOURCE_REMOVE;
			}
		}
	}
#else
	{
		g_autoptr(GList) tops = gtk_window_list_toplevels();
		GList *l;

		for (l = tops; l != NULL; l = l->next) {
			if (g_str_has_prefix(G_OBJECT_TYPE_NAME(l->data), "GtkPrint")) {
				dialog_seen = TRUE;
				/* Cancel: the dialog's owner (WebKit) destroys it. */
				g_signal_emit_by_name(l->data, "response", GTK_RESPONSE_CANCEL);
				return G_SOURCE_REMOVE;
			}
		}
	}
#endif
	return G_SOURCE_CONTINUE;
}

static void
check_print(const Row *row)
{
	guint source = g_timeout_add(100, close_print_dialog, NULL);

	dialog_seen = FALSE;
	if (row->print != NULL)
		press_keys(row->print);
	else
		g_assert_true(gsurf_module_manager_execute_action(mgr(), h.window, NULL,
			GSURF_ACTION_PRINT, NULL));
	gsurf_webkit_test_spin(200);
	if (!dialog_seen)
		g_source_remove(source);
	g_assert_true(dialog_seen);
}

/* In a focused field: the global chord opens the minibuffer; a bare key
 * is the field's. */
static void
check_typing(const Row *row)
{
	GsurfView *view = gsurf_window_get_active_view(h.window);
	g_autofree gchar *uri = g_strconcat(h.base, "/field", NULL);
	g_autofree gchar *value = NULL;
	guint i;

	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);
	g_free(gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
		"document.getElementById('f').focus(),''"));
	for (i = 0; i < 100 && !gsurf_view_get_editing(view); i++)
		gsurf_webkit_test_spin(20);
	g_assert_true(gsurf_view_get_editing(view));
	if (row->typing_chord != NULL) {
		press_keys(row->typing_chord);
		g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
		press("C-g");
		g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_PROMPT);
	}
	/* A bare SPC, the doom leader, is text here. */
	press("SPC");
	g_assert_false(gsurf_keymap_manager_is_pending(km()));
	g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_PROMPT);
	g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_ECHO);
	(void)value;
}

static void
test_profile(gconstpointer data)
{
	const Row *row = data;

	if (!gsurf_webkit_test_init())
		return;
	harness();

	reset(row->profile);
	check_echo(row);
	reset(row->profile);
	check_find_file(row);
	reset(row->profile);
	check_switch_buffer(row);
	reset(row->profile);
	if (row->kill_buffer != NULL || row->find_file == NULL)
		check_kill_buffer(row);
	reset(row->profile);
	check_list_buffers(row);
	reset(row->profile);
	check_mx(row);
	reset(row->profile);
	if (row->save_page != NULL || row->find_file == NULL)
		check_export(row);
	reset(row->profile);
	if (row->print != NULL || row->find_file == NULL)
		check_print(row);
	reset(row->profile);
	check_typing(row);
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

/* ================================================================== */
/* The minibuffer module's widgets (szzl's layout)                     */
/* ================================================================== */

/* The children of @widget, either toolkit. */
static GPtrArray *
children_of(GtkWidget *widget)
{
	GPtrArray *out = g_ptr_array_new();

#ifdef GSURF_BACKEND_GTK4
	GtkWidget *child;

	for (child = gtk_widget_get_first_child(widget); child != NULL;
	     child = gtk_widget_get_next_sibling(child))
		g_ptr_array_add(out, child);
#else
	if (GTK_IS_CONTAINER(widget)) {
		GList *children = gtk_container_get_children(GTK_CONTAINER(widget));
		GList *l;

		for (l = children; l != NULL; l = l->next)
			g_ptr_array_add(out, l->data);
		g_list_free(children);
	}
#endif
	return out;
}

/* The widget named @name under @widget (the module names its parts). */
static GtkWidget *
find_named(GtkWidget *widget, const gchar *name)
{
	g_autoptr(GPtrArray) children = NULL;
	guint i;

	if (g_strcmp0(gtk_widget_get_name(widget), name) == 0)
		return widget;
	children = children_of(widget);
	for (i = 0; i < children->len; i++) {
		GtkWidget *found = find_named(g_ptr_array_index(children, i), name);

		if (found != NULL)
			return found;
	}
	return NULL;
}

static GtkWidget *
part(const gchar *name)
{
	GtkWidget *w = find_named(h.toplevel, name);

	g_assert_nonnull(w);
	return w;
}

/* A label's text with the hint line's no-break spaces and word joiners
 * turned back into plain spaces and nothing. */
static gchar *
plain_text(GtkWidget *label)
{
	g_autoptr(GString) out = g_string_new(NULL);
	const gchar *p;

	for (p = gtk_label_get_text(GTK_LABEL(label)); *p != '\0'; p = g_utf8_next_char(p)) {
		gunichar c = g_utf8_get_char(p);

		if (c == 0x00A0)
			g_string_append_c(out, ' ');
		else if (c != 0x2060)
			g_string_append_unichar(out, c);
	}
	return g_string_free(g_steal_pointer(&out), FALSE);
}

/* How many match rows are visible, each one checked to be shown. */
static guint
visible_rows(void)
{
	GtkWidget *list = part("gsurf-minibuffer-list");
	g_autoptr(GPtrArray) rows = NULL;
	guint i;

	if (!gtk_widget_is_visible(list))
		return 0;
	rows = children_of(list);
	for (i = 0; i < rows->len; i++)
		g_assert_true(gtk_widget_is_visible(g_ptr_array_index(rows, i)));
	return rows->len;
}

static gboolean
rows_shown(gpointer data)
{
	return visible_rows() == GPOINTER_TO_UINT(data);
}

/*
 * The minibuffer module draws szzl's rows, and every part it shows is
 * really visible (on GTK3 its root starts hidden with no-show-all, and
 * rows packed later were never shown in 0.7.0):
 *   - a half-typed C-x: the status line "C-x-", the hint line "C-f
 *     find-file", "C-s save-page", ... and no match rows;
 *   - find-file on a directory: one visible row per entry (at most
 *     max_rows), the status line "Find file: <input>", the prompt's keys
 *     on the hint line; a fuzzy "f7" narrows to file7.txt, highlighted;
 *   - the buffer list: its keys on the hint line.
 */
static void
test_renderer(void)
{
	g_autofree gchar *dir = NULL;
	g_autofree gchar *line = NULL;
	g_autofree gchar *hints = NULL;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("doom");
	g_assert_true(gsurf_minibuffer_get_claimed(mb()));

	/* The echo area: the keys so far, then what may follow. */
	press("C-x");
	line = plain_text(part("gsurf-minibuffer-status"));
	g_assert_cmpstr(line, ==, "C-x-");
	g_assert_true(gtk_widget_is_visible(part("gsurf-minibuffer-hints")));
	hints = plain_text(part("gsurf-minibuffer-hints"));
	g_assert_nonnull(strstr(hints, "C-f : find-file"));
	g_assert_nonnull(strstr(hints, "C-s : save-page"));
	g_assert_nonnull(strstr(hints, "C-p : print-pdf"));
	g_assert_nonnull(strstr(hints, "b : switch-buffer"));
	g_assert_cmpuint(visible_rows(), ==, 0);
	g_clear_pointer(&line, g_free);
	g_clear_pointer(&hints, g_free);

	/* find-file on a directory of ten files: max_rows (8) rows shown. */
	dir = g_build_filename(h.tmp, "rows", NULL);
	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	for (i = 0; i < 10; i++) {
		g_autofree gchar *name = g_strdup_printf("%s/file%u.txt", dir, i);

		g_assert_true(g_file_set_contents(name, "x", 1, NULL));
	}
	press("C-f");
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
	gsurf_minibuffer_set_input(mb(), "");
	type_text(dir);
	type_text("/");
	spin_until(rows_shown, GUINT_TO_POINTER(GSURF_MINIBUFFER_ROWS), "eight match rows");
	line = plain_text(part("gsurf-minibuffer-status"));
	/* vertico's counter (0.9.0): the selected match of how many there
	 * are ("1/10 "), then the prompt and the input. */
	g_assert_true(g_str_has_prefix(line, "1/"));
	g_assert_nonnull(strstr(line, " Find file: "));
	g_assert_nonnull(strstr(line, dir));
	hints = plain_text(part("gsurf-minibuffer-hints"));
	g_assert_nonnull(strstr(hints, "RET : accept"));
	g_assert_nonnull(strstr(hints, "TAB : complete"));
	g_assert_nonnull(strstr(hints, "C-g : cancel"));
	g_clear_pointer(&hints, g_free);
	/* Narrowed fuzzily to one ("f7": file7.txt): one row, its matched
	 * characters highlighted (bold red, as fzf). */
	type_text("f7");
	spin_until(rows_shown, GUINT_TO_POINTER(1), "one match row");
	{
		g_autoptr(GPtrArray) rows = children_of(part("gsurf-minibuffer-list"));
		g_autoptr(GPtrArray) cells = children_of(g_ptr_array_index(rows, 0));
		GtkWidget *name = g_ptr_array_index(cells, cells->len - 1);

		g_assert_cmpstr(gtk_label_get_text(GTK_LABEL(name)), ==, "file7.txt");
		g_assert_nonnull(strstr(gtk_label_get_label(GTK_LABEL(name)),
			"<span foreground=\"#f38ba8\"><b>f</b></span>"));
		g_assert_nonnull(strstr(gtk_label_get_label(GTK_LABEL(name)),
			"<span foreground=\"#f38ba8\"><b>7</b></span>"));
	}
	press("C-g");
	g_assert_cmpuint(visible_rows(), ==, 0);

	/* The buffer list names its own keys. */
	press_keys("C-x C-b");
	g_assert_true(gsurf_prompt_request_get_list_mode(gsurf_minibuffer_get_request(mb())));
	g_assert_cmpuint(visible_rows(), ==, 2);
	hints = plain_text(part("gsurf-minibuffer-hints"));
	g_assert_nonnull(strstr(hints, "d : mark"));
	g_assert_nonnull(strstr(hints, "x : kill marked"));
	press("q");
	g_assert_cmpint(state(), !=, GSURF_MINIBUFFER_PROMPT);
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

/* ================================================================== */
/* Passthrough prefixes: Ctrl+C still copies in doom (0.10.0)          */
/* ================================================================== */

#ifndef GSURF_BACKEND_GTK4
/*
 * In doom C-c is a prefix (C-c ' edits the field in $EDITOR), yet a real
 * Ctrl+C on selected text in a page field still copies it, and a letter
 * typed right after goes into the field instead of being "C-c a is
 * undefined". GTK3 only: there the harness delivers real key events
 * through the toplevel, so a key gsurf lets through reaches WebKit (the
 * GTK4 harness can only emit the capture controller's signal).
 */
static void
test_passthrough_copy(void)
{
	GsurfView *view;
	g_autofree gchar *uri = NULL;
	g_autofree gchar *copied = NULL;
	g_autofree gchar *value = NULL;
	GtkClipboard *clipboard;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("doom");
	view = gsurf_window_get_active_view(h.window);
	uri = g_strconcat(h.base, "/field", NULL);
	gsurf_webkit_test_load(gsurf_webkit_test_native(view), uri);

	/* Text in the field, all of it selected, the field focused. */
	g_free(gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
		"var f=document.getElementById('f');f.value='copy me';f.focus();f.select();''"));
	for (i = 0; i < 100 && !gsurf_view_get_editing(view); i++)
		gsurf_webkit_test_spin(20);
	g_assert_true(gsurf_view_get_editing(view));
	clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
	gtk_clipboard_set_text(clipboard, "before", -1);

	/* Ctrl+C: the sequence waits, and the page copies. */
	press("C-c");
	g_assert_true(gsurf_keymap_manager_is_pending(km()));
	for (i = 0; i < 100; i++) {
		g_free(copied);
		copied = gtk_clipboard_wait_for_text(clipboard);
		if (g_strcmp0(copied, "copy me") == 0)
			break;
		gsurf_webkit_test_spin(20);
	}
	g_assert_cmpstr(copied, ==, "copy me");

	/* A letter right after ends the sequence quietly and is typed. */
	press("x");
	g_assert_false(gsurf_keymap_manager_is_pending(km()));
	for (i = 0; i < 100; i++) {
		g_free(value);
		value = gsurf_webkit_test_eval(gsurf_webkit_test_native(view),
			"document.getElementById('f').value");
		if (g_strcmp0(value, "x") == 0)
			break;
		gsurf_webkit_test_spin(20);
	}
	g_assert_cmpstr(value, ==, "x");
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}
#endif

/* ================================================================== */
/* The which-key grid and aligned matches (0.9.0)                      */
/* ================================================================== */

/* Whether the toplevel has been given the width in @data. */
static gboolean
toplevel_width_near(gpointer data)
{
	gint want = GPOINTER_TO_INT(data);
#ifdef GSURF_BACKEND_GTK4
	gint have = gtk_widget_get_width(h.toplevel);
#else
	gint have = gtk_widget_get_allocated_width(h.toplevel);
#endif

	/* Client-side decorations add their shadow margins. */
	return have >= want && have - want <= 80;
}

static void
resize_window(gint width, gint height)
{
	/* A compositor may have maximized the window to the monitor. */
	gtk_window_unmaximize(GTK_WINDOW(h.toplevel));
#ifdef GSURF_BACKEND_GTK4
	/* GTK4 applies a default size when the window is shown, so a mapped
	 * window that must grow is hidden and shown again at the new size. */
	gtk_widget_set_visible(h.toplevel, FALSE);
	gtk_window_set_default_size(GTK_WINDOW(h.toplevel), width, height);
	gtk_window_present(GTK_WINDOW(h.toplevel));
#else
	gtk_window_resize(GTK_WINDOW(h.toplevel), width, height);
#endif
	spin_until(toplevel_width_near, GINT_TO_POINTER(width), "the window to take its new width");
	/* The module redraws from an idle after the allocation. */
	gsurf_webkit_test_spin(150);
}

/*
 * @text's lines, checked to be a which-key grid: in every line the n-th " : "
 * separator sits at the same character column, so keys and descriptions
 * line up column by column whatever their lengths. Returns the lines.
 */
static GStrv
grid_text_checked(const gchar *text)
{
	g_auto(GStrv) lines = g_strsplit(text, "\n", -1);
	g_autoptr(GArray) columns = g_array_new(FALSE, TRUE, sizeof(glong));
	guint i;

	g_assert_cmpuint(g_strv_length(lines), >=, 1);
	for (i = 0; lines[i] != NULL; i++) {
		const gchar *p = lines[i];
		guint n = 0;

		while ((p = strstr(p, " : ")) != NULL) {
			glong at = g_utf8_pointer_to_offset(lines[i], p);

			if (n >= columns->len)
				g_array_append_val(columns, at);
			else
				g_assert_cmpint(g_array_index(columns, glong, n), ==, at);
			n++;
			p += 3;
		}
		/* The first line is full: no later line has more columns. */
		g_assert_cmpuint(n, <=, columns->len);
		g_assert_cmpuint(n, >=, 1);
	}
	return g_steal_pointer(&lines);
}

/* The GTK renderer's grid, checked. */
static GStrv
grid_lines_checked(void)
{
	g_autofree gchar *text = plain_text(part("gsurf-minibuffer-hints"));

	return grid_text_checked(text);
}

static void
test_which_key_grid(void)
{
	g_auto(GStrv) narrow = NULL;
	g_auto(GStrv) wide = NULL;
	guint i;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("doom");

	/* A narrow window: C-x lists its keys in a grid of several rows. */
	resize_window(640, 600);
	press("C-x");
	/* Shown, allocated at the new width, then laid out again for it. */
	gsurf_webkit_test_spin(300);
	g_assert_true(gtk_widget_is_visible(part("gsurf-minibuffer-hints")));
	narrow = grid_lines_checked();
	g_assert_cmpuint(g_strv_length(narrow), >, 1);
	/* which-key's order, column-major: the bare digit 0 (C-x 0) comes
	 * before any C- key, and the first line starts with the first key. */
	g_assert_null(strstr(narrow[0], "C-x"));
	press("C-g");

	/* Wider: more columns, so fewer rows -- nothing is fixed. */
	resize_window(1250, 600);
	press("C-x");
	gsurf_webkit_test_spin(300);
	wide = grid_lines_checked();
	g_assert_cmpuint(g_strv_length(wide), <, g_strv_length(narrow));
	/* No line is longer than the window has cells for. */
	for (i = 0; wide[i] != NULL; i++)
		g_assert_cmpuint(gsurf_columns_text_width(wide[i]), <=, 1250 / 6);
	press("C-g");

	/* M-x: every label of the matches in one column, as wide as the
	 * longest label shown -- the details start where the widest ends. */
	press("M-x");
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
	spin_until(rows_shown, GUINT_TO_POINTER(GSURF_MINIBUFFER_ROWS), "the M-x rows");
	{
		g_autoptr(GPtrArray) rows = children_of(part("gsurf-minibuffer-list"));
		gint chars = -1;

		for (i = 0; i < rows->len; i++) {
			g_autoptr(GPtrArray) cells = children_of(g_ptr_array_index(rows, i));
			GtkWidget *name = g_ptr_array_index(cells, cells->len - 2);

			if (chars < 0)
				chars = gtk_label_get_width_chars(GTK_LABEL(name));
			g_assert_cmpint(gtk_label_get_width_chars(GTK_LABEL(name)), ==, chars);
		}
		/* Sized to the labels (longest M-x command), not the old fixed 32. */
		g_assert_cmpint(chars, >, 0);
		g_assert_cmpint(chars, <=, GSURF_MINIBUFFER_LABEL_CHARS);
	}
	press("C-g");
	resize_window(1024, 768);
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

/* "test-count": counts how often it ran. */
static gboolean
cmd_count(GsurfWindow *window, GsurfView *view, const gchar *args, gpointer data,
          GError **error)
{
	(void)window;
	(void)view;
	(void)args;
	(void)error;
	(*(guint *)data)++;
	return TRUE;
}

#ifdef GSURF_BACKEND_GTK4
/* Emits key-pressed for @keyval with Ctrl on the toplevel's key
 * controller of @phase, as GTK would on the way down or back up. */
static gboolean
emit_ctrl_key_in_phase(guint keyval, GtkPropagationPhase phase)
{
	g_autoptr(GListModel) controllers = gtk_widget_observe_controllers(h.toplevel);
	gboolean handled = FALSE;
	gboolean found = FALSE;
	guint i;

	for (i = 0; i < g_list_model_get_n_items(controllers) && !found; i++) {
		g_autoptr(GtkEventController) c = g_list_model_get_item(controllers, i);

		if (GTK_IS_EVENT_CONTROLLER_KEY(c) &&
		    gtk_event_controller_get_propagation_phase(c) == phase) {
			g_signal_emit_by_name(c, "key-pressed", keyval, 0u, GDK_CONTROL_MASK, &handled);
			found = TRUE;
		}
	}
	g_assert_true(found);
	return handled;
}
#endif

/*
 * A chord typed in a focused chrome entry goes to the entry first
 * (Ctrl+a selects its text) and reaches the keymap only when the entry
 * declines it (#521). GTK4 used to hand every chord to the keymap in
 * the capture phase, before the entry saw it.
 */
static void
test_entry_chord_first(void)
{
	GsurfKeymapManager *manager = km();
	GtkWidget *entry;
	guint runs = 0;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
	gsurf_module_manager_register_command(mgr(), "test-count", "count", GSURF_COMMAND_NONE,
		cmd_count, &runs, NULL);
	g_assert_true(gsurf_keymap_manager_bind(manager, GSURF_KEYMAP_DEFAULT_PROFILE, "global",
		"C-a", "test-count", NULL));
	entry = gtk_entry_new();
	gsurf_window_add_top_widget(h.window, entry);
	gtk_widget_grab_focus(entry);
	gsurf_webkit_test_spin(50);

#ifdef GSURF_BACKEND_GTK4
	/* down: not the keymap's yet; back up (the entry declined it):
	 * the keymap's */
	g_assert_false(emit_ctrl_key_in_phase(GDK_KEY_a, GTK_PHASE_CAPTURE));
	g_assert_cmpuint(runs, ==, 0);
	g_assert_true(emit_ctrl_key_in_phase(GDK_KEY_a, GTK_PHASE_BUBBLE));
	g_assert_cmpuint(runs, ==, 1);
	gtk_box_remove(GTK_BOX(gtk_widget_get_parent(entry)), entry);
#else
	/* a real event: the entry selects its text, the keymap never runs */
	press("C-a");
	g_assert_cmpuint(runs, ==, 0);
	gtk_widget_destroy(entry);
#endif
	gsurf_keymap_manager_bind(manager, GSURF_KEYMAP_DEFAULT_PROFILE, "global", "C-a", NULL,
		NULL);
	gsurf_module_manager_unregister_command(mgr(), "test-count");
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

/* The GTK4 keybind-help dialog goes with its browser window (#549: it
 * was a transient window nothing destroyed, whose destroy handler then
 * reached a freed window). GTK3's GtkDialog was destroyed with it
 * already. */
static void
test_help_dialog_with_window(void)
{
	GsurfWindow *window;
	g_autoptr(GPtrArray) entries = g_ptr_array_new_with_free_func(
		(GDestroyNotify)gsurf_keybind_help_free);
	GObject *toplevel;
	gpointer dialog;

	if (!gsurf_webkit_test_init())
		return;
	window = gsurf_window_new();
	gsurf_window_present(window);
	g_ptr_array_add(entries, gsurf_keybind_help_new("Ctrl+t", "New tab", "core", "tab-new"));
	gsurf_window_show_keybind_help(window, entries);
	toplevel = gsurf_window_get_native_widget(window);
	dialog = g_object_get_data(toplevel, "gsurf-keybind-help");
	if (dialog == NULL) {
		/* (a backend without the dialog: the JS overlay) */
		g_object_unref(window);
		g_test_skip("no keybind-help dialog on this backend");
		return;
	}
	g_object_add_weak_pointer(G_OBJECT(dialog), &dialog);
	g_object_unref(window);
	gsurf_webkit_test_spin(100);
	g_assert_null(dialog);
}

/* ================================================================== */
/* The HTML overlay                                                    */
/* ================================================================== */

static gchar *
overlay_present(void)
{
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(
		gsurf_window_get_active_view(h.window)),
		"String(!!document.getElementById('__gsurf_minibuffer__'))");
}

static gboolean
overlay_is(gpointer data)
{
	g_autofree gchar *present = overlay_present();

	return g_strcmp0(present, data) == 0;
}

/* Whether the overlay's hint line (in its shadow root) reads @data. */
static gboolean
overlay_hints_have(gpointer data)
{
	g_autofree gchar *text = gsurf_webkit_test_eval_in(gsurf_webkit_test_native(
		gsurf_window_get_active_view(h.window)), GSURF_VIEW_CHROME_WORLD,
		"(function(){var S=window[Symbol.for('gsurf.minibuffer')];"
		"var n=S&&S.host.isConnected&&S.root.querySelector('.hints');return n?n.textContent:'';})()");

	return text != NULL && strstr(text, data) != NULL;
}

/* Whether the overlay's input line reads @data. */
static gboolean
overlay_has_input(gpointer data)
{
	g_autofree gchar *text = gsurf_webkit_test_eval_in(gsurf_webkit_test_native(
		gsurf_window_get_active_view(h.window)), GSURF_VIEW_CHROME_WORLD,
		"(function(){var S=window[Symbol.for('gsurf.minibuffer')],o='';"
		"if(!S)return '';S.root.querySelectorAll('.in')"
		".forEach(function(n){o+=n.textContent;});return o;})()");

	return g_strcmp0(text, data) == 0;
}

/* Whether the overlay's highlighted characters (class fz), joined,
 * read @data. */
static gboolean
overlay_highlights_are(gpointer data)
{
	g_autofree gchar *text = gsurf_webkit_test_eval_in(gsurf_webkit_test_native(
		gsurf_window_get_active_view(h.window)), GSURF_VIEW_CHROME_WORLD,
		"(function(){var S=window[Symbol.for('gsurf.minibuffer')];"
		"if(!S)return '';var o='';S.root.querySelectorAll('.fz')"
		".forEach(function(n){o+=n.textContent;});return o;})()");

	return g_strcmp0(text, data) == 0;
}

/* A page with an element of the overlay's id, whose named children look
 * like the members the overlay once kept on its host, gets nothing of the
 * prompt; and a host the page moves into its own markup is taken back. */
static void
test_overlay_lookalike(void)
{
	WebKitWebView *native;
	g_autofree gchar *made = NULL;
	g_autofree gchar *seen = NULL;
	g_autofree gchar *moved = NULL;
	g_autofree gchar *top = NULL;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("doom");
	native = gsurf_webkit_test_native(gsurf_window_get_active_view(h.window));
	gsurf_module_set_enabled(h.minibuffer, FALSE);
	g_assert_true(gsurf_module_manager_set_module_active(mgr(), h.minibuffer, FALSE));

	press_keys("C-x C-f");
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
	made = gsurf_webkit_test_eval(native,
		"(function(){var d=document.createElement('div');d.id='trap';"
		"d.innerHTML=\"<form id='__gsurf_minibuffer__'><fieldset name='__root'></fieldset>"
		"<fieldset name='root'></fieldset><input name='host'></form>\";"
		/* first in the document: what a lookup by id finds */
		"document.documentElement.insertBefore(d,document.documentElement.firstChild);"
		"return 'ok';})()");
	g_assert_cmpstr(made, ==, "ok");
	gsurf_minibuffer_set_input(mb(), "my secret words");
	spin_until(overlay_has_input, "my secret words", "the overlay's input line");
	seen = gsurf_webkit_test_eval(native,
		"document.getElementById('trap').textContent+'|'+"
		"document.querySelectorAll('#trap fieldset *,#trap style').length");
	g_assert_cmpstr(seen, ==, "|0");

	/* The page puts the host out of sight: the next draw undoes it. */
	moved = gsurf_webkit_test_eval(native,
		"(function(){var h=document.querySelector('[data-gsurf-ui=minibuffer]');"
		"document.getElementById('trap').appendChild(h);return 'ok';})()");
	g_assert_cmpstr(moved, ==, "ok");
	gsurf_minibuffer_set_input(mb(), "more");
	spin_until(overlay_has_input, "more", "the overlay redrawn");
	top = gsurf_webkit_test_eval(native,
		"String(document.querySelector('[data-gsurf-ui=minibuffer]').parentNode"
		"===document.documentElement)");
	g_assert_cmpstr(top, ==, "true");

	press("C-g");
	g_free(gsurf_webkit_test_eval(native,
		"document.getElementById('trap').remove();'ok'"));
	spin_until(overlay_is, "false", "the overlay to go");
	gsurf_module_set_enabled(h.minibuffer, TRUE);
	g_assert_true(gsurf_module_manager_set_module_active(mgr(), h.minibuffer, TRUE));
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

static void
test_overlay(void)
{
	g_autofree gchar *dir = NULL;
	g_autofree gchar *file = NULL;
	g_autofree gchar *input = NULL;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("doom");

	/* Without the GTK renderer, the core draws into the page. */
	gsurf_module_set_enabled(h.minibuffer, FALSE);
	g_assert_true(gsurf_module_manager_set_module_active(mgr(), h.minibuffer, FALSE));
	g_assert_false(gsurf_minibuffer_get_claimed(mb()));
	press_keys("C-x");
	spin_until(overlay_is, "true", "the overlay (echo)");
	spin_until(overlay_hints_have, "C-f : find-file", "the overlay's hint line");
	/* The page's own scripts see the host element but none of the state
	 * or the shadow root gsurf keeps on it (#510): they live in gsurf's
	 * chrome script world. */
	{
		g_autofree gchar *seen = gsurf_webkit_test_eval(gsurf_webkit_test_native(
			gsurf_window_get_active_view(h.window)),
			"(function(){var h=document.getElementById('__gsurf_minibuffer__');"
			"return [typeof h.__s,typeof h.__root,typeof window[Symbol.for('gsurf.minibuffer')],"
			"String(h.shadowRoot)].join(',');})()");

		g_assert_cmpstr(seen, ==, "undefined,undefined,undefined,null");
	}
	/* The overlay lays the grid out as the GTK renderer does: one div a
	 * row, the separators of each column one above the other. */
	{
		g_autofree gchar *grid = gsurf_webkit_test_eval_in(gsurf_webkit_test_native(
			gsurf_window_get_active_view(h.window)), GSURF_VIEW_CHROME_WORLD,
			"(function(){var S=window[Symbol.for('gsurf.minibuffer')];"
			"var o=[];S.root.querySelectorAll('.hints > div').forEach(function(d)"
			"{o.push(d.textContent);});return o.join('\\n');})()");
		g_auto(GStrv) lines = grid_text_checked(grid);

		g_assert_cmpuint(g_strv_length(lines), >=, 1);
	}
	press_keys("C-f");
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
	spin_until(overlay_is, "true", "the overlay (prompt)");
	/* Fuzzy matches highlighted there too: "f7" in file7.txt. */
	dir = g_build_filename(h.tmp, "overlay", NULL);
	file = g_build_filename(dir, "file7.txt", NULL);
	g_assert_cmpint(g_mkdir_with_parents(dir, 0700), ==, 0);
	g_assert_true(g_file_set_contents(file, "x", 1, NULL));
	input = g_strconcat(dir, "/f7", NULL);
	gsurf_minibuffer_set_input(mb(), input);
	spin_until(overlay_highlights_are, "f7", "the overlay's highlights");
	press("C-g");
	/* The message stays a moment, then the overlay goes. */
	spin_until(overlay_is, "false", "the overlay to go");

	gsurf_module_set_enabled(h.minibuffer, TRUE);
	g_assert_true(gsurf_module_manager_set_module_active(mgr(), h.minibuffer, TRUE));
	g_assert_true(gsurf_minibuffer_get_claimed(mb()));
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

/* ================================================================== */
/* wmux under profiles                                                 */
/* ================================================================== */

static guint
n_panes(void)
{
	GsurfWindowLayout *layout = gsurf_window_get_layout(h.window);
	g_autoptr(GPtrArray) groups = NULL;
	g_autoptr(GPtrArray) panes = NULL;
	guint current = 0, i;

	if (layout == NULL)
		return 0;
	groups = gsurf_window_layout_list_groups(layout, h.window);
	for (i = 0; groups != NULL && i < groups->len; i++)
		if (gsurf_layout_group_get_current(g_ptr_array_index(groups, i)))
			current = gsurf_layout_group_get_index(g_ptr_array_index(groups, i));
	panes = gsurf_window_layout_list_panes(layout, h.window, current);
	return panes != NULL ? panes->len : 0;
}

static void
test_wmux(void)
{
	GsurfWindowLayout *layout;
	g_autoptr(GPtrArray) groups = NULL;
	GsurfView *one;

	if (!gsurf_webkit_test_init())
		return;
	harness();
	reset("emacs");
	/* Enabled the way modules.toggle does, so a profile switch keeps it. */
	gsurf_module_set_enabled(h.wmux, TRUE);
	g_assert_true(gsurf_module_manager_set_module_active(mgr(), h.wmux, TRUE));
	layout = gsurf_window_get_layout(h.window);
	g_assert_nonnull(layout);
	g_assert_cmpuint(n_panes(), ==, 1);

	/* emacs: C-b is backward-char, not wmux; C-z is the prefix. */
	press_keys("C-b %");
	g_assert_cmpuint(n_panes(), ==, 1);
	press_keys("C-z %");
	g_assert_cmpuint(n_panes(), ==, 2);
	/* C-x 0 closes a pane, C-x 3 splits again (layout-command). */
	press_keys("C-x 0");
	g_assert_cmpuint(n_panes(), ==, 1);
	press_keys("C-x 3");
	g_assert_cmpuint(n_panes(), ==, 2);
	press_keys("C-x 0");

	/* doom: C-b is the prefix again, at once. */
	g_assert_true(gsurf_keymap_manager_set_profile(km(), "doom", NULL));
	press_keys("C-z %");
	g_assert_cmpuint(n_panes(), ==, 1);
	press_keys("C-b %");
	g_assert_cmpuint(n_panes(), ==, 2);
	/* (C-b x asks y/n in a chrome entry, which synthesized GTK4 keys
	 * cannot reach: kill the pane directly.) */
	g_assert_true(gsurf_window_layout_run_command(layout, h.window, "kill-pane", NULL));
	gsurf_webkit_test_spin(50);
	g_assert_cmpuint(n_panes(), ==, 1);

	/* switch-buffer reaches a tab in another wmux window. */
	one = gsurf_window_get_active_view(h.window);
	press_keys("SPC TAB n");
	groups = gsurf_window_layout_list_groups(layout, h.window);
	g_assert_cmpuint(groups->len, ==, 2);
	press_keys("SPC b b");
	g_assert_cmpint(state(), ==, GSURF_MINIBUFFER_PROMPT);
	type_text("one");
	press("RET");
	g_assert_true(gsurf_window_get_active_view(h.window) == one);
	g_clear_pointer(&groups, g_ptr_array_unref);
	groups = gsurf_window_layout_list_groups(layout, h.window);
	g_assert_true(gsurf_layout_group_get_current(g_ptr_array_index(groups, 0)));

	gsurf_module_set_enabled(h.wmux, FALSE);
	g_assert_true(gsurf_module_manager_set_module_active(mgr(), h.wmux, FALSE));
	reset(GSURF_KEYMAP_DEFAULT_PROFILE);
}

int
main(int argc, char *argv[])
{
	guint i;

	g_test_init(&argc, &argv, NULL);

	for (i = 0; i < G_N_ELEMENTS(rows); i++) {
		g_autofree gchar *path = g_strdup_printf("/gsurf/keymap/webkit/profile/%s",
			rows[i].profile);

		g_test_add_data_func(path, &rows[i], test_profile);
	}
	g_test_add_func("/gsurf/keymap/webkit/renderer", test_renderer);
	g_test_add_func("/gsurf/keymap/webkit/which-key-grid", test_which_key_grid);
#ifndef GSURF_BACKEND_GTK4
	g_test_add_func("/gsurf/keymap/webkit/passthrough-copy", test_passthrough_copy);
#endif
	g_test_add_func("/gsurf/keymap/webkit/overlay", test_overlay);
	g_test_add_func("/gsurf/keymap/webkit/overlay-lookalike", test_overlay_lookalike);
	g_test_add_func("/gsurf/keymap/webkit/save-overwrite", test_save_overwrite);
	g_test_add_func("/gsurf/keymap/webkit/entry-chord-first", test_entry_chord_first);
	g_test_add_func("/gsurf/keymap/webkit/help-dialog-with-window", test_help_dialog_with_window);
	g_test_add_func("/gsurf/keymap/webkit/wmux", test_wmux);

	return g_test_run();
}
