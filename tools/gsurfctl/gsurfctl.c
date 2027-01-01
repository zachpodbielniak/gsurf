/*
 * gsurfctl.c - drive a running gsurf from the shell
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * A client of the control socket every gsurf opens (control.enabled,
 * on by default) at $XDG_RUNTIME_DIR/gsurf/<pid>-XXXXXX/control.sock:
 * list the instances, pick one (-i PID|NAME, $GSURF_INSTANCE, the only
 * one running, else the most recently focused), send a command (open a
 * tab, list the tabs or the tab tree, read the page, run an action, drive
 * wmux), print the result as text or JSON (-j), follow the event stream
 * (watch), or send the same command to every instance (-a). Everything
 * the socket offers is reachable with `call METHOD`. See
 * docs/gsurfctl.org and docs/control.org.
 */

#include <gsurf.h>
#include <control/gsurf-control.h>

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

/* exit statuses */
#define EXIT_OK          (0)
#define EXIT_FAILED      (1)  /* the command failed (the instance said why) */
#define EXIT_USAGE       (2)
#define EXIT_NO_INSTANCE (3)  /* no instance, or it could not be reached */
#define EXIT_KIOSK       (4)  /* refused by kiosk mode */
#define EXIT_TIMEOUT     (5)  /* what was waited for did not come in time */

static gchar   *opt_instance = NULL;
static gchar   *opt_socket = NULL;
static gboolean opt_json = FALSE;
static gboolean opt_pretty = FALSE;
static gboolean opt_all = FALSE;
static gdouble  opt_timeout = 30.0;
static gboolean opt_quiet = FALSE;
static gchar   *opt_completion = NULL;
static gboolean opt_version = FALSE;
static gboolean opt_license = FALSE;

static GOptionEntry entries[] = {
	{ "instance", 'i', 0, G_OPTION_ARG_STRING, &opt_instance,
	  "The instance to talk to: a pid, a control.name or a runtime directory id (default: "
	  "$GSURF_INSTANCE, else the only one running, else the most recently focused)", "ID" },
	{ "socket", 'S', 0, G_OPTION_ARG_FILENAME, &opt_socket,
	  "A control socket's path instead of an instance", "PATH" },
	{ "all", 'a', 0, G_OPTION_ARG_NONE, &opt_all,
	  "Send the command to every running instance", NULL },
	{ "json", 'j', 0, G_OPTION_ARG_NONE, &opt_json,
	  "Print results as JSON (one line; -p to indent)", NULL },
	{ "pretty", 'p', 0, G_OPTION_ARG_NONE, &opt_pretty,
	  "Indent JSON output", NULL },
	{ "timeout", 'T', 0, G_OPTION_ARG_DOUBLE, &opt_timeout,
	  "Seconds to wait for a reply, and for what `wait` waits for (0: forever; default 30)",
	  "S" },
	{ "quiet", 'q', 0, G_OPTION_ARG_NONE, &opt_quiet,
	  "Print nothing on success", NULL },
	{ "completion", 0, 0, G_OPTION_ARG_STRING, &opt_completion,
	  "Print a shell completion script (bash) and exit", "SHELL" },
	{ "version", 'V', 0, G_OPTION_ARG_NONE, &opt_version,
	  "Print the version and exit", NULL },
	{ "license", 0, 0, G_OPTION_ARG_NONE, &opt_license,
	  "Print the license and exit", NULL },
	{ NULL }
};

static const gchar license_text[] =
	"gsurfctl - drive a running gsurf\n"
	"Copyright (C) 2026 Zach Podbielniak\n"
	"\n"
	"This program is free software: you can redistribute it and/or modify\n"
	"it under the terms of the GNU Affero General Public License as published\n"
	"by the Free Software Foundation, either version 3 of the License, or\n"
	"(at your option) any later version.\n"
	"\n"
	"This program is distributed in the hope that it will be useful,\n"
	"but WITHOUT ANY WARRANTY; without even the implied warranty of\n"
	"MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the\n"
	"GNU Affero General Public License for more details.\n"
	"\n"
	"You should have received a copy of the GNU Affero General Public License\n"
	"along with this program.  If not, see <https://www.gnu.org/licenses/>.\n";

static const gchar help_description[] =
	"Options may come before or after the command; \"--\" ends them. The words\n"
	"after wmux, eval and call are taken literally (put options before those).\n"
	"VIEW is a view id (gsurfctl tabs). A command about a page takes --view VIEW\n"
	"or --index N (the tab's position, from 0); without either it acts on the\n"
	"active view.\n"
	"\n"
	"Commands (gsurfctl help COMMAND tells one):\n"
	"  list                       the running instances\n"
	"  info                       this instance: pid, version, views, focus\n"
	"  open [URL] [--bg] [--container ID] [--child-of VIEW]\n"
	"  nav URL                    load URL in the view\n"
	"  back, forward, stop, reload [--hard] [--ignore-cors]\n"
	"  tabs                       the views (* active, + on screen)\n"
	"  tab VIEW, close [VIEW]     switch to, close a view (or --index N)\n"
	"  tree                       the tab tree\n"
	"  move VIEW --parent P|--before V|--after V|--index N\n"
	"  collapse VIEW [on|off]     fold a subtree in the tab sidebar\n"
	"  containers, reopen VIEW CONTAINER\n"
	"  title, uri, text           the page's title, URI, rendered text\n"
	"  eval [--await] [--arg N=V] JS|-f FILE   run JavaScript, print its value\n"
	"  wait [SELECTOR] [--visible S] [--gone S] [--url GLOB] [--load] [--js EXPR]\n"
	"  click SELECTOR, type [SELECTOR] TEXT [--clear], key [ctrl+]KEY\n"
	"  select SELECTOR VALUE, check SELECTOR [on|off], upload SELECTOR FILE\n"
	"  fill SELECTOR [--submit]   type a secret from standard input\n"
	"  request [METHOD] URL [-H H] [-d DATA] [--ignore-cors]   in the page's session\n"
	"  cookies [URL|--all] [--header|--netscape]\n"
	"  frames                     the page's frames (--frame takes their ids)\n"
	"  screenshot FILE            write a PNG of the page\n"
	"  window-screenshot FILE     write a PNG of the whole window (chrome, minibuffer)\n"
	"  actions, action NAME       list, run a key-binding action\n"
	"  mode [normal|insert]       the vim-style input mode\n"
	"  panes [--window N], windows, wmux 'COMMAND',\n"
	"  select-window N, rename-window N [NAME]      wmux panes and windows\n"
	"  config [KEY], modules, module NAME [on|off]\n"
	"  methods                    every method of the control socket\n"
	"  watch [TOPIC...]           print events until interrupted (view, uri,\n"
	"                             title, load, mode, layout, download, lrg,\n"
	"                             keymap; network [--show-secrets] [--bodies])\n"
	"  call METHOD [JSON|K=V...]  a raw JSON-RPC call\n"
	"  help [COMMAND|--names]     this list, one command, or the names\n"
	"\n"
	"Exit status: 0 ok, 1 the command failed, 2 usage, 3 no instance (or it\n"
	"could not be reached), 4 refused by kiosk mode or a secret hold, 5 timed out.\n"
	"\n"
	"Examples:\n"
	"  gsurfctl list\n"
	"  gsurfctl open https://example.org --bg\n"
	"  gsurfctl open ./notes.html\n"
	"  gsurfctl -j tabs | yq -p json '.[] | .id + \" \" + .uri'\n"
	"  gsurfctl tree\n"
	"  gsurfctl tab 4 && gsurfctl title\n"
	"  gsurfctl move 7 --parent 3\n"
	"  gsurfctl reopen 7 temporary\n"
	"  gsurfctl text --view 7 | less\n"
	"  gsurfctl eval 'document.querySelectorAll(\"a\").length'\n"
	"  gsurfctl eval --await 'fetch(\"/api/me\").then(r => r.json())'\n"
	"  gsurfctl eval --arg id=user 'document.getElementById(args.id).value'\n"
	"  gsurfctl nav https://example.org/login && gsurfctl wait --load --visible '#user'\n"
	"  gsurfctl type '#user' zach && pass show example | gsurfctl fill '#pass' --submit\n"
	"  gsurfctl request POST /api/items -H 'Content-Type: application/json' -d '{\"n\":1}'\n"
	"  gsurfctl watch network --show-secrets\n"
	"  gsurfctl screenshot page.png\n"
	"  gsurfctl window-screenshot window.png\n"
	"  gsurfctl action zoom-in\n"
	"  gsurfctl downloads && gsurfctl download-cancel 3\n"
	"  gsurfctl mode insert\n"
	"  gsurfctl wmux 'split-window -h https://github.com'\n"
	"  gsurfctl select-window 1 && gsurfctl panes\n"
	"  gsurfctl config modules.wmux.prefix\n"
	"  gsurfctl module wmux off\n"
	"  gsurfctl watch view uri\n"
	"  gsurfctl -i work open https://mail.example.org\n"
	"  gsurfctl -a reload\n"
	"  gsurfctl call views.list\n"
	"  gsurfctl call open uri=https://example.org background=true\n"
	"  source <(gsurfctl --completion bash)\n";

static const gchar bash_completion[] =
	"# bash completion for gsurfctl (source <(gsurfctl --completion bash))\n"
	"_gsurfctl() {\n"
	"\tlocal cur prev words cword cmd i\n"
	"\t_init_completion 2>/dev/null || { cur=\"${COMP_WORDS[COMP_CWORD]}\"; "
	"prev=\"${COMP_WORDS[COMP_CWORD-1]}\"; words=(\"${COMP_WORDS[@]}\"); cword=${COMP_CWORD}; }\n"
	"\tcase \"${prev}\" in\n"
	"\t\t-i|--instance)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -W \"$(gsurfctl list --names 2>/dev/null)\" -- \"${cur}\"); return ;;\n"
	"\t\t-S|--socket)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -f -- \"${cur}\"); return ;;\n"
	"\t\t-f|--file|-o|--output)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -f -- \"${cur}\"); return ;;\n"
	"\t\t--credentials)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -W \"same-origin include omit\" -- \"${cur}\"); return ;;\n"
	"\t\t--button)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -W \"left middle right\" -- \"${cur}\"); return ;;\n"
	"\t\t--completion)\n"
	"\t\t\tmapfile -t COMPREPLY < <(compgen -W \"bash\" -- \"${cur}\"); return ;;\n"
	"\tesac\n"
	"\tif [[ \"${cur}\" == -* ]]; then\n"
	"\t\tmapfile -t COMPREPLY < <(compgen -W \"-i --instance -S --socket -a --all -j --json -p --pretty "
	"-T --timeout -q --quiet --completion -V --version --license -h --help --bg --container --child-of "
	"--hard --ignore-cors --await --file --arg --argjson --frame --selector --visible --gone "
	"--url --load --js --at --button --modifiers --clear --submit --host --header --data "
	"--method --credentials --include --output --fail --netscape --show-secrets --bodies --view --parent --before --after --index --window --placement --names\" -- \"${cur}\"); return\n"
	"\tfi\n"
	"\tcmd=\"\"\n"
	"\tfor (( i = 1; i < cword; i++ )); do\n"
	"\t\tcase \"${words[i]}\" in\n"
	"\t\t\t-i|--instance|-S|--socket|-T|--timeout|--completion|--container|--child-of|--view|"
	"--parent|--before|--after|--index|--window|--placement) (( i++ )) ;;\n"
	"\t\t\t-*) ;;\n"
	"\t\t\t*) cmd=\"${words[i]}\"; break ;;\n"
	"\t\tesac\n"
	"\tdone\n"
	"\tcase \"${cmd}\" in\n"
	"\t\t\"\") mapfile -t COMPREPLY < <(compgen -W \"$(gsurfctl help --names 2>/dev/null)\" -- \"${cur}\") ;;\n"
	"\t\taction) mapfile -t COMPREPLY < <(compgen -W \"$(gsurfctl actions --names 2>/dev/null)\" -- \"${cur}\") ;;\n"
	"\t\tmodule) mapfile -t COMPREPLY < <(compgen -W \"$(gsurfctl modules --names 2>/dev/null) on off\" -- \"${cur}\") ;;\n"
	"\t\tmode) mapfile -t COMPREPLY < <(compgen -W \"normal insert\" -- \"${cur}\") ;;\n"
	"\t\trequest) mapfile -t COMPREPLY < <(compgen -W \"GET POST PUT PATCH DELETE HEAD OPTIONS\" -- \"${cur}\") ;;\n"
	"\t\tcheck) mapfile -t COMPREPLY < <(compgen -W \"on off\" -- \"${cur}\") ;;\n"
	"\t\tcollapse) mapfile -t COMPREPLY < <(compgen -W \"on off\" -- \"${cur}\") ;;\n"
	"\t\twatch) mapfile -t COMPREPLY < <(compgen -W \"view uri title load mode layout download lrg keymap network\" -- \"${cur}\") ;;\n"
	"\t\t3d-arrange) mapfile -t COMPREPLY < <(compgen -W \"carousel grid free single-panel stack\" -- \"${cur}\") ;;\n"
	"\t\t3d-env) mapfile -t COMPREPLY < <(compgen -W \"studio sky workshop cockpit void\" -- \"${cur}\") ;;\n"
	"\t\t3d-reading|3d-history|3d-pin) mapfile -t COMPREPLY < <(compgen -W \"on off\" -- \"${cur}\") ;;\n"
	"\t\t3d-camera) mapfile -t COMPREPLY < <(compgen -W \"orbit zoom reset overview save restore\" -- \"${cur}\") ;;\n"
	"\t\thelp) mapfile -t COMPREPLY < <(compgen -W \"$(gsurfctl help --names 2>/dev/null) --names\" -- \"${cur}\") ;;\n"
	"\t\tcall) mapfile -t COMPREPLY < <(compgen -W \"$(gsurfctl methods --names 2>/dev/null)\" -- \"${cur}\") ;;\n"
	"\t\tscreenshot|window-screenshot|3d-shot|open|upload) mapfile -t COMPREPLY < <(compgen -f -- \"${cur}\") ;;\n"
	"\t\t*) COMPREPLY=() ;;\n"
	"\tesac\n"
	"}\n"
	"complete -F _gsurfctl gsurfctl\n";

/* ------------------------------------------------------------------ */
/* Output                                                              */
/* ------------------------------------------------------------------ */

static gchar *
json_text(JsonNode *node)
{
	g_autoptr(JsonGenerator) generator = json_generator_new();

	json_generator_set_pretty(generator, opt_pretty);
	json_generator_set_root(generator, node);
	return json_generator_to_data(generator, NULL);
}

/* A value on one line for the human form. */
static gchar *
scalar_text(JsonNode *node)
{
	GType type;

	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
		return g_strdup("-");
	if (!JSON_NODE_HOLDS_VALUE(node))
		return json_text(node);
	type = json_node_get_value_type(node);
	if (type == G_TYPE_STRING)
		return g_strdup(json_node_get_string(node));
	if (type == G_TYPE_BOOLEAN)
		return g_strdup(json_node_get_boolean(node) ? "yes" : "no");
	if (type == G_TYPE_INT64)
		return g_strdup_printf("%" G_GINT64_FORMAT, json_node_get_int(node));
	if (type == G_TYPE_DOUBLE) {
		gchar buffer[G_ASCII_DTOSTR_BUF_SIZE];

		return g_strdup(g_ascii_formatd(buffer, sizeof(buffer), "%.2f",
			json_node_get_double(node)));
	}
	return json_text(node);
}

