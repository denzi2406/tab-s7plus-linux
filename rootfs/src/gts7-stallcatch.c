// SPDX-License-Identifier: GPL-2.0
/*
 * Galaxy Tab S7+ lost-core experiment: wait for the kernel's RCU stall
 * report, then write the GICv3 redistributor state of every CPU (three
 * snapshots, 1 s apart) and the active and pending SPIs with their target
 * CPU (an SPI that stays active on the lost CPU is the handler it hangs in)
 * and the running (R) and blocked (D) tasks with their CPU - the kernel's
 * stall report leaves out the task on a CPU that does not answer the NMI -
 * into the kernel log, and crash the kernel via SysRq
 * so that the panic reboot follows and the console log in pstore keeps it.
 * Not into a file: writing it can block behind the stopped CPU.
 *
 *   gts7-stallcatch <cpu>
 *   gts7-stallcatch dump      one snapshot to stdout, no crash (a test)
 *
 * Runs pinned to <cpu> as SCHED_FIFO with locked memory; start one instance
 * on two different CPUs (the first to fire takes /run/gts7-stallcatch.lock).
 * Use with kernel.max_rcu_stall_to_panic=2, so the kernel's own panic is
 * only the backstop.
 *
 * Build: aarch64-linux-gnu-gcc -O2 -static -o gts7-stallcatch gts7-stallcatch.c
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <fcntl.h>
#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GICD_BASE	0x17a00000UL
#define GICD_SIZE	0x10000UL
#define NR_SPI_WORDS	32	/* GICD_ISACTIVER/ISPENDR words, 32 IRQs each */
#define GICR_BASE	0x17a60000UL
#define GICR_STRIDE	0x20000UL
#define NR_GICR		8

static volatile uint8_t *gicr, *gicd;

static uint32_t rd32(volatile uint8_t *base, unsigned long off)
{
	return *(volatile uint32_t *)(base + off);
}

static int kmsg_w = -1;

static void klog(const char *line)	/* one record at KERN_EMERG, always on the console */
{
	char out[512];
	int n = snprintf(out, sizeof(out), "<0>gts7-stallcatch: %s", line);

	if (kmsg_w < 0)
		fputs(out + 3, stdout);
	else if (write(kmsg_w, out, n) < 0)
		perror("/dev/kmsg");
}

static void dump_gicr(int snap)
{
	char line[200];
	int i;

	snprintf(line, sizeof(line), "snapshot %d: rd aff ctlr waker pwrr isenabler0 ispendr0 isactiver0\n", snap);
	klog(line);
	for (i = 0; i < NR_GICR; i++) {
		volatile uint8_t *rd = gicr + i * GICR_STRIDE;
		volatile uint8_t *sgi = rd + 0x10000;

		snprintf(line, sizeof(line), "%d %08x %08x %08x %08x %08x %08x %08x\n", i,
			 rd32(rd, 0x000c), rd32(rd, 0x0000), rd32(rd, 0x0014),
			 rd32(rd, 0x0024), rd32(sgi, 0x0100), rd32(sgi, 0x0200),
			 rd32(sgi, 0x0300));
		klog(line);
	}
}

static void dump_spis(int snap)
{
	char line[200];
	int w, b;

	for (w = 1; w < NR_SPI_WORDS; w++) {
		uint32_t act = rd32(gicd, 0x0300 + w * 4);
		/* pending only counts when enabled: masked level IRQs stay pending */
		uint32_t pend = rd32(gicd, 0x0200 + w * 4) & rd32(gicd, 0x0100 + w * 4);

		for (b = 0; b < 32; b++) {
			int irq = w * 32 + b;

			if (!((act | pend) >> b & 1))
				continue;
			/* GICD_IROUTER<n>: Aff1 is the CPU number here (0x000 .. 0x700) */
			snprintf(line, sizeof(line), "snapshot %d: SPI %d (hwirq %d) %s%s route %08x\n",
				 snap, irq - 32, irq, act >> b & 1 ? "active " : "",
				 pend >> b & 1 ? "pending " : "", rd32(gicd, 0x6000 + irq * 8));
			klog(line);
		}
	}
}

