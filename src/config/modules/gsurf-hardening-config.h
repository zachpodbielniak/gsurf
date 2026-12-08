/*
 * gsurf-hardening-config.h - Typed options of the hardening module
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * The `modules.hardening:` section as a plain C struct, the module's member of
 * #GsurfModuleConfigs (GsurfConfig::modules). A YAML config overlays it;
 * a C config assigns it:
 *
 *   config->modules.hardening.enabled = TRUE;
 *   config->modules.hardening.dnt = 1;
 *   GSURF_CONFIG_SET_STRING(config->modules.hardening.referer, "strip_cross_origin");
 *   {
 *       const gchar *skip[] = { "https_only", NULL };
 *
 *       g_ptr_array_add(config->modules.hardening.exempt,
 *           gsurf_hardening_config_exemption_new("^(localhost|.*\\.lan)$", skip));
 *   }
 *
 * See docs/hardening.org.
 */

#ifndef GSURF_HARDENING_CONFIG_H
#define GSURF_HARDENING_CONFIG_H

#include <glib.h>

G_BEGIN_DECLS

/**
 * GsurfHardeningConfigExemption: (copy-func gsurf_hardening_config_exemption_copy) (free-func gsurf_hardening_config_exemption_free)
 * @match: (nullable): the case-insensitive regex matched against the
 *   top-level page's host (`match`; required: a missing or invalid
 *   pattern rejects the whole `exempt` list)
 * @skip: (nullable) (array zero-terminated=1): the per-site features the
 *   site skips (`skip`: https_only, strip_params, referer, gpc, dnt,
 *   no_prefetch, webrtc or all; %NULL, no `skip:`, is a full site
 *   exception; an empty list skips nothing and is reported)
 *
 * One site exception (an element of `modules.hardening.exempt:`). In
 * YAML a bare pattern is a rule without `skip:`.
 *
 * Since: 0.8.0
 */
typedef struct _GsurfHardeningConfigExemption
{
	gchar  *match;
	gchar **skip;
} GsurfHardeningConfigExemption;

/**
 * GsurfHardeningConfig:
 * @enabled: run the module (`enabled`, default %FALSE)
 * @https_only: upgrade http:// navigations and subresources (`https_only`,
 *   default %TRUE)
 * @https_only_local: also upgrade localhost, LAN and private addresses
 *   (`https_only_local`, default %FALSE)
 * @strip_params: (nullable) (array zero-terminated=1): glob names of the
 *   query parameters stripped (`strip_params`, default utm_*, fbclid,
 *   gclid, dclid, mc_eid, igshid, _hsenc, yclid, msclkid; an empty list
 *   strips nothing; %NULL is the default list; YAML that is not a list is
 *   reported and keeps the value)
 * @referer: (nullable): the cross-origin Referer policy (`referer`:
 *   "off", "trim_cross_origin" or "strip_cross_origin", YAML false / "no"
 *   meaning off; default "trim_cross_origin"; %NULL or "" is the default,
 *   anything else is reported and the default used)
 * @gpc: send Sec-GPC: 1 and set navigator.globalPrivacyControl (`gpc`,
 *   default %TRUE)
 * @dnt: send DNT: 1 (`dnt`: 1 on, 0 off, -1 (YAML null or absent)
 *   follows the core `network.do_not_track`; default -1)
 * @no_prefetch: turn DNS prefetch off and cancel prefetches and pings
 *   (`no_prefetch`, default %TRUE)
 * @third_party_cookies: (nullable): the cookie policy of every session
 *   (`third_party_cookies`: "allow", "block" or "block_all", "true" /
 *   "false" meaning block / allow; default "block"; %NULL or "" is the
 *   default, anything else is reported and blocks)
 * @itp: WebKit's intelligent tracking prevention (`itp`, default %TRUE)
 * @webrtc: leave WebRTC to the core setting; %FALSE forces it off
 *   (`webrtc`, default %FALSE)
 * @exempt: (element-type GsurfHardeningConfigExemption): site exceptions
 *   (`exempt`; never %NULL, default empty: the shipped config exempts
 *   localhost and *.lan from https_only). A YAML `exempt:` replaces the
 *   whole list.
 * @web_process_extension: (nullable): the hardening web-process extension
 *   (`web_process_extension`; %NULL or "": the one built next to
 *   hardening.so; `~/` is expanded, a relative path is relative to the
 *   launch directory)
 *
 * The options of the hardening module (`modules.hardening:`).
 *
 * Since: 0.8.0
 */
typedef struct _GsurfHardeningConfig
{
	gboolean    enabled;
	gboolean    https_only;
	gboolean    https_only_local;
	gchar     **strip_params;
	gchar      *referer;
	gboolean    gpc;
	gint        dnt;
	gboolean    no_prefetch;
	gchar      *third_party_cookies;
	gboolean    itp;
	gboolean    webrtc;
	GPtrArray  *exempt;
	gchar      *web_process_extension;
} GsurfHardeningConfig;

/**
 * gsurf_hardening_config_exemption_new:
 * @match: (nullable): the host pattern
 * @skip: (nullable) (array zero-terminated=1): the features skipped, or
 *   %NULL for a full site exception
 *
 * A site exception for #GsurfHardeningConfig's @exempt (which frees it).
 *
 * Returns: (transfer full): a new #GsurfHardeningConfigExemption
 *
 * Since: 0.8.0
 */
GsurfHardeningConfigExemption *gsurf_hardening_config_exemption_new(const gchar *match,
                                                                    const gchar * const *skip);

/**
 * gsurf_hardening_config_exemption_copy:
 * @exemption: (nullable): a #GsurfHardeningConfigExemption
 *
 * A deep copy.
 *
 * Returns: (transfer full) (nullable): a new #GsurfHardeningConfigExemption, or %NULL
 *
 * Since: 0.8.0
 */
GsurfHardeningConfigExemption *gsurf_hardening_config_exemption_copy(const GsurfHardeningConfigExemption *exemption);

/**
 * gsurf_hardening_config_exemption_free:
 * @exemption: (nullable) (transfer full): a #GsurfHardeningConfigExemption
 *
 * Frees @exemption and what it holds.
 *
 * Since: 0.8.0
 */
void gsurf_hardening_config_exemption_free(GsurfHardeningConfigExemption *exemption);

G_END_DECLS

#endif /* GSURF_HARDENING_CONFIG_H */