/* An object of scalars fits one line. */
static gboolean
is_flat(JsonObject *object)
{
	g_autoptr(GList) members = json_object_get_members(object);
	GList *l;

	for (l = members; l != NULL; l = l->next) {
		JsonNode *node = json_object_get_member(object, l->data);

		if (JSON_NODE_HOLDS_OBJECT(node) || JSON_NODE_HOLDS_ARRAY(node))
			return FALSE;
	}
	return TRUE;
}

/* "key: value  key: value" */
static gchar *
flat_line(JsonObject *object)
{
	g_autoptr(GList) members = json_object_get_members(object);
	GString *line = g_string_new(NULL);
	GList *l;

	for (l = members; l != NULL; l = l->next) {
		g_autofree gchar *value = scalar_text(json_object_get_member(object, l->data));

		g_string_append_printf(line, "%s%s: %s", line->len > 0 ? "  " : "",
			(const gchar *)l->data, value);
	}
	return g_string_free(line, FALSE);
}

/* Any JSON as indented "key: value" lines. */
static void
print_human(JsonNode *node, guint indent, const gchar *key)
{
	g_autofree gchar *pad = g_strnfill(indent * 2, ' ');

	if (JSON_NODE_HOLDS_OBJECT(node)) {
		JsonObject *object = json_node_get_object(node);
		g_autoptr(GList) members = NULL;
		GList *l;

		if (key != NULL)
			g_print("%s%s:\n", pad, key);
		members = json_object_get_members(object);
		for (l = members; l != NULL; l = l->next)
			print_human(json_object_get_member(object, l->data),
				key != NULL ? indent + 1 : indent, l->data);
		return;
	}
	if (JSON_NODE_HOLDS_ARRAY(node)) {
		JsonArray *array = json_node_get_array(node);
		g_autofree gchar *inner = g_strnfill((key != NULL ? indent + 1 : indent) * 2, ' ');
		guint i;

		if (key != NULL)
			g_print("%s%s:%s\n", pad, key,
				json_array_get_length(array) == 0 ? " (none)" : "");
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonNode *item = json_array_get_element(array, i);

			if (JSON_NODE_HOLDS_OBJECT(item) && is_flat(json_node_get_object(item))) {
				g_autofree gchar *line = flat_line(json_node_get_object(item));

				g_print("%s- %s\n", inner, line);
			} else if (JSON_NODE_HOLDS_VALUE(item) || JSON_NODE_HOLDS_NULL(item)) {
				g_autofree gchar *value = scalar_text(item);

				g_print("%s- %s\n", inner, value);
			} else {
				g_print("%s-\n", inner);
				print_human(item, (key != NULL ? indent + 1 : indent) + 1, NULL);
			}
		}
		return;
	}
	{
		g_autofree gchar *value = scalar_text(node);

		if (key != NULL)
			g_print("%s%s: %s\n", pad, key, value);
		else
			g_print("%s%s\n", pad, value);
	}
}

static const gchar *
str_member(JsonObject *object, const gchar *name)
{
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return "";
	node = json_object_get_member(object, name);
	if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_STRING)
		return "";
	return json_node_get_string(node);
}

static gint64
int_member(JsonObject *object, const gchar *name)
{
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return 0;
	node = json_object_get_member(object, name);
	if (!JSON_NODE_HOLDS_VALUE(node) || json_node_get_value_type(node) != G_TYPE_INT64)
		return 0;
	return json_node_get_int(node);
}

static gboolean
bool_member(JsonObject *object, const gchar *name)
{
	JsonNode *node;

	if (object == NULL || !json_object_has_member(object, name))
		return FALSE;
	node = json_object_get_member(object, name);
	return JSON_NODE_HOLDS_VALUE(node) && json_node_get_value_type(node) == G_TYPE_BOOLEAN &&
		json_node_get_boolean(node);
}

/* "ID\tTITLE\tURI" for a view object (marked * active, + on screen,
 * ~ discarded: its page unloaded, since 0.10.0). */
static void
print_view(JsonObject *view, const gchar *indent)
{
	const gchar *title = str_member(view, "title");

	g_print("%s%s%" G_GINT64_FORMAT "\t%s\t%s\n", indent,
		bool_member(view, "active") ? "*" : bool_member(view, "visible") ? "+"
		: bool_member(view, "discarded") ? "~" : " ",
		int_member(view, "id"), *title != '\0' ? title : "-", str_member(view, "uri"));
}

static void
print_tree_nodes(JsonArray *nodes, guint depth)
{
	guint i;

	for (i = 0; nodes != NULL && i < json_array_get_length(nodes); i++) {
		JsonObject *node = json_array_get_object_element(nodes, i);
		g_autofree gchar *pad = g_strnfill(depth * 2, ' ');

		print_view(node, pad);
		if (json_object_has_member(node, "children") &&
		    JSON_NODE_HOLDS_ARRAY(json_object_get_member(node, "children")))
			print_tree_nodes(json_object_get_array_member(node, "children"), depth + 1);
	}
}

static void
print_panes(JsonObject *group)
{
	JsonArray *panes = json_object_has_member(group, "panes")
		? json_object_get_array_member(group, "panes") : NULL;
	guint i;

	g_print("window %" G_GINT64_FORMAT ": %s%s\n", int_member(group, "index"),
		str_member(group, "name"), bool_member(group, "current") ? " (current)" : "");
	for (i = 0; panes != NULL && i < json_array_get_length(panes); i++) {
		JsonObject *pane = json_array_get_object_element(panes, i);

		g_print("  %s%" G_GINT64_FORMAT ": view %" G_GINT64_FORMAT "\t%s\t%s%s\n",
			bool_member(pane, "active") ? "*" : " ", int_member(pane, "index"),
			int_member(pane, "view"), str_member(pane, "title"), str_member(pane, "uri"),
			bool_member(pane, "zoomed") ? "\t(zoomed)" : "");
	}
}

/* "ID\tSTATE\tPROGRESS\tSIZE\tFILENAME\tDESTINATION" for a download object
 * (downloads.list, download.cancel): PROGRESS is a percentage over a
 * known total, else "-"; SIZE is what arrived. */
static void
print_download(JsonObject *d)
{
	gint64 received = int_member(d, "received");
	gint64 total = int_member(d, "total");
	g_autofree gchar *formatted = g_format_size((guint64)MAX(received, 0));
	/* g_format_size() puts a no-break space before the unit; a table for
	 * cut/awk wants a plain one. */
	g_auto(GStrv) parts = g_strsplit(formatted, "\u00a0", -1);
	g_autofree gchar *size = g_strjoinv(" ", parts);
	g_autofree gchar *percent = total > 0
		? g_strdup_printf("%" G_GINT64_FORMAT "%%", MIN(received, total) * 100 / total)
		: g_strdup("-");
	const gchar *destination = str_member(d, "destination");

	g_print("%" G_GINT64_FORMAT "\t%s\t%s\t%s\t%s\t%s\n", int_member(d, "id"),
		str_member(d, "state"), percent, size, str_member(d, "filename"),
		*destination != '\0' ? destination : "-");
}

/* site: the key `site KEY` asks for alone (set by b_site(), printed by
 * print_site()). */
static const gchar *site_key_shown = NULL;

/* A site setting's JSON value as text: on/off, a number, a string,
 * "-" for none. */
static gchar *
site_value_text(JsonNode *node)
{
	if (node == NULL || JSON_NODE_HOLDS_NULL(node))
		return g_strdup("-");
	if (JSON_NODE_HOLDS_VALUE(node)) {
		GType type = json_node_get_value_type(node);

		if (type == G_TYPE_BOOLEAN)
			return g_strdup(json_node_get_boolean(node) ? "on" : "off");
		if (type == G_TYPE_DOUBLE) {
			gchar buf[G_ASCII_DTOSTR_BUF_SIZE];

			return g_strdup(g_ascii_formatd(buf, sizeof buf, "%.2f",
				json_node_get_double(node)));
		}
		if (type == G_TYPE_STRING)
			return g_strdup(*json_node_get_string(node) != '\0' ? json_node_get_string(node)
			                                                    : "(engine default)");
	}
	return json_to_string(node, FALSE);
}

/* site / site.get: "key  value  source" per setting (one row for
 * `site KEY`), after the site's name. */
static void
print_site(JsonObject *site)
{
	JsonObject *settings = json_object_get_object_member(site, "settings");
	const gchar *const *keys = gsurf_site_settings_list_keys();
	guint i;

	if (settings == NULL)
		return;
	if (site_key_shown == NULL)
		g_print("%s%s\n", str_member(site, "host"),
			bool_member(site, "saved") ? "" : "  (not saved: ephemeral session)");
	for (i = 0; keys[i] != NULL; i++) {
		JsonObject *entry;
		g_autofree gchar *value = NULL;

		if (site_key_shown != NULL && g_strcmp0(site_key_shown, keys[i]) != 0)
			continue;
		if (!json_object_has_member(settings, keys[i]))
			continue;
		entry = json_object_get_object_member(settings, keys[i]);
		value = site_value_text(json_object_get_member(entry, "value"));
		if (site_key_shown != NULL)
			g_print("%s\t%s\n", value, str_member(entry, "source"));
		else
			g_print("  %-15s %-18s %s\n", keys[i], value, str_member(entry, "source"));
	}
}

/* "ID\tON|OFF\tVERSION\tWORLD\tNAME[\tPROBLEM]" for a user script
 * (userscripts.list, userscripts.set, userscripts.install). */
static void
print_userscript(JsonObject *s)
{
	const gchar *problem = str_member(s, "problem");
	const gchar *version = str_member(s, "version");

	g_print("%s\t%s\t%s\t%s\t%s%s%s\n", str_member(s, "id"),
		bool_member(s, "enabled") ? "on" : "off", *version != '\0' ? version : "-",
		str_member(s, "world"), str_member(s, "name"),
		problem != NULL && *problem != '\0' ? "\t" : "",
		problem != NULL ? problem : "");
}

/* The human form of @result for command @name. */
static void
print_for(const gchar *name, JsonNode *result)
{
	JsonObject *object = JSON_NODE_HOLDS_OBJECT(result) ? json_node_get_object(result) : NULL;
	JsonArray *array = JSON_NODE_HOLDS_ARRAY(result) ? json_node_get_array(result) : NULL;
	guint i;

	/* 1. A view (open, nav, tab, move, ...). */
	if (object != NULL && json_object_has_member(object, "id") &&
	    json_object_has_member(object, "opener_id")) {
		print_view(object, "");
		return;
	}
	if (g_strcmp0(name, "tabs") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++)
			print_view(json_array_get_object_element(array, i), "");
		return;
	}
	if (g_strcmp0(name, "tree") == 0 && object != NULL) {
		print_tree_nodes(json_object_get_array_member(object, "tree"), 0);
		return;
	}
	if ((g_strcmp0(name, "panes") == 0 || g_strcmp0(name, "wmux") == 0 ||
	     g_strcmp0(name, "select-window") == 0 || g_strcmp0(name, "rename-window") == 0) &&
	    object != NULL) {
		print_panes(object);
		return;
	}
	if (g_strcmp0(name, "windows") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++)
			print_panes(json_array_get_object_element(array, i));
		return;
	}
	if (g_strcmp0(name, "downloads") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++)
			print_download(json_array_get_object_element(array, i));
		return;
	}
	if (g_strcmp0(name, "download-cancel") == 0 && object != NULL) {
		print_download(object);
		return;
	}
	if (g_strcmp0(name, "userscripts") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++)
			print_userscript(json_array_get_object_element(array, i));
		return;
	}
	if (g_strcmp0(name, "userscripts") == 0 && object != NULL &&
	    json_object_has_member(object, "id")) {
		print_userscript(object);
		return;
	}
	if (g_strcmp0(name, "containers") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonObject *c = json_array_get_object_element(array, i);

			g_print("%s\t%s\t%" G_GINT64_FORMAT " views%s\n", str_member(c, "id"),
				str_member(c, "name"), int_member(c, "n_views"),
				bool_member(c, "temporary") ? "\ttemporary" : "");
		}
		return;
	}
	if (g_strcmp0(name, "actions") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonObject *a = json_array_get_object_element(array, i);

			g_print("%s%s\n", str_member(a, "name"),
				bool_member(a, "allowed") ? "" : "\t(refused in kiosk mode)");
		}
		return;
	}
	if (g_strcmp0(name, "modules") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonObject *m = json_array_get_object_element(array, i);

			g_print("%-16s %-8s %s\n", str_member(m, "name"),
				bool_member(m, "active") ? "active" : "off", str_member(m, "description"));
		}
		return;
	}
	if (g_strcmp0(name, "methods") == 0 && array != NULL) {
		for (i = 0; i < json_array_get_length(array); i++) {
			JsonObject *m = json_array_get_object_element(array, i);

			g_print("%-22s %s\n", str_member(m, "name"), str_member(m, "params"));
		}
		return;
	}
	if (g_strcmp0(name, "mode") == 0 && object != NULL) {
		g_print("%s\n", str_member(object, "mode"));
		return;
	}
	if (g_strcmp0(name, "keymap") == 0 && object != NULL &&
	    json_object_has_member(object, "bindings")) {
		JsonArray *profiles = json_object_get_array_member(object, "profiles");
		JsonArray *bindings = json_object_get_array_member(object, "bindings");

		/* The profiles (* active), then the shown profile's bindings. */
		for (i = 0; profiles != NULL && i < json_array_get_length(profiles); i++) {
			JsonObject *p = json_array_get_object_element(profiles, i);

			g_print("%s %-10s %s\n", bool_member(p, "active") ? "*" : " ",
				str_member(p, "name"), str_member(p, "description"));
		}
		if (bindings != NULL && json_array_get_length(bindings) > 0)
			g_print("\n%s:\n", str_member(object, "profile"));
		for (i = 0; bindings != NULL && i < json_array_get_length(bindings); i++) {
			JsonObject *b = json_array_get_object_element(bindings, i);

			g_print("  %-14s %-7s %-34s %s\n", str_member(b, "keys"), str_member(b, "state"),
				str_member(b, "command"), str_member(b, "description"));
		}
		return;
	}
	if (g_strcmp0(name, "keymap") == 0 && object != NULL &&
	    json_object_has_member(object, "result")) {
		const gchar *pending = str_member(object, "pending");

		g_print("%s%s%s\n", str_member(object, "result"),
			pending != NULL && *pending != '\0' ? "\t" : "",
			pending != NULL ? pending : "");
		return;
	}
	if (g_strcmp0(name, "site") == 0 && object != NULL &&
	    json_object_has_member(object, "settings")) {
		print_site(object);
		return;
	}
	if (g_strcmp0(name, "site") == 0 && object != NULL &&
	    json_object_has_member(object, "sites")) {
		JsonArray *sites = json_object_get_array_member(object, "sites");

		for (i = 0; sites != NULL && i < json_array_get_length(sites); i++) {
			JsonObject *site = json_array_get_object_element(sites, i);
			JsonObject *settings = json_object_get_object_member(site, "settings");
			g_autoptr(GList) keys = settings != NULL ? json_object_get_members(settings)
			                                         : NULL;
			GList *l;

			g_print("%s", str_member(site, "host"));
			for (l = keys; l != NULL; l = l->next) {
				g_autofree gchar *value = site_value_text(
					json_object_get_member(settings, l->data));

				g_print("%s%s=%s", l == keys ? "\t" : ", ", (const gchar *)l->data, value);
			}
			g_print("\n");
		}
		return;
	}
	if (g_strcmp0(name, "3d-shot") == 0 && object != NULL) {
		g_print("%s\n", str_member(object, "path"));
		return;
	}
	if (g_str_has_prefix(name, "3d") && object != NULL
	    && json_object_has_member(object, "arrangement")) {
		g_print("%s  %s  %s%s%s  (%" G_GINT64_FORMAT " panels)\n",
			str_member(object, "mode"),
			bool_member(object, "history") ? "history"
			                               : str_member(object, "arrangement"),
			str_member(object, "environment"),
			bool_member(object, "reading") ? "  reading" : "",
			bool_member(object, "animating") ? "  moving" : "",
			json_object_get_int_member(object, "panels"));
		return;
	}
	if ((g_strcmp0(name, "screenshot") == 0 || g_strcmp0(name, "window-screenshot") == 0) &&
	    object != NULL) {
		g_print("%s\n", str_member(object, "path"));
		return;
	}
	if (g_strcmp0(name, "action") == 0 || g_strcmp0(name, "close") == 0 ||
	    g_strcmp0(name, "module") == 0) {
		if (object != NULL && json_object_has_member(object, "name") &&
		    json_object_has_member(object, "active"))
			g_print("%s %s\n", str_member(object, "name"),
				bool_member(object, "active") ? "active" : "off");
		else
			g_print("ok\n");
		return;
	}
	if (JSON_NODE_HOLDS_NULL(result)) {
		g_print("ok\n");
		return;
	}
	print_human(result, 0, NULL);
}

