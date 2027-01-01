/*
 * gsurf-web-process.c - Web-process extension registry
 *
 * Copyright (C) 2026 Zach Podbielniak
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "gsurf-web-process.h"
#include <glib/gstdio.h>
#include <gio/gio.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <fcntl.h>

/* One registered web-process extension. */
typedef struct {
	gchar    *path;   /* absolute path of the .so */
	GVariant *data;   /* initialization payload, or NULL */
} WebProcessExtension;

static GMutex      registry_lock;
static GHashTable *registry;   /* name (gchar*) -> WebProcessExtension* */

static void
web_process_extension_free(gpointer data)
{
	WebProcessExtension *ext = data;

	g_free(ext->path);
	g_clear_pointer(&ext->data, g_variant_unref);
	g_free(ext);
}

/* Lazily create the registry; callers hold registry_lock. */
static GHashTable *
get_registry(void)
{
	if (registry == NULL)
		registry = g_hash_table_new_full(g_str_hash, g_str_equal, g_free,
			web_process_extension_free);
	return registry;
}

void
gsurf_web_process_extension_register(const gchar *name, const gchar *path, GVariant *data)
{
	WebProcessExtension *ext;

	g_return_if_fail(name != NULL && *name != '\0');
	g_return_if_fail(path != NULL && g_path_is_absolute(path));

	ext = g_new0(WebProcessExtension, 1);
	ext->path = g_strdup(path);
	ext->data = data != NULL ? g_variant_ref_sink(data) : NULL;

	g_mutex_lock(&registry_lock);
	g_hash_table_replace(get_registry(), g_strdup(name), ext);
	g_mutex_unlock(&registry_lock);
}

void
gsurf_web_process_extension_unregister(const gchar *name)
{
	g_return_if_fail(name != NULL);

	g_mutex_lock(&registry_lock);
	if (registry != NULL)
		g_hash_table_remove(registry, name);
	g_mutex_unlock(&registry_lock);
}

/* Each process's directory is "webext-PID-NONCE", and while the process
 * lives it holds an flock() on "webext-PID-NONCE.lock" beside it. The
 * nonce keeps two processes with the same PID in different PID
 * namespaces (a flatpak, a distrobox, a container sharing the runtime
 * directory) apart; the lock says the owner is alive wherever it runs,
 * which /proc/PID cannot: a live process in another namespace has no
 * /proc entry here, and a dead one's PID may be reused here. */
static gint link_lock_fd = -1;
static gchar *link_dir_name = NULL;
static GMutex link_name_lock;   /* guards the two above */

/* The leaf name of this process's directory (no lock taken). Made once
 * and kept for the life of the process. */
static const gchar *
link_directory_name(void)
{
	const gchar *name;

	g_mutex_lock(&link_name_lock);
	if (link_dir_name == NULL)
		link_dir_name = g_strdup_printf("webext-%ld-%08x", (long)getpid(),
			(guint)g_random_int());
	name = link_dir_name;
	g_mutex_unlock(&link_name_lock);
	return name;
}

/* Take this process's liveness lock, once. Kept open (never closed) for
 * the life of the process, so the kernel drops it when the process ends
 * however it ends. */
