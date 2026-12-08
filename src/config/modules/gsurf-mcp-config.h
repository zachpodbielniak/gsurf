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
 */

#ifndef GSURF_MCP_CONFIG_H
#define GSURF_MCP_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfMcpConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 *
 * The options of the mcp module (`modules.mcp:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfMcpConfig
{
	gboolean enabled;
} GsurfMcpConfig;

G_END_DECLS

#endif /* GSURF_MCP_CONFIG_H */
