/*
 * gsurf-mcp-config.h - Typed options of the mcp module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.mcp:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.mcp.enabled = TRUE;
 *   GSURF_CONFIG_SET_STRING(config->modules.mcp.socket_name, "myproject");
 *   g_hash_table_replace(config->modules.mcp.tools, g_strdup("navigate"),
 *       GINT_TO_POINTER(TRUE));
 *
 * `tools:` is a mapping of booleans in YAML, so it is a table of
 * booleans here (utf8 -> GINT_TO_POINTER(gboolean)) rather than a list
 * of names: a C config turns a tool on or off by name, like the YAML.
 * See docs/mcp.org, "Enabling".
 */

#ifndef GSURF_MCP_CONFIG_H
#define GSURF_MCP_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfMcpConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @transport: (nullable): the in-process transport (`transport`, default
 *   "unix-socket", the only one served in-process; any other value makes
 *   the module listen on nothing and point at the gsurf-mcp relay;
 *   %NULL or "" is "unix-socket")
 * @socket_name: (nullable): the socket is
 *   `$XDG_RUNTIME_DIR/gsurf-mcp-<socket_name>.sock` (`socket_name`,
 *   default %NULL or "": `gsurf-mcp-<pid>.sock`)
 * @tools: (element-type utf8 gboolean): which tools are enabled
 *   (`tools`, a mapping of tool name to true/false; a tool not listed
 *   is off; default empty: every tool off). Never %NULL; keys are
 *   g_strdup()ed, values GINT_TO_POINTER(TRUE / FALSE); a YAML `tools:`
 *   replaces the whole table
 *
 * The options of the mcp module (`modules.mcp:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfMcpConfig
{
	gboolean    enabled;
	gchar      *transport;
	gchar      *socket_name;
	GHashTable *tools;
} GsurfMcpConfig;

G_END_DECLS

#endif /* GSURF_MCP_CONFIG_H */
