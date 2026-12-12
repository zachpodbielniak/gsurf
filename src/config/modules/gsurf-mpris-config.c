/*
 * gsurf-mpris-config.c - The mpris module's options: defaults and fields
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Both options are generic strings. The validate hook reports a `follow`
 * the module does not know and fills empty values with the defaults; the
 * module's configure() repeats the checks, so a C config is checked as a
 * YAML one is.
 */

#include "config/gsurf-module-configs.h"
#include "config/gsurf-module-configs-private.h"

gboolean
gsurf_mpris_config_follow_is_valid(const gchar *follow)
{
	return g_strcmp0(follow, GSURF_MPRIS_FOLLOW_ACTIVE) == 0 ||
	       g_strcmp0(follow, GSURF_MPRIS_FOLLOW_LAST_PLAYING) == 0;
}

/* One row per YAML key (`enabled` is implied). */
static const GsurfConfigField fields[] = {
	GSURF_CONFIG_FIELD_ROW(GsurfMprisConfig, STRING, "identity", identity),
	GSURF_CONFIG_FIELD_ROW(GsurfMprisConfig, STRING, "follow", follow),
	GSURF_CONFIG_FIELD_END
};

/* The defaults: off in the library (the shipped configs turn it on),
 * named "gsurf", following the tab that played last. */
static void
mpris_config_init(gpointer data)
{
	GsurfMprisConfig *config = data;

	config->enabled = FALSE;
	config->identity = g_strdup(GSURF_MPRIS_DEFAULT_IDENTITY);
	config->follow = g_strdup(GSURF_MPRIS_FOLLOW_LAST_PLAYING);
}

/*
 * mpris_config_validate:
 * @data: the #GsurfMprisConfig a YAML overlay just changed
 *
 * An empty identity or follow quietly becomes the default; an unknown
 * follow is reported with its value and becomes the default.
 */
static void
mpris_config_validate(gpointer data)
{
	GsurfMprisConfig *config = data;

	/* 1. The name clients show. */
	if (config->identity == NULL || *config->identity == '\0')
		GSURF_CONFIG_SET_STRING(config->identity, GSURF_MPRIS_DEFAULT_IDENTITY);

	/* 2. The tab the player follows. */
	if (config->follow == NULL || *config->follow == '\0') {
		GSURF_CONFIG_SET_STRING(config->follow, GSURF_MPRIS_FOLLOW_LAST_PLAYING);
	} else if (!gsurf_mpris_config_follow_is_valid(config->follow)) {
		g_warning("gsurf: config: modules.mpris.follow: \"%s\" is not active or "
			"last-playing; using last-playing", config->follow);
		GSURF_CONFIG_SET_STRING(config->follow, GSURF_MPRIS_FOLLOW_LAST_PLAYING);
	}
}

const GsurfModuleConfigClass gsurf_mpris_config_class = {
	.name = "mpris",
	.offset = G_STRUCT_OFFSET(GsurfModuleConfigs, mpris),
	.size = sizeof(GsurfMprisConfig),
	.fields = fields,
	.init = mpris_config_init,
	.validate = mpris_config_validate,
};
