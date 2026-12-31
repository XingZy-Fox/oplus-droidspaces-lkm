// SPDX-License-Identifier: GPL-2.0-only
/* Issue #19: access(2)/faccessat(2) on fabricated id-map procfs files. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { \
	dprintf(2, "FAIL userns-idmap-access line %d: %s errno=%d\n", \
		__LINE__, #expr, errno); \
	_exit(1); } } while (0)

static void write_file(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY);
	CHECK(fd >= 0);
	CHECK(write(fd, value, strlen(value)) == (ssize_t)strlen(value));
	CHECK(close(fd) == 0);
}

static void check_exists(const char *path)
{
	CHECK(access(path, F_OK) == 0);
	CHECK(faccessat(AT_FDCWD, path, F_OK, 0) == 0);
#ifdef SYS_faccessat2
	CHECK(syscall(SYS_faccessat2, AT_FDCWD, path, F_OK, 0) == 0);
#endif
	CHECK(access(path, X_OK) == -1 && errno == EACCES);
}

static void run_userns(void)
{
	/* Unprivileged owner, matching Chromium's content sandbox. */
	CHECK(setgid(1000) == 0 && setuid(1000) == 0);
	CHECK(unshare(CLONE_NEWUSER) == 0);

	check_exists("/proc/self/setgroups");
	check_exists("/proc/self/uid_map");
	check_exists("/proc/self/gid_map");
	check_exists("/proc/self/projid_map");

	/* The probe must not just exist: the following writes must succeed. */
	write_file("/proc/self/setgroups", "deny\n");
	write_file("/proc/self/uid_map", "0 1000 1\n");
	write_file("/proc/self/gid_map", "0 1000 1\n");
}

int main(void)
{
	pid_t pid;
	int status;

	pid = fork();
	CHECK(pid >= 0);
	if (!pid) {
		run_userns();
		puts("userns: id-map access ok");
		_exit(0);
	}
	CHECK(waitpid(pid, &status, 0) == pid);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		dprintf(2, "FAIL userns-idmap-access: child status=0x%x\n",
			status);
		return 1;
	}

	puts("DS_USERNS_IDMAP_ACCESS_PASS: access/faccessat see id-map files in a new user namespace");
	return 0;
}
