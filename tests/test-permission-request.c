/*
 * test-permission-request.c - GsurfPermissionRequest
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <gsurf.h>

/* counts ::decided and keeps the last answer */
typedef struct {
	guint    count;
	gboolean allowed;
} Decisions;

static void
on_decided(
	GsurfPermissionRequest *request,
	gboolean                allowed,
	gpointer                data
){
	Decisions *d;

	(void)request;
	d = (Decisions *)data;
	d->count++;
	d->allowed = allowed;
}

/* A request is decided once (#579): a second allow or deny, as when a
 * module and the prompt both answer, emits nothing, so the engine's
 * request is never answered twice. */
static void
test_decided_once(void)
{
	g_autoptr(GsurfPermissionRequest) req = NULL;
	Decisions d = { 0, FALSE };

	req = gsurf_permission_request_new(GSURF_PERMISSION_TYPE_GEOLOCATION,
		"https://a.example");
	g_signal_connect(req, "decided", G_CALLBACK(on_decided), &d);
	g_assert_false(gsurf_permission_request_get_handled(req));

	gsurf_permission_request_deny(req);
	g_assert_true(gsurf_permission_request_get_handled(req));
	g_assert_cmpuint(d.count, ==, 1);
	g_assert_false(d.allowed);

	gsurf_permission_request_allow(req);
	gsurf_permission_request_deny(req);
	g_assert_cmpuint(d.count, ==, 1);
	g_assert_false(d.allowed);
}

/* the same for a request that was allowed first */
static void
test_allowed_once(void)
{
	g_autoptr(GsurfPermissionRequest) req = NULL;
	Decisions d = { 0, FALSE };

	req = gsurf_permission_request_new(GSURF_PERMISSION_TYPE_NOTIFICATION,
		"https://b.example");
	g_signal_connect(req, "decided", G_CALLBACK(on_decided), &d);
	gsurf_permission_request_allow(req);
	gsurf_permission_request_deny(req);
	g_assert_cmpuint(d.count, ==, 1);
	g_assert_true(d.allowed);
}

int
main(
	int    argc,
	char **argv
){
	g_test_init(&argc, &argv, NULL);
	g_test_add_func("/gsurf/permission-request/decided-once", test_decided_once);
	g_test_add_func("/gsurf/permission-request/allowed-once", test_allowed_once);
	return g_test_run();
}
