/*
 * test-edit-in-editor-webkit.c - edit-in-editor in a real WebKit view
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Drives the edit-in-editor command (GTK3/WebKitGTK 4.1 or GTK4/6.0)
 * against a loopback page with every kind of field, with a fake editor
 * (a shell script the test writes) as editor.command. One window serves
 * every case (each case puts the page back first).
 *   - textarea, text input, contenteditable, a textarea in an open
 *     shadow root and one in a same-origin frame: the edited text comes
 *     back into the field, with its input (and change) events;
 *   - a React-like field (a per-element value tracker that hides writes
 *     through el.value) sees the new value in its input listener;
 *   - the focus moves elsewhere while the editor is open: the original
 *     field still gets the text, the newly focused one does not;
 *     edit-in-editor on the field still open says "Already editing this
 *     field";
 *   - the field is removed while the editor is open: the text is on the
 *     clipboard and the echo area says so;
 *   - nothing focused: "No text field focused"; a read-only field and a
 *     password field are refused;
 *   - an editor that fails leaves the field as it was, and the field can
 *     be edited again afterwards.
 * Runs only with GSURF_TEST_GUI=1 (make test-gui).
 */

#include <gsurf.h>
#include <glib/gstdio.h>
#include <string.h>

#include "test-util.h"
#include "webkit-test-util.h"

/* ------------------------------------------------------------------ */
/* The page                                                            */
/* ------------------------------------------------------------------ */

/* Every field logs its beforeinput/input/change events (in the page's own world)
 * into window.__events as "id:type"; #react imitates React's value
 * tracker: a write through el.value updates the tracker, so only a
 * native-setter write followed by an input event shows up in
 * window.__reactSeen. */
static const gchar page_html[] =
	"<!doctype html><html><head><title>fields</title></head><body>"
	"<textarea id='ta'>first line\nsecond</textarea>"
	"<input id='in' type='text' value='short'>"
	"<input id='other' type='search' value='untouched'>"
	"<div id='ce' contenteditable='true'><p>rich <b>text</b></p></div>"
	"<input id='react' type='text' value='react'>"
	"<input id='ro' type='text' value='fixed' readonly>"
	"<input id='pw' type='password' value='hunter2'>"
	"<textarea id='gone'>doomed</textarea>"
	"<button id='btn'>button</button>"
	"<shadow-host id='host'></shadow-host>"
	"<iframe id='fr' src='/frame'></iframe>"
	"<script>"
	"window.__events=[];"
	"function log(e){var t=e.composedPath()[0];window.__events.push((t.id||t.tagName)+':'+e.type);}"
	"document.addEventListener('input',log,true);document.addEventListener('change',log,true);"
	"document.addEventListener('beforeinput',log,true);"
	"customElements.define('shadow-host',class extends HTMLElement{constructor(){super();"
	"var r=this.attachShadow({mode:'open'});"
	"r.innerHTML=\"<textarea id='sta'>in the shadow</textarea>\";}});"
	"(function(){var r=document.getElementById('react');"
	"var d=Object.getOwnPropertyDescriptor(HTMLInputElement.prototype,'value');"
	"var tracked=d.get.call(r);window.__reactSeen=null;"
	"Object.defineProperty(r,'value',{configurable:true,"
	"get:function(){return d.get.call(this);},"
	"set:function(v){tracked=String(v);d.set.call(this,v);}});"
	"r.addEventListener('input',function(){var v=d.get.call(r);"
	"if(v!==tracked){tracked=v;window.__reactSeen=v;}});})();"
	"</script></body></html>";

static const gchar frame_html[] =
	"<!doctype html><html><body><textarea id='framed'>in the frame</textarea>"
	"<script>window.__events=[];document.addEventListener('input',function(e){"
	"window.__events.push(e.target.id+':input');},true);</script></body></html>";

static void
serve(SoupServer *server, SoupServerMessage *msg, const char *path, GHashTable *query,
      gpointer data)
{
	const gchar *body = g_str_equal(path, "/frame") ? frame_html : page_html;

	(void)server;
	(void)query;
	(void)data;
	soup_server_message_set_status(msg, 200, NULL);
	soup_server_message_set_response(msg, "text/html", SOUP_MEMORY_STATIC, body, strlen(body));
}

