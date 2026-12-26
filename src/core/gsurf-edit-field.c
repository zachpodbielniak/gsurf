/*
 * gsurf-edit-field.c - Edit the focused page field in an external editor
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Three steps, each asynchronous, so the browser keeps running while the
 * editor is open:
 *
 *   1. take (script world GSURF_EDIT_FIELD_WORLD): find the focused text
 *      field, refuse what cannot be edited, remember the element under a
 *      fresh random token (in the world's own map: the page never sees it)
 *      and return {s, text};
 *   2. the editor (gsurf_editor_edit_async()) on the text;
 *   3. put (same world): write the edited text into the element the token
 *      names, whether or not it still has the focus, or report it gone;
 *      then the clipboard gets the text.
 *
 * A failed edit releases the token (release), so the field can be edited
 * again. A backend without script worlds (--lrg) runs the same scripts in
 * the page's world.
 */

#include "core/gsurf-edit-field.h"

#include "config/gsurf-config.h"
#include "core/gsurf-prompt.h"
#include "core/gsurf-view.h"
#include "util/gsurf-editor.h"
#include "window/gsurf-window.h"

#include <json-glib/json-glib.h>
#include <string.h>

G_DEFINE_QUARK(gsurf-edit-field-error-quark, gsurf_edit_field_error)

/* The script message handler that keeps GSURF_EDIT_FIELD_WORLD alive in
 * a view between the steps of an edit (see take_field()). */
#define KEEP_WORLD_HANDLER "gsurfEditInEditor"

/* ================================================================== */
/* The page's side                                                     */
/* ================================================================== */

/*
 * The state kept in the world's global (non-enumerable): token ->
 * element. A token is a random UUID made for one edit, so an editor
 * opened on a page never writes into the page the tab shows by then (up
 * to 0.11.2 every document counted e1, e2, ... from the start). The element is held strongly, not through
 * a WeakRef: a WeakRef names the world's JavaScript wrapper of the node,
 * which the engine may collect while the node itself lives on. Every
 * token is dropped again by put or release, and all of them with the
 * world when the page navigates.
 */
#define JS_STATE \
	"var W=window,K='__gsurfEditInEditor',S=W[K];" \
	"if(!S){S={m:new Map()};try{Object.defineProperty(W,K,{value:S});}catch(x){W[K]=S;}}"

/*
 * take(id): the deepest focused element, through open shadow roots and
 * same-origin frames (a cross-origin frame's document is null from
 * here). Editable: <textarea>, an <input> of a text type (text, search,
 * url, email, tel; never password), or a contenteditable element, whose
 * outermost editing host is taken whole (innerText). Returns JSON:
 * {s:"ok",text,kind} or {s:"none"|"busy"|"cross-origin"|"readonly"}.
 */
static const gchar take_js_format[] =
	"(function(id){" JS_STATE
	"function out(o){return JSON.stringify(o);}"
	"function deep(d){var a=d.activeElement;"
	"while(a&&a.shadowRoot&&a.shadowRoot.activeElement)a=a.shadowRoot.activeElement;return a;}"
	"var a=deep(document);"
	"while(a&&(a.tagName==='IFRAME'||a.tagName==='FRAME')){var d=null;"
	"try{d=a.contentDocument;}catch(x){}"
	"if(!d)return out({s:'cross-origin'});a=deep(d);}"
	"if(!a||a.nodeType!==1)return out({s:'none'});"
	"var el=a,kind;"
	"if(a.tagName==='TEXTAREA')kind='textarea';"
	"else if(a.tagName==='INPUT'){"
	"if(!/^(text|search|url|email|tel)$/.test(String(a.type||'text').toLowerCase()))"
	"return out({s:'none'});kind='input';}"
	"else if(a.isContentEditable){kind='editable';"
	"while(el.parentElement&&el.parentElement.isContentEditable)el=el.parentElement;}"
	"else return out({s:'none'});"
	"if(kind!=='editable'&&(el.readOnly||el.disabled))return out({s:'readonly'});"
	"var busy=false;S.m.forEach(function(e){if(e===el)busy=true;});"
	"if(busy)return out({s:'busy'});"
	"S.m.set(id,el);"
	"return out({s:'ok',kind:kind,text:kind==='editable'?el.innerText:String(el.value)});"
	"})(%s)";

/*
 * put(id, text): the element the token names, if it is still in a
 * document, gets @text. <input>/<textarea>: the prototype's own value
 * setter (a framework's per-element value tracker, React's, never sees
 * the write, so it notices the change in the input event), then input
 * (InputEvent, insertReplacementText) and change. contenteditable: focus,
 * select all of it, execCommand("insertText") (or "delete" for no text),
 * which fires beforeinput and input like typing; where that is refused,
 * innerText and an input event. Returns "ok" or "gone".
 */
