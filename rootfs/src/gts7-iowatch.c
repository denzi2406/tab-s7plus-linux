// SPDX-License-Identifier: GPL-2.0
/*
 * Galaxy Tab S7+: storage-stall watchdog. The kernel has no hung-task
 * detector, and a UFS stall freezes everything that touches the disk (sshd,
 * journald) while the network stack keeps answering, so the tablet hangs
 * until someone presses Power + Volume-Down.
 *
 * Every INTERVAL s a worker thread reads one block of the UFS disk with
 * O_DIRECT; every FS_INTERVAL s a second one rewrites and fsyncs a small file
 * on the root file system, which also catches a stuck journal or a file
 * system lock held by a task that never runs again (the raw read bypasses
 * ext4). If either is still pending after TIMEOUT s: raise the console log
 * level (pstore console keeps it), dump blocked tasks and all CPU backtraces
 * via SysRq w/l, wait a few seconds and reboot via SysRq b. Everything is
 * locked in RAM; the watchdog path itself touches only procfs.
 *
 *   gts7-iowatch [-n] [-t timeout] [-d /dev/sda] [-f file]   (-n: dry run, no SysRq)
 *   gts7-iowatch -n -S                                       (dry run, simulated stall)
 */
#define _GNU_SOURCE
#include <fcntl.h>
#include <malloc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define INTERVAL	10
#define FS_INTERVAL	30
#define BLOCK		4096

static const char *dev = "/dev/sda";
static const char *probe_file = "/var/lib/gts7-iowatch.probe";
static int timeout = 90, dry_run, simulate;
/* monotonic s of the pending operation, 0 = idle */
static atomic_llong read_started, fsync_started;

static long long now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec;
}

static void write_str(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY);

	if (fd < 0)
		return;
	/* a failed write cannot be reported anywhere useful */
	if (write(fd, s, strlen(s)) < 0) {
	}
	close(fd);
}

static void kmsg(const char *msg)
{
	char buf[160];

	snprintf(buf, sizeof(buf), "<2>gts7-iowatch: %s\n", msg);
	write_str("/dev/kmsg", buf);
}

static void *reader(void *arg)
{
	off_t span = 64LL << 20, pos = 0;
	void *buf;
	int fd;

	(void)arg;
	if (posix_memalign(&buf, BLOCK, BLOCK))
		exit(1);
	fd = open(dev, O_RDONLY | O_DIRECT);
	if (fd < 0) {
		perror(dev);
		exit(1);
	}
	for (;;) {
		read_started = now();
		if (simulate && pos >= 3 * BLOCK)
			pause();		/* simulated stall */
		if (pread(fd, buf, BLOCK, pos) != BLOCK)
			kmsg("read failed");
		read_started = 0;
		pos = (pos + 1024 * 1024 + BLOCK) % span;
		sleep(INTERVAL);
	}
	return NULL;
}

static void *syncer(void *arg)
{
	char stamp[24];
	int fd, n;

	(void)arg;
	for (;;) {
		fsync_started = now();
		fd = open(probe_file, O_WRONLY | O_CREAT | O_TRUNC, 0600);
		if (fd >= 0) {
			n = snprintf(stamp, sizeof(stamp), "%lld\n", now());
			if (write(fd, stamp, n) != n || fsync(fd))
				kmsg("probe file write failed");
			close(fd);
		}
		fsync_started = 0;
		sleep(FS_INTERVAL);
	}
	return NULL;
}

int main(int argc, char **argv)
{
	pthread_attr_t attr;
	pthread_t thr;
	int opt;

	while ((opt = getopt(argc, argv, "nSt:d:f:")) != -1) {
		switch (opt) {
		case 'n': dry_run = 1; break;
		case 'S': simulate = 1; break;
		case 't': timeout = atoi(optarg); break;
		case 'd': dev = optarg; break;
		case 'f': probe_file = optarg; break;
		default:
			fprintf(stderr, "usage: %s [-n] [-S] [-t s] [-d dev] [-f file]\n", argv[0]);
			return 2;
		}
	}
	/* keep the locked footprint small: one malloc arena, a small stack */
	mallopt(M_ARENA_MAX, 1);
	pthread_attr_init(&attr);
	pthread_attr_setstacksize(&attr, 128 * 1024);
	if (mlockall(MCL_CURRENT | MCL_FUTURE))
		perror("mlockall");
	if (pthread_create(&thr, &attr, reader, NULL) ||
	    pthread_create(&thr, &attr, syncer, NULL))
		return 1;

	fprintf(stderr, "gts7-iowatch: watching %s and %s, timeout %d s%s\n", dev,
		probe_file, timeout, dry_run ? " (dry run)" : "");
	for (;;) {
		long long r, f, since;
		const char *what;
		char msg[96];

		sleep(2);
		r = read_started;
		f = fsync_started;
		if (r && now() - r >= timeout) {
			what = "storage read";
			since = r;
		} else if (f && now() - f >= timeout) {
			what = "file system write";
			since = f;
		} else {
			continue;
		}
		fprintf(stderr, "gts7-iowatch: %s pending for %lld s\n", what, now() - since);
		if (dry_run) {
			fprintf(stderr, "gts7-iowatch: dry run, would dump w/l and reboot\n");
			return 3;
		}
		write_str("/proc/sys/kernel/printk", "8");
		snprintf(msg, sizeof(msg), "%s stalled, dumping blocked tasks and rebooting", what);
		kmsg(msg);
		write_str("/proc/sysrq-trigger", "w");
		write_str("/proc/sysrq-trigger", "l");
		sleep(8);
		write_str("/proc/sysrq-trigger", "b");
		sleep(30);
	}
}