/* @text as a JSON string literal, quotes included. g_strescape() is no
 * JSON escaper: it writes non-ASCII as octal escapes ("\\303"), which
 * JSON does not have. */
static gchar *
json_string_literal(const gchar *text)
{
	g_autoptr(JsonNode) node = json_node_new(JSON_NODE_VALUE);

	json_node_set_string(node, text != NULL ? text : "");
	return json_to_string(node, FALSE);
}

/* Prints @result of command @name from @instance. */
static void
print_result(const gchar *name, const gchar *instance, JsonNode *result)
{
	if (opt_quiet)
		return;
	if (opt_json) {
		g_autofree gchar *text = json_text(result);

		if (opt_all) {
			g_autofree gchar *quoted = json_string_literal(instance);

			g_print("{\"instance\":%s,\"result\":%s}\n", quoted, text);
		} else {
			g_print("%s\n", text);
		}
		return;
	}
	if (opt_all)
		g_print("[%s]\n", instance);
	print_for(name, result);
}

/* ------------------------------------------------------------------ */
/* Commands                                                            */
/* ------------------------------------------------------------------ */

/* A command's words: positional arguments and --flags. */
typedef struct {
	GPtrArray  *args;    /* gchar* (borrowed) */
	GHashTable *flags;   /* name -> value ("" for a switch); borrowed / static */
	GPtrArray  *given;   /* name, value, name, value, ...: every flag in order, for
	                      * those that may be given more than once; borrowed */
} Words;

typedef gboolean (*BuildFunc) (Words *w, JsonObject *params, GError **error);

typedef struct {
	const gchar *name;
	const gchar *method;      /* NULL: handled locally / specially */
	const gchar *usage;
	const gchar *summary;
	gint         min_args;
	gint         max_args;    /* -1: any */
	gboolean     literal;     /* every word after the command is an argument */
	BuildFunc    build;
	const gchar *flags;       /* the --flags it takes, by space: "name", "name=" with a
	                           * value, "name|X" or "name|X=" with the short form -X */
} Command;

/* The flags of a command acting on one view. */
#define VIEW_FLAGS "view= index="

static gboolean
usage_error(GError **error, const gchar *format, ...) G_GNUC_PRINTF(2, 3);

static gboolean
usage_error(GError **error, const gchar *format, ...)
{
	va_list ap;
	g_autofree gchar *message = NULL;

	va_start(ap, format);
	message = g_strdup_vprintf(format, ap);
	va_end(ap);
	g_set_error_literal(error, G_OPTION_ERROR, G_OPTION_ERROR_BAD_VALUE, message);
	return FALSE;
}

/* A VIEW word as an integer member. */
static gboolean
set_id(JsonObject *params, const gchar *member, const gchar *text, GError **error)
{
	gchar *end = NULL;
	gint64 value;

	value = g_ascii_strtoll(text, &end, 10);
	if (text == NULL || *text == '\0' || end == NULL || *end != '\0')
		return usage_error(error, "'%s' is not a number", text != NULL ? text : "");
	json_object_set_int_member(params, member, value);
	return TRUE;
}

/* --view VIEW or --index N (a position, as `tabs -j` gives it), accepted
 * by every command acting on a view (VIEW_FLAGS). */
static gboolean
add_view_flag(Words *w, JsonObject *params, GError **error)
{
	const gchar *view = g_hash_table_lookup(w->flags, "view");
	const gchar *index = g_hash_table_lookup(w->flags, "index");

	if (view != NULL && index != NULL)
		return usage_error(error, "give --view or --index, not both");
	if (index != NULL)
		return set_id(params, "index", index, error);
	return view == NULL || set_id(params, "view", view, error);
}

/* Whether a flag picks a view. */
static gboolean
has_view_flag(Words *w)
{
	return g_hash_table_contains(w->flags, "view") || g_hash_table_contains(w->flags, "index");
}

static gboolean
b_view(Words *w, JsonObject *params, GError **error)
{
	return add_view_flag(w, params, error);
}

static gboolean
b_reload(Words *w, JsonObject *params, GError **error)
{
	if (g_hash_table_contains(w->flags, "hard"))
		json_object_set_boolean_member(params, "hard", TRUE);
	if (g_hash_table_contains(w->flags, "ignore-cors"))
		json_object_set_boolean_member(params, "ignore_cors", TRUE);
	return add_view_flag(w, params, error);
}

/* A URL word: an existing file becomes a file:// URI (relative to the
 * shell's directory, not gsurf's), anything else goes as typed. */
static gchar *
url_arg(const gchar *word)
{
	if (!g_str_has_prefix(word, "/") && !g_str_has_prefix(word, "./") &&
	    !g_str_has_prefix(word, "../") && !g_str_has_prefix(word, "~/"))
		if (strstr(word, "://") != NULL || !g_file_test(word, G_FILE_TEST_EXISTS))
			return g_strdup(word);
	{
		g_autofree gchar *home = g_str_has_prefix(word, "~/")
			? g_build_filename(g_get_home_dir(), word + 2, NULL) : NULL;
		g_autofree gchar *absolute = g_canonicalize_filename(home != NULL ? home : word,
			NULL);

		return g_filename_to_uri(absolute, NULL, NULL);
	}
}

static gboolean
b_open(Words *w, JsonObject *params, GError **error)
{
	const gchar *container = g_hash_table_lookup(w->flags, "container");
	const gchar *parent = g_hash_table_lookup(w->flags, "child-of");

	if (w->args->len > 0) {
		g_autofree gchar *uri = url_arg(g_ptr_array_index(w->args, 0));

		json_object_set_string_member(params, "uri", uri);
	}
	if (g_hash_table_contains(w->flags, "bg") || g_hash_table_contains(w->flags, "background"))
		json_object_set_boolean_member(params, "background", TRUE);
	if (container != NULL)
		json_object_set_string_member(params, "container", container);
	return parent == NULL || set_id(params, "parent", parent, error);
}

static gboolean
b_nav(Words *w, JsonObject *params, GError **error)
{
	g_autofree gchar *uri = url_arg(g_ptr_array_index(w->args, 0));

	json_object_set_string_member(params, "uri", uri);
	return add_view_flag(w, params, error);
}

/* An optional VIEW argument (else --view or --index). */
static gboolean
b_view_arg(Words *w, JsonObject *params, GError **error)
{
	if (w->args->len > 0 && has_view_flag(w))
		return usage_error(error, "give a VIEW, --view or --index, only one of them");
	if (w->args->len > 0)
		return set_id(params, "view", g_ptr_array_index(w->args, 0), error);
	return add_view_flag(w, params, error);
}

/* tab: a view has to be named. */
static gboolean
b_tab(Words *w, JsonObject *params, GError **error)
{
	if (w->args->len == 0 && !has_view_flag(w))
		return usage_error(error, "usage: gsurfctl tab VIEW|--index N");
	return b_view_arg(w, params, error);
}

static gboolean
b_download_cancel(Words *w, JsonObject *params, GError **error)
{
	return set_id(params, "id", g_ptr_array_index(w->args, 0), error);
}

static gboolean
b_move(Words *w, JsonObject *params, GError **error)
{
	static const gchar *const places[] = { "parent", "before", "after", "index", NULL };
	guint i;
	guint n = 0;

	if (!set_id(params, "view", g_ptr_array_index(w->args, 0), error))
		return FALSE;
	for (i = 0; places[i] != NULL; i++) {
		const gchar *value = g_hash_table_lookup(w->flags, places[i]);

		if (value == NULL)
			continue;
		n++;
		if (!set_id(params, places[i], value, error))
			return FALSE;
	}
	if (n != 1)
		return usage_error(error, "move needs exactly one of --parent, --before, --after "
			"and --index");
	return TRUE;
}

/* on/off (or true/false, yes/no, 1/0) */
static gboolean
parse_switch(const gchar *word, gboolean *out, GError **error)
{
	static const gchar *const yes[] = { "on", "true", "yes", "1", NULL };
	static const gchar *const no[] = { "off", "false", "no", "0", NULL };

	if (g_strv_contains(yes, word))
		*out = TRUE;
	else if (g_strv_contains(no, word))
		*out = FALSE;
	else
		return usage_error(error, "'%s' is not on or off", word);
	return TRUE;
}

static gboolean
b_collapse(Words *w, JsonObject *params, GError **error)
{
	gboolean on = TRUE;

	if (!set_id(params, "view", g_ptr_array_index(w->args, 0), error))
		return FALSE;
	if (w->args->len > 1 && !parse_switch(g_ptr_array_index(w->args, 1), &on, error))
		return FALSE;
	json_object_set_boolean_member(params, "collapsed", on);
	return TRUE;
}

static gboolean
b_reopen(Words *w, JsonObject *params, GError **error)
{
	if (!set_id(params, "view", g_ptr_array_index(w->args, 0), error))
		return FALSE;
	json_object_set_string_member(params, "container", g_ptr_array_index(w->args, 1));
	return TRUE;
}

/* All the arguments joined by spaces. */
static gchar *
joined(Words *w, guint from)
{
	GString *s = g_string_new(NULL);
	guint i;

	for (i = from; i < w->args->len; i++) {
		if (s->len > 0)
			g_string_append_c(s, ' ');
		g_string_append(s, g_ptr_array_index(w->args, i));
	}
	return g_string_free(s, FALSE);
}

/* ----- Automation (since 0.12.0) ----- */

static gboolean
has_flag(Words *w, const gchar *name)
{
	return g_hash_table_contains(w->flags, name);
}

static const gchar *
flag_value(Words *w, const gchar *name)
{
	return g_hash_table_lookup(w->flags, name);
}

/* All of standard input, read once: -a sends it to every instance. */
static GBytes *
read_stdin(void)
{
	static GBytes *input = NULL;
	GByteArray *bytes;
	guint8 buffer[65536];
	gsize n;

	if (input != NULL)
		return input;
	bytes = g_byte_array_new();
	while ((n = fread(buffer, 1, sizeof(buffer), stdin)) > 0)
		g_byte_array_append(bytes, buffer, (guint)n);
	input = g_byte_array_free_to_bytes(bytes);
	return input;
}

/* The contents of @name, "-" for standard input; NULL with @error set. */
static GBytes *
read_input(const gchar *name, GError **error)
{
	g_autoptr(GError) failed = NULL;
	gchar *data = NULL;
	gsize length = 0;

	if (strcmp(name, "-") == 0)
		return g_bytes_ref(read_stdin());
	if (!g_file_get_contents(name, &data, &length, &failed)) {
		usage_error(error, "%s", failed->message);
		return NULL;
	}
	return g_bytes_new_take(data, length);
}

/* @bytes as text, or NULL when they are none (not UTF-8, or with a NUL). */
static gchar *
bytes_text(GBytes *bytes)
{
	gsize length = 0;
	const gchar *data = g_bytes_get_data(bytes, &length);

	if (length > 0 && !g_utf8_validate(data, (gssize)length, NULL))
		return NULL;
	return g_strndup(data != NULL ? data : "", length);
}

/* --frame F: an id as a number, a site as it is. */
static gboolean
add_frame_flag(Words *w, JsonObject *params)
{
	const gchar *frame = flag_value(w, "frame");
	gchar *end = NULL;
	gint64 id;

	if (frame == NULL)
		return TRUE;
	id = g_ascii_strtoll(frame, &end, 10);
	if (*frame != '\0' && *end == '\0')
		json_object_set_int_member(params, "frame", id);
	else
		json_object_set_string_member(params, "frame", frame);
	return TRUE;
}

static gboolean
b_frame(Words *w, JsonObject *params, GError **error)
{
	return add_frame_flag(w, params) && add_view_flag(w, params, error);
}

/*
 * eval [--await] [--arg N=V]... [--argjson N=JSON]... [-f FILE|-] [JS].
 * The values travel as data: a quote in one cannot end a string of the
 * script.
 */
static gboolean
b_eval(Words *w, JsonObject *params, GError **error)
{
	g_autoptr(JsonObject) args = json_object_new();
	g_autofree gchar *script = NULL;
	const gchar *file = flag_value(w, "file");
	guint i;

	/* 1. The script. */
	if ((file != NULL) == (w->args->len > 0))
		return usage_error(error, "give the script as JS or with --file, %s",
			file != NULL ? "not both" : "one of them");
	if (file != NULL) {
		g_autoptr(GBytes) bytes = read_input(file, error);

		if (bytes == NULL)
			return FALSE;
		script = bytes_text(bytes);
		if (script == NULL)
			return usage_error(error, "%s is not UTF-8 text", file);
	} else {
		script = joined(w, 0);
	}
	json_object_set_string_member(params, "script", script);

	/* 2. Its parameters. */
	for (i = 0; i < w->given->len; i += 2) {
		const gchar *name = g_ptr_array_index(w->given, i);
		const gchar *value = g_ptr_array_index(w->given, i + 1);
		gboolean json = strcmp(name, "argjson") == 0;
		const gchar *eq = strchr(value, '=');
		g_autofree gchar *key = NULL;

		if (!json && strcmp(name, "arg") != 0)
			continue;
		if (eq == NULL || eq == value)
			return usage_error(error, "--%s takes NAME=VALUE", name);
		key = g_strndup(value, (gsize)(eq - value));
		if (json) {
			JsonNode *node = json_from_string(eq + 1, NULL);

			if (node == NULL)
				return usage_error(error, "--argjson %s: not JSON: %s", key, eq + 1);
			json_object_set_member(args, key, node);
		} else if (!g_utf8_validate(eq + 1, -1, NULL)) {
			return usage_error(error, "--arg %s: not UTF-8 text", key);
		} else {
			json_object_set_string_member(args, key, eq + 1);
		}
	}
	if (json_object_get_size(args) > 0)
		json_object_set_object_member(params, "args", g_steal_pointer(&args));
	if (has_flag(w, "await"))
		json_object_set_boolean_member(params, "await", TRUE);
	return b_frame(w, params, error);
}

/* wait [SEL] [--selector|--visible|--gone SEL] [--url GLOB] [--load]
 * [--js EXPR]; -T is how long. */
