/*-
 * SPDX-License-Identifier: BSD-2-Clause
 *
 * Copyright (c) 2026 The SiliconBSD Project
 *
 * Minimal static PID 1 for the native bring-up RAM-root image.
 *
 * Goals:
 *   - run from a tiny UFS image preloaded by loader.efi as md(4) /dev/md0;
 *   - make sure /dev is usable and attach stdio to /dev/console;
 *   - print enough identity/diagnostic output to prove userland started;
 *   - restart a rescue(8) shell on the console (no dynamic libraries needed).
 *
 * This is a bring-up/recovery shell, not a general-purpose init(8).  It does
 * not read /etc/rc, does not manage gettys and does not configure networking.
 */

#include <sys/param.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <sys/ttycom.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/utsname.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static volatile sig_atomic_t shutdown_howto;

static void
shutdown_handler(int sig)
{
	switch (sig) {
	case SIGUSR2:
		shutdown_howto = RB_POWEROFF;
		break;
	case SIGUSR1:
		shutdown_howto = RB_HALT;
		break;
	case SIGINT:
		shutdown_howto = RB_AUTOBOOT;
		break;
	default:
		break;
	}
}

static void
install_shutdown_handlers(void)
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = shutdown_handler;
	sigemptyset(&sa.sa_mask);
	(void)sigaction(SIGUSR1, &sa, NULL);
	(void)sigaction(SIGUSR2, &sa, NULL);
	(void)sigaction(SIGINT, &sa, NULL);
}

static void
mount_devfs(void)
{
	struct iovec iov[4];
	char fstype[] = "fstype";
	char devfs[] = "devfs";
	char fspath[] = "fspath";
	char path[] = "/dev";

	mkdir("/dev", 0755);
	iov[0].iov_base = fstype;
	iov[0].iov_len = sizeof(fstype);
	iov[1].iov_base = devfs;
	iov[1].iov_len = sizeof(devfs);
	iov[2].iov_base = fspath;
	iov[2].iov_len = sizeof(fspath);
	iov[3].iov_base = path;
	iov[3].iov_len = sizeof(path);
	if (nmount(iov, nitems(iov), 0) != 0 && errno != EBUSY) {
		dprintf(2, "bringup-init: mounting devfs on /dev failed: %s\n",
		    strerror(errno));
	}
}

static int
open_console(void)
{
	int fd;

	fd = open("/dev/console", O_RDWR);
	if (fd < 0) {
		mount_devfs();
		fd = open("/dev/console", O_RDWR);
	}
	if (fd < 0) {
		fd = open("/dev/ttyv0", O_RDWR);
	}
	if (fd < 0) {
		fd = open("/dev/ttyu0", O_RDWR);
	}
	if (fd >= 0) {
		(void)dup2(fd, STDIN_FILENO);
		(void)dup2(fd, STDOUT_FILENO);
		(void)dup2(fd, STDERR_FILENO);
		if (fd > STDERR_FILENO)
			(void)close(fd);
	}
	return (fd >= 0 ? 0 : -1);
}

static void
print_identity(void)
{
	struct utsname u;

	printf("\n");
	printf("SiliconBSD bring-up init (PID %d)\n", (int)getpid());
	if (uname(&u) == 0) {
		printf("uname: %s %s %s %s\n", u.sysname, u.release,
		    u.version, u.machine);
	}
	printf("root: RAM-backed md(4) image; console: /dev/console\n");
	printf("shell: /rescue/sh (static rescue binary, no dynamic libs)\n");
	printf("SILICONBSD_BRINGUP_READY\n");
	fflush(stdout);
}

int
main(void)
{
	int console_ok;

	mkdir("/dev", 0755);
	console_ok = (open_console() == 0);
	if (!console_ok) {
		mount_devfs();
		console_ok = (open_console() == 0);
	}
	setvbuf(stdout, NULL, _IONBF, 0);
	setvbuf(stderr, NULL, _IONBF, 0);

	if (!console_ok)
		dprintf(STDERR_FILENO,
		    "bringup-init: no console device available\n");

	print_identity();
	install_shutdown_handlers();

	(void)setenv("PATH", "/rescue:/sbin:/bin:/usr/sbin:/usr/bin", 1);
	(void)setenv("HOME", "/", 1);
	(void)setenv("TERM", "vt100", 1);
	(void)setenv("SHELL", "/rescue/sh", 1);
	(void)setenv("PS1", "# ", 1);

	for (;;) {
		pid_t pid;
		int status;

		pid = fork();
		if (pid == 0) {
			int fd;

			(void)setsid();
			fd = open("/dev/console", O_RDWR);
			if (fd >= 0) {
				(void)ioctl(fd, TIOCSCTTY, 0);
				(void)dup2(fd, STDIN_FILENO);
				(void)dup2(fd, STDOUT_FILENO);
				(void)dup2(fd, STDERR_FILENO);
				if (fd > STDERR_FILENO)
					(void)close(fd);
			}
			execl("/rescue/sh", "sh", "-i", (char *)NULL);
			dprintf(STDERR_FILENO,
			    "bringup-init: exec /rescue/sh failed: %s\n",
			    strerror(errno));
			_exit(127);
		}
		if (pid < 0) {
			dprintf(STDERR_FILENO,
			    "bringup-init: fork failed: %s; retrying\n",
			    strerror(errno));
			sleep(1);
			continue;
		}
		if (waitpid(pid, &status, 0) < 0) {
			if (errno == EINTR) {
				if (shutdown_howto != 0)
					(void)reboot(shutdown_howto);
				continue;
			}
			sleep(1);
			continue;
		}
		if (shutdown_howto != 0)
			(void)reboot(shutdown_howto);
		printf("\nbringup-init: /rescue/sh exited (status 0x%x); "
		    "restarting\n", status);
		sleep(1);
	}
}