static void
hold_link_lock(const gchar *parent)
{
	g_autofree gchar *lock_name = NULL;
	g_autofree gchar *lock_path = NULL;
	gint fd;

	lock_name = g_strconcat(link_directory_name(), ".lock", NULL);
	g_mutex_lock(&link_name_lock);
	if (link_lock_fd >= 0) {
		g_mutex_unlock(&link_name_lock);
		return;
	}
	lock_path = g_build_filename(parent, lock_name, NULL);
	fd = g_open(lock_path, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
	if (fd >= 0 && flock(fd, LOCK_EX | LOCK_NB) != 0) {
		close(fd);
		fd = -1;
	}
	link_lock_fd = fd;
	g_mutex_unlock(&link_name_lock);
}

/* Whether the process that made the directory @name (in @parent) is
 * gone. A directory with a lock file is gone exactly when its lock can
 * be taken; one without (made by a gsurf before 0.11.2, "webext-PID")
 * falls back to /proc/PID. */
static gboolean
link_dir_owner_gone(const gchar *parent, const gchar *name)
{
	g_autofree gchar *lock_name = g_strconcat(name, ".lock", NULL);
	g_autofree gchar *lock_path = g_build_filename(parent, lock_name, NULL);
	g_autofree gchar *proc = NULL;
	gchar *end = NULL;
	guint64 pid;
	gint fd;

	fd = g_open(lock_path, O_RDWR | O_CLOEXEC, 0);
	if (fd >= 0) {
		gboolean gone = flock(fd, LOCK_EX | LOCK_NB) == 0;

		/* the lock is released by close(); the file goes with the
		 * directory below */
		close(fd);
		return gone;
	}
	pid = g_ascii_strtoull(name + 7, &end, 10);
	if (end == NULL || *end != '\0' || pid == 0)
		return FALSE;   /* a new-style name without its lock: not ours to judge */
	proc = g_strdup_printf("/proc/%" G_GUINT64_FORMAT, pid);
	return !g_file_test(proc, G_FILE_TEST_EXISTS);
}

/* Remove link directories left behind by gsurf processes that are gone, so
 * the runtime directory does not accumulate one entry per past launch. */
static void
prune_stale_link_dirs(const gchar *parent)
{
	g_autoptr(GDir) dir = g_dir_open(parent, 0, NULL);
	const gchar *name;

	if (dir == NULL)
		return;
	while ((name = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *path = NULL;
		g_autofree gchar *lock_path = NULL;
		g_autoptr(GDir) stale = NULL;
		const gchar *entry;

		if (!g_str_has_prefix(name, "webext-") || g_str_has_suffix(name, ".lock"))
			continue;
		if (g_strcmp0(name, link_directory_name()) == 0)
			continue;
		if (!link_dir_owner_gone(parent, name))
			continue;
		path = g_build_filename(parent, name, NULL);
		stale = g_dir_open(path, 0, NULL);
		while (stale != NULL && (entry = g_dir_read_name(stale)) != NULL) {
			g_autofree gchar *link = g_build_filename(path, entry, NULL);
			g_unlink(link);
		}
		g_rmdir(path);
		lock_path = g_strconcat(path, ".lock", NULL);
		g_unlink(lock_path);
	}
}

/* This process's directory of extension links (not created). */
static gchar *
link_directory_path(void)
{
	return g_build_filename(g_get_user_runtime_dir(), "gsurf", link_directory_name(), NULL);
}

static gchar *
build_link_directory(void)
{
	g_autofree gchar *parent = g_build_filename(g_get_user_runtime_dir(), "gsurf", NULL);
	g_autofree gchar *dir_path = link_directory_path();
	g_autoptr(GDir) dir = NULL;
	GHashTableIter it;
	gpointer key, value;
	const gchar *entry;

	if (g_mkdir_with_parents(dir_path, 0700) != 0) {
		g_warning("gsurf: cannot create web-process extension directory %s", dir_path);
		return NULL;
	}
	hold_link_lock(parent);
	prune_stale_link_dirs(parent);

	/* Drop links from an earlier registration set. */
	dir = g_dir_open(dir_path, 0, NULL);
	while (dir != NULL && (entry = g_dir_read_name(dir)) != NULL) {
		g_autofree gchar *link = g_build_filename(dir_path, entry, NULL);
		g_unlink(link);
	}

	g_hash_table_iter_init(&it, registry);
	while (g_hash_table_iter_next(&it, &key, &value)) {
		WebProcessExtension *ext = value;
		g_autofree gchar *base = g_path_get_basename(ext->path);
		g_autofree gchar *link_name = g_strdup_printf("%s-%s", (const gchar *)key, base);
		g_autofree gchar *link = g_build_filename(dir_path, link_name, NULL);

		if (symlink(ext->path, link) != 0)
			g_warning("gsurf: cannot link web-process extension %s", ext->path);
	}
	return g_steal_pointer(&dir_path);
}

gchar *
gsurf_web_process_extension_get_directory(void)
{
	gchar *dir = NULL;

	g_mutex_lock(&registry_lock);
	if (registry != NULL && g_hash_table_size(registry) == 1) {
		/* A single extension: point the engine at its own directory, which
		 * also keeps it readable inside a sandboxed web process. */
		GHashTableIter it;
		gpointer value;

		g_hash_table_iter_init(&it, registry);
		if (g_hash_table_iter_next(&it, NULL, &value))
			dir = g_path_get_dirname(((WebProcessExtension *)value)->path);
	} else if (registry != NULL && g_hash_table_size(registry) > 1) {
		dir = build_link_directory();
	}
	g_mutex_unlock(&registry_lock);
	return dir;
}

gchar *
gsurf_web_process_extension_get_link_directory(void)
{
	gchar *path = link_directory_path();

	/* It must exist before a sandbox can be told about it. */
	if (g_mkdir_with_parents(path, 0700) != 0) {
		g_warning("gsurf: cannot create web-process extension directory %s: %s",
			path, g_strerror(errno));
		g_free(path);
		return NULL;
	}
	{
		g_autofree gchar *parent = g_path_get_dirname(path);

		hold_link_lock(parent);
	}
	return path;
}

/* Whether @target is already a copy of @source: a regular file (not a
 * link) of the same size, written no earlier than @source. */
static gboolean
copy_is_current(const gchar *source, const gchar *target)
{
	GStatBuf from, to;

	if (g_lstat(target, &to) != 0 || !S_ISREG(to.st_mode))
		return FALSE;
	if (g_stat(source, &from) != 0)
		return FALSE;
	return from.st_size == to.st_size && to.st_mtime >= from.st_mtime;
}

/* Copy @source to @target atomically: into a temporary file next to it,
 * then renamed over it. A web process starting at the same moment (the
 * directory is shared by every context, and each new web process asks
 * for it again) never finds the file missing or half written, and one
 * that already mapped the old copy keeps its inode. */
static gboolean
copy_atomically(const gchar *source, const gchar *target, GError **error)
{
	g_autofree gchar *tmp_path = g_strdup_printf("%s.tmp-%ld", target, (long)getpid());
	g_autoptr(GFile) from = g_file_new_for_path(source);
	g_autoptr(GFile) tmp = g_file_new_for_path(tmp_path);

	if (!g_file_copy(from, tmp, G_FILE_COPY_OVERWRITE, NULL, NULL, NULL, error))
		return FALSE;
	if (g_rename(tmp_path, target) != 0) {
		gint saved = errno;

		g_unlink(tmp_path);
		g_set_error(error, G_FILE_ERROR, g_file_error_from_errno(saved),
			"cannot rename %s to %s: %s", tmp_path, target, g_strerror(saved));
		return FALSE;
	}
	return TRUE;
}

gchar *
gsurf_web_process_extension_build_copy_directory(void)
{
	g_autofree gchar *parent = g_build_filename(g_get_user_runtime_dir(), "gsurf", NULL);
	g_autofree gchar *dir_path = NULL;
	g_autoptr(GHashTable) wanted = NULL;
	g_autoptr(GDir) dir = NULL;
	GHashTableIter it;
	gpointer key, value;
	const gchar *entry;

	g_mutex_lock(&registry_lock);
	if (registry == NULL || g_hash_table_size(registry) == 0) {
		g_mutex_unlock(&registry_lock);
		return NULL;
	}
	dir_path = gsurf_web_process_extension_get_link_directory();
	if (dir_path == NULL) {
		g_mutex_unlock(&registry_lock);
		return NULL;
	}
	prune_stale_link_dirs(parent);

	/* 1. A current copy of each registered extension, as "NAME-FILE.so".
	 * The directory is asked for again by every new web process (each
	 * context, each view's process), so an up-to-date copy is kept
	 * rather than rewritten; a changed one is replaced atomically. */
	wanted = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
	g_hash_table_iter_init(&it, registry);
	while (g_hash_table_iter_next(&it, &key, &value)) {
		WebProcessExtension *ext = value;
		g_autofree gchar *base = g_path_get_basename(ext->path);
		gchar *name = g_strdup_printf("%s-%s", (const gchar *)key, base);
		g_autofree gchar *target = g_build_filename(dir_path, name, NULL);
		g_autoptr(GError) error = NULL;

		g_hash_table_add(wanted, name);
		if (copy_is_current(ext->path, target))
			continue;
		/* A missing copy only loses that extension; the rest still load. */
		if (!copy_atomically(ext->path, target, &error))
			g_warning("gsurf: cannot copy web-process extension %s to %s: %s",
				ext->path, target, error->message);
	}

	/* 2. Drop whatever else is here: extensions unregistered since, the
	 * links of gsurf_web_process_extension_get_directory(), leftovers. */
	dir = g_dir_open(dir_path, 0, NULL);
	while (dir != NULL && (entry = g_dir_read_name(dir)) != NULL) {
		if (!g_hash_table_contains(wanted, entry)) {
			g_autofree gchar *old = g_build_filename(dir_path, entry, NULL);

			g_unlink(old);
		}
	}
	g_mutex_unlock(&registry_lock);
	return g_steal_pointer(&dir_path);
}

GVariant *
gsurf_web_process_extension_get_user_data(void)
{
	GVariantBuilder builder;
	GHashTableIter it;
	gpointer key, value;

	g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
	g_mutex_lock(&registry_lock);
	if (registry != NULL) {
		g_hash_table_iter_init(&it, registry);
		while (g_hash_table_iter_next(&it, &key, &value)) {
			WebProcessExtension *ext = value;

			if (ext->data != NULL)
				g_variant_builder_add(&builder, "{sv}", (const gchar *)key, ext->data);
		}
	}
	g_mutex_unlock(&registry_lock);
	return g_variant_ref_sink(g_variant_builder_end(&builder));
}

/* --- whether the engine's sandbox can start --- */

/* The directory of the session bus's socket, which WebKit mounts in the
 * sandbox of its D-Bus proxy: read from the address as WebKit does. NULL
 * when the address names no path (an abstract socket, another transport). */
static gchar *
session_bus_directory(const gchar *address)
{
	const gchar *path;
	g_autofree gchar *socket_path = NULL;

	if (!g_str_has_prefix(address, "unix:"))
		return NULL;
	path = strstr(address, "path=");
	if (path == NULL)
		return NULL;
	path += strlen("path=");
	socket_path = g_strndup(path, strcspn(path, ","));
	return g_path_get_dirname(socket_path);
}

/* The program @name: the system's own, which WebKit runs and which a
 * security policy may single out, before another one on $PATH. */
static gchar *
find_system_program(const gchar *name)
{
	gchar *path = g_build_filename("/usr/bin", name, NULL);

	if (g_file_test(path, G_FILE_TEST_IS_EXECUTABLE))
		return path;
	g_free(path);
	return g_find_program_in_path(name);
}

/* Run true(1) in a sandbox like WebKit's: @proxy FALSE for the web
 * process's, TRUE for the D-Bus proxy's, which has @bus_dir mounted and a
 * /.flatpak-info made in its root. The mounts keep WebKit's order: a
 * @bus_dir of "/" covers everything before it. */
static gboolean
try_sandbox(const gchar *bwrap, gboolean proxy, const gchar *bus_dir)
{
	static const gchar *const layout[] = {
		"--ro-bind", "/usr", "/usr",
		"--ro-bind-try", "/bin", "/bin",
		"--ro-bind-try", "/lib", "/lib",
		"--ro-bind-try", "/lib64", "/lib64",
		"--ro-bind-try", "/nix/store", "/nix/store",
		"--ro-bind-try", "/gnu/store", "/gnu/store",
		"--ro-bind", "/etc", "/etc",
		"--dev", "/dev", "--proc", "/proc", "--tmpfs", "/tmp",
		"--unshare-uts", "--unshare-pid", "--new-session", NULL
	};
	g_autoptr(GPtrArray) argv = g_ptr_array_new();
	g_autofree gchar *program = find_system_program("true");
	gint status = 0;
	guint i;

	if (program == NULL)
		return FALSE;
	g_ptr_array_add(argv, (gpointer)bwrap);
	for (i = 0; layout[i] != NULL; i++)
		g_ptr_array_add(argv, (gpointer)layout[i]);
	if (proxy) {
		if (bus_dir != NULL) {
			g_ptr_array_add(argv, (gpointer)"--bind");
			g_ptr_array_add(argv, (gpointer)bus_dir);
			g_ptr_array_add(argv, (gpointer)bus_dir);
		}
		/* Contents from standard input, which is /dev/null. */
		g_ptr_array_add(argv, (gpointer)"--ro-bind-data");
		g_ptr_array_add(argv, (gpointer)"0");
		g_ptr_array_add(argv, (gpointer)"/.flatpak-info");
	} else {
		g_ptr_array_add(argv, (gpointer)"--unshare-net");
		g_ptr_array_add(argv, (gpointer)"--unshare-ipc");
	}
	g_ptr_array_add(argv, program);
	g_ptr_array_add(argv, NULL);
	return g_spawn_sync(NULL, (gchar **)argv->pdata, NULL,
			G_SPAWN_STDOUT_TO_DEV_NULL | G_SPAWN_STDERR_TO_DEV_NULL,
			NULL, NULL, NULL, NULL, &status, NULL) &&
		g_spawn_check_wait_status(status, NULL);
}

static gboolean
sandbox_probe(void)
{
	const gchar *address = g_getenv("DBUS_SESSION_BUS_ADDRESS");
	g_autofree gchar *bwrap = NULL;
	g_autofree gchar *proxy = NULL;
	g_autofree gchar *bus_dir = NULL;

	/* WebKit asks the Flatpak portal, or sandboxes nothing (Snap). */
	if (g_file_test("/.flatpak-info", G_FILE_TEST_EXISTS) ||
	    g_getenv("SNAP_NAME") != NULL)
		return TRUE;
	bwrap = find_system_program("bwrap");
	if (bwrap == NULL || !try_sandbox(bwrap, FALSE, NULL))
		return FALSE;
	/* Without a session bus there is no proxy to start. */
	if (address == NULL)
		return TRUE;
	proxy = find_system_program("xdg-dbus-proxy");
	if (proxy == NULL)
		return FALSE;
	bus_dir = session_bus_directory(address);
	return try_sandbox(bwrap, TRUE, bus_dir);
}

gboolean
gsurf_web_process_sandbox_can_start(void)
{
	static gsize answer = 0;   /* 0 not tried, 1 no, 2 yes */

	if (g_once_init_enter(&answer))
		g_once_init_leave(&answer, sandbox_probe() ? 2 : 1);
	return answer == 2;
}