/* One line per R or D thread: pid, comm, state, CPU it last ran on, user and
 * system ticks. Only /proc/<pid>/task/<tid>/stat is read: no mmap_lock. */
static void dump_tasks(void)
{
	DIR *pd = opendir("/proc"), *td;
	struct dirent *p, *t;
	char path[600], buf[1024], line[400];

	if (!pd)
		return;
	while ((p = readdir(pd))) {
		if (p->d_name[0] < '0' || p->d_name[0] > '9')
			continue;
		snprintf(path, sizeof(path), "/proc/%s/task", p->d_name);
		td = opendir(path);
		if (!td)
			continue;
		while ((t = readdir(td))) {
			char *c, state, comm[32];
			unsigned long ut, st;
			int fd, n, cpu, f;

			if (t->d_name[0] < '0' || t->d_name[0] > '9')
				continue;
			snprintf(path, sizeof(path), "/proc/%s/task/%s/stat", p->d_name, t->d_name);
			fd = open(path, O_RDONLY);
			if (fd < 0)
				continue;
			n = read(fd, buf, sizeof(buf) - 1);
			close(fd);
			if (n <= 0)
				continue;
			buf[n] = 0;
			/* comm may contain spaces: fields restart after the last ')' */
			c = strrchr(buf, ')');
			if (!c || sscanf(buf, "%*d (%31[^)]", comm) != 1)
				continue;
			state = c[2];
			if (state != 'R' && state != 'D')
				continue;
			/* after ')': state is field 3, utime 14, stime 15, processor 39 */
			c += 2;
			for (f = 3, ut = st = 0, cpu = -1; *c && f <= 39; f++) {
				if (f == 14)
					ut = strtoul(c, NULL, 10);
				else if (f == 15)
					st = strtoul(c, NULL, 10);
				else if (f == 39)
					cpu = atoi(c);
				c = strchr(c, ' ');
				if (!c)
					break;
				c++;
			}
			snprintf(line, sizeof(line), "task %s %s %c cpu %d utime %lu stime %lu\n",
				 t->d_name, comm, state, cpu, ut, st);
			klog(line);
		}
		closedir(td);
	}
	closedir(pd);
}

/* Breadcrumbs of the crumbs kernel (#19+): last exception, WFI, firmware call
 * and interrupt per CPU. A plain debugfs read, no IPI; absent on other kernels. */
static char crumbs[8192];	/* last dump, for resolve_crumbs() */

/* Physical address behind a user VA via /proc/<pid>/pagemap (needs root);
 * 0 if not present. */
static unsigned long long user_pa(unsigned int pid, unsigned long long va)
{
	unsigned long long ent;
	char path[64];
	int fd;

	snprintf(path, sizeof(path), "/proc/%u/pagemap", pid);
	fd = open(path, O_RDONLY);
	if (fd < 0)
		return 0;
	if (pread(fd, &ent, 8, (va >> 12) * 8) != 8)
		ent = 0;
	close(fd);
	if (!(ent & (1ULL << 63)))
		return 0;
	return ((ent & ((1ULL << 55) - 1)) << 12) | (va & 0xfff);
}

/* The mapping (file + offset) that holds @pc and the 8 instruction words
 * around it, from /proc/<pid>/maps and /proc/<pid>/mem; also the whole maps
 * line of the mapping that holds the fault address @far. */
