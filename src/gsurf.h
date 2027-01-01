/*
 * gsurf.h - GSURF (GObject Surf) Main Umbrella Header
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Include this header to get access to all public GSURF APIs.
 *
 * GSURF is a GObject-based web browser library (a port of suckless surf)
 * with a modular extension system, YAML + C configuration, and an
 * optional MCP server. The bulk of the browser lives in this library so
 * that other applications can embed it.
 */

#ifndef GSURF_H
#define GSURF_H

#define GSURF_INSIDE

/* Core headers */
#include "gsurf-types.h"
#include "gsurf-enums.h"
#include "gsurf-version.h"

/* Configuration */
#include "config/gsurf-settings.h"
#include "config/gsurf-config.h"
#include "config/gsurf-config-compiler.h"
#include "config/gsurf-keymap.h"

/* Boxed types */
#include "boxed/gsurf-hit-test.h"
#include "boxed/gsurf-certificate.h"
#include "boxed/gsurf-navigation-action.h"
#include "boxed/gsurf-menu-item.h"
#include "boxed/gsurf-uri-parameters.h"
#include "boxed/gsurf-keybind.h"
#include "boxed/gsurf-mousebind.h"
#include "boxed/gsurf-keybind-help.h"

/* Core classes */
#include "core/gsurf-view.h"
#include "core/gsurf-view-frames.h"
#include "core/gsurf-view-automation.h"
#include "core/gsurf-remote.h"
#include "core/gsurf-backend.h"
#include "core/gsurf-application.h"
#include "core/gsurf-download.h"
#include "core/gsurf-find-controller.h"
#include "core/gsurf-permission-request.h"
#include "core/gsurf-web-process.h"
#include "core/gsurf-container-registry.h"
#include "core/gsurf-prompt.h"
#include "core/gsurf-minibuffer.h"
#include "core/gsurf-spell-check.h"
#include "core/gsurf-edit-field.h"

/* Window */
#include "window/gsurf-window.h"
#include "window/gsurf-window-layout.h"

/* Module system */
#include "module/gsurf-module.h"
#include "module/gsurf-module-manager.h"
#include "config/gsurf-config-binds.h"

/* Hook-point interfaces */
#include "interfaces/gsurf-input-handler.h"
#include "interfaces/gsurf-action-handler.h"
#include "interfaces/gsurf-uri-handler.h"
#include "interfaces/gsurf-navigation-hook.h"
#include "interfaces/gsurf-script-injector.h"
#include "interfaces/gsurf-setting-provider.h"
#include "interfaces/gsurf-permission-handler.h"
#include "interfaces/gsurf-download-handler.h"
#include "interfaces/gsurf-cert-handler.h"
#include "interfaces/gsurf-request-filter.h"
#include "interfaces/gsurf-status-provider.h"
#include "interfaces/gsurf-context-menu-provider.h"
#include "interfaces/gsurf-render-overlay.h"
#include "interfaces/gsurf-prompt-provider.h"
#include "interfaces/gsurf-keybind-provider.h"
#include "interfaces/gsurf-tab-tree-provider.h"

/* Utilities */
#include "util/gsurf-keys.h"
#include "util/gsurf-kiosk.h"
#include "util/gsurf-pwa.h"
#include "util/gsurf-host-rules.h"
#include "util/gsurf-private-file.h"
#include "util/gsurf-languages.h"
#include "util/gsurf-runtime-dir.h"
#include "util/gsurf-site-zoom.h"
#include "core/gsurf-site-settings.h"
#include "util/gsurf-keyseq.h"
#include "util/gsurf-columns.h"
#include "util/gsurf-editor.h"

#undef GSURF_INSIDE

G_BEGIN_DECLS

/**
 * gsurf_init:
 * @argc: (inout) (optional): address of argc from main()
 * @argv: (inout) (array length=argc) (optional): address of argv from main()
 *
 * Initializes the GSURF library. Must be called before using any other
 * GSURF functions. Idempotent.
 */
void gsurf_init(int *argc, char ***argv);

/**
 * gsurf_init_check:
 * @argc: (inout) (optional): address of argc from main()
 * @argv: (inout) (array length=argc) (optional): address of argv from main()
 * @error: (out) (optional): location to store an error
 *
 * Initializes the GSURF library, returning %FALSE on failure instead of
 * aborting.
 *
 * Returns: %TRUE on success
 */
gboolean gsurf_init_check(int *argc, char ***argv, GError **error);

/**
 * gsurf_is_initialized:
 *
 * Returns: %TRUE if GSURF has been initialized.
 */
gboolean gsurf_is_initialized(void);

G_END_DECLS

#endif /* GSURF_H */