static const gchar put_js_format[] =
	"(function(id,text){" JS_STATE
	"var el=S.m.get(id);S.m.delete(id);"
	"if(!el||!el.isConnected)return 'gone';"
	"function fire(t,o){var e;try{e=t==='input'?new InputEvent(t,o):new Event(t,o);}"
	"catch(x){e=new Event(t,o);}el.dispatchEvent(e);}"
	"if(el.tagName==='TEXTAREA'||el.tagName==='INPUT'){"
	"var p=el.tagName==='TEXTAREA'?HTMLTextAreaElement.prototype:HTMLInputElement.prototype;"
	"Object.getOwnPropertyDescriptor(p,'value').set.call(el,text);"
	"fire('input',{bubbles:true,composed:true,inputType:'insertReplacementText',data:text});"
	"fire('change',{bubbles:true});return 'ok';}"
	"var doc=el.ownerDocument,done=false;"
	"try{el.focus();var sel=doc.getSelection();sel.selectAllChildren(el);"
	"done=text===''?doc.execCommand('delete',false):doc.execCommand('insertText',false,text);"
	"}catch(x){done=false;}"
	"if(!done||el.innerText.replace(/\\n+$/,'')!==text.replace(/\\n+$/,'')){"
	"el.innerText=text;"
	"fire('input',{bubbles:true,composed:true,inputType:'insertReplacementText',data:text});}"
	"return 'ok';"
	"})(%s,%s)";

/* release(id): forget a token (the edit failed or was cancelled). */
static const gchar release_js_format[] =
	"(function(id){" JS_STATE "S.m.delete(id);return 'ok';})(%s)";

/* @text as a JavaScript string literal (JSON: quotes, backslashes,
 * control characters and non-ASCII escaped or kept as valid UTF-8). */
static gchar *
js_string(
	const gchar *text
){
	g_autoptr(JsonNode) node = json_node_new(JSON_NODE_VALUE);

	json_node_set_string(node, text != NULL ? text : "");
	return json_to_string(node, FALSE);
}

/* ================================================================== */
/* One edit                                                            */
/* ================================================================== */

typedef struct {
	GsurfView   *view;        /* weak: the tab may close meanwhile */
	GsurfWindow *window;      /* weak, nullable: the echo area */
	gchar       *world;       /* GSURF_EDIT_FIELD_WORLD, or NULL (page world) */
	gchar       *id;          /* the token of the element in the page */
	gchar       *text;        /* the edited text */
	gboolean     copied;      /* the field was gone: the clipboard has it */
} EditField;

static void
edit_field_free(
	EditField *edit
){
	if (edit->view != NULL)
		g_object_remove_weak_pointer(G_OBJECT(edit->view), (gpointer *)&edit->view);
	if (edit->window != NULL)
		g_object_remove_weak_pointer(G_OBJECT(edit->window), (gpointer *)&edit->window);
	g_free(edit->world);
	g_free(edit->id);
	g_free(edit->text);
	g_free(edit);
}

/* Shows @text in the edit's echo area (the active window's when its own
 * is gone). */
static void
say(
	EditField   *edit,
	const gchar *text
){
	gsurf_prompt_message(edit->window, text);
}

/* Reports @error (taken) in the echo area (its message as it is for the
 * page's refusals, "edit-in-editor: ..." for the editor's), then fails
 * @task (the caller keeps its reference). */
static void
fail(
	GTask  *task,
	GError *error
){
	EditField *edit = g_task_get_task_data(task);

	if (error->domain == GSURF_EDIT_FIELD_ERROR) {
		say(edit, error->message);
	} else {
		g_autofree gchar *text = g_strdup_printf("edit-in-editor: %s", error->message);

		say(edit, text);
	}
	g_task_return_error(task, error);
}

/* Runs @script in the edit's world. */
static void
run_in_page(
	EditField           *edit,
	const gchar         *script,
	GAsyncReadyCallback  callback,
	gpointer             data
){
	gsurf_view_run_javascript_in_world_async(edit->view, script, edit->world, NULL, callback,
		data);
}

/* Fire-and-forget release of the edit's token (the field can be edited
 * again). */
static void
release_token(
	EditField *edit
){
	g_autofree gchar *id = NULL;
	g_autofree gchar *script = NULL;

	if (edit->view == NULL || edit->id == NULL)
		return;
	id = js_string(edit->id);
	script = g_strdup_printf(release_js_format, id);
	run_in_page(edit, script, NULL, NULL);
}