/* ------------------------------------------------------------------ */
/* A prompt provider that records messages                             */
/* ------------------------------------------------------------------ */

typedef struct {
	GObject    parent;
	GPtrArray *messages;
} TestPrompt;
typedef struct { GObjectClass parent; } TestPromptClass;

GType test_prompt_get_type(void);
static void test_prompt_iface_init(GsurfPromptProviderInterface *iface);
G_DEFINE_TYPE_WITH_CODE(TestPrompt, test_prompt, G_TYPE_OBJECT,
	G_IMPLEMENT_INTERFACE(GSURF_TYPE_PROMPT_PROVIDER, test_prompt_iface_init))

static gboolean
test_prompt_message(GsurfPromptProvider *provider, GsurfWindow *window, const gchar *text)
{
	(void)window;
	g_ptr_array_add(((TestPrompt *)provider)->messages, g_strdup(text));
	return TRUE;
}

static void
test_prompt_iface_init(GsurfPromptProviderInterface *iface)
{
	iface->message = test_prompt_message;
}

static void
test_prompt_finalize(GObject *object)
{
	g_ptr_array_unref(((TestPrompt *)object)->messages);
	G_OBJECT_CLASS(test_prompt_parent_class)->finalize(object);
}

static void
test_prompt_class_init(TestPromptClass *klass)
{
	G_OBJECT_CLASS(klass)->finalize = test_prompt_finalize;
}

static void
test_prompt_init(TestPrompt *self)
{
	self->messages = g_ptr_array_new_with_free_func(g_free);
}

/* ------------------------------------------------------------------ */
/* The harness: one window, one view, the page                         */
/* ------------------------------------------------------------------ */

typedef struct {
	SoupServer  *server;
	gchar       *uri;
	GsurfConfig *config;
	GsurfApplication *app;
	GsurfWindow *window;
	GsurfView   *view;
	TestPrompt  *prompt;
	gchar       *scratch;
	gchar       *editor;     /* the fake editor's path */
	gchar       *started;    /* the "wait" editor touches this */
	gchar       *go;         /* ... and waits for this */
} H;

static H *harness_state = NULL;

/* A fake editor: `fake-editor MODE DRAFT`. ok: "edited " before the
 * text; wait: the same once $FAKE_GO exists (it touches $FAKE_STARTED
 * first); wait2: once $FAKE_GO.2 exists; fail: exits 3. */
static const gchar fake_editor_sh[] =
	"#!/bin/sh\n"
	"mode=\"$1\"; draft=\"$2\"\n"
	"case \"$mode\" in\n"
	"  wait) : > \"$FAKE_STARTED\"\n"
	"        while [ ! -e \"$FAKE_GO\" ]; do sleep 0.05; done ;;\n"
	"  wait2) while [ ! -e \"$FAKE_GO.2\" ]; do sleep 0.05; done ;;\n"
	"  fail) exit 3 ;;\n"
	"esac\n"
	"printf 'edited %s\\n' \"$(cat \"$draft\")\" > \"$draft\"\n";

static gchar *
eval(H *h, const gchar *expression)
{
	return gsurf_webkit_test_eval(gsurf_webkit_test_native(h->view), expression);
}

static void
assert_eval(H *h, const gchar *expression, const gchar *want)
{
	g_autofree gchar *got = eval(h, expression);

	if (g_strcmp0(got, want) != 0)
		g_test_message("%s -> %s", expression, got);
	g_assert_cmpstr(got, ==, want);
}

/* Loads the page and waits for its frame and shadow root. */
static void
load_page(H *h)
{
	guint i;

	gsurf_webkit_test_load(gsurf_webkit_test_native(h->view), h->uri);
	for (i = 0; i < 200; i++) {
		g_autofree gchar *ready = eval(h,
			"String(!!(document.getElementById('host').shadowRoot&&"
			"document.getElementById('fr').contentDocument&&"
			"document.getElementById('fr').contentDocument.getElementById('framed')))");

		if (g_strcmp0(ready, "true") == 0)
			return;
		gsurf_webkit_test_spin(25);
	}
	g_error("the test page never got ready");
}

/* The shared harness, made on first use; each case gets a fresh page,
 * the "ok" editor and no messages. Returns NULL when GUI tests are off. */