static gboolean
b_wait(Words *w, JsonObject *params, GError **error)
{
	static const gchar *const names[][2] = { { "selector", "selector" },
		{ "visible", "visible" }, { "gone", "gone" }, { "url", "uri" }, { "js", "js" } };
	gboolean any = has_flag(w, "load");
	guint i;

	if (w->args->len > 0) {
		if (has_flag(w, "selector"))
			return usage_error(error, "give the selector once");
		json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
		any = TRUE;
	}
	for (i = 0; i < G_N_ELEMENTS(names); i++) {
		if (!has_flag(w, names[i][0]))
			continue;
		json_object_set_string_member(params, names[i][1], flag_value(w, names[i][0]));
		any = TRUE;
	}
	if (!any)
		return usage_error(error, "wait for what? SELECTOR, --visible, --gone, --url, --load "
			"or --js");
	if (has_flag(w, "load"))
		json_object_set_boolean_member(params, "load", TRUE);
	json_object_set_double_member(params, "timeout", MAX(opt_timeout, 0.0));
	return b_frame(w, params, error);
}

/* "ctrl,shift" or "ctrl+shift" as the 'modifiers' array; gsurf checks the
 * names. */
static void
set_modifiers(JsonObject *params, const gchar *text)
{
	g_auto(GStrv) names = g_strsplit_set(text, ",+", -1);
	JsonArray *array = json_array_new();
	guint i;

	for (i = 0; names[i] != NULL; i++)
		if (*names[i] != '\0')
			json_array_add_string_element(array, names[i]);
	json_object_set_array_member(params, "modifiers", array);
}

static gboolean
b_click(Words *w, JsonObject *params, GError **error)
{
	static const gchar *const buttons[] = { "left", "middle", "right" };
	const gchar *at = flag_value(w, "at");
	const gchar *button = flag_value(w, "button");
	guint i;

	if ((at != NULL) == (w->args->len > 0))
		return usage_error(error, "click SELECTOR or click --at X,Y");
	if (at != NULL) {
		gchar *end = NULL;
		gdouble x = g_ascii_strtod(at, &end);
		gdouble y;

		if (end == at || *end != ',')
			return usage_error(error, "--at takes X,Y (pixels in the page's view)");
		at = end + 1;
		y = g_ascii_strtod(at, &end);
		if (end == at || *end != '\0')
			return usage_error(error, "--at takes X,Y (pixels in the page's view)");
		json_object_set_double_member(params, "x", x);
		json_object_set_double_member(params, "y", y);
	} else {
		json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
	}
	if (button != NULL) {
		for (i = 0; i < G_N_ELEMENTS(buttons); i++)
			if (strcmp(button, buttons[i]) == 0 || (button[0] == (gchar)('1' + i) &&
			                                        button[1] == '\0'))
				break;
		if (i == G_N_ELEMENTS(buttons))
			return usage_error(error, "--button is left, middle or right");
		json_object_set_int_member(params, "button", i + 1);
	}
	if (has_flag(w, "modifiers"))
		set_modifiers(params, flag_value(w, "modifiers"));
	return b_frame(w, params, error);
}

static gboolean
b_type(Words *w, JsonObject *params, GError **error)
{
	if (w->args->len == 2)
		json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
	json_object_set_string_member(params, "text",
		g_ptr_array_index(w->args, w->args->len - 1));
	if (has_flag(w, "clear"))
		json_object_set_boolean_member(params, "clear", TRUE);
	return b_frame(w, params, error);
}

/* key [MODIFIER+]...KEY: "Enter", "ctrl+a", "ctrl++". */
static gboolean
b_key(Words *w, JsonObject *params, GError **error)
{
	const gchar *word = g_ptr_array_index(w->args, 0);
	gsize length = strlen(word);
	const gchar *plus = length > 1 ? g_strrstr_len(word, (gssize)length - 1, "+") : NULL;

	if (plus != NULL) {
		g_autofree gchar *modifiers = g_strndup(word, (gsize)(plus - word));

		set_modifiers(params, modifiers);
		word = plus + 1;
	}
	json_object_set_string_member(params, "key", word);
	return add_view_flag(w, params, error);
}

/* One line from the terminal, not shown while it is typed. */
static gchar *
prompt_secret(void)
{
	struct termios old;
	struct termios silent;
	gchar line[4096];
	gboolean read_one;

	if (tcgetattr(STDIN_FILENO, &old) != 0)
		return NULL;
	silent = old;
	silent.c_lflag &= (tcflag_t)~ECHO;
	g_printerr("Secret: ");
	tcsetattr(STDIN_FILENO, TCSAFLUSH, &silent);
	read_one = fgets(line, sizeof(line), stdin) != NULL;
	tcsetattr(STDIN_FILENO, TCSAFLUSH, &old);
	g_printerr("\n");
	return read_one ? g_strdup(line) : NULL;
}

/* fill SEL [--submit] [--host H]: the secret comes from standard input,
 * never from the command line, which every process can read (ps). */
static gboolean
b_fill(Words *w, JsonObject *params, GError **error)
{
	static gchar *secret = NULL;   /* asked for once: -a fills every instance */
	gsize length;

	if (secret == NULL)
		secret = isatty(STDIN_FILENO) ? prompt_secret() : bytes_text(read_stdin());
	if (secret == NULL)
		return usage_error(error, "no secret on standard input");
	length = strlen(secret);
	if (length > 0 && secret[length - 1] == '\n')
		secret[--length] = '\0';
	if (length > 0 && secret[length - 1] == '\r')
		secret[--length] = '\0';
	if (length == 0)
		return usage_error(error, "no secret on standard input");
	json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
	json_object_set_string_member(params, "text", secret);
	if (has_flag(w, "submit"))
		json_object_set_boolean_member(params, "submit", TRUE);
	if (has_flag(w, "host"))
		json_object_set_string_member(params, "host", flag_value(w, "host"));
	return add_view_flag(w, params, error);
}

/* The arguments from @from on, as array member @name; @paths: made
 * absolute, gsurf's directory is not the shell's. */
static void
set_list(Words *w, JsonObject *params, guint from, const gchar *name, gboolean paths)
{
	JsonArray *array = json_array_new();
	guint i;

	for (i = from; i < w->args->len; i++) {
		const gchar *word = g_ptr_array_index(w->args, i);
		g_autofree gchar *path = paths ? g_canonicalize_filename(word, NULL) : NULL;

		json_array_add_string_element(array, path != NULL ? path : word);
	}
	json_object_set_array_member(params, name, array);
}

static gboolean
b_select(Words *w, JsonObject *params, GError **error)
{
	json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
	set_list(w, params, 1, "value", FALSE);
	return b_frame(w, params, error);
}

static gboolean
b_upload(Words *w, JsonObject *params, GError **error)
{
	json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
	set_list(w, params, 1, "files", TRUE);
	return b_frame(w, params, error);
}

static gboolean
b_check(Words *w, JsonObject *params, GError **error)
{
	gboolean on = TRUE;

	if (w->args->len > 1 && !parse_switch(g_ptr_array_index(w->args, 1), &on, error))
		return FALSE;
	json_object_set_string_member(params, "selector", g_ptr_array_index(w->args, 0));
	json_object_set_boolean_member(params, "checked", on);
	return b_frame(w, params, error);
}

/*
 * request [METHOD] URL [-H 'NAME: VALUE']... [-d DATA|@FILE|-] ...: named
 * like curl's options where they do the same. As there, data without a
 * Content-Type is a form.
 */
static gboolean
b_request(Words *w, JsonObject *params, GError **error)
{
	JsonObject *headers = json_object_new();
	const gchar *data = flag_value(w, "data");
	const gchar *method = flag_value(w, "method");
	gboolean typed = FALSE;
	guint i;

	json_object_set_object_member(params, "headers", headers);
	if (w->args->len == 2) {
		if (method != NULL)
			return usage_error(error, "give the method once");
		method = g_ptr_array_index(w->args, 0);
	}
	if (method != NULL)
		json_object_set_string_member(params, "method", method);
	json_object_set_string_member(params, "url",
		g_ptr_array_index(w->args, w->args->len - 1));

	/* 1. The headers; one given twice is a list. */
	for (i = 0; i < w->given->len; i += 2) {
		const gchar *header = g_ptr_array_index(w->given, i + 1);
		const gchar *colon;
		g_autofree gchar *name = NULL;
		g_autofree gchar *value = NULL;

		if (strcmp(g_ptr_array_index(w->given, i), "header") != 0)
			continue;
		colon = strchr(header, ':');
		if (colon == NULL || colon == header)
			return usage_error(error, "-H takes 'NAME: VALUE', not '%s'", header);
		name = g_strstrip(g_strndup(header, (gsize)(colon - header)));
		value = g_strstrip(g_strdup(colon + 1));
		if (json_object_has_member(headers, name)) {
			g_autofree gchar *both = g_strconcat(json_object_get_string_member(headers, name),
				", ", value, NULL);

			json_object_set_string_member(headers, name, both);
		} else {
			json_object_set_string_member(headers, name, value);
		}
		typed = typed || g_ascii_strcasecmp(name, "content-type") == 0;
	}

	/* 2. The body: text, or base64 for what is none. */
	if (data != NULL) {
		g_autoptr(GBytes) bytes = NULL;
		g_autofree gchar *text = NULL;
		gsize length = 0;

		if (data[0] == '@' || strcmp(data, "-") == 0)
			bytes = read_input(data[0] == '@' ? data + 1 : data, error);
		else
			bytes = g_bytes_new(data, strlen(data));
		if (bytes == NULL)
			return FALSE;
		text = bytes_text(bytes);
		if (text != NULL && strlen(text) == g_bytes_get_size(bytes)) {
			json_object_set_string_member(params, "body", text);
		} else {
			const guchar *raw = g_bytes_get_data(bytes, &length);
			g_autofree gchar *encoded = g_base64_encode(raw, length);

			json_object_set_string_member(params, "body_base64", encoded);
		}
		if (!typed)
			json_object_set_string_member(headers, "Content-Type",
				"application/x-www-form-urlencoded");
	}
	if (has_flag(w, "credentials"))
		json_object_set_string_member(params, "credentials", flag_value(w, "credentials"));
	if (has_flag(w, "ignore-cors"))
		json_object_set_boolean_member(params, "ignore_cors", TRUE);
	return add_view_flag(w, params, error);
}

static gboolean
b_cookies(Words *w, JsonObject *params, GError **error)
{
	if (has_flag(w, "all")) {
		if (w->args->len > 0)
			return usage_error(error, "cookies URL or cookies --all, not both");
		if (has_flag(w, "header"))
			return usage_error(error, "--header is for one address, not --all");
		json_object_set_boolean_member(params, "all", TRUE);
	} else if (w->args->len > 0) {
		json_object_set_string_member(params, "uri", g_ptr_array_index(w->args, 0));
	}
	if (has_flag(w, "header") && has_flag(w, "netscape"))
		return usage_error(error, "--header or --netscape, not both");
	return add_view_flag(w, params, error);
}

/* watch [TOPIC]... [--view VIEW] [--show-secrets] [--bodies]; the flags
 * are the network topic's, which gsurf checks. */
static gboolean
b_watch(Words *w, JsonObject *params, GError **error)
{
	set_list(w, params, 0, "topics", FALSE);
	if (has_flag(w, "show-secrets"))
		json_object_set_boolean_member(params, "show_secrets", TRUE);
	if (has_flag(w, "bodies"))
		json_object_set_boolean_member(params, "bodies", TRUE);
	return !has_flag(w, "view") || set_id(params, "view", flag_value(w, "view"), error);
}

static gboolean
b_screenshot(Words *w, JsonObject *params, GError **error)
{
	g_autofree gchar *path = g_canonicalize_filename(g_ptr_array_index(w->args, 0), NULL);

	json_object_set_string_member(params, "path", path);
	return add_view_flag(w, params, error);
}

/* window-screenshot FILE: the whole window, so no --view. */
static gboolean
b_window_screenshot(Words *w, JsonObject *params, GError **error)
{
	g_autofree gchar *path = g_canonicalize_filename(g_ptr_array_index(w->args, 0), NULL);

	(void)error;
	json_object_set_string_member(params, "path", path);
	return TRUE;
}

/* --- the --lrg=3d scene ------------------------------------------------ */

/* 3d-arrange [ID] / 3d-env [ID]: no ID steps to the next one. */
static gboolean
b_3d_arrange(Words *w, JsonObject *params, GError **error)
{
	(void)error;
	if (w->args->len > 0)
		json_object_set_string_member(params, "arrangement",
			g_ptr_array_index(w->args, 0));
	return TRUE;
}

static gboolean
b_3d_env(Words *w, JsonObject *params, GError **error)
{
	(void)error;
	if (w->args->len > 0)
		json_object_set_string_member(params, "environment",
			g_ptr_array_index(w->args, 0));
	return TRUE;
}

/* 3d-reading / 3d-history [on|off]: no word toggles. */
static gboolean
b_3d_switch(Words *w, JsonObject *params, GError **error)
{
	gboolean on;

	if (w->args->len == 0)
		return TRUE;
	if (!parse_switch(g_ptr_array_index(w->args, 0), &on, error))
		return FALSE;
	json_object_set_boolean_member(params, "enabled", on);
	return TRUE;
}

/* 3d-pin [on|off] [--placement "X Y Z YAW W H"] [--view VIEW] */
static gboolean
b_3d_pin(Words *w, JsonObject *params, GError **error)
{
	const gchar *placement = g_hash_table_lookup(w->flags, "placement");

	if (!b_3d_switch(w, params, error))
		return FALSE;
	if (placement != NULL)
		json_object_set_string_member(params, "placement", placement);
	return add_view_flag(w, params, error);
}

/* A number word for 3d-camera. */
static gboolean
set_number(JsonObject *params, const gchar *member, const gchar *text, GError **error)
{
	gchar *end = NULL;
	gdouble value = g_ascii_strtod(text, &end);

	if (*text == '\0' || end == NULL || *end != '\0')
		return usage_error(error, "'%s' is not a number", text);
	json_object_set_double_member(params, member, value);
	return TRUE;
}

/* 3d-camera orbit YAW [PITCH] | zoom FACTOR | reset | overview |
 *           save NAME | restore NAME */
static gboolean
b_3d_camera(Words *w, JsonObject *params, GError **error)
{
	const gchar *op = g_ptr_array_index(w->args, 0);
	const gchar *a1 = w->args->len > 1 ? g_ptr_array_index(w->args, 1) : NULL;
	const gchar *a2 = w->args->len > 2 ? g_ptr_array_index(w->args, 2) : NULL;

	json_object_set_string_member(params, "op", op);
	if (g_strcmp0(op, "orbit") == 0) {
		if (a1 == NULL)
			return usage_error(error, "3d-camera orbit YAW [PITCH] (degrees)");
		return set_number(params, "yaw", a1, error)
		    && (a2 == NULL || set_number(params, "pitch", a2, error));
	}
	if (g_strcmp0(op, "zoom") == 0) {
		if (a1 == NULL)
			return usage_error(error, "3d-camera zoom FACTOR (<1 closer, >1 away)");
		return set_number(params, "factor", a1, error);
	}
	if (g_strcmp0(op, "save") == 0 || g_strcmp0(op, "restore") == 0) {
		if (a1 == NULL)
			return usage_error(error, "3d-camera %s NAME", op);
		json_object_set_string_member(params, "name", a1);
		return TRUE;
	}
	if (g_strcmp0(op, "reset") == 0 || g_strcmp0(op, "overview") == 0)
		return TRUE;
	return usage_error(error, "unknown camera op '%s' (orbit, zoom, reset, overview, save, "
		"restore)", op);
}