/*
 * The field is gone (or its page, or its tab): the edited text goes to
 * the clipboard, through the edit's view or, when the tab closed, the
 * window's active view. Without either the text is lost (an error).
 */
static void
copy_instead(
	GTask *task
){
	EditField *edit = g_task_get_task_data(task);
	GsurfView *view = edit->view;

	if (view == NULL && edit->window != NULL)
		view = gsurf_window_get_active_view(edit->window);
	if (view == NULL || !gsurf_view_can_copy_text(view)) {
		fail(task, g_error_new_literal(GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_LOST,
			"The field and its tab are gone; the edited text could not be kept"));
		return;
	}
	gsurf_view_copy_text(view, edit->text);
	edit->copied = TRUE;
	say(edit, "The field is gone; the edited text is on the clipboard");
	g_task_return_boolean(task, TRUE);
}

/* 3. put answered: "ok" (written back) or "gone". */
static void
on_put(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = G_TASK(user_data);
	g_autoptr(GError) error = NULL;
	g_autofree gchar *answer = NULL;
	EditField *edit = g_task_get_task_data(task);

	answer = gsurf_view_run_javascript_in_world_finish(GSURF_VIEW(source), result, &error);
	if (g_strcmp0(answer, "ok") == 0) {
		say(edit, "Edited text written back");
		g_task_return_boolean(task, TRUE);
		return;
	}
	/* "gone", or the page could not run it (navigated, crashed). */
	g_debug("edit-in-editor: the field did not take the text (%s)",
		error != NULL ? error->message : answer);
	copy_instead(task);
}

/* 2. The editor is done: write the text back, or report the failure. */
static void
on_edited(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = G_TASK(user_data);
	g_autofree gchar *id = NULL;
	g_autofree gchar *text = NULL;
	g_autofree gchar *script = NULL;
	EditField *edit = g_task_get_task_data(task);
	GError *error = NULL;

	(void)source;
	edit->text = gsurf_editor_edit_finish(result, &error);
	if (edit->text == NULL) {
		release_token(edit);
		fail(task, error);
		return;
	}
	if (edit->view == NULL) {
		copy_instead(task);
		return;
	}
	id = js_string(edit->id);
	text = js_string(edit->text);
	script = g_strdup_printf(put_js_format, id, text);
	run_in_page(edit, script, on_put, g_object_ref(task));
}

/* Starts the editor on @text (the field is taken). */
static void
start_editor(
	GTask       *task,
	const gchar *text
){
	g_autofree gchar *draft = NULL;
	g_autofree gchar *message = NULL;
	g_autofree gchar *program = NULL;
	g_auto(GStrv) argv = NULL;
	EditField *edit = g_task_get_task_data(task);

	/* "Editing in emacsclient_tty": the program's name, not its path. */
	argv = gsurf_editor_get_argv(gsurf_config_get_default(), NULL);
	program = argv != NULL ? g_path_get_basename(argv[0]) : g_strdup("the editor");
	message = g_strdup_printf("Editing the field in %s", program);
	say(edit, message);

	draft = gsurf_editor_draft_name(gsurf_view_get_uri(edit->view));
	gsurf_editor_edit_async(gsurf_config_get_default(), text, draft,
		g_task_get_cancellable(task), on_edited, g_object_ref(task));
}

static void take_field(GTask *task);

