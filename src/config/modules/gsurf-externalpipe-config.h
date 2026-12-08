/*
 * gsurf-externalpipe-config.h - Typed options of the externalpipe module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.externalpipe:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.externalpipe.enabled = TRUE;
 *   g_ptr_array_add(config->modules.externalpipe.commands,
 *       gsurf_externalpipe_config_command_new("Ctrl+Shift+l",
 *           "linkextract | dmenu -l 20 | xargs -r gsurf", "html"));
 */

#ifndef GSURF_EXTERNALPIPE_CONFIG_H
#define GSURF_EXTERNALPIPE_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfExternalpipeConfigCommand: (copy-func gsurf_externalpipe_config_command_copy) (free-func gsurf_externalpipe_config_command_free)
 * @key: (nullable): the key that runs the command (`key`; required)
 * @command: (nullable): the shell command, run with `sh -c` and the data
 *   on its standard input (`command`; required)
 * @input: (nullable): what is piped in (`input`: "html", "text", "uri"
 *   or "selection"; %NULL or "" is "html", anything else is reported
 *   and pipes the HTML)
 *
 * One external command (an element of `modules.externalpipe.commands:`).
 * An entry without a key or a command is reported and skipped.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfExternalpipeConfigCommand
{
	gchar *key;
	gchar *command;
	gchar *input;
} GsurfExternalpipeConfigCommand;

/**
 * GsurfExternalpipeConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @commands: (element-type GsurfExternalpipeConfigCommand): the commands
 *   (`commands`; never %NULL, default empty). A YAML `commands:` replaces
 *   the whole list.
 *
 * The options of the externalpipe module (`modules.externalpipe:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfExternalpipeConfig
{
	gboolean   enabled;
	GPtrArray *commands;
} GsurfExternalpipeConfig;

/**
 * gsurf_externalpipe_config_command_new:
 * @key: (nullable): the key that runs it, such as "Ctrl+Shift+l"
 * @command: (nullable): the shell command
 * @input: (nullable): "html", "text", "uri" or "selection"
 *
 * An external command for #GsurfExternalpipeConfig's @commands (which
 * frees it).
 *
 * Returns: (transfer full): a new #GsurfExternalpipeConfigCommand
 *
 * Since: 0.8.0
 */
GsurfExternalpipeConfigCommand *gsurf_externalpipe_config_command_new(const gchar *key,
                                                                      const gchar *command,
                                                                      const gchar *input);

/**
 * gsurf_externalpipe_config_command_copy:
 * @command: (nullable): a #GsurfExternalpipeConfigCommand
 *
 * A deep copy.
 *
 * Returns: (transfer full) (nullable): a new #GsurfExternalpipeConfigCommand, or %NULL
 *
 * Since: 0.8.0
 */
GsurfExternalpipeConfigCommand *gsurf_externalpipe_config_command_copy(const GsurfExternalpipeConfigCommand *command);

/**
 * gsurf_externalpipe_config_command_free:
 * @command: (nullable) (transfer full): a #GsurfExternalpipeConfigCommand
 *
 * Frees @command and its strings.
 *
 * Since: 0.8.0
 */
void gsurf_externalpipe_config_command_free(GsurfExternalpipeConfigCommand *command);

G_END_DECLS

#endif /* GSURF_EXTERNALPIPE_CONFIG_H */