static gboolean
b_3d_shot(Words *w, JsonObject *params, GError **error)
{
	g_autofree gchar *path = g_canonicalize_filename(g_ptr_array_index(w->args, 0), NULL);

	(void)error;
	json_object_set_string_member(params, "path", path);
	return TRUE;
}

static gboolean
b_action(Words *w, JsonObject *params, GError **error)
{
	json_object_set_string_member(params, "name", g_ptr_array_index(w->args, 0));
	return add_view_flag(w, params, error);
}

static gboolean
b_panes(Words *w, JsonObject *params, GError **error)
{
	const gchar *window = g_hash_table_lookup(w->flags, "window");

	if (w->args->len > 0 && window != NULL)
		return usage_error(error, "give N or --window N, not both");
	if (w->args->len > 0)
		window = g_ptr_array_index(w->args, 0);
	return window == NULL || set_id(params, "window", window, error);
}

static gboolean
b_wmux(Words *w, JsonObject *params, GError **error)
{
	g_autofree gchar *command = joined(w, 0);

	(void)error;
	json_object_set_string_member(params, "command", command);
	return TRUE;
}

static gboolean
b_select_window(Words *w, JsonObject *params, GError **error)
{
	return set_id(params, "window", g_ptr_array_index(w->args, 0), error);
}

static gboolean
b_rename_window(Words *w, JsonObject *params, GError **error)
{
	if (!set_id(params, "window", g_ptr_array_index(w->args, 0), error))
		return FALSE;
	if (w->args->len > 1) {
		g_autofree gchar *name = joined(w, 1);

		json_object_set_string_member(params, "name", name);
	}
	return TRUE;
}

static gboolean
b_config(Words *w, JsonObject *params, GError **error)
{
	(void)error;
	if (w->args->len > 0)
		json_object_set_string_member(params, "key", g_ptr_array_index(w->args, 0));
	return TRUE;
}

static gboolean
b_module(Words *w, JsonObject *params, GError **error)
{
	gboolean on = TRUE;

	json_object_set_string_member(params, "name", g_ptr_array_index(w->args, 0));
	if (w->args->len > 1) {
		if (!parse_switch(g_ptr_array_index(w->args, 1), &on, error))
			return FALSE;
		json_object_set_boolean_member(params, "enabled", on);
	}
	return TRUE;
}

static gboolean
b_mode(Words *w, JsonObject *params, GError **error)
{
	/* printing it is about the window, not a view */
	if (w->args->len == 0 && has_view_flag(w))
		return usage_error(error, "mode takes --view and --index only to set the mode");
	if (w->args->len > 0)
		json_object_set_string_member(params, "mode", g_ptr_array_index(w->args, 0));
	return add_view_flag(w, params, error);
}

/* keymap: no argument (keymap.get), PROFILE (keymap.set_profile),
 * show PROFILE, bind PROFILE STATE KEYS COMMAND..., unbind PROFILE STATE
 * KEYS, press KEYS... The method is chosen in run_command(). */
static gboolean
b_keymap(Words *w, JsonObject *params, GError **error)
{
	const gchar *verb = w->args->len > 0 ? g_ptr_array_index(w->args, 0) : NULL;

	if (verb == NULL)
		return TRUE;
	if (g_strcmp0(verb, "show") == 0) {
		if (w->args->len != 2)
			return usage_error(error, "keymap show PROFILE");
		json_object_set_string_member(params, "profile", g_ptr_array_index(w->args, 1));
		return TRUE;
	}
	if (g_strcmp0(verb, "bind") == 0 || g_strcmp0(verb, "unbind") == 0) {
		gboolean bind = g_strcmp0(verb, "bind") == 0;

		if (w->args->len < (bind ? 5u : 4u) || (!bind && w->args->len != 4))
			return usage_error(error, bind ? "keymap bind PROFILE STATE 'KEYS' COMMAND..."
			                               : "keymap unbind PROFILE STATE 'KEYS'");
		json_object_set_string_member(params, "profile", g_ptr_array_index(w->args, 1));
		json_object_set_string_member(params, "state", g_ptr_array_index(w->args, 2));
		json_object_set_string_member(params, "keys", g_ptr_array_index(w->args, 3));
		if (bind) {
			g_autofree gchar *command = joined(w, 4);

			json_object_set_string_member(params, "command", command);
		}
		return TRUE;
	}
	if (g_strcmp0(verb, "press") == 0) {
		g_autofree gchar *keys = NULL;

		if (w->args->len < 2)
			return usage_error(error, "keymap press 'KEYS'");
		keys = joined(w, 1);
		json_object_set_string_member(params, "keys", keys);
		return TRUE;
	}
	if (w->args->len != 1)
		return usage_error(error, "keymap [PROFILE|show PROFILE|bind ...|unbind ...|press ...]");
	json_object_set_string_member(params, "profile", verb);
	return TRUE;
}

/*
 * b_site:
 *
 * site [HOST] [KEY [VALUE|default]], site list, site reset [HOST]. The
 * first word is the host unless it is a setting's name; VALUE "default"
 * forgets the choice. The method is chosen in run_command() from the
 * same words (site_method()).
 */
static gboolean
b_site(Words *w, JsonObject *params, GError **error)
{
	guint n = w->args->len, at = 0;
	const gchar *first = n > 0 ? g_ptr_array_index(w->args, 0) : NULL;

	if (g_strcmp0(first, "list") == 0)
		return (n == 1 && !has_view_flag(w)) || usage_error(error, "site list");
	if (g_strcmp0(first, "reset") == 0) {
		if (n > 2 || (n == 2 && has_view_flag(w)))
			return usage_error(error, "site reset [HOST|--view VIEW|--index N]");
		if (n == 2)
			json_object_set_string_member(params, "host", g_ptr_array_index(w->args, 1));
		return add_view_flag(w, params, error);
	}

	/* [HOST] KEY [VALUE] */
	if (first != NULL && !gsurf_site_settings_key_is_valid(first)) {
		if (has_view_flag(w))
			return usage_error(error, "give a HOST, or the site's tab with --view or "
				"--index, not both");
		json_object_set_string_member(params, "host", first);
		at = 1;
	}
	if (at < n) {
		const gchar *key = g_ptr_array_index(w->args, at);

		if (!gsurf_site_settings_key_is_valid(key)) {
			g_autofree gchar *keys = g_strjoinv(", ",
				(gchar **)gsurf_site_settings_list_keys());

			return usage_error(error, "'%s' is not a site setting (%s)", key, keys);
		}
		json_object_set_string_member(params, "key", key);
		site_key_shown = key;
	}
	if (at + 1 < n) {
		const gchar *value = g_ptr_array_index(w->args, at + 1);

		if (at + 2 < n)
			return usage_error(error, "site [HOST] [KEY [VALUE|default]] (quote a value "
				"with spaces)");
		if (g_strcmp0(value, "default") == 0)
			json_object_set_null_member(params, "value");
		else
			json_object_set_string_member(params, "value", value);
		site_key_shown = NULL;
	}
	return add_view_flag(w, params, error);
}

/* The method of a `site` command line (see b_site()). */
static const gchar *
site_method(Words *w)
{
	guint n = w->args->len;
	const gchar *first = n > 0 ? g_ptr_array_index(w->args, 0) : NULL;
	guint at = (first != NULL && !gsurf_site_settings_key_is_valid(first)) ? 1 : 0;

	if (g_strcmp0(first, "list") == 0)
		return "site.list";
	if (g_strcmp0(first, "reset") == 0)
		return "site.reset";
	return at + 1 < n ? "site.set" : "site.get";
}

/* userscripts: no argument or `list` (userscripts.list), `enable ID`,
 * `disable ID` (userscripts.set), `install URL|FILE`
 * (userscripts.install), `reload` (userscripts.reload). The method is
 * chosen in run_command(). */
static gboolean
b_userscripts(Words *w, JsonObject *params, GError **error)
{
	const gchar *verb = w->args->len > 0 ? g_ptr_array_index(w->args, 0) : NULL;
	const gchar *arg = w->args->len > 1 ? g_ptr_array_index(w->args, 1) : NULL;

	if (verb == NULL || g_strcmp0(verb, "list") == 0 || g_strcmp0(verb, "reload") == 0) {
		if (w->args->len > 1)
			return usage_error(error, "userscripts [list|reload]");
		return TRUE;
	}
	if (g_strcmp0(verb, "enable") == 0 || g_strcmp0(verb, "disable") == 0) {
		if (w->args->len != 2)
			return usage_error(error, "userscripts %s ID", verb);
		json_object_set_string_member(params, "id", arg);
		json_object_set_boolean_member(params, "enabled", g_strcmp0(verb, "enable") == 0);
		return TRUE;
	}
	if (g_strcmp0(verb, "install") == 0) {
		g_autofree gchar *path = NULL;

		if (w->args->len != 2)
			return usage_error(error, "userscripts install URL|FILE");
		/* A URL as is; a file made absolute (the browser's working
		 * directory is not this one). */
		if (strstr(arg, "://") != NULL) {
			json_object_set_string_member(params, "url", arg);
			return TRUE;
		}
		path = g_canonicalize_filename(arg, NULL);
		json_object_set_string_member(params, "path", path);
		return TRUE;
	}
	return usage_error(error, "userscripts [list | enable ID | disable ID | install URL|FILE "
		"| reload]");
}