static H *
harness(void)
{
	H *h = harness_state;
	g_autoptr(GError) error = NULL;
	g_autofree gchar *quoted = NULL;

	if (!gsurf_webkit_test_init())
		return NULL;
	if (h == NULL) {
		h = g_new0(H, 1);

		/* 1. The page's server and the fake editor. */
		h->server = soup_server_new(NULL, NULL);
		soup_server_add_handler(h->server, NULL, serve, NULL, NULL);
		h->uri = g_strdup_printf("http://127.0.0.1:%u/",
			gsurf_webkit_test_listen(h->server));
		h->scratch = g_dir_make_tmp("gsurf-edit-webkit-XXXXXX", NULL);
		g_assert_nonnull(h->scratch);
		h->editor = g_build_filename(h->scratch, "fake editor.sh", NULL);
		g_assert_true(g_file_set_contents(h->editor, fake_editor_sh, -1, NULL));
		g_assert_cmpint(g_chmod(h->editor, 0700), ==, 0);
		h->started = g_build_filename(h->scratch, "started", NULL);
		h->go = g_build_filename(h->scratch, "go", NULL);
		g_setenv("FAKE_STARTED", h->started, TRUE);
		g_setenv("FAKE_GO", h->go, TRUE);

		/* 2. Config, application, one window with one view, and the
		 *    prompt provider that records the echo area. */
		h->config = gsurf_config_new();
		gsurf_config_set_default(h->config);
		h->app = gsurf_application_new(h->config);
		gsurf_module_manager_set_application(gsurf_module_manager_get_default(), h->app);
		gsurf_module_manager_set_config(gsurf_module_manager_get_default(), h->config);
		h->prompt = g_object_new(test_prompt_get_type(), NULL);
		gsurf_prompt_set_provider(G_OBJECT(h->prompt));
		h->window = gsurf_window_new();
		h->view = gsurf_view_new();
		gsurf_window_add_view(h->window, h->view);
		gsurf_application_add_window(h->app, h->window);
		gsurf_window_present(h->window);
		harness_state = h;
	}

	/* 3. Per case: the page as served, the ok editor, no messages. */
	quoted = g_shell_quote(h->editor);
	g_free(h->config->editor_command);
	h->config->editor_command = g_strdup_printf("%s ok", quoted);
	g_free(h->config->editor_terminal);
	h->config->editor_terminal = NULL;
	(void)g_unlink(h->started);
	(void)g_unlink(h->go);
	load_page(h);
	gsurf_view_focus(h->view);
	g_ptr_array_set_size(h->prompt->messages, 0);
	return h;
}

static void
harness_free(void)
{
	H *h = harness_state;

	if (h == NULL)
		return;
	gsurf_prompt_set_provider(NULL);
	gsurf_module_manager_set_application(gsurf_module_manager_get_default(), NULL);
	gsurf_module_manager_set_config(gsurf_module_manager_get_default(), NULL);
	gsurf_config_set_default(NULL);
	gtk_widget_set_visible(gsurf_window_get_native_widget(h->window), FALSE);
	g_clear_object(&h->view);
	g_clear_object(&h->window);
	g_clear_object(&h->app);
	g_clear_object(&h->config);
	g_clear_object(&h->prompt);
	g_clear_object(&h->server);
	gsurf_test_rmtree(h->scratch);
	g_free(h->scratch);
	g_free(h->editor);
	g_free(h->started);
	g_free(h->go);
	g_free(h->uri);
	g_free(h);
	harness_state = NULL;
}

/* Uses the fake editor in @mode for the next edits. */
static void
use_editor(H *h, const gchar *mode)
{
	g_autofree gchar *quoted = g_shell_quote(h->editor);

	g_free(h->config->editor_command);
	h->config->editor_command = g_strdup_printf("%s %s", quoted, mode);
}

/* Focuses a field with @expression (an element, in the page's world)
 * and waits until the view knows it is editing. */
static void
focus(H *h, const gchar *expression)
{
	g_autofree gchar *script = g_strdup_printf("(%s).focus();'ok'", expression);
	guint i;

	g_free(eval(h, script));
	for (i = 0; i < 200 && !gsurf_view_get_editing(h->view); i++)
		gsurf_webkit_test_spin(10);
	g_assert_true(gsurf_view_get_editing(h->view));
}

