// SPDX-License-Identifier: GPL-2.0-only
/*
 * Verify that /proc/<pid>/status carries the NSpid-family lines and that they
 * report the pid namespace hierarchy correctly. Run after the module is
 * loaded; passes on kernels that already print the lines natively.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
	dprintf(2, "NSSTAT FAIL line %d: %s (errno=%d)\n", __LINE__, #expr, errno); \
	_exit(1); } } while (0)

static void read_status(char *buf, size_t size)
{
	int fd = open("/proc/self/status", O_RDONLY);
	ssize_t n;
	size_t off = 0;

	CHECK(fd >= 0);
	while (off < size - 1) {
		n = read(fd, buf + off, size - 1 - off);
		if (n < 0 && errno == EINTR)
			continue;
		CHECK(n >= 0);
		if (n == 0)
			break;
		off += (size_t)n;
	}
	close(fd);
	buf[off] = 0;
}

static const char *find_line(const char *buf, const char *key)
{
	size_t klen = strlen(key);
	const char *p = buf;

	while (p && *p) {
		if (!strncmp(p, key, klen))
			return p;
		p = strchr(p, '\n');
		if (p)
			p++;
	}
	return NULL;
}

static int parse_fields(const char *line, int *vals, int max)
{
	const char *p = strchr(line, ':');
	int n = 0;

	if (!p)
		return -1;
	p++;
	while (*p && *p != '\n') {
		char *end;
		long v;

		while (*p == '\t')
			p++;
		if (*p == '\n' || !*p)
			break;
		if (n >= max)
			return -1;
		errno = 0;
		v = strtol(p, &end, 10);
		if (end == p || errno)
			return -1;
		vals[n++] = (int)v;
		p = end;
	}
	return n;
}

static void check_status(const int *expected, int count)
{
	char buf[8192];
	static const char * const keys[] = { "NStgid:", "NSpid:", "NSpgid:", "NSsid:" };
	int i;

	read_status(buf, sizeof(buf));
	for (i = 0; i < 4; i++) {
		const char *line = find_line(buf, keys[i]);
		int vals[8];
		int n;

		CHECK(line != NULL);
		n = parse_fields(line, vals, 8);
		CHECK(n == count);
		if (count == 1)
			CHECK(vals[0] == expected[i]);
	}
}

static void check_ns_link(const char *path)
{
	char buf[128];
	struct stat st;
	ssize_t n;

	CHECK(lstat(path, &st) == 0);
	CHECK(S_ISLNK(st.st_mode));
	CHECK(stat(path, &st) == 0);
	CHECK(st.st_ino != 0);
	n = readlink(path, buf, sizeof(buf) - 1);
	CHECK(n > 5);
	buf[n] = '\0';
	CHECK(!strncmp(buf, "pid:[", 5));
	CHECK(buf[n - 1] == ']');
}

/* Every namespace entry that resolves must also be enumerated by readdir. */
static void check_ns_listed(const char *name)
{
	char path[64];
	struct dirent *de;
	struct stat st;
	DIR *dir;
	int found = 0;

	snprintf(path, sizeof(path), "/proc/self/ns/%s", name);
	if (lstat(path, &st) != 0)
		return;
	dir = opendir("/proc/self/ns");
	CHECK(dir != NULL);
	while ((de = readdir(dir)) != NULL) {
		if (!strcmp(de->d_name, name)) {
			found = 1;
			break;
		}
	}
	closedir(dir);
	CHECK(found == 1);
}

static void check_ns_listing(void)
{
	static const char * const names[] = {
		"ipc", "pid", "pid_for_children", "user",
	};
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		check_ns_listed(names[i]);
}

/* Repeated lookups must reuse the cached procfs symlink inode (stable st_ino). */
static void check_ns_stable(const char *name)
{
	char path[64];
	struct stat a, b;

	snprintf(path, sizeof(path), "/proc/self/ns/%s", name);
	if (lstat(path, &a) != 0)
		return;
	CHECK(S_ISLNK(a.st_mode));
	CHECK(lstat(path, &b) == 0);
	CHECK(a.st_ino == b.st_ino);
	CHECK(stat(path, &a) == 0);
	CHECK(stat(path, &b) == 0);
	CHECK(a.st_ino == b.st_ino);
}

static void check_ns_stability(void)
{
	static const char * const names[] = {
		"ipc", "pid", "pid_for_children", "user",
	};
	size_t i;

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		check_ns_stable(names[i]);
}

/* The id-map files resolve relative to a /proc/<pid> directory fd too. */
static void check_idmap_dfd(void)
{
	char buf[256];
	int dfd, fd;
	ssize_t n;

	dfd = open("/proc/self", O_PATH | O_DIRECTORY | O_CLOEXEC);
	CHECK(dfd >= 0);
	fd = openat(dfd, "uid_map", O_RDONLY | O_CLOEXEC);
	CHECK(fd >= 0);
	n = read(fd, buf, sizeof(buf) - 1);
	CHECK(n > 0);
	close(fd);
	fd = openat(dfd, "gid_map", O_RDONLY | O_CLOEXEC);
	CHECK(fd >= 0);
	n = read(fd, buf, sizeof(buf) - 1);
	CHECK(n > 0);
	close(fd);
	close(dfd);
}

int main(void)
{
	int expected[4] = { (int)getpid(), (int)getpid(), (int)getpgrp(),
			    (int)getsid(0) };
	pid_t child;
	int status;

	/* Single level: every line has exactly the init-namespace value. */
	check_status(expected, 1);
	check_ns_link("/proc/self/ns/pid_for_children");
	check_ns_listing();
	check_ns_stability();
	check_idmap_dfd();

	/* Nested pid namespace: the grandchild is pid 1 in the new namespace
	 * and its pid struct carries two levels, so every NS* line must list
	 * the outer pid followed by the inner one.
	 */
	child = fork();
	CHECK(child >= 0);
	if (child == 0) {
		pid_t grandchild;

		CHECK(unshare(CLONE_NEWPID) == 0);
		grandchild = fork();
		CHECK(grandchild >= 0);
		if (grandchild == 0) {
			char buf[8192];
			const char *line;
			int vals[8];

			CHECK(getpid() == 1);
			check_ns_link("/proc/self/ns/pid");
			check_ns_link("/proc/self/ns/pid_for_children");
			check_ns_listing();
			check_ns_stability();
			read_status(buf, sizeof(buf));
			line = find_line(buf, "NSpid:");
			CHECK(line != NULL);
			CHECK(parse_fields(line, vals, 8) == 2);
			CHECK(vals[0] > 1);
			CHECK(vals[1] == 1);
			line = find_line(buf, "NStgid:");
			CHECK(line != NULL);
			CHECK(parse_fields(line, vals, 8) == 2);
			CHECK(vals[0] > 1);
			CHECK(vals[1] == 1);
			_exit(0);
		}
		CHECK(waitpid(grandchild, &status, 0) == grandchild);
		CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
		_exit(0);
	}
	CHECK(waitpid(child, &status, 0) == child);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	puts("NSSTAT OK");
	return 0;
}