/* 1. take answered: a field (its token and text) or why not. */
static void
on_taken(
	GObject      *source,
	GAsyncResult *result,
	gpointer      user_data
){
	g_autoptr(GTask) task = G_TASK(user_data);
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonParser) parser = NULL;
	g_autofree gchar *answer = NULL;
	EditField *edit = g_task_get_task_data(task);
	JsonObject *object = NULL;
	const gchar *state;

	/* 1. A backend without script worlds: once more, in the page's. */
	answer = gsurf_view_run_javascript_in_world_finish(GSURF_VIEW(source), result, &error);
	if (answer == NULL && edit->world != NULL &&
	    g_error_matches(error, G_IO_ERROR, G_IO_ERROR_NOT_SUPPORTED)) {
		g_clear_pointer(&edit->world, g_free);
		take_field(g_steal_pointer(&task));
		return;
	}

	/* 2. The answer: a JSON object with a state. */
	parser = json_parser_new();
	if (answer != NULL && json_parser_load_from_data(parser, answer, -1, NULL) &&
	    JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser)))
		object = json_node_get_object(json_parser_get_root(parser));
	state = object != NULL ? json_object_get_string_member_with_default(object, "s", "") : "";
	if (object == NULL) {
		fail(task, g_error_new(GSURF_EDIT_FIELD_ERROR,
			GSURF_EDIT_FIELD_ERROR_PAGE, "The page cannot be asked for its field%s%s",
			error != NULL ? ": " : "", error != NULL ? error->message : ""));
		return;
	}

	/* 3. Why not, in the words the user reads. */
	if (g_strcmp0(state, "ok") != 0) {
		GsurfEditFieldError code = GSURF_EDIT_FIELD_ERROR_NO_FIELD;
		const gchar *text = "No text field focused";

		if (g_strcmp0(state, "busy") == 0) {
			code = GSURF_EDIT_FIELD_ERROR_BUSY;
			text = "Already editing this field";
		} else if (g_strcmp0(state, "cross-origin") == 0) {
			code = GSURF_EDIT_FIELD_ERROR_CROSS_ORIGIN;
			text = "The focused field is in a frame of another site; it cannot be edited";
		} else if (g_strcmp0(state, "readonly") == 0) {
			code = GSURF_EDIT_FIELD_ERROR_READ_ONLY;
			text = "The focused field is read-only";
		}
		fail(task, g_error_new_literal(GSURF_EDIT_FIELD_ERROR, code, text));
		return;
	}

	/* 4. Taken: the editor on its text. */
	start_editor(task, json_object_get_string_member_with_default(object, "text", ""));
}

/* Runs take in the edit's world. Takes @task. */
static void
take_field(
	GTask *task
){
	EditField *edit = g_task_get_task_data(task);
	g_autofree gchar *id = NULL;
	g_autofree gchar *script = NULL;

	if (edit->view == NULL) {
		fail(task, g_error_new_literal(GSURF_EDIT_FIELD_ERROR, GSURF_EDIT_FIELD_ERROR_PAGE,
			"The tab is gone"));
		g_object_unref(task);
		return;
	}
	/* A named world lives only while something of the view holds it: a
	 * script message handler in it does (registered once per view, and
	 * never removed with the user scripts), so the token taken here is
	 * still there when the editor is done. Nothing posts to it. */
	if (edit->world != NULL)
		gsurf_view_register_script_message(edit->view, KEEP_WORLD_HANDLER, edit->world);
	id = js_string(edit->id);
	script = g_strdup_printf(take_js_format, id);
	run_in_page(edit, script, on_taken, task);
}

void
gsurf_edit_field_in_editor_async(
	GsurfView           *view,
	GsurfWindow         *window,
	GCancellable        *cancellable,
	GAsyncReadyCallback  callback,
	gpointer             user_data
){
	g_autoptr(GError) error = NULL;
	g_auto(GStrv) argv = NULL;
	GTask *task;
	EditField *edit;

	g_return_if_fail(GSURF_IS_VIEW(view));
	g_return_if_fail(window == NULL || GSURF_IS_WINDOW(window));

	/* 1. The edit's state; the view and window are watched, not held. */
	task = g_task_new(NULL, cancellable, callback, user_data);
	g_task_set_source_tag(task, gsurf_edit_field_in_editor_async);
	edit = g_new0(EditField, 1);
	edit->view = view;
	g_object_add_weak_pointer(G_OBJECT(view), (gpointer *)&edit->view);
	edit->window = window;
	if (window != NULL)
		g_object_add_weak_pointer(G_OBJECT(window), (gpointer *)&edit->window);
	edit->world = g_strdup(GSURF_EDIT_FIELD_WORLD);
	edit->id = g_uuid_string_random();
	g_task_set_task_data(task, edit, (GDestroyNotify)edit_field_free);

	/* 2. No editor configured: say so before touching the page. */
	argv = gsurf_editor_get_argv(gsurf_config_get_default(), &error);
	if (argv == NULL) {
		fail(task, g_steal_pointer(&error));
		g_object_unref(task);
		return;
	}

	/* 3. Take the field (the task is handed on). */
	take_field(task);
}

gboolean
gsurf_edit_field_in_editor_finish(
	GAsyncResult  *result,
	gboolean      *copied,
	GError       **error
){
	EditField *edit;

	g_return_val_if_fail(g_task_is_valid(result, NULL), FALSE);
	g_return_val_if_fail(g_task_get_source_tag(G_TASK(result)) ==
		gsurf_edit_field_in_editor_async, FALSE);

	edit = g_task_get_task_data(G_TASK(result));
	if (copied != NULL)
		*copied = edit != NULL && edit->copied;
	return g_task_propagate_boolean(G_TASK(result), error);
}