/* One edit through the API, waited for (bounded). */
typedef struct {
	gboolean  done;
	gboolean  ok;
	gboolean  copied;
	GError   *error;
} Outcome;

static void
on_done(GObject *source, GAsyncResult *result, gpointer user_data)
{
	Outcome *out = user_data;

	(void)source;
	out->ok = gsurf_edit_field_in_editor_finish(result, &out->copied, &out->error);
	out->done = TRUE;
}

static void
start_edit(H *h, Outcome *out)
{
	memset(out, 0, sizeof *out);
	gsurf_edit_field_in_editor_async(h->view, h->window, NULL, on_done, out);
}

static void
wait_edit(Outcome *out)
{
	guint i;

	for (i = 0; i < 1000 && !out->done; i++)
		gsurf_webkit_test_spin(10);
	g_assert_true(out->done);
}

/* Whether the echo area said @text. */
static gboolean
said(H *h, const gchar *text)
{
	guint i;

	for (i = 0; i < h->prompt->messages->len; i++)
		if (g_strcmp0(g_ptr_array_index(h->prompt->messages, i), text) == 0)
			return TRUE;
	return FALSE;
}

/* Waits (bounded) for the echo area to say @text. */
static void
wait_said(H *h, const gchar *text)
{
	guint i;

	for (i = 0; i < 1000 && !said(h, text); i++)
		gsurf_webkit_test_spin(10);
	if (!said(h, text))
		for (i = 0; i < h->prompt->messages->len; i++)
			g_test_message("said: %s", (gchar *)g_ptr_array_index(h->prompt->messages, i));
	g_assert_true(said(h, text));
}

/* Waits (bounded) for the "wait" editor to be running. */
static void
wait_started(H *h)
{
	guint i;

	for (i = 0; i < 1000 && !g_file_test(h->started, G_FILE_TEST_EXISTS); i++)
		gsurf_webkit_test_spin(10);
	g_assert_true(g_file_test(h->started, G_FILE_TEST_EXISTS));
}

/* Lets the "wait" editor finish. */
static void
release_editor(H *h)
{
	g_assert_true(g_file_set_contents(h->go, "", 0, NULL));
}

/* No draft directory is left where drafts are made ($XDG_RUNTIME_DIR,
 * which the test leaves alone: WebKit's sandbox needs the real one). */
static void
assert_no_drafts(H *h)
{
	const gchar *base = g_getenv("XDG_RUNTIME_DIR");
	g_autoptr(GDir) dir = NULL;
	const gchar *name;

	(void)h;
	if (base == NULL || !g_file_test(base, G_FILE_TEST_IS_DIR))
		base = g_get_tmp_dir();
	dir = g_dir_open(base, 0, NULL);
	g_assert_nonnull(dir);
	while ((name = g_dir_read_name(dir)) != NULL)
		g_assert_false(g_str_has_prefix(name, "gsurf-edit-"));
}

/* ------------------------------------------------------------------ */
/* Tests                                                               */
/* ------------------------------------------------------------------ */

/* The command on a textarea: text back, input and change fired. */
static void
test_textarea(void)
{
	H *h = harness();
	g_autoptr(GError) error = NULL;

	if (h == NULL)
		return;
	focus(h, "document.getElementById('ta')");
	g_assert_true(gsurf_module_manager_execute_command(gsurf_module_manager_get_default(),
		h->window, h->view, "edit-in-editor", &error));
	g_assert_no_error(error);
	wait_said(h, "Edited text written back");
	g_assert_true(said(h, "Editing the field in fake editor.sh"));
	assert_eval(h, "document.getElementById('ta').value", "edited first line\nsecond");
	assert_eval(h, "window.__events.join(',')", "ta:input,ta:change");
	assert_no_drafts(h);
}