static const Command commands[] = {
	{ "list", NULL, "list [--names]", "the running instances: pid, name, views, active page",
	  0, 0, FALSE, NULL, "names" },
	{ "info", "instance.info", "info", "this instance: pid, version, backend, name, kiosk, "
	  "windows, views, the active page, focused_at", 0, 0, FALSE, NULL, NULL },
	{ "open", "open", "open [URL] [--bg] [--container ID] [--child-of VIEW]",
	  "open URL (default: the new-view page) in a new tab, focused unless --bg; a file path "
	  "opens as file://; --child-of puts it under VIEW in the tab tree", 0, 1, FALSE, b_open, "bg background container= child-of=" },
	{ "nav", "navigate", "nav URL [--view VIEW|--index N]", "load URL in the view", 1, 1, FALSE, b_nav, VIEW_FLAGS },
	{ "back", "back", "back [--view VIEW|--index N]", "go back", 0, 0, FALSE, b_view, VIEW_FLAGS },
	{ "forward", "forward", "forward [--view VIEW|--index N]", "go forward", 0, 0, FALSE, b_view, VIEW_FLAGS },
	{ "reload", "reload", "reload [--hard] [--ignore-cors] [--view VIEW|--index N]",
	  "reload (--hard bypasses the cache; --ignore-cors loads this one document without "
	  "CORS, to see whether that is what breaks it: only on pages you trust)",
	  0, 0, FALSE, b_reload, "hard ignore-cors " VIEW_FLAGS },
	{ "stop", "stop", "stop [--view VIEW|--index N]", "stop loading", 0, 0, FALSE, b_view, VIEW_FLAGS },
	{ "tabs", "views.list", "tabs", "the views: id, title, URI (* active, + on screen)",
	  0, 0, FALSE, NULL, NULL },
	{ "tab", "views.activate", "tab VIEW|--index N",
	  "switch to VIEW (or to the tab at position N)", 0, 1, FALSE, b_tab, VIEW_FLAGS },
	{ "close", "views.close", "close [VIEW|--index N]", "close VIEW (default: the active one)",
	  0, 1, FALSE, b_view_arg, VIEW_FLAGS },
	{ "tree", "tree.get", "tree", "the tab tree (indented)", 0, 0, FALSE, NULL, NULL },
	{ "move", "tree.move", "move VIEW --parent P|--before V|--after V|--index N",
	  "move VIEW and its subtree in the tab tree (--parent 0: a root at the end)",
	  1, 1, FALSE, b_move, "parent= before= after= index=" },
	{ "collapse", "tree.collapse", "collapse VIEW [on|off]",
	  "fold (or unfold) VIEW's subtree in the tab sidebar", 1, 2, FALSE, b_collapse, NULL },
	{ "containers", "containers.list", "containers", "the containers: id, name, views",
	  0, 0, FALSE, NULL, NULL },
	{ "reopen", "containers.reopen", "reopen VIEW CONTAINER",
	  "reopen VIEW in CONTAINER (an id, temporary or default); prints the new view",
	  2, 2, FALSE, b_reopen, NULL },
	{ "downloads", "downloads.list", "downloads", "the downloads: id, state, progress, size, "
	  "file name, destination (needs the downloads module)", 0, 0, FALSE, NULL, NULL },
	{ "download-cancel", "download.cancel", "download-cancel ID",
	  "cancel the running download ID (an id from downloads)", 1, 1, FALSE, b_download_cancel, NULL },
	{ "userscripts", NULL, "userscripts [list | enable ID | disable ID | install URL|FILE | "
	  "reload]", "the user scripts (id, on/off, version, world, name, problem); enable or "
	  "disable one; install one without asking; read them again (needs the userscripts "
	  "module)", 0, 2, FALSE, b_userscripts, NULL },
	{ "title", "page.title", "title [--view VIEW|--index N]", "the page title", 0, 0, FALSE, b_view, VIEW_FLAGS },
	{ "uri", "page.uri", "uri [--view VIEW|--index N]", "the page URI", 0, 0, FALSE, b_view, VIEW_FLAGS },
	{ "text", "page.text", "text [--frame F] [--view VIEW|--index N]",
	  "the page's rendered text, or a frame's", 0, 0, FALSE, b_frame, "frame= " VIEW_FLAGS },
	{ "frames", "page.frames", "frames [--view VIEW|--index N]",
	  "the page's frames: id, address, place (needs the frames module)", 0, 0, FALSE, b_view,
	  VIEW_FLAGS },
	{ "eval", "page.eval", "eval [--await] [--arg NAME=VALUE]... [--argjson NAME=JSON]... "
	  "[--frame F] [--view VIEW|--index N] JS|-f FILE",
	  "run JS (or FILE, - for standard input) in the page and print its value; --await waits "
	  "for a promise (statements then give their value with return); --arg values are "
	  "args.NAME in the script", 0, -1, TRUE, b_eval,
	  "await file|f= arg= argjson= frame= " VIEW_FLAGS },
	{ "wait", "page.wait", "wait [SELECTOR] [--visible SELECTOR] [--gone SELECTOR] [--url GLOB] "
	  "[--load] [--js EXPR] [--frame F] [--view VIEW|--index N]",
	  "wait until all of it holds: something matches, is shown, is gone, the address matches, "
	  "the page has loaded, EXPR is true (its value is printed); -T SECONDS is how long, and "
	  "exit status 5 says that it did not come", 0, 1, FALSE, b_wait,
	  "selector= visible= gone= url= load js= frame= " VIEW_FLAGS },
	{ "click", "page.click", "click SELECTOR|--at X,Y [--button left|middle|right] "
	  "[--modifiers ctrl,shift,alt,super] [--frame F] [--view VIEW|--index N]",
	  "click an element, or a point of the page's view", 0, 1, FALSE, b_click,
	  "at= button= modifiers= frame= " VIEW_FLAGS },
	{ "type", "page.type", "type [SELECTOR] TEXT [--clear] [--frame F] [--view VIEW|--index N]",
	  "type TEXT into an element, or where the focus is; --clear empties it first (passwords: "
	  "see fill)", 1, 2, FALSE, b_type, "clear frame= " VIEW_FLAGS },
	{ "key", "page.key", "key [MODIFIER+]KEY [--view VIEW|--index N]",
	  "press a key where the focus is: Enter, Tab, Escape, ArrowDown, ctrl+a", 1, 1, FALSE,
	  b_key, VIEW_FLAGS },
	{ "fill", "page.fill_secret", "fill SELECTOR [--submit] [--host HOST] "
	  "[--view VIEW|--index N]",
	  "type a secret, read from standard input, into a field; --submit presses Enter; --host "
	  "refuses on another site. Screenshots and scripts are refused until the page navigates "
	  "away", 1, 1, FALSE, b_fill, "submit host= " VIEW_FLAGS },
	{ "select", "page.select", "select SELECTOR VALUE... [--frame F] [--view VIEW|--index N]",
	  "choose in a <select>, by an option's value or its label", 2, -1, FALSE, b_select,
	  "frame= " VIEW_FLAGS },
	{ "check", "page.check", "check SELECTOR [on|off] [--frame F] [--view VIEW|--index N]",
	  "set a checkbox, radio button or switch", 1, 2, FALSE, b_check, "frame= " VIEW_FLAGS },
	{ "upload", "page.upload", "upload SELECTOR FILE... [--frame F] [--view VIEW|--index N]",
	  "put files into a file field", 2, -1, FALSE, b_upload, "frame= " VIEW_FLAGS },
	{ "request", "page.request", "request [METHOD] URL [-H 'NAME: VALUE']... "
	  "[-d DATA|@FILE|-] [--credentials same-origin|include|omit] [--ignore-cors] [--include] "
	  "[-o FILE] [--fail] [--view VIEW|--index N]",
	  "send a request as the page would (its session, its CORS) and print the body; "
	  "--ignore-cors reads what CORS would refuse; --include prints status and headers; "
	  "--fail exits 1 on a status of 400 or more", 1, 2, FALSE, b_request,
	  "method|X= header|H= data|d= credentials= ignore-cors include output|o= fail " VIEW_FLAGS },
	{ "cookies", "cookies.list", "cookies [URL|--all] [--header|--netscape] "
	  "[--view VIEW|--index N]",
	  "the cookies for the page (or URL, or all of the container's), values and HttpOnly ones "
	  "included; --header: as a Cookie header; --netscape: as a curl cookie file", 0, 1, FALSE,
	  b_cookies, "all header netscape " VIEW_FLAGS },
	{ "screenshot", "page.screenshot", "screenshot FILE [--view VIEW|--index N]",
	  "write a PNG of the visible page to FILE", 1, 1, FALSE, b_screenshot, VIEW_FLAGS },
	{ "window-screenshot", "window.screenshot", "window-screenshot FILE",
	  "write a PNG of the whole window (page, tabs, address bar, minibuffer) to FILE", 1, 1,
	  FALSE, b_window_screenshot, NULL },
	{ "3d", "lrg.state", "3d", "the --lrg=3d scene: arrangement, environment, reading, "
	  "history, panels, pinned tabs, camera bookmarks", 0, 0, FALSE, NULL, NULL },
	{ "3d-arrange", "lrg.arrange", "3d-arrange [ID]", "set the tab arrangement (carousel, "
	  "grid, free, single-panel, stack); no ID: the next one", 0, 1, FALSE, b_3d_arrange, NULL },
	{ "3d-env", "lrg.environment", "3d-env [ID]", "set the environment (studio, sky, "
	  "workshop, cockpit, void); no ID: the next one", 0, 1, FALSE, b_3d_env, NULL },
	{ "3d-reading", "lrg.reading", "3d-reading [on|off]", "read the active tab head-on, "
	  "pixel-exact (no on/off: toggle)", 0, 1, FALSE, b_3d_switch, NULL },
	{ "3d-history", "lrg.history", "3d-history [on|off]", "show the active tab's history "
	  "as a stack of pages (no on/off: toggle)", 0, 1, FALSE, b_3d_switch, NULL },
	{ "3d-focus", "lrg.focus", "3d-focus [VIEW|--index N]", "make VIEW active and fly the camera to "
	  "it", 0, 1, FALSE, b_view_arg, VIEW_FLAGS },
	{ "3d-pin", "lrg.pin", "3d-pin [on|off] [--placement \"X Y Z YAW W H\"] "
	  "[--view VIEW|--index N]",
	  "pin a tab's panel where it is or at a placement (off: unpin)", 0, 1, FALSE,
	  b_3d_pin, "placement= " VIEW_FLAGS },
	{ "3d-unpin-all", "lrg.unpin_all", "3d-unpin-all", "unpin every panel", 0, 0, FALSE,
	  NULL, NULL },
	{ "3d-camera", "lrg.camera", "3d-camera orbit YAW [PITCH] | zoom FACTOR | reset | "
	  "overview | save NAME | restore NAME", "move the camera, or save/restore a camera "
	  "bookmark", 1, 3, FALSE, b_3d_camera, NULL },
	{ "3d-shot", "lrg.screenshot", "3d-shot FILE", "write a PNG of the next 3D frame "
	  "(scene and chrome, as shown) to FILE", 1, 1, FALSE, b_3d_shot, NULL },
	{ "actions", "actions.list", "actions [--names]", "every action name", 0, 0, FALSE, NULL, "names" },
	{ "action", "action.run", "action NAME [--view VIEW|--index N]",
	  "run an action as its key binding would (zoom-in, tab-next, ...)", 1, 1, FALSE,
	  b_action, VIEW_FLAGS },
	{ "mode", NULL, "mode [normal|insert [--view VIEW|--index N]]", "print or set the input mode (needs modal)",
	  0, 1, FALSE, b_mode, VIEW_FLAGS },
	{ "keymap", NULL, "keymap [PROFILE | show PROFILE | bind PROFILE STATE 'KEYS' COMMAND... "
	  "| unbind PROFILE STATE 'KEYS' | press 'KEYS']",
	  "the keymap profiles and the active one's bindings; PROFILE switches (default, vim, "
	  "doom, emacs, ...); bind/unbind change a profile until exit (STATE: global, normal, "
	  "leader, localleader); press types keys into it", 0, -1, TRUE, b_keymap, NULL },
	{ "panes", "layout.panes", "panes [N|--window N]",
	  "the panes of the current (or Nth) wmux window", 0, 1, FALSE, b_panes, "window=" },
	{ "windows", "layout.groups", "windows", "the wmux windows and their panes", 0, 0, FALSE,
	  NULL, NULL },
	{ "wmux", "layout.command", "wmux 'COMMAND'",
	  "run a wmux (tmux-style) command, e.g. 'split-window -h https://github.com'",
	  1, -1, TRUE, b_wmux, NULL },
	{ "select-window", "layout.select_group", "select-window N", "show wmux window N",
	  1, 1, FALSE, b_select_window, NULL },
	{ "rename-window", "layout.rename_group", "rename-window N [NAME]",
	  "rename wmux window N (no NAME: automatic naming)", 1, -1, FALSE, b_rename_window, NULL },
	{ "config", "config.get", "config [KEY]",
	  "a config value (browser.homepage, modules.wmux.prefix, ...; no KEY: the core keys)",
	  0, 1, FALSE, b_config, NULL },
	{ "modules", "modules.list", "modules [--names]", "the loaded modules", 0, 0, FALSE, NULL, "names" },
	{ "module", "modules.toggle", "module NAME [on|off]",
	  "switch a module on or off (no on/off: flip it)", 1, 2, FALSE, b_module, NULL },
	{ "site", NULL, "site [HOST] [KEY [VALUE|default]] | site list | site reset [HOST] "
	  "(without HOST: [--view VIEW|--index N])",
	  "a site's per-site settings (value and source; default: the active tab's site), one "
	  "of them, or set one (default forgets the choice); list: every site with choices; "
	  "reset: forget a site's choices", 0, 3, FALSE, b_site, VIEW_FLAGS },
	{ "methods", "methods.list", "methods [--names]", "every method of the control socket",
	  0, 0, FALSE, NULL, "names" },
	{ "watch", "events.subscribe", "watch [TOPIC...] [network [--view VIEW] "
	  "[--show-secrets [--bodies]]]",
	  "print events until interrupted (view, uri, title, load, mode, layout, download, lrg, "
	  "keymap); network, only when named: the pages' requests, with tokens and cookies "
	  "hidden unless --show-secrets; --bodies adds what fetch() and XMLHttpRequest send and "
	  "get", 0, -1, FALSE, b_watch, "view= show-secrets bodies" },
	{ "call", NULL, "call METHOD [JSON|K=V...]",
	  "a raw call; K=V values are JSON when they parse (n=3, b=true), else strings",
	  1, -1, TRUE, NULL, NULL },
	{ "help", NULL, "help [COMMAND|--names]", "the commands, one command's usage, or the "
	  "command names", 0, 1, FALSE, NULL, "names" },
	{ NULL, NULL, NULL, NULL, 0, 0, FALSE, NULL, NULL }
};

static const Command *
find_command(const gchar *name)
{
	guint i;

	for (i = 0; commands[i].name != NULL; i++)
		if (g_strcmp0(commands[i].name, name) == 0)
			return &commands[i];
	return NULL;
}

/*
 * The flag of @cmd that @word gives ("--view", "--view=3", "-H"): its long
 * name (interned), or NULL. @valued gets whether it takes a value.
 */
static const gchar *
flag_of(const Command *cmd, const gchar *word, gboolean *valued)
{
	g_auto(GStrv) flags = g_strsplit(cmd->flags != NULL ? cmd->flags : "", " ", -1);
	gboolean brief = word[0] == '-' && word[1] != '-' && word[1] != '\0' && word[2] == '\0';
	gsize length = strcspn(word, "=");
	guint i;

	if (!brief && (!g_str_has_prefix(word, "--") || length < 3))
		return NULL;
	for (i = 0; flags[i] != NULL; i++) {
		gchar *value = strchr(flags[i], '=');
		gchar *letter;

		if (value != NULL)
			*value = '\0';
		letter = strchr(flags[i], '|');
		if (letter != NULL)
			*letter++ = '\0';
		if (brief ? letter == NULL || letter[0] != word[1]
		          : strlen(flags[i]) != length - 2 ||
		            strncmp(flags[i], word + 2, length - 2) != 0)
			continue;
		*valued = value != NULL;
		return g_intern_string(flags[i]);
	}
	return NULL;
}

/* Splits a command's words into arguments and --flags. A flag the command
 * does not take is an error: ignoring it would run the command on
 * something else than what was meant (`close --index 2` closed the active
 * tab). */
static gboolean
parse_words(const Command *cmd, gint argc, gchar **argv, Words *w, GError **error)
{
	gint i;
	gboolean ended = FALSE;

	w->args = g_ptr_array_new();
	w->flags = g_hash_table_new(g_str_hash, g_str_equal);
	w->given = g_ptr_array_new();
	for (i = 0; i < argc; i++) {
		const gchar *word = argv[i];
		const gchar *name;
		const gchar *value;
		const gchar *eq;
		gboolean valued = FALSE;

		/* 1. An argument. A literal command (eval, wmux, call) takes its
		 * flags only before its first one. */
		if (ended || (cmd->literal && w->args->len > 0)) {
			g_ptr_array_add(w->args, (gpointer)word);
			continue;
		}
		if (strcmp(word, "--") == 0) {
			ended = TRUE;
			continue;
		}
		name = flag_of(cmd, word, &valued);
		if (name == NULL && !g_str_has_prefix(word, "--")) {
			g_ptr_array_add(w->args, (gpointer)word);
			continue;
		}

		/* 2. A flag. */
		eq = word[1] == '-' ? strchr(word, '=') : NULL;
		if (name == NULL)
			return usage_error(error, "%s takes no %.*s%s\nusage: gsurfctl %s", cmd->name,
				(gint)strcspn(word, "="), word, cmd->literal
					? " (put -- before words of its own that start with --)" : "",
				cmd->usage);
		if (!valued && eq != NULL)
			return usage_error(error, "--%s takes no value", name);
		if (valued && eq == NULL && i + 1 >= argc)
			return usage_error(error, "%s needs a value", word);
		value = !valued ? "" : eq != NULL ? eq + 1 : argv[++i];
		g_hash_table_insert(w->flags, (gpointer)name, (gpointer)value);
		g_ptr_array_add(w->given, (gpointer)name);
		g_ptr_array_add(w->given, (gpointer)value);
	}
	if ((gint)w->args->len < cmd->min_args ||
	    (cmd->max_args >= 0 && (gint)w->args->len > cmd->max_args))
		return usage_error(error, "usage: gsurfctl %s", cmd->usage);
	return TRUE;
}

static void
words_clear(Words *w)
{
	g_clear_pointer(&w->args, g_ptr_array_unref);
	g_clear_pointer(&w->flags, g_hash_table_unref);
	g_clear_pointer(&w->given, g_ptr_array_unref);
}

/* The exit status for a failed call. */
static gint
status_for(const GError *error)
{
	if (error->domain != GSURF_CONTROL_ERROR)
		return EXIT_NO_INSTANCE;
	switch (error->code) {
	case GSURF_CONTROL_ERROR_CLOSED:            return EXIT_NO_INSTANCE;
	case GSURF_CONTROL_ERROR_PERMISSION_DENIED: return EXIT_KIOSK;
	case GSURF_CONTROL_ERROR_TIMEOUT:           return EXIT_TIMEOUT;
	default:                                    return EXIT_FAILED;
	}
}

static gint
report(const gchar *instance, const GError *error)
{
	if (opt_json && !opt_quiet) {
		g_autofree gchar *escaped = json_string_literal(error->message);

		g_print("{\"error\":{\"code\":%d,\"message\":%s}}\n",
			error->domain == GSURF_CONTROL_ERROR ? gsurf_control_error_to_code(error) : -32005,
			escaped);
	}
	g_printerr("gsurfctl: %s%s%s\n", opt_all ? instance : "", opt_all ? ": " : "",
		error->message);
	return status_for(error);
}

/* One K=V value: JSON when it parses (12, true, null, [1], "s"), else the
 * text as a string. */
static JsonNode *
value_from_text(const gchar *text)
{
	g_autoptr(JsonParser) parser = json_parser_new();
	JsonNode *node;

	if (json_parser_load_from_data(parser, text, -1, NULL) &&
	    json_parser_get_root(parser) != NULL)
		return json_node_copy(json_parser_get_root(parser));
	node = json_node_new(JSON_NODE_VALUE);
	json_node_set_string(node, text);
	return node;
}

/* `call METHOD [JSON|K=V...]` params. */
static JsonObject *
call_params(Words *w, GError **error)
{
	g_autoptr(JsonObject) params = json_object_new();
	guint i;

	for (i = 1; i < w->args->len; i++) {
		const gchar *arg = g_ptr_array_index(w->args, i);
		const gchar *eq = strchr(arg, '=');

		if (arg[0] == '{') {
			g_autoptr(JsonParser) parser = json_parser_new();
			JsonObject *object;
			g_autoptr(GList) members = NULL;
			GList *l;

			if (!json_parser_load_from_data(parser, arg, -1, NULL) ||
			    !JSON_NODE_HOLDS_OBJECT(json_parser_get_root(parser))) {
				usage_error(error, "call: '%s' is not a JSON object", arg);
				return NULL;
			}
			object = json_node_get_object(json_parser_get_root(parser));
			members = json_object_get_members(object);
			for (l = members; l != NULL; l = l->next)
				json_object_set_member(params, l->data,
					json_object_dup_member(object, l->data));
		} else if (eq != NULL && eq != arg) {
			g_autofree gchar *key = g_strndup(arg, (gsize)(eq - arg));

			json_object_set_member(params, key, value_from_text(eq + 1));
		} else {
			usage_error(error, "call: '%s' is neither a JSON object nor KEY=VALUE", arg);
			return NULL;
		}
	}
	return g_steal_pointer(&params);
}