static void user_code(unsigned int cpu, unsigned int pid, unsigned long long pc,
		      unsigned long long far)
{
	char path[64], buf[512], comm[32] = "", line[400];
	unsigned long long lo, hi, off;
	unsigned int w[8];
	FILE *f;
	int fd, n, i;

	snprintf(path, sizeof(path), "/proc/%u/maps", pid);
	f = fopen(path, "r");
	if (f) {
		while (fgets(buf, sizeof(buf), f)) {
			char *file = strchr(buf, '/');

			if (sscanf(buf, "%llx-%llx %*s %llx", &lo, &hi, &off) != 3)
				continue;
			buf[strcspn(buf, "\n")] = 0;
			if (far >= lo && far < hi) {
				snprintf(line, sizeof(line), "crumb-farmap %u pid %u far %llx in %s\n",
					 cpu, pid, far, buf);
				klog(line);
			}
			if (pc < lo || pc >= hi)
				continue;
			snprintf(line, sizeof(line), "crumb-map %u pid %u pc %llx in %s +%#llx\n",
				 cpu, pid, pc, file ? file : "[anon]", pc - lo + off);
			klog(line);
		}
		fclose(f);
	}
	/* thread name and the start of the command line (Electron --type=...) */
	snprintf(path, sizeof(path), "/proc/%u/comm", pid);
	fd = open(path, O_RDONLY);
	if (fd >= 0) {
		n = read(fd, comm, sizeof(comm) - 1);
		comm[n > 0 ? n : 0] = 0;
		comm[strcspn(comm, "\n")] = 0;
		close(fd);
	}
	snprintf(path, sizeof(path), "/proc/%u/cmdline", pid);
	fd = open(path, O_RDONLY);
	if (fd >= 0) {
		n = read(fd, buf, 240);
		close(fd);
		for (i = 0; i < n - 1; i++)
			if (!buf[i])
				buf[i] = ' ';
		buf[n > 0 ? n : 0] = 0;
		snprintf(line, sizeof(line), "crumb-cmd %u pid %u [%s] %s\n", cpu, pid, comm, buf);
		klog(line);
	}
	snprintf(path, sizeof(path), "/proc/%u/mem", pid);
	fd = open(path, O_RDONLY);
	if (fd >= 0 && pread(fd, w, sizeof(w), pc - 16) == sizeof(w)) {
		snprintf(line, sizeof(line), "crumb-insn %u pc-16: %08x %08x %08x %08x [%08x] %08x %08x %08x\n",
			 cpu, w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
		klog(line);
	}
	if (fd >= 0)
		close(fd);
}

/* For each CPU whose last exception came from user space: the physical
 * pages behind its PC and fault address. Runs in the forked child (the
 * pagemap read takes the process' mmap lock). */
/* page table check of a lost task's process (kernel /sys/kernel/debug/gts7_ptcheck) */
static void ptcheck(unsigned int pid)
{
	char buf[8192], pidstr[16], line[400], *l, *e;
	int fd = open("/sys/kernel/debug/gts7_ptcheck", O_RDWR), n, k = 0;

	if (fd < 0)
		return;
	n = snprintf(pidstr, sizeof(pidstr), "%u", pid);
	if (write(fd, pidstr, n) != n) {
		close(fd);
		return;
	}
	lseek(fd, 0, SEEK_SET);
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	buf[n > 0 ? n : 0] = 0;
	for (l = buf; k < 12 && (e = strchr(l, '\n')); l = e + 1, k++) {
		*e = 0;
		snprintf(line, sizeof(line), "%s\n", l);
		klog(line);
	}
}

/* /proc/kpageflags of the page at @pa (0 if unknown) */
static unsigned long long kpageflags(unsigned long long pa)
{
	unsigned long long v = 0;
	int fd;

	if (!pa)
		return 0;
	fd = open("/proc/kpageflags", O_RDONLY);
	if (fd < 0)
		return 0;
	if (pread(fd, &v, sizeof(v), (pa >> 12) * sizeof(v)) != sizeof(v))
		v = 0;
	close(fd);
	return v;
}

static void resolve_crumbs(void)
{
	char line[300], *l, *e, kind[16];
	unsigned long long pc, far, fpa;
	unsigned int cpu, pid;

	for (l = crumbs; (e = strchr(l, '\n')); l = e + 1) {
		char *p = strstr(l, " pc "), *q = strstr(l, " pid "), *f = strstr(l, " far ");

		if (sscanf(l, "crumb %u %15s", &cpu, kind) != 2 || strncmp(kind, "el0", 3) ||
		    !p || !q || !f)
			continue;
		pc = strtoull(p + 4, NULL, 16);
		pid = strtoul(q + 5, NULL, 10);
		far = strtoull(f + 5, NULL, 16);
		fpa = user_pa(pid, far);
		snprintf(line, sizeof(line), "crumb-pa %u pid %u pc %llx pa %llx far %llx pa %llx kpf %llx\n",
			 cpu, pid, pc, user_pa(pid, pc), far, fpa, kpageflags(fpa));
		klog(line);
		user_code(cpu, pid, pc, far);
		ptcheck(pid);
	}
}

static void dump_crumbs(int snap)
{
	char buf[8192], line[600], *l, *e;
	int fd = open("/sys/kernel/debug/gts7_crumbs", O_RDONLY), n, got = 0;

	if (fd < 0)
		return;
	while (got < (int)sizeof(buf) - 1 &&
	       (n = read(fd, buf + got, sizeof(buf) - 1 - got)) > 0)
		got += n;
	close(fd);
	buf[got] = 0;
	memcpy(crumbs, buf, got + 1);
	for (l = buf; (e = strchr(l, '\n')); l = e + 1) {
		*e = 0;
		snprintf(line, sizeof(line), "snapshot %d: %s\n", snap, l);
		klog(line);
	}
}

/* RAS error records of this CPU and the shared DSU/L3 (kernel #27+, no IPI). */
/*
 * Flight recorder (/sys/kernel/debug/gts7_ring): the kernel froze it when a
 * running CPU (the suspect) stopped recording, and lists the events of all
 * CPUs around the suspect's last one (t0). Print them in time order with the
 * time relative to t0, in the widest window that fits 230 lines.
 */
struct ring_ev {
	unsigned long long t, esr, far, pc, x8, a0, a1;
	int cpu;
	unsigned int type, kind, pid, irq;
};

static char ringbuf[1 << 20];
static struct ring_ev ring_evs[16384];

static int ring_cmp(const void *a, const void *b)
{
	const struct ring_ev *x = a, *y = b;

	return x->t < y->t ? -1 : x->t > y->t;
}

static long long ring_dt(const struct ring_ev *v, unsigned long long t0, unsigned long long freq)
{
	return ((long long)v->t - (long long)t0) * 1000000 / (long long)freq;
}

static void dump_ring(void)
{
	static const char *const types[] = { "?", "in", "out", "irq", "sw", "wfi", "wake", "ipi" };
	static const char *const kinds[] = { "-", "el1-sync", "el1-irq", "el1-fiq", "el1-err",
					     "el0-sync", "el0-irq", "el0-fiq", "el0-err" };
	static const int before[] = { 1000, 400, 150, 60 }, after[] = { 300, 150, 60, 30 };
	unsigned long long t0 = 0, now = 0, freq = 19200000;
	int fd = open("/sys/kernel/debug/gts7_ring", O_RDONLY), n, got = 0, nev = 0, i, w;
	int frozen = 0, suspect = -1;
	char line[320], *l, *e;
	FILE *disk;

	if (fd < 0)
		return;
	while (got < (int)sizeof(ringbuf) - 1 &&
	       (n = read(fd, ringbuf + got, sizeof(ringbuf) - 1 - got)) > 0)
		got += n;
	close(fd);
	ringbuf[got] = 0;
	for (l = ringbuf; (e = strchr(l, '\n')); l = e + 1) {
		struct ring_ev *v = &ring_evs[nev];

		*e = 0;
		if (sscanf(l, "frozen %d suspect %d t0 %llu now %llu freq %llu",
			   &frozen, &suspect, &t0, &now, &freq) == 5)
			continue;
		if (nev < (int)(sizeof(ring_evs) / sizeof(ring_evs[0])) &&
		    sscanf(l, "ev %d %llu %u %u %u %u %llx %llx %llx %llu %llx %llx", &v->cpu,
			   &v->t, &v->type, &v->kind, &v->pid, &v->irq, &v->esr, &v->far,
			   &v->pc, &v->x8, &v->a0, &v->a1) == 12)
			nev++;
	}
	disk = fopen("/proc/diskstats", "r");
	if (disk) {	/* UFS I/O so far (sectors), to compare with a test's start */
		unsigned long long rd = 0, wr = 0, r, w2;
		char dl[256], dev[32];

		while (fgets(dl, sizeof(dl), disk))
			if (sscanf(dl, "%*u %*u %31s %*u %*u %llu %*u %*u %*u %llu", dev, &r, &w2) == 3 &&
			    !strncmp(dev, "sd", 2) && strlen(dev) == 3) {
				rd += r;
				wr += w2;
			}
		fclose(disk);
		snprintf(line, sizeof(line), "ring-disk rd %llu wr %llu KiB\n", rd / 2, wr / 2);
		klog(line);
	}
	fd = open("/sys/kernel/debug/gts7_ring_alarms", O_RDONLY);
	if (fd >= 0) {	/* earlier silences that ended (false alarms) */
		char abuf[16384];
		int k = 0;

		got = read(fd, abuf, sizeof(abuf) - 1);
		close(fd);
		abuf[got > 0 ? got : 0] = 0;
		for (l = abuf; k < 12 && (e = strchr(l, '\n')); l = e + 1, k++) {
			*e = 0;
			snprintf(line, sizeof(line), "ring-%s\n", l);
			klog(line);
		}
	}
	if (!frozen || !freq) {
		snprintf(line, sizeof(line), "ring: not frozen (%d events)\n", nev);
		klog(line);
		return;
	}
	for (w = 0; w < 3; w++) {	/* narrow the window until it fits */
		int cnt = 0;

		for (i = 0; i < nev; i++) {
			long long dt = ring_dt(&ring_evs[i], t0, freq);

			cnt += dt >= -before[w] && dt <= after[w];
		}
		if (cnt <= 230)
			break;
	}
	snprintf(line, sizeof(line), "ring: frozen, suspect cpu %d, %d events, window -%d..+%d us\n",
		 suspect, nev, before[w], after[w]);
	klog(line);
	qsort(ring_evs, nev, sizeof(ring_evs[0]), ring_cmp);
	for (i = 0, n = 0; i < nev && n < 230; i++) {
		struct ring_ev *v = &ring_evs[i];
		long long dt = ring_dt(v, t0, freq);
		const char *k = v->kind < 9 ? kinds[v->kind] : "?";

		if (dt < -before[w] || dt > after[w])
			continue;
		if (v->type == 1)
			snprintf(line, sizeof(line), "ring %+lld cpu %d in %s pid %u esr %llx far %llx pc %llx x8 %llu x0 %llx x1 %llx\n",
				 dt, v->cpu, k, v->pid, v->esr, v->far, v->pc, v->x8, v->a0, v->a1);
		else if (v->type == 3)
			snprintf(line, sizeof(line), "ring %+lld cpu %d irq %u\n", dt, v->cpu, v->irq);
		else if (v->type == 7)
			snprintf(line, sizeof(line), "ring %+lld cpu %d ipi %u -> %llx\n", dt, v->cpu, v->irq, v->x8);
		else if (v->type == 4)
			snprintf(line, sizeof(line), "ring %+lld cpu %d sw %u -> %u\n", dt, v->cpu, v->pid, v->irq);
		else
			snprintf(line, sizeof(line), "ring %+lld cpu %d %s %s\n", dt, v->cpu,
				 types[v->type < 8 ? v->type : 0], k);
		klog(line);
		n++;
	}
}

static void dump_ras(int snap)
{
	char buf[1024], line[300], *l, *e;
	int fd = open("/sys/kernel/debug/gts7_ras_local", O_RDONLY), n;

	if (fd < 0)
		return;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		return;
	buf[n] = 0;
	for (l = buf; (e = strchr(l, '\n')); l = e + 1) {
		*e = 0;
		snprintf(line, sizeof(line), "snapshot %d: %s\n", snap, l);
		klog(line);
	}
}

int main(int argc, char **argv)
{
	struct sched_param sp = { .sched_priority = 99 };
	char buf[8192];
	cpu_set_t set;
	int kmsg, mem, lock, i;

	if (argc != 2) {
		fprintf(stderr, "usage: %s <cpu> | dump\n", argv[0]);
		return 2;
	}
	if (!strcmp(argv[1], "dump")) {
		mem = open("/dev/mem", O_RDONLY | O_SYNC);
		if (mem < 0) {
			perror("/dev/mem");
			return 1;
		}
		gicr = mmap(NULL, NR_GICR * GICR_STRIDE, PROT_READ, MAP_SHARED, mem, GICR_BASE);
		gicd = mmap(NULL, GICD_SIZE, PROT_READ, MAP_SHARED, mem, GICD_BASE);
		if (gicr == MAP_FAILED || gicd == MAP_FAILED) {
			perror("mmap");
			return 1;
		}
		dump_gicr(0);
		dump_spis(0);
		dump_crumbs(0);
		dump_ras(0);
		dump_ring();
		resolve_crumbs();
		dump_tasks();
		return 0;
	}
	CPU_ZERO(&set);
	CPU_SET(atoi(argv[1]), &set);
	sched_setaffinity(0, sizeof(set), &set);
	sched_setscheduler(0, SCHED_FIFO, &sp);

	mem = open("/dev/mem", O_RDONLY | O_SYNC);
	if (mem < 0) {
		perror("/dev/mem");
		return 1;
	}
	gicr = mmap(NULL, NR_GICR * GICR_STRIDE, PROT_READ, MAP_SHARED, mem, GICR_BASE);
	gicd = mmap(NULL, GICD_SIZE, PROT_READ, MAP_SHARED, mem, GICD_BASE);
	if (gicr == MAP_FAILED || gicd == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	kmsg = open("/dev/kmsg", O_RDONLY);
	if (kmsg < 0) {
		perror("/dev/kmsg");
		return 1;
	}
	lseek(kmsg, 0, SEEK_END);
	kmsg_w = open("/dev/kmsg", O_WRONLY);
	mlockall(MCL_CURRENT | MCL_FUTURE);

	for (;;) {
		ssize_t n = read(kmsg, buf, sizeof(buf) - 1);

		if (n <= 0)
			continue;
		buf[n] = 0;
		if (strstr(buf, "detected stalls on CPUs") || strstr(buf, "self-detected stall"))
			break;
	}

	lock = open("/run/gts7-stallcatch.lock", O_CREAT | O_EXCL | O_WRONLY, 0644);
	if (lock < 0)
		pause();	/* the other instance fires */

	snprintf(buf, sizeof(buf), "stall caught on CPU %s at %ld\n", argv[1], (long)time(NULL));
	klog(buf);
	for (i = 0; i < 3; i++) {
		dump_gicr(i);
		dump_spis(i);
		dump_crumbs(i);
		dump_ras(i);
		if (i == 0)
			dump_ring();
		if (i == 0) {
			/* in a child, so a /proc read that blocks behind the lost
			   CPU cannot stop the crash dump: at most 2 s (the
			   APSS watchdog must not bite before the panic) */
			pid_t child = fork();

			if (child == 0) {
				resolve_crumbs();
				dump_tasks();
				_exit(0);
			}
			for (int w = 0; child > 0 && w < 20; w++) {
				if (waitpid(child, NULL, WNOHANG) == child)
					break;
				usleep(100000);
			}
		}
		sleep(1);
	}

	i = open("/proc/sysrq-trigger", O_WRONLY);
	if (i >= 0 && write(i, "c", 1) < 0)
		perror("/proc/sysrq-trigger");
	return 0;
}
