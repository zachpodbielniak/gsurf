/*
 * gsurf-cert-manager-config.h - Typed options of the cert_manager module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.cert_manager:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.cert_manager.enabled = TRUE;
 *   g_hash_table_replace(config->modules.cert_manager.pins,
 *                        g_strdup("self-signed.lan"), g_strdup(""));
 *
 * See docs/modules.org, "Certificate exceptions".
 */

#ifndef GSURF_CERT_MANAGER_CONFIG_H
#define GSURF_CERT_MANAGER_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfCertManagerConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @pins: (element-type utf8 utf8): the hosts allowed past TLS
 *   certificate errors (`pins`, a mapping, default empty). The keys are
 *   the hosts; the values (e.g. a "sha256//..." pin) are kept but not
 *   checked yet. Never %NULL: a YAML `pins:` replaces the whole table
 *
 * The options of the cert_manager module (`modules.cert_manager:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfCertManagerConfig
{
	gboolean    enabled;
	GHashTable *pins;
} GsurfCertManagerConfig;

G_END_DECLS

#endif /* GSURF_CERT_MANAGER_CONFIG_H */