/* @text from a page for a terminal: control characters, which could move
 * the cursor or worse, become '.'; @lines keeps line ends and tabs. */
static gchar *
printable(const gchar *text, gboolean lines)
{
	gchar *copy = g_strdup(text);
	gchar *p;

	for (p = copy; *p != '\0'; p++)
		if (((guchar)*p < 0x20 && !(lines && (*p == '\n' || *p == '\t'))) || *p == 0x7f)
			*p = '.';
	return copy;
}

/* A body's lines, each after @mark. */
static void
print_body(const gchar *mark, const gchar *body, gboolean truncated)
{
	g_autofree gchar *safe = printable(body, TRUE);
	g_auto(GStrv) lines = g_strsplit(safe, "\n", -1);
	guint i;

	for (i = 0; lines[i] != NULL; i++)
		if (lines[i + 1] != NULL || *lines[i] != '\0')
			g_print("%s %s\n", mark, lines[i]);
	if (truncated)
		g_print("%s [cut here]\n", mark);
}

/*
 * One network event, close to how curl -v shows a request: '>' goes out,
 * '<' comes in, '!' failed. The number ties the lines of a request
 * together.
 */
static void
print_network(const gchar *event, JsonObject *data)
{
	gint64 id = int_member(data, "request");
	g_autofree gchar *uri = printable(str_member(data, "uri"), FALSE);
	g_autofree gchar *method = printable(str_member(data, "method"), FALSE);
	const gchar *mark = strcmp(event, "network.request") == 0 ? ">" : "<";
	JsonArray *cookies;
	guint i;

	if (strcmp(event, "network.request") == 0) {
		g_print("> %" G_GINT64_FORMAT " %s %s\n", id, method, uri);
	} else if (strcmp(event, "network.response") == 0) {
		g_print("< %" G_GINT64_FORMAT " %" G_GINT64_FORMAT " %s (%" G_GINT64_FORMAT " ms)\n",
			id, int_member(data, "status"), uri, int_member(data, "duration_ms"));
	} else if (strcmp(event, "network.redirect") == 0) {
		g_autofree gchar *to = printable(str_member(data, "to"), FALSE);

		g_print("< %" G_GINT64_FORMAT " %" G_GINT64_FORMAT " %s -> %s\n", id,
			int_member(data, "status"), uri, to);
	} else if (strcmp(event, "network.failed") == 0) {
		g_autofree gchar *why = printable(str_member(data, "error"), FALSE);

		g_print("! %" G_GINT64_FORMAT " %s %s: %s%s\n", id, method, uri,
			bool_member(data, "cors") ? "CORS: " : "", why);
	} else if (strcmp(event, "network.cookies") == 0) {
		/* what the jar holds for the address: the engine does not show
		 * the header it sends */
		g_print("> %" G_GINT64_FORMAT " [cookies]", id);
		cookies = json_object_get_array_member(data, "cookies");
		for (i = 0; i < json_array_get_length(cookies); i++) {
			JsonObject *cookie = json_array_get_object_element(cookies, i);
			g_autofree gchar *name = printable(str_member(cookie, "name"), FALSE);
			g_autofree gchar *value = printable(str_member(cookie, "value"), FALSE);

			g_print("%s %s=%s", i > 0 ? ";" : "", name, value);
		}
		g_print("\n");
	} else if (strcmp(event, "network.body") == 0) {
		g_print("= %s %s (%" G_GINT64_FORMAT ")\n", method, uri, int_member(data, "status"));
		print_body("=>", str_member(data, "request_body"),
			bool_member(data, "request_truncated"));
		print_body("=<", str_member(data, "response_body"),
			bool_member(data, "response_truncated"));
	}
	if (json_object_has_member(data, "headers") &&
	    JSON_NODE_HOLDS_OBJECT(json_object_get_member(data, "headers"))) {
		JsonObject *headers = json_object_get_object_member(data, "headers");
		g_autoptr(GList) names = json_object_get_members(headers);
		GList *l;

		for (l = names; l != NULL; l = l->next) {
			g_autofree gchar *name = printable(l->data, FALSE);
			g_autofree gchar *value = printable(str_member(headers, l->data), FALSE);

			g_print("%s   %s: %s\n", mark, name, value);
		}
	}
}

/* "a=1; b=2": what a Cookie header would say. */
static void
print_cookie_header(JsonArray *cookies)
{
	guint i;

	for (i = 0; i < json_array_get_length(cookies); i++) {
		JsonObject *c = json_array_get_object_element(cookies, i);

		g_print("%s%s=%s", i > 0 ? "; " : "", str_member(c, "name"), str_member(c, "value"));
	}
	if (i > 0)
		g_print("\n");
}

/* cookies: a table, or the file curl -b and wget --load-cookies read. */
static void
print_cookies(JsonArray *cookies, gboolean netscape)
{
	guint i;

	if (netscape)
		g_print("# Netscape HTTP Cookie File\n");
	for (i = 0; i < json_array_get_length(cookies); i++) {
		JsonObject *c = json_array_get_object_element(cookies, i);
		const gchar *domain = str_member(c, "domain");

		if (netscape) {
			g_print("%s%s\t%s\t%s\t%s\t%" G_GINT64_FORMAT "\t%s\t%s\n",
				bool_member(c, "http_only") ? "#HttpOnly_" : "", domain,
				domain[0] == '.' ? "TRUE" : "FALSE", str_member(c, "path"),
				bool_member(c, "secure") ? "TRUE" : "FALSE", int_member(c, "expires"),
				str_member(c, "name"), str_member(c, "value"));
			continue;
		}
		g_print("%s\t%s\t%s\t%s\t%s%s%s\n", str_member(c, "name"), str_member(c, "value"),
			domain, str_member(c, "path"), str_member(c, "same_site"),
			bool_member(c, "secure") ? ",secure" : "",
			bool_member(c, "http_only") ? ",httponly" : "");
	}
}

/*
 * request: the body as it came to standard output or -o FILE, after the
 * status and headers with --include. Returns the exit status.
 */
static gint
print_response(Words *w, JsonObject *response)
{
	gint64 status = int_member(response, "status");
	const gchar *output = flag_value(w, "output");
	gboolean refused = has_flag(w, "fail") && status >= 400;
	g_autofree guchar *decoded = NULL;
	const gchar *body = str_member(response, "body");
	gsize length = strlen(body);

	/* 1. The status and headers. */
	if (!opt_quiet && !opt_json && has_flag(w, "include")) {
		JsonObject *headers = json_object_get_object_member(response, "headers");
		g_autoptr(GList) names = json_object_get_members(headers);
		GList *l;

		g_print("%" G_GINT64_FORMAT " %s\n", status, str_member(response, "status_text"));
		for (l = names; l != NULL; l = l->next)
			g_print("%s: %s\n", (const gchar *)l->data, str_member(headers, l->data));
		g_print("\n");
	}

	/* 2. --fail: no body, and the status as the reason. */
	if (refused) {
		g_printerr("gsurfctl: %s answered %" G_GINT64_FORMAT " %s\n",
			str_member(response, "url"), status, str_member(response, "status_text"));
		return EXIT_FAILED;
	}

	/* 3. The body. */
	if (json_object_has_member(response, "body_base64")) {
		decoded = g_base64_decode(str_member(response, "body_base64"), &length);
		body = (const gchar *)decoded;
	}
	if (output != NULL) {
		g_autoptr(GError) error = NULL;

		if (!g_file_set_contents_full(output, body, (gssize)length,
				G_FILE_SET_CONTENTS_CONSISTENT, 0600, &error)) {
			g_printerr("gsurfctl: %s\n", error->message);
			return EXIT_FAILED;
		}
	} else if (!opt_quiet && !opt_json) {
		fflush(stdout);
		fwrite(body, 1, length, stdout);
		/* a prompt should not end up behind the last line */
		if (length > 0 && body[length - 1] != '\n' && isatty(STDOUT_FILENO))
			fputc('\n', stdout);
		fflush(stdout);
	}
	return EXIT_OK;
}

/* The commands whose output print_result() does not make. */
static gboolean
prints_itself(const Command *cmd)
{
	static const gchar *const names[] = { "click", "type", "key", "fill", "check", "wait",
		"select", "upload", "cookies", "request", NULL };

	return g_strv_contains(names, cmd->name);
}

/*
 * What the automation commands print: the thing a script wants and no
 * more (-j has the rest). Returns FALSE for the other commands.
 */
static gboolean
print_automation(const Command *cmd, Words *w, JsonNode *result)
{
	JsonObject *object = JSON_NODE_HOLDS_OBJECT(result) ? json_node_get_object(result) : NULL;
	JsonArray *list;
	guint i;

	if (g_strcmp0(cmd->name, "click") == 0 || g_strcmp0(cmd->name, "type") == 0 ||
	    g_strcmp0(cmd->name, "key") == 0 || g_strcmp0(cmd->name, "fill") == 0 ||
	    g_strcmp0(cmd->name, "check") == 0)
		return TRUE;
	if (g_strcmp0(cmd->name, "wait") == 0) {
		/* a plain "true" is what the exit status says already */
		if (object != NULL && json_object_has_member(object, "value") &&
		    !bool_member(object, "value"))
			print_for("eval", json_object_get_member(object, "value"));
		return TRUE;
	}
	if (g_strcmp0(cmd->name, "select") == 0 || g_strcmp0(cmd->name, "upload") == 0) {
		gboolean chosen = g_strcmp0(cmd->name, "select") == 0;

		list = json_object_get_array_member(object, chosen ? "selected" : "files");
		for (i = 0; i < json_array_get_length(list); i++)
			g_print("%s\n", str_member(json_array_get_object_element(list, i),
				chosen ? "value" : "name"));
		return TRUE;
	}
	if (g_strcmp0(cmd->name, "cookies") == 0 && JSON_NODE_HOLDS_ARRAY(result)) {
		if (has_flag(w, "header"))
			print_cookie_header(json_node_get_array(result));
		else
			print_cookies(json_node_get_array(result), has_flag(w, "netscape"));
		return TRUE;
	}
	return FALSE;
}

static volatile sig_atomic_t interrupted = 0;

static void
on_interrupt(int signum)
{
	(void)signum;
	interrupted = 1;
}

static gint
run_watch(GsurfControlClient *client, const gchar *instance, Words *w)
{
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) params = json_object_new();
	g_autoptr(JsonNode) subscribed = NULL;

	if (!b_watch(w, params, &error)) {
		g_printerr("gsurfctl: %s\n", error->message);
		return EXIT_USAGE;
	}
	subscribed = gsurf_control_client_call(client, "events.subscribe", params, &error);
	if (subscribed == NULL)
		return report(instance, error);
	signal(SIGINT, on_interrupt);
	signal(SIGTERM, on_interrupt);
	while (!interrupted) {
		g_autoptr(JsonNode) event = gsurf_control_client_read_event(client, 250, &error);
		JsonObject *object;

		if (event == NULL) {
			if (error != NULL) {
				/* The instance quit: the stream simply ends. */
				if (g_error_matches(error, GSURF_CONTROL_ERROR, GSURF_CONTROL_ERROR_CLOSED))
					return EXIT_OK;
				return report(instance, error);
			}
			continue;
		}
		if (opt_json) {
			g_autofree gchar *text = json_text(event);

			g_print("%s\n", text);
		} else if (JSON_NODE_HOLDS_OBJECT(event)) {
			JsonNode *data;
			g_autofree gchar *line = NULL;

			object = json_node_get_object(event);
			data = json_object_has_member(object, "data")
				? json_object_get_member(object, "data") : NULL;
			if (strcmp(str_member(object, "topic"), "network") == 0 && data != NULL &&
			    JSON_NODE_HOLDS_OBJECT(data)) {
				print_network(str_member(object, "event"), json_node_get_object(data));
				fflush(stdout);
				continue;
			}
			line = data != NULL && JSON_NODE_HOLDS_OBJECT(data) &&
				is_flat(json_node_get_object(data))
				? flat_line(json_node_get_object(data))
				: (data != NULL ? json_text(data) : g_strdup(""));
			g_print("[%s] %s %s\n", str_member(object, "topic"),
				str_member(object, "event"), line);
		}
		fflush(stdout);
	}
	return EXIT_OK;
}

/* Prints the "name" member of every element of array @result. */
static void
print_names(JsonNode *result)
{
	JsonArray *array = JSON_NODE_HOLDS_ARRAY(result) ? json_node_get_array(result) : NULL;
	guint i;

	for (i = 0; array != NULL && i < json_array_get_length(array); i++)
		g_print("%s\n", str_member(json_array_get_object_element(array, i), "name"));
}