/* A text input and a contenteditable element. */
static void
test_input_and_contenteditable(void)
{
	H *h = harness();
	Outcome out;

	if (h == NULL)
		return;

	/* 1. <input type=text>. */
	focus(h, "document.getElementById('in')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_no_error(out.error);
	g_assert_true(out.ok);
	g_assert_false(out.copied);
	assert_eval(h, "document.getElementById('in').value", "edited short");
	assert_eval(h, "window.__events.join(',')", "in:input,in:change");

	/* 2. contenteditable: its text, as typing would insert it. */
	g_free(eval(h, "window.__events=[];'ok'"));
	focus(h, "document.getElementById('ce')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_no_error(out.error);
	g_assert_true(out.ok);
	assert_eval(h, "document.getElementById('ce').innerText.trim()", "edited rich text");
	/* beforeinput too: it went in as typing does (execCommand), so the
	 * page's undo has it. */
	assert_eval(h, "window.__events.join(',')", "ce:beforeinput,ce:input");
	assert_no_drafts(h);
}

/* A field in an open shadow root and one in a same-origin frame. */
static void
test_shadow_and_frame(void)
{
	H *h = harness();
	Outcome out;

	if (h == NULL)
		return;

	/* 1. The shadow root's textarea (the focus tracker sees through). */
	focus(h, "document.getElementById('host').shadowRoot.getElementById('sta')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_no_error(out.error);
	assert_eval(h, "document.getElementById('host').shadowRoot.getElementById('sta').value",
		"edited in the shadow");
	/* input is composed and reaches the document; change, as a real
	 * one, stays inside the shadow root. */
	assert_eval(h, "window.__events.join(',')", "sta:input");

	/* 2. The frame's textarea. */
	focus(h, "document.getElementById('fr').contentDocument.getElementById('framed')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_no_error(out.error);
	assert_eval(h, "document.getElementById('fr').contentDocument.getElementById('framed').value",
		"edited in the frame");
	assert_eval(h, "document.getElementById('fr').contentWindow.__events.join(',')",
		"framed:input");
}

/* A framework's value tracker notices the change. */
static void
test_react_like(void)
{
	H *h = harness();
	Outcome out;

	if (h == NULL)
		return;
	focus(h, "document.getElementById('react')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_no_error(out.error);
	assert_eval(h, "document.getElementById('react').value", "edited react");
	assert_eval(h, "String(window.__reactSeen)", "edited react");
}

/* The focus moves while the editor is open: the original field gets the
 * text; asking again for the open field is refused. */
static void
test_focus_moved(void)
{
	H *h = harness();
	Outcome first;
	Outcome again;

	if (h == NULL)
		return;
	use_editor(h, "wait");
	focus(h, "document.getElementById('ta')");
	start_edit(h, &first);
	wait_started(h);

	/* 1. The same field again while it is open: "Already editing". */
	use_editor(h, "ok");
	start_edit(h, &again);
	wait_edit(&again);
	g_assert_error(again.error, GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_BUSY);
	g_clear_error(&again.error);
	g_assert_true(said(h, "Already editing this field"));

	/* 2. The user goes on in another field; then the editor exits. */
	focus(h, "document.getElementById('other')");
	g_assert_false(first.done);
	release_editor(h);
	wait_edit(&first);
	g_assert_no_error(first.error);
	g_assert_true(first.ok);
	g_assert_false(first.copied);
	assert_eval(h, "document.getElementById('ta').value", "edited first line\nsecond");
	assert_eval(h, "document.getElementById('other').value", "untouched");
	assert_no_drafts(h);
}

/* The field is removed while the editor is open: the clipboard. */
static void
test_field_removed(void)
{
	H *h = harness();
	g_autofree gchar *clip = NULL;
	Outcome out;

	if (h == NULL)
		return;
	use_editor(h, "wait");
	focus(h, "document.getElementById('gone')");
	start_edit(h, &out);
	wait_started(h);
	g_free(eval(h, "document.getElementById('gone').remove();'ok'"));
	release_editor(h);
	wait_edit(&out);
	g_assert_no_error(out.error);
	g_assert_true(out.ok);
	g_assert_true(out.copied);
	g_assert_true(said(h, "The field is gone; the edited text is on the clipboard"));
	clip = gsurf_view_read_clipboard_text(h->view);
	g_assert_cmpstr(clip, ==, "edited doomed");
	assert_no_drafts(h);
}

/* The page is left while the editor is open, and a field of the next page
 * is being edited too: the first editor's text goes to the clipboard,
 * never into that field (tokens once counted from 1 in every document). */
static void
test_navigated(void)
{
	H *h = harness();
	g_autofree gchar *clip = NULL;
	g_autofree gchar *go2 = NULL;
	Outcome first, second;

	if (h == NULL)
		return;
	go2 = g_strconcat(h->go, ".2", NULL);
	(void)g_unlink(go2);
	use_editor(h, "wait");
	focus(h, "document.getElementById('ta')");
	start_edit(h, &first);
	wait_started(h);

	load_page(h);
	use_editor(h, "wait2");
	focus(h, "document.getElementById('in')");
	start_edit(h, &second);
	gsurf_webkit_test_spin(300);

	release_editor(h);
	wait_edit(&first);
	g_assert_no_error(first.error);
	g_assert_true(first.copied);
	assert_eval(h, "document.getElementById('in').value", "short");
	clip = gsurf_view_read_clipboard_text(h->view);
	g_assert_cmpstr(clip, ==, "edited first line\nsecond");

	g_assert_true(g_file_set_contents(go2, "", 0, NULL));
	wait_edit(&second);
	g_assert_no_error(second.error);
	g_assert_false(second.copied);
	assert_eval(h, "document.getElementById('in').value", "edited short");
	assert_no_drafts(h);
}

/* Nothing (editable) focused, read-only and password fields. */
static void
test_refusals(void)
{
	H *h = harness();
	Outcome out;

	if (h == NULL)
		return;

	/* 1. No field: the body has the focus. */
	g_free(eval(h, "document.activeElement&&document.activeElement.blur&&"
		"document.activeElement.blur();'ok'"));
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_error(out.error, GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_NO_FIELD);
	g_clear_error(&out.error);
	g_assert_true(said(h, "No text field focused"));

	/* 2. A button has the focus: not a text field either. */
	g_free(eval(h, "document.getElementById('btn').focus();'ok'"));
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_error(out.error, GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_NO_FIELD);
	g_clear_error(&out.error);

	/* 3. Read-only. */
	focus(h, "document.getElementById('ro')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_error(out.error, GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_READ_ONLY);
	g_clear_error(&out.error);
	g_assert_true(said(h, "The focused field is read-only"));

	/* 4. A password never goes to a file. */
	focus(h, "document.getElementById('pw')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_error(out.error, GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_NO_FIELD);
	g_clear_error(&out.error);
	assert_eval(h, "document.getElementById('pw').value", "hunter2");
	assert_no_drafts(h);
}

/* A failing editor: the field as it was, and it can be edited again. */
static void
test_editor_fails(void)
{
	H *h = harness();
	Outcome out;

	if (h == NULL)
		return;
	use_editor(h, "fail");
	h->config->editor_terminal = g_strdup("env");  /* the retry fails too */
	focus(h, "document.getElementById('in')");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_error(out.error, GSURF_EDITOR_ERROR, GSURF_EDITOR_ERROR_FAILED);
	g_clear_error(&out.error);
	g_assert_true(said(h, "edit-in-editor: the editor failed; the text is unchanged"));
	assert_eval(h, "document.getElementById('in').value", "short");
	assert_eval(h, "window.__events.length", "0");
	assert_no_drafts(h);

	/* The token was released: the same field edits fine now. */
	use_editor(h, "ok");
	start_edit(h, &out);
	wait_edit(&out);
	g_assert_no_error(out.error);
	assert_eval(h, "document.getElementById('in').value", "edited short");
}

int
main(int argc, char *argv[])
{
	gint status;

	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/edit-in-editor/webkit/textarea", test_textarea);
	g_test_add_func("/gsurf/edit-in-editor/webkit/input-and-contenteditable",
		test_input_and_contenteditable);
	g_test_add_func("/gsurf/edit-in-editor/webkit/shadow-and-frame", test_shadow_and_frame);
	g_test_add_func("/gsurf/edit-in-editor/webkit/react-like", test_react_like);
	g_test_add_func("/gsurf/edit-in-editor/webkit/focus-moved", test_focus_moved);
	g_test_add_func("/gsurf/edit-in-editor/webkit/field-removed", test_field_removed);
	g_test_add_func("/gsurf/edit-in-editor/webkit/navigated", test_navigated);
	g_test_add_func("/gsurf/edit-in-editor/webkit/refusals", test_refusals);
	g_test_add_func("/gsurf/edit-in-editor/webkit/editor-fails", test_editor_fails);
	status = g_test_run();
	harness_free();
	return status;
}
