/*
 * gsurf-enums.c - GSURF enum/flags GType registration
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "gsurf-enums.h"

#include <string.h>

/*
 * Variadic so the brace-enclosed value list (which contains commas) is
 * captured whole as __VA_ARGS__ and used directly as an array initializer.
 */
#define GSURF_DEFINE_ENUM_TYPE(TypeName, type_name, ...)               \
GType                                                                  \
type_name##_get_type(void)                                             \
{                                                                      \
	static gsize g_define_id = 0;                                  \
	if (g_once_init_enter(&g_define_id)) {                         \
		static const GEnumValue v[] = __VA_ARGS__;             \
		GType id = g_enum_register_static(#TypeName, v);       \
		g_once_init_leave(&g_define_id, id);                   \
	}                                                              \
	return (GType)g_define_id;                                     \
}

#define GSURF_DEFINE_FLAGS_TYPE(TypeName, type_name, ...)              \
GType                                                                  \
type_name##_get_type(void)                                             \
{                                                                      \
	static gsize g_define_id = 0;                                  \
	if (g_once_init_enter(&g_define_id)) {                         \
		static const GFlagsValue v[] = __VA_ARGS__;            \
		GType id = g_flags_register_static(#TypeName, v);      \
		g_once_init_leave(&g_define_id, id);                   \
	}                                                              \
	return (GType)g_define_id;                                     \
}

#define EV(value, nick) { value, #value, nick }
#define END_EV { 0, NULL, NULL }

GSURF_DEFINE_ENUM_TYPE(GsurfBackendType, gsurf_backend_type, {
	EV(GSURF_BACKEND_GTK3_WEBKIT2, "gtk3-webkit2"),
	EV(GSURF_BACKEND_GTK4_WEBKIT6, "gtk4-webkit6"),
	EV(GSURF_BACKEND_LRG, "lrg"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfChromeEdge, gsurf_chrome_edge, {
	EV(GSURF_CHROME_EDGE_LEFT, "left"),
	EV(GSURF_CHROME_EDGE_RIGHT, "right"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfLayoutDropZone, gsurf_layout_drop_zone, {
	EV(GSURF_LAYOUT_DROP_CENTER, "center"),
	EV(GSURF_LAYOUT_DROP_LEFT, "left"),
	EV(GSURF_LAYOUT_DROP_RIGHT, "right"),
	EV(GSURF_LAYOUT_DROP_TOP, "top"),
	EV(GSURF_LAYOUT_DROP_BOTTOM, "bottom"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfTabTreePosition, gsurf_tab_tree_position, {
	EV(GSURF_TAB_TREE_POSITION_BEFORE, "before"),
	EV(GSURF_TAB_TREE_POSITION_AFTER, "after"),
	EV(GSURF_TAB_TREE_POSITION_CHILD, "child"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfLrgRenderMode, gsurf_lrg_render_mode, {
	EV(GSURF_LRG_RENDER_MODE_2D, "2d"),
	EV(GSURF_LRG_RENDER_MODE_3D, "3d"),
	EV(GSURF_LRG_RENDER_MODE_3DVR, "3dvr"),
	END_EV
})

GSURF_DEFINE_FLAGS_TYPE(GsurfKeyMod, gsurf_key_mod, {
	EV(GSURF_MOD_NONE, "none"),
	EV(GSURF_MOD_SHIFT, "shift"),
	EV(GSURF_MOD_CTRL, "ctrl"),
	EV(GSURF_MOD_ALT, "alt"),
	EV(GSURF_MOD_SUPER, "super"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfModePolicy, gsurf_mode_policy, {
	EV(GSURF_MODE_NORMAL, "normal"),
	EV(GSURF_MODE_INSERT, "insert"),
	EV(GSURF_MODE_FOLLOW, "follow"),
	EV(GSURF_MODE_FIND, "find"),
	EV(GSURF_MODE_PASSTHROUGH, "passthrough"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfLoadEvent, gsurf_load_event, {
	EV(GSURF_LOAD_STARTED, "started"),
	EV(GSURF_LOAD_REDIRECTED, "redirected"),
	EV(GSURF_LOAD_COMMITTED, "committed"),
	EV(GSURF_LOAD_FINISHED, "finished"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfPolicyDecision, gsurf_policy_decision, {
	EV(GSURF_POLICY_USE, "use"),
	EV(GSURF_POLICY_IGNORE, "ignore"),
	EV(GSURF_POLICY_DOWNLOAD, "download"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfFilterVerdict, gsurf_filter_verdict, {
	EV(GSURF_FILTER_ALLOW, "allow"),
	EV(GSURF_FILTER_BLOCK, "block"),
	EV(GSURF_FILTER_REDIRECT, "redirect"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfTlsDecision, gsurf_tls_decision, {
	EV(GSURF_TLS_REJECT, "reject"),
	EV(GSURF_TLS_PROCEED, "proceed"),
	EV(GSURF_TLS_PROMPT, "prompt"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfPermissionVerdict, gsurf_permission_verdict, {
	EV(GSURF_PERMISSION_DENY, "deny"),
	EV(GSURF_PERMISSION_ALLOW, "allow"),
	EV(GSURF_PERMISSION_PROMPT, "prompt"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfModuleState, gsurf_module_state, {
	EV(GSURF_MODULE_STATE_LOADED, "loaded"),
	EV(GSURF_MODULE_STATE_ACTIVE, "active"),
	EV(GSURF_MODULE_STATE_INACTIVE, "inactive"),
	EV(GSURF_MODULE_STATE_ERROR, "error"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfHookPoint, gsurf_hook_point, {
	EV(GSURF_HOOK_KEY_PRESS, "key-press"),
	EV(GSURF_HOOK_KEY_RELEASE, "key-release"),
	EV(GSURF_HOOK_BUTTON_PRESS, "button-press"),
	EV(GSURF_HOOK_BUTTON_RELEASE, "button-release"),
	EV(GSURF_HOOK_SCROLL, "scroll"),
	EV(GSURF_HOOK_URI_REWRITE, "uri-rewrite"),
	EV(GSURF_HOOK_PRE_NAVIGATE, "pre-navigate"),
	EV(GSURF_HOOK_POST_NAVIGATE, "post-navigate"),
	EV(GSURF_HOOK_DECIDE_POLICY, "decide-policy"),
	EV(GSURF_HOOK_LOAD_STARTED, "load-started"),
	EV(GSURF_HOOK_LOAD_COMMITTED, "load-committed"),
	EV(GSURF_HOOK_LOAD_FINISHED, "load-finished"),
	EV(GSURF_HOOK_LOAD_FAILED, "load-failed"),
	EV(GSURF_HOOK_TLS_ERROR, "tls-error"),
	EV(GSURF_HOOK_RESOURCE_REQUEST, "resource-request"),
	EV(GSURF_HOOK_RESOURCE_RESPONSE, "resource-response"),
	EV(GSURF_HOOK_INJECT_SCRIPT, "inject-script"),
	EV(GSURF_HOOK_INJECT_STYLE, "inject-style"),
	EV(GSURF_HOOK_CONTEXT_MENU, "context-menu"),
	EV(GSURF_HOOK_DOWNLOAD_REQUESTED, "download-requested"),
	EV(GSURF_HOOK_DOWNLOAD_FINISHED, "download-finished"),
	EV(GSURF_HOOK_PERMISSION_REQUEST, "permission-request"),
	EV(GSURF_HOOK_TITLE_CHANGE, "title-change"),
	EV(GSURF_HOOK_STATUS_CHANGE, "status-change"),
	EV(GSURF_HOOK_PROGRESS_CHANGE, "progress-change"),
	EV(GSURF_HOOK_FAVICON_CHANGE, "favicon-change"),
	EV(GSURF_HOOK_RENDER_OVERLAY, "render-overlay"),
	EV(GSURF_HOOK_VIEW_CREATE, "view-create"),
	EV(GSURF_HOOK_VIEW_DESTROY, "view-destroy"),
	EV(GSURF_HOOK_WINDOW_CREATE, "window-create"),
	EV(GSURF_HOOK_FULLSCREEN, "fullscreen"),
	EV(GSURF_HOOK_WEB_PROCESS_CRASHED, "web-process-crashed"),
	EV(GSURF_HOOK_LAST, "last"),
	END_EV
})

GSURF_DEFINE_ENUM_TYPE(GsurfAction, gsurf_action, {
	EV(GSURF_ACTION_NONE, "none"),
	EV(GSURF_ACTION_BACK, "back"),
	EV(GSURF_ACTION_FORWARD, "forward"),
	EV(GSURF_ACTION_RELOAD, "reload"),
	EV(GSURF_ACTION_RELOAD_NOCACHE, "reload-nocache"),
	EV(GSURF_ACTION_STOP, "stop"),
	EV(GSURF_ACTION_HOME, "home"),
	EV(GSURF_ACTION_OPEN_PROMPT, "open-prompt"),
	EV(GSURF_ACTION_OPEN_NEW_VIEW, "open-new-view"),
	EV(GSURF_ACTION_SCROLL_UP, "scroll-up"),
	EV(GSURF_ACTION_SCROLL_DOWN, "scroll-down"),
	EV(GSURF_ACTION_SCROLL_LEFT, "scroll-left"),
	EV(GSURF_ACTION_SCROLL_RIGHT, "scroll-right"),
	EV(GSURF_ACTION_SCROLL_TOP, "scroll-top"),
	EV(GSURF_ACTION_SCROLL_BOTTOM, "scroll-bottom"),
	EV(GSURF_ACTION_PAGE_UP, "page-up"),
	EV(GSURF_ACTION_PAGE_DOWN, "page-down"),
	EV(GSURF_ACTION_HALF_PAGE_UP, "half-page-up"),
	EV(GSURF_ACTION_HALF_PAGE_DOWN, "half-page-down"),
	EV(GSURF_ACTION_ZOOM_IN, "zoom-in"),
	EV(GSURF_ACTION_ZOOM_OUT, "zoom-out"),
	EV(GSURF_ACTION_ZOOM_RESET, "zoom-reset"),
	EV(GSURF_ACTION_FIND, "find"),
	EV(GSURF_ACTION_FIND_NEXT, "find-next"),
	EV(GSURF_ACTION_FIND_PREV, "find-prev"),
	EV(GSURF_ACTION_COPY_URL, "copy-url"),
	EV(GSURF_ACTION_PASTE_URL, "paste-url"),
	EV(GSURF_ACTION_ENTER_NORMAL_MODE, "enter-normal-mode"),
	EV(GSURF_ACTION_ENTER_INSERT_MODE, "enter-insert-mode"),
	EV(GSURF_ACTION_FOLLOW_HINTS, "follow-hints"),
	EV(GSURF_ACTION_FOLLOW_HINTS_NEW_VIEW, "follow-hints-new-view"),
	EV(GSURF_ACTION_TAB_NEW, "tab-new"),
	EV(GSURF_ACTION_TAB_CLOSE, "tab-close"),
	EV(GSURF_ACTION_TAB_NEXT, "tab-next"),
	EV(GSURF_ACTION_TAB_PREV, "tab-prev"),
	EV(GSURF_ACTION_TAB_REOPEN, "tab-reopen"),
	EV(GSURF_ACTION_TOGGLE_FULLSCREEN, "toggle-fullscreen"),
	EV(GSURF_ACTION_QUIT, "quit"),
	EV(GSURF_ACTION_TOGGLE_SETTING, "toggle-setting"),
	EV(GSURF_ACTION_MODULE, "module"),
	EV(GSURF_ACTION_SHOW_KEYBINDS, "show-keybinds"),
	EV(GSURF_ACTION_TAB_SIDEBAR_TOGGLE, "tab-sidebar-toggle"),
	EV(GSURF_ACTION_TAB_TREE_COLLAPSE, "tab-tree-collapse"),
	EV(GSURF_ACTION_TAB_MOVE_UP, "tab-move-up"),
	EV(GSURF_ACTION_TAB_MOVE_DOWN, "tab-move-down"),
	EV(GSURF_ACTION_CONTAINER_NEW_TEMP, "container-new-temp"),
	EV(GSURF_ACTION_CONTAINER_REOPEN_NEXT, "container-reopen-next"),
	EV(GSURF_ACTION_DARK_MODE_TOGGLE, "dark-mode-toggle"),
	EV(GSURF_ACTION_DARK_MODE_TOGGLE_SITE, "dark-mode-toggle-site"),
	EV(GSURF_ACTION_FORM_AUTOFILL, "form-autofill"),
	EV(GSURF_ACTION_PANE_SPLIT_RIGHT, "pane-split-right"),
	EV(GSURF_ACTION_PANE_SPLIT_DOWN, "pane-split-down"),
	EV(GSURF_ACTION_OPEN_NEW_VIEW_BACKGROUND, "open-new-view-background"),
	EV(GSURF_ACTION_LRG_CYCLE_ARRANGEMENT, "lrg-cycle-arrangement"),
	EV(GSURF_ACTION_LRG_CYCLE_ENVIRONMENT, "lrg-cycle-environment"),
	EV(GSURF_ACTION_LRG_READING, "lrg-reading"),
	EV(GSURF_ACTION_LRG_HISTORY, "lrg-history"),
	EV(GSURF_ACTION_LRG_FOCUS, "lrg-focus"),
	EV(GSURF_ACTION_LRG_PIN, "lrg-pin"),
	EV(GSURF_ACTION_LRG_UNPIN_ALL, "lrg-unpin-all"),
	EV(GSURF_ACTION_LRG_CAMERA_RESET, "lrg-camera-reset"),
	EV(GSURF_ACTION_LRG_OVERVIEW, "lrg-overview"),
	EV(GSURF_ACTION_LRG_ORBIT_LEFT, "lrg-orbit-left"),
	EV(GSURF_ACTION_LRG_ORBIT_RIGHT, "lrg-orbit-right"),
	EV(GSURF_ACTION_LRG_ORBIT_UP, "lrg-orbit-up"),
	EV(GSURF_ACTION_LRG_ORBIT_DOWN, "lrg-orbit-down"),
	EV(GSURF_ACTION_LRG_ZOOM_IN, "lrg-zoom-in"),
	EV(GSURF_ACTION_LRG_ZOOM_OUT, "lrg-zoom-out"),
	EV(GSURF_ACTION_FIND_FILE, "find-file"),
	EV(GSURF_ACTION_FIND_FILE_NEW_TAB, "find-file-new-tab"),
	EV(GSURF_ACTION_SWITCH_BUFFER, "switch-buffer"),
	EV(GSURF_ACTION_LIST_BUFFERS, "list-buffers"),
	EV(GSURF_ACTION_KILL_BUFFER, "kill-buffer"),
	EV(GSURF_ACTION_SAVE_PAGE, "save-page"),
	EV(GSURF_ACTION_PRINT_PDF, "print-pdf"),
	EV(GSURF_ACTION_PRINT, "print"),
	EV(GSURF_ACTION_EXECUTE_COMMAND, "execute-command"),
	EV(GSURF_ACTION_KEYMAP_PROFILE_NEXT, "keymap-profile-next"),
	EV(GSURF_ACTION_KEYBOARD_QUIT, "keyboard-quit"),
	EV(GSURF_ACTION_NEXT_BUFFER, "next-buffer"),
	EV(GSURF_ACTION_PREVIOUS_BUFFER, "previous-buffer"),
	EV(GSURF_ACTION_CONFIG_RELOAD, "config-reload"),
	END_EV
})

GsurfAction
gsurf_action_from_string(const gchar *str)
{
	GEnumClass *klass;
	GEnumValue *value;
	gchar *nick;
	GsurfAction action = GSURF_ACTION_NONE;

	if (str == NULL || *str == '\0')
		return GSURF_ACTION_NONE;

	/* Accept underscores as a convenience (config style). */
	nick = g_strdelimit(g_strdup(str), "_", '-');

	klass = g_type_class_ref(GSURF_TYPE_ACTION);
	value = g_enum_get_value_by_nick(klass, nick);
	if (value != NULL)
		action = (GsurfAction)value->value;
	g_type_class_unref(klass);

	g_free(nick);
	return action;
}

const gchar *
gsurf_action_to_string(GsurfAction action)
{
	GEnumClass *klass;
	GEnumValue *value;
	const gchar *nick = NULL;

	klass = g_type_class_ref(GSURF_TYPE_ACTION);
	value = g_enum_get_value(klass, action);
	if (value != NULL)
		nick = value->value_nick;
	g_type_class_unref(klass);

	return nick;
}

const gchar *
gsurf_mode_policy_get_label(GsurfModePolicy mode)
{
	switch (mode) {
	case GSURF_MODE_NORMAL:      return "NORMAL";
	case GSURF_MODE_INSERT:      return "INSERT";
	case GSURF_MODE_FOLLOW:      return "FOLLOW";
	case GSURF_MODE_FIND:        return "FIND";
	case GSURF_MODE_PASSTHROUGH: return "PASSTHROUGH";
	default:                     return NULL;
	}
}

const gchar *
gsurf_action_get_description(GsurfAction action)
{
	switch (action) {
	case GSURF_ACTION_NONE:                 return "No action";
	case GSURF_ACTION_BACK:                 return "Go back";
	case GSURF_ACTION_FORWARD:              return "Go forward";
	case GSURF_ACTION_RELOAD:               return "Reload the page";
	case GSURF_ACTION_RELOAD_NOCACHE:       return "Reload, bypassing the cache";
	case GSURF_ACTION_STOP:                 return "Stop loading";
	case GSURF_ACTION_HOME:                 return "Go to the homepage";
	case GSURF_ACTION_OPEN_PROMPT:          return "Open the address bar";
	case GSURF_ACTION_OPEN_NEW_VIEW:        return "Open in a new view";
	case GSURF_ACTION_SCROLL_UP:            return "Scroll up";
	case GSURF_ACTION_SCROLL_DOWN:          return "Scroll down";
	case GSURF_ACTION_SCROLL_LEFT:          return "Scroll left";
	case GSURF_ACTION_SCROLL_RIGHT:         return "Scroll right";
	case GSURF_ACTION_SCROLL_TOP:           return "Scroll to the top";
	case GSURF_ACTION_SCROLL_BOTTOM:        return "Scroll to the bottom";
	case GSURF_ACTION_PAGE_UP:              return "Page up";
	case GSURF_ACTION_PAGE_DOWN:            return "Page down";
	case GSURF_ACTION_HALF_PAGE_UP:         return "Half-page up";
	case GSURF_ACTION_HALF_PAGE_DOWN:       return "Half-page down";
	case GSURF_ACTION_ZOOM_IN:              return "Zoom in";
	case GSURF_ACTION_ZOOM_OUT:             return "Zoom out";
	case GSURF_ACTION_ZOOM_RESET:           return "Reset zoom";
	case GSURF_ACTION_FIND:                 return "Find in page";
	case GSURF_ACTION_FIND_NEXT:            return "Find next match";
	case GSURF_ACTION_FIND_PREV:            return "Find previous match";
	case GSURF_ACTION_COPY_URL:             return "Copy the current URI";
	case GSURF_ACTION_PASTE_URL:            return "Paste a URI and load it";
	case GSURF_ACTION_ENTER_NORMAL_MODE:    return "Enter normal mode";
	case GSURF_ACTION_ENTER_INSERT_MODE:    return "Enter insert mode";
	case GSURF_ACTION_FOLLOW_HINTS:         return "Follow link hints";
	case GSURF_ACTION_FOLLOW_HINTS_NEW_VIEW: return "Follow a hint in a new view";
	case GSURF_ACTION_TAB_NEW:              return "Open a new tab";
	case GSURF_ACTION_TAB_CLOSE:            return "Close the current tab";
	case GSURF_ACTION_TAB_NEXT:             return "Switch to the next tab";
	case GSURF_ACTION_TAB_PREV:             return "Switch to the previous tab";
	case GSURF_ACTION_TAB_REOPEN:           return "Reopen the last closed tab";
	case GSURF_ACTION_TOGGLE_FULLSCREEN:    return "Toggle fullscreen";
	case GSURF_ACTION_QUIT:                 return "Quit";
	case GSURF_ACTION_TOGGLE_SETTING:       return "Toggle a web-engine setting";
	case GSURF_ACTION_MODULE:               return "Module-defined action";
	case GSURF_ACTION_SHOW_KEYBINDS:        return "Show all keybindings";
	case GSURF_ACTION_TAB_SIDEBAR_TOGGLE: return "Show or hide the tree-style tab sidebar";
	case GSURF_ACTION_TAB_TREE_COLLAPSE: return "Collapse or expand the current tab's subtree";
	case GSURF_ACTION_TAB_MOVE_UP:  return "Move the current tab up";
	case GSURF_ACTION_TAB_MOVE_DOWN: return "Move the current tab down";
	case GSURF_ACTION_CONTAINER_NEW_TEMP: return "Open a tab in a new temporary container";
	case GSURF_ACTION_CONTAINER_REOPEN_NEXT: return "Reopen the current page in the next container";
	case GSURF_ACTION_DARK_MODE_TOGGLE: return "Toggle dark mode";
	case GSURF_ACTION_DARK_MODE_TOGGLE_SITE: return "Toggle dark mode for the current site";
	case GSURF_ACTION_FORM_AUTOFILL: return "Fill the focused form from an autofill profile";
	case GSURF_ACTION_PANE_SPLIT_RIGHT: return "Split the pane, the new pane on the right";
	case GSURF_ACTION_PANE_SPLIT_DOWN: return "Split the pane, the new pane below";
	case GSURF_ACTION_OPEN_NEW_VIEW_BACKGROUND:
		return "Open in a new background tab";
	case GSURF_ACTION_LRG_CYCLE_ARRANGEMENT: return "3D: switch to the next tab arrangement";
	case GSURF_ACTION_LRG_CYCLE_ENVIRONMENT: return "3D: switch to the next environment";
	case GSURF_ACTION_LRG_READING: return "3D: read the current tab flat (toggle)";
	case GSURF_ACTION_LRG_HISTORY: return "3D: show the tab's history in depth (toggle)";
	case GSURF_ACTION_LRG_FOCUS: return "3D: fly the camera to the current tab";
	case GSURF_ACTION_LRG_PIN: return "3D: pin or unpin the current tab's panel";
	case GSURF_ACTION_LRG_UNPIN_ALL: return "3D: unpin every panel";
	case GSURF_ACTION_LRG_CAMERA_RESET: return "3D: reset the camera";
	case GSURF_ACTION_LRG_OVERVIEW: return "3D: pull back until every tab is in view";
	case GSURF_ACTION_LRG_ORBIT_LEFT: return "3D: orbit the camera left";
	case GSURF_ACTION_LRG_ORBIT_RIGHT: return "3D: orbit the camera right";
	case GSURF_ACTION_LRG_ORBIT_UP: return "3D: orbit the camera up";
	case GSURF_ACTION_LRG_ORBIT_DOWN: return "3D: orbit the camera down";
	case GSURF_ACTION_LRG_ZOOM_IN: return "3D: move the camera closer";
	case GSURF_ACTION_LRG_ZOOM_OUT: return "3D: move the camera away";
	case GSURF_ACTION_FIND_FILE: return "Find file: open a file or URL from the minibuffer";
	case GSURF_ACTION_FIND_FILE_NEW_TAB: return "Find file in a new tab";
	case GSURF_ACTION_SWITCH_BUFFER: return "Switch to another tab (buffer) by name";
	case GSURF_ACTION_LIST_BUFFERS: return "List all tabs (buffers) in the buffer list";
	case GSURF_ACTION_KILL_BUFFER: return "Kill a tab (buffer), the current one by default";
	case GSURF_ACTION_SAVE_PAGE: return "Save the page to a file (MHTML)";
	case GSURF_ACTION_PRINT_PDF: return "Print the page to a PDF file";
	case GSURF_ACTION_PRINT: return "Print the page on a printer";
	case GSURF_ACTION_EXECUTE_COMMAND: return "Run a command by name (M-x)";
	case GSURF_ACTION_KEYMAP_PROFILE_NEXT: return "Switch to the next keymap profile";
	case GSURF_ACTION_KEYBOARD_QUIT: return "Quit: cancel keys, stop loading, leave the field";
	case GSURF_ACTION_NEXT_BUFFER: return "Next tab (buffer)";
	case GSURF_ACTION_PREVIOUS_BUFFER: return "Previous tab (buffer)";
	case GSURF_ACTION_CONFIG_RELOAD: return "Reload the config files (keys, settings)";
	case GSURF_ACTION_LAST:
	default:                                return NULL;
	}
}

gboolean
gsurf_lrg_render_mode_from_string(const gchar *str, GsurfLrgRenderMode *out_mode)
{
	GEnumClass *klass;
	GEnumValue *value;
	gchar *token, *lower;
	const gchar *colon;
	gboolean found = FALSE;

	if (out_mode != NULL)
		*out_mode = GSURF_LRG_RENDER_MODE_2D;

	/* Bare --lrg (NULL/empty) means the default 2D mode, like emacs --lrg. */
	if (str == NULL || *str == '\0')
		return TRUE;

	/* cmacs accepts MODE:ARRANGEMENT:ENVIRONMENT; only MODE matters here. */
	colon = strchr(str, ':');
	token = colon ? g_strndup(str, (gsize)(colon - str)) : g_strdup(str);
	lower = g_ascii_strdown(token, -1);

	klass = g_type_class_ref(GSURF_TYPE_LRG_RENDER_MODE);
	value = g_enum_get_value_by_nick(klass, lower);
	if (value != NULL) {
		if (out_mode != NULL)
			*out_mode = (GsurfLrgRenderMode)value->value;
		found = TRUE;
	}
	g_type_class_unref(klass);

	g_free(lower);
	g_free(token);
	return found;
}

const gchar *
gsurf_lrg_render_mode_to_string(GsurfLrgRenderMode mode)
{
	GEnumClass *klass;
	GEnumValue *value;
	const gchar *nick = NULL;

	klass = g_type_class_ref(GSURF_TYPE_LRG_RENDER_MODE);
	value = g_enum_get_value(klass, mode);
	if (value != NULL)
		nick = value->value_nick;
	g_type_class_unref(klass);

	return nick;
}

gboolean
gsurf_lrg_render_mode_is_implemented(GsurfLrgRenderMode mode)
{
	/* 2D always; 3D when the libregnum scene is linked in; VR is reserved. */
	if (mode == GSURF_LRG_RENDER_MODE_2D)
		return TRUE;
#ifdef GSURF_HAVE_LRG_3D
	if (mode == GSURF_LRG_RENDER_MODE_3D)
		return TRUE;
#endif
	return FALSE;
}

/* Environment ids a spec token may name (the rest are arrangements). */
static const gchar *const lrg_spec_environments[] = {
	"void", "workshop", "cockpit", "sky", "studio", NULL
};

gboolean
gsurf_lrg_spec_parse(const gchar *spec, GsurfLrgRenderMode *out_mode,
                     gchar **out_arrangement, gchar **out_environment)
{
	g_auto(GStrv) parts = NULL;
	gchar *arrangement = NULL;
	gchar *environment = NULL;
	gboolean known;
	guint i;

	/* MODE is the first token; ',' separates like ':' (the mode parser on its
	 * own only knows ':'). */
	if (spec != NULL && *spec != '\0') {
		parts = g_strsplit_set(spec, ":,", -1);
		known = gsurf_lrg_render_mode_from_string(parts[0], out_mode);
	} else {
		known = gsurf_lrg_render_mode_from_string(spec, out_mode);
	}

	/* Tokens after MODE: environment if it is a known environment id,
	 * arrangement otherwise; the last of each kind wins. */
	if (parts != NULL) {
		for (i = 1; parts[i] != NULL; i++) {
			gchar *tok = g_ascii_strdown(g_strstrip(parts[i]), -1);

			if (*tok == '\0') {
				g_free(tok);
			} else if (g_strv_contains(lrg_spec_environments, tok)) {
				g_free(environment);
				environment = tok;
			} else {
				g_free(arrangement);
				arrangement = tok;
			}
		}
	}

	if (out_arrangement != NULL)
		*out_arrangement = arrangement;
	else
		g_free(arrangement);
	if (out_environment != NULL)
		*out_environment = environment;
	else
		g_free(environment);
	return known;
}