/* Runs command @cmd (words @w) on the instance at @path. */
static gint
run_on(const gchar *path, const gchar *instance, const Command *cmd, Words *w)
{
	g_autoptr(GsurfControlClient) client = gsurf_control_client_new();
	g_autoptr(GError) error = NULL;
	g_autoptr(JsonObject) params = NULL;
	g_autoptr(JsonNode) result = NULL;
	const gchar *method = cmd->method;

	if (!gsurf_control_client_connect(client, path, &error)) {
		g_printerr("gsurfctl: %s: cannot connect: %s\n", instance, error->message);
		return EXIT_NO_INSTANCE;
	}
	gsurf_control_client_set_timeout(client,
		opt_timeout > 0.0 ? (guint)(opt_timeout * 1000.0) : 0);

	/* 1. The specials. */
	if (g_strcmp0(cmd->name, "watch") == 0)
		return run_watch(client, instance, w);
	if (g_strcmp0(cmd->name, "call") == 0) {
		method = g_ptr_array_index(w->args, 0);
		params = call_params(w, &error);
		if (params == NULL) {
			g_printerr("gsurfctl: %s\n", error->message);
			return EXIT_USAGE;
		}
	} else if (g_strcmp0(cmd->name, "mode") == 0) {
		method = w->args->len > 0 ? "mode.set" : "mode.get";
	} else if (g_strcmp0(cmd->name, "site") == 0) {
		method = site_method(w);
	} else if (g_strcmp0(cmd->name, "keymap") == 0) {
		const gchar *verb = w->args->len > 0 ? g_ptr_array_index(w->args, 0) : NULL;

		if (verb == NULL || g_strcmp0(verb, "show") == 0)
			method = "keymap.get";
		else if (g_strcmp0(verb, "bind") == 0)
			method = "keymap.bind";
		else if (g_strcmp0(verb, "unbind") == 0)
			method = "keymap.unbind";
		else if (g_strcmp0(verb, "press") == 0)
			method = "keymap.press";
		else
			method = "keymap.set_profile";
	} else if (g_strcmp0(cmd->name, "userscripts") == 0) {
		const gchar *verb = w->args->len > 0 ? g_ptr_array_index(w->args, 0) : NULL;

		if (g_strcmp0(verb, "enable") == 0 || g_strcmp0(verb, "disable") == 0)
			method = "userscripts.set";
		else if (g_strcmp0(verb, "install") == 0)
			method = "userscripts.install";
		else if (g_strcmp0(verb, "reload") == 0)
			method = "userscripts.reload";
		else
			method = "userscripts.list";
	}

	/* 2. The params. */
	if (params == NULL) {
		params = json_object_new();
		if (cmd->build != NULL && !cmd->build(w, params, &error)) {
			g_printerr("gsurfctl: %s\n", error->message);
			return EXIT_USAGE;
		}
	}

	/* 3. The call and its answer. `wait` ends by its own clock, in gsurf:
	 *    this side only waits a little longer. */
	if (g_strcmp0(cmd->name, "wait") == 0 && opt_timeout > 0.0)
		gsurf_control_client_set_timeout(client, (guint)((opt_timeout + 5.0) * 1000.0));
	result = gsurf_control_client_call(client, method, params, &error);
	if (result == NULL)
		return report(instance, error);
	if (g_hash_table_contains(w->flags, "names") && !opt_json) {
		print_names(result);
		return EXIT_OK;
	}
	if (!opt_json && !opt_quiet && opt_all && prints_itself(cmd))
		g_print("[%s]\n", instance);
	if (g_strcmp0(cmd->name, "request") == 0 && JSON_NODE_HOLDS_OBJECT(result)) {
		if (opt_json)
			print_result(cmd->name, instance, result);
		return print_response(w, json_node_get_object(result));
	}
	if (!opt_json && !opt_quiet && print_automation(cmd, w, result))
		return EXIT_OK;
	print_result(cmd->name, instance, result);
	return EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Instances                                                           */
/* ------------------------------------------------------------------ */

/* A label for @inst: its name, else its pid. */
static gchar *
label_for(GsurfControlInstance *inst)
{
	if (gsurf_control_instance_get_name(inst) != NULL)
		return g_strdup(gsurf_control_instance_get_name(inst));
	return g_strdup_printf("%" G_GINT64_FORMAT, gsurf_control_instance_get_pid(inst));
}

/* instance.info of @inst, or NULL. */
static JsonNode *
info_of(GsurfControlInstance *inst)
{
	g_autoptr(GsurfControlClient) client = gsurf_control_client_new();

	if (!gsurf_control_client_connect(client, gsurf_control_instance_get_socket_path(inst),
			NULL))
		return NULL;
	gsurf_control_client_set_timeout(client, 3000);
	return gsurf_control_client_call(client, "instance.info", NULL, NULL);
}

static gint
cmd_list(gboolean names_only)
{
	g_autoptr(GPtrArray) list = gsurf_control_list_instances(NULL);
	g_autoptr(JsonBuilder) b = NULL;
	guint i;

	if (names_only) {
		for (i = 0; i < list->len; i++) {
			GsurfControlInstance *inst = g_ptr_array_index(list, i);

			if (gsurf_control_instance_get_name(inst) != NULL)
				g_print("%s\n", gsurf_control_instance_get_name(inst));
			g_print("%" G_GINT64_FORMAT "\n", gsurf_control_instance_get_pid(inst));
		}
		return EXIT_OK;
	}
	if (opt_json)
		b = json_builder_new();
	if (b != NULL)
		json_builder_begin_array(b);
	for (i = 0; i < list->len; i++) {
		GsurfControlInstance *inst = g_ptr_array_index(list, i);
		g_autoptr(JsonNode) info = info_of(inst);
		JsonObject *object = info != NULL && JSON_NODE_HOLDS_OBJECT(info)
			? json_node_get_object(info) : NULL;

		if (b != NULL) {
			json_builder_begin_object(b);
			json_builder_set_member_name(b, "pid");
			json_builder_add_int_value(b, gsurf_control_instance_get_pid(inst));
			json_builder_set_member_name(b, "name");
			if (gsurf_control_instance_get_name(inst) != NULL)
				json_builder_add_string_value(b, gsurf_control_instance_get_name(inst));
			else
				json_builder_add_null_value(b);
			json_builder_set_member_name(b, "id");
			json_builder_add_string_value(b, gsurf_control_instance_get_id(inst));
			json_builder_set_member_name(b, "socket");
			json_builder_add_string_value(b, gsurf_control_instance_get_socket_path(inst));
			json_builder_set_member_name(b, "info");
			if (info != NULL)
				json_builder_add_value(b, json_node_copy(info));
			else
				json_builder_add_null_value(b);
			json_builder_end_object(b);
			continue;
		}
		if (opt_quiet)
			continue;
		g_print("%-8" G_GINT64_FORMAT " %-12s %3" G_GINT64_FORMAT " views  %s\n",
			gsurf_control_instance_get_pid(inst),
			gsurf_control_instance_get_name(inst) != NULL
				? gsurf_control_instance_get_name(inst) : "-",
			int_member(object, "views"), str_member(object, "uri"));
	}
	if (b != NULL) {
		g_autoptr(JsonNode) root = NULL;
		g_autofree gchar *text = NULL;

		json_builder_end_array(b);
		root = json_builder_get_root(b);
		text = json_text(root);
		g_print("%s\n", text);
	}
	if (list->len == 0 && !opt_json && !opt_quiet)
		g_printerr("gsurfctl: no gsurf is running\n");
	return EXIT_OK;
}

/*
 * pick_instance:
 *
 * -S, else -i / $GSURF_INSTANCE, else the only instance, else the most
 * recently focused one (instance.info focused_at). Sets @path and
 * @label; returns an exit status (EXIT_OK when found).
 */
static gint
pick_instance(gchar **path, gchar **label)
{
	const gchar *spec = opt_instance != NULL ? opt_instance : g_getenv("GSURF_INSTANCE");
	g_autoptr(GPtrArray) list = NULL;
	gint64 best_time = G_MININT64;
	gint best = -1;
	guint i;

	if (opt_socket != NULL) {
		*path = g_strdup(opt_socket);
		*label = g_strdup(opt_socket);
		return EXIT_OK;
	}
	if (spec != NULL && *spec != '\0') {
		g_autoptr(GError) error = NULL;
		g_autoptr(GsurfControlInstance) inst = gsurf_control_find_instance(NULL, spec, &error);

		if (inst == NULL) {
			g_printerr("gsurfctl: %s (gsurfctl list shows the running ones)\n",
				error->message);
			return EXIT_NO_INSTANCE;
		}
		*path = g_strdup(gsurf_control_instance_get_socket_path(inst));
		*label = label_for(inst);
		return EXIT_OK;
	}
	list = gsurf_control_list_instances(NULL);
	if (list->len == 0) {
		g_printerr("gsurfctl: no gsurf is running\n");
		return EXIT_NO_INSTANCE;
	}
	if (list->len == 1) {
		best = 0;
	} else {
		for (i = 0; i < list->len; i++) {
			g_autoptr(JsonNode) info = info_of(g_ptr_array_index(list, i));
			gint64 at;

			if (info == NULL || !JSON_NODE_HOLDS_OBJECT(info))
				continue;
			at = int_member(json_node_get_object(info), "focused_at");
			if (best < 0 || at > best_time) {
				best = (gint)i;
				best_time = at;
			}
		}
		if (best < 0)
			best = (gint)list->len - 1;
	}
	*path = g_strdup(gsurf_control_instance_get_socket_path(g_ptr_array_index(list, best)));
	*label = label_for(g_ptr_array_index(list, best));
	return EXIT_OK;
}

/* ------------------------------------------------------------------ */
/* Arguments                                                           */
/* ------------------------------------------------------------------ */

/* The global options that take a value as the next word. */
static gboolean
takes_value(const gchar *word)
{
	static const gchar *const valued[] = { "-i", "--instance", "-S", "--socket", "-T",
		"--timeout", "--completion", NULL };

	return g_strv_contains(valued, word);
}

/* Whether @word is one of gsurfctl's own options (not a command flag). */
static gboolean
is_global_option(const gchar *word)
{
	static const gchar *const switches[] = { "-a", "--all", "-j", "--json", "-p", "--pretty",
		"-q", "--quiet", "-V", "--version", "--license", "-h", "--help", "-?",
		"--help-all", NULL };
	static const gchar *const prefixes[] = { "--instance=", "--socket=", "--timeout=",
		"--completion=", NULL };
	guint i;

	if (takes_value(word) || g_strv_contains(switches, word))
		return TRUE;
	for (i = 0; prefixes[i] != NULL; i++)
		if (g_str_has_prefix(word, prefixes[i]))
			return TRUE;
	/* Bundled short switches such as -jp, or -i5 / -T2. */
	if (word[0] == '-' && word[1] != '-' && word[1] != '\0' && !g_ascii_isdigit(word[1])) {
		const gchar *p;

		if (strchr("iST", word[1]) != NULL)
			return TRUE;
		for (p = word + 1; *p != '\0'; p++)
			if (strchr("ajpqVh", *p) == NULL)
				return FALSE;
		return TRUE;
	}
	return FALSE;
}

/*
 * Splits the command line into gsurfctl's options (argv[0] first, for
 * GOption) and the command's words: options anywhere until "--" or,
 * for wmux, eval and call, until the command word.
 */
static void
split_arguments(gint argc, gchar **argv, GPtrArray **out_options, GPtrArray **out_words)
{
	GPtrArray *options = g_ptr_array_new();
	GPtrArray *words = g_ptr_array_new();
	gboolean ended = FALSE;
	const Command *cmd = NULL;
	gboolean have_command = FALSE;
	gint i;

	g_ptr_array_add(options, argv[0]);
	for (i = 1; i < argc; i++) {
		if (!ended && strcmp(argv[i], "--") == 0) {
			ended = TRUE;
			/* After the command word it is the command's too: its own
			 * --flags end there as well (parse_words()). */
			if (have_command)
				g_ptr_array_add(words, argv[i]);
			continue;
		}
		/* A command flag's value is its own, whatever it looks like. */
		if (!ended && cmd != NULL) {
			gboolean valued = FALSE;

			if (flag_of(cmd, argv[i], &valued) != NULL) {
				g_ptr_array_add(words, argv[i]);
				if (valued && strchr(argv[i], '=') == NULL && i + 1 < argc)
					g_ptr_array_add(words, argv[++i]);
				continue;
			}
		}
		if (!ended && is_global_option(argv[i])) {
			g_ptr_array_add(options, argv[i]);
			if (takes_value(argv[i]) && i + 1 < argc)
				g_ptr_array_add(options, argv[++i]);
			continue;
		}
		if (!have_command) {
			cmd = find_command(argv[i]);
			have_command = TRUE;
			if (cmd != NULL && cmd->literal)
				ended = TRUE;
		}
		g_ptr_array_add(words, argv[i]);
	}
	g_ptr_array_add(options, NULL);
	g_ptr_array_add(words, NULL);
	*out_options = options;
	*out_words = words;
}

static gint
cmd_help(gint argc, gchar **argv, GOptionContext *context)
{
	const Command *cmd;
	guint i;

	if (argc > 0 && strcmp(argv[0], "--names") == 0) {
		for (i = 0; commands[i].name != NULL; i++)
			g_print("%s\n", commands[i].name);
		return EXIT_OK;
	}
	if (argc > 0) {
		cmd = find_command(argv[0]);
		if (cmd == NULL) {
			g_printerr("gsurfctl: unknown command '%s' (gsurfctl help lists them)\n", argv[0]);
			return EXIT_USAGE;
		}
		g_print("usage: gsurfctl %s\n  %s\n", cmd->usage, cmd->summary);
		if (cmd->method != NULL)
			g_print("  method: %s\n", cmd->method);
		return EXIT_OK;
	}
	{
		g_autofree gchar *help = g_option_context_get_help(context, TRUE, NULL);

		g_print("%s", help);
	}
	return EXIT_OK;
}

int
main(int argc, char **argv)
{
	g_autoptr(GOptionContext) context = NULL;
	g_autoptr(GError) error = NULL;
	g_autoptr(GPtrArray) options = NULL;
	g_autoptr(GPtrArray) words_argv = NULL;
	g_autofree gchar *path = NULL;
	g_autofree gchar *label = NULL;
	const Command *cmd;
	Words w = { NULL, NULL, NULL };
	gint status;

	context = g_option_context_new("COMMAND [ARGUMENTS...] - drive a running gsurf");
	g_option_context_set_summary(context,
		"Talks to a running gsurf's control socket\n"
		"($XDG_RUNTIME_DIR/gsurf/<pid>-XXXXXX/control.sock; control.enabled in the config).");
	g_option_context_set_description(context, help_description);
	g_option_context_add_main_entries(context, entries, NULL);

	split_arguments(argc, argv, &options, &words_argv);
	{
		gint n = (gint)options->len - 1;
		gchar **vector = (gchar **)options->pdata;

		if (!g_option_context_parse(context, &n, &vector, &error)) {
			g_printerr("gsurfctl: %s\n", error->message);
			return EXIT_USAGE;
		}
		if (n > 1) {
			g_printerr("gsurfctl: unexpected '%s'\n", vector[1]);
			return EXIT_USAGE;
		}
	}
	argc = (gint)words_argv->len - 1;
	argv = (gchar **)words_argv->pdata;

	/* 1. What needs no instance. */
	if (opt_version) {
		g_print("gsurfctl %s\n", gsurf_get_version_string());
		return EXIT_OK;
	}
	if (opt_license) {
		g_print("%s", license_text);
		return EXIT_OK;
	}
	if (opt_completion != NULL) {
		if (strcmp(opt_completion, "bash") != 0) {
			g_printerr("gsurfctl: --completion: only bash is supported\n");
			return EXIT_USAGE;
		}
		g_print("%s", bash_completion);
		return EXIT_OK;
	}
	if (argc < 1) {
		g_autofree gchar *help = g_option_context_get_help(context, TRUE, NULL);

		g_printerr("%s", help);
		return EXIT_USAGE;
	}
	cmd = find_command(argv[0]);
	if (cmd == NULL) {
		g_printerr("gsurfctl: unknown command '%s' (gsurfctl help lists them)\n", argv[0]);
		return EXIT_USAGE;
	}
	if (g_strcmp0(cmd->name, "help") == 0)
		return cmd_help(argc - 1, argv + 1, context);
	if (!parse_words(cmd, argc - 1, argv + 1, &w, &error)) {
		g_printerr("gsurfctl: %s\n", error->message);
		words_clear(&w);
		return EXIT_USAGE;
	}
	if (g_strcmp0(cmd->name, "list") == 0) {
		status = cmd_list(g_hash_table_contains(w.flags, "names"));
		words_clear(&w);
		return status;
	}

	/* 2. Every instance. watch follows one instance until it is stopped,
	 *    so with -a it would never reach the second: refused. */
	if (opt_all && g_strcmp0(cmd->name, "watch") == 0) {
		g_printerr("gsurfctl: watch follows one instance; pick it with -i NAME\n");
		words_clear(&w);
		return EXIT_USAGE;
	}
	if (opt_all) {
		g_autoptr(GPtrArray) list = gsurf_control_list_instances(NULL);
		guint i;

		if (list->len == 0) {
			g_printerr("gsurfctl: no gsurf is running\n");
			words_clear(&w);
			return EXIT_NO_INSTANCE;
		}
		status = EXIT_OK;
		for (i = 0; i < list->len; i++) {
			GsurfControlInstance *inst = g_ptr_array_index(list, i);
			g_autofree gchar *name = label_for(inst);
			gint one = run_on(gsurf_control_instance_get_socket_path(inst), name, cmd, &w);

			if (one != EXIT_OK)
				status = one;
		}
		words_clear(&w);
		return status;
	}

	/* 3. One instance. */
	status = pick_instance(&path, &label);
	if (status == EXIT_OK)
		status = run_on(path, label, cmd, &w);
	words_clear(&w);
	return status;
}
