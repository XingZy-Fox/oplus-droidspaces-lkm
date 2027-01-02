// SPDX-License-Identifier: GPL-2.0-only
#define _GNU_SOURCE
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
	dprintf(2, "FAIL userns-chroot line %d: %s errno=%d\n", __LINE__, #expr, errno); \
	_exit(1); } } while (0)

static void write_file(const char *path, const char *value)
{
	int fd = open(path, O_WRONLY);
	CHECK(fd >= 0);
	CHECK(write(fd, value, strlen(value)) == (ssize_t)strlen(value));
	CHECK(close(fd) == 0);
}

static void setup_root(void)
{
	int fd;

	CHECK(mkdir("/chroot-test", 0755) == 0);
	fd = open("/chroot-test/inside", O_CREAT | O_WRONLY, 0644);
	CHECK(fd >= 0);
	CHECK(close(fd) == 0);
	fd = open("/outside-marker", O_CREAT | O_WRONLY, 0644);
	CHECK(fd >= 0);
	CHECK(close(fd) == 0);
}

static void check_chroot(void)
{
	CHECK(chroot("/chroot-test") == 0);
	CHECK(chdir("/") == 0);
	CHECK(access("/inside", F_OK) == 0);
	CHECK(access("/outside-marker", F_OK) == -1 && errno == ENOENT);
}

static void expect_child_ok(pid_t pid)
{
	int status;

	CHECK(waitpid(pid, &status, 0) == pid);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		dprintf(2, "FAIL userns-chroot: child status=0x%x\n", status);
		exit(1);
	}
}

int main(void)
{
	pid_t pid;
	int fd;

	CHECK(getuid() == 0);
	setup_root();

	/* Plain root chroot, as the reporter's first command. */
	pid = fork();
	CHECK(pid >= 0);
	if (!pid) {
		check_chroot();
		puts("plain-root: chroot ok");
		_exit(0);
	}
	expect_child_ok(pid);

	/*
	 * unshare(CLONE_NEWUSER) followed by chroot(2): the pipe that killed
	 * Firefox's content sandbox. The new namespace root maps to uid 0.
	 */
	pid = fork();
	CHECK(pid >= 0);
	if (!pid) {
		CHECK(unshare(CLONE_NEWUSER) == 0);
		fd = open("/proc/self/setgroups", O_WRONLY);
		if (fd >= 0) {
			ssize_t ret = write(fd, "deny\n", 5);
			(void)ret;
			close(fd);
		}
		write_file("/proc/self/uid_map", "0 0 1\n");
		write_file("/proc/self/gid_map", "0 0 1\n");
		check_chroot();
		puts("userns: chroot ok");
		_exit(0);
	}
	expect_child_ok(pid);

	puts("DS_USERNS_CHROOT_PASS: chroot works in a new user namespace");
	return 0;
}
