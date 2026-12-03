/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The POSIX line on a PC: what a program sees of the kernel through /proc, kill(), reboot() through the port's
 * hook, getcwd() / chdir(), isatty(), and `top` / `top mem` / `kill` as before: the same lines in
 * the same columns.
 */
#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../lib/posix.h"
#include "../bin/date.h"
#include "../vfs/sys.h"

#include <signal.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

ALLOC_INIT_HEAP(8192);

static int failures;
#define CHECK(c)                                                                     \
	do {                                                                         \
		if (!(c)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			failures++;                                                  \
		}                                                                    \
	} while (0)

static uint64_t fake_us = 1000000u;

static uint64_t fake_clock(void)
{
	return fake_us += 37u;
}

/* the console: what is written to it */
static char sink[2048];
static unsigned int sink_len;

static int sink_write(void *args, void *buffer, unsigned int length)
{
	if (length > sizeof(sink) - 1u - sink_len) {
		length = sizeof(sink) - 1u - sink_len;
	}
	memcpy(sink + sink_len, buffer, length);
	sink_len += length;
	sink[sink_len] = '\0';
	return (int)length;
}

static const vfs_handler_t sink_node = {.write_handler = sink_write};

static int worker(void *arg, uint64_t now)
{
	return 50;
}

/* opens a RAM file and keeps it open (closed when it is killed) */
static int opener_fd = -1;

static int opener(void *arg, uint64_t now)
{
	if (opener_fd < 0) {
		opener_fd = open("/tmp/held", O_WRONLY | O_CREAT, 0);
	}
	return 1000;
}

/* a node poll() watches: ready when the test says */
static int gate_ready;
static int gate_poll(void *args, int events)
{
	return gate_ready ? POLLIN : 0;
}
static int gate_read(void *args, void *buffer, unsigned int length)
{
	return 0;
}
static const vfs_handler_t gate_node = {.read_handler = gate_read, .poll_handler = gate_poll};

/* a file system whose files are ready when the test says (the type's poll op) */
static int pfs_ready;
static int pfs_token;
static void *pfs_mount(const char *source, bool format) { return &pfs_token; }
static void pfs_umount(void *fs) {}
static int pfs_info(void *fs, const char *name, vfs_info_t *info) { return -1; }
static int pfs_dir(void *fs, uint16_t *index, char *name, vfs_info_t *info) { return -1; }
static void *pfs_open(void *fs, const char *name, int flags) { return &pfs_token; }
static int pfs_read(void *file, void *buffer, unsigned int length) { return 0; }
static int pfs_write(void *file, const void *buffer, unsigned int length) { return (int)length; }
static int pfs_close(void *file) { return 0; }
static int pfs_remove(void *fs, const char *name) { return -1; }
static int pfs_poll(void *file, int events) { return pfs_ready ? POLLIN : POLLOUT; }
static const char *pfs_source(void *fs) { return "pfs"; }
static vfs_fs_type_t pfs_type = {
	.name = "pfs", .mount = pfs_mount, .umount = pfs_umount, .info = pfs_info, .dir = pfs_dir,
	.open = pfs_open, .read = pfs_read, .write = pfs_write, .close = pfs_close, .remove = pfs_remove,
	.source = pfs_source, .poll = pfs_poll,
};

/* waits for the gate with poll() on a handle of its own: asleep for long, woken when it opens,
   its handle still open after the wake (the wake is no task end) */
static int waiter_fd = -1, waiter_own = -1, waiter_runs, waiter_kept;
static uint64_t waiter_woken;

static int waiter(void *arg, uint64_t now)
{
	if (waiter_own < 0) {
		waiter_own = open("gate", O_RDONLY, 0);
	}

	struct pollfd p = {waiter_own, POLLIN, 0};

	waiter_runs++;

	if (poll(&p, 1, 30000) == 0) {
		return 30000;
	}

	waiter_woken = fake_us;
	waiter_kept = (close(waiter_own) == 0);
	return -1;
}

/* hand-over (LETS_IOC_GIVE): a task opens a file, starts a child and gives it the handle (or not),
   then ends, as a command starting a link task does */
static int giver_fd = -1, giver_child = -1, giver_gave = -1;
static bool giver_give;

static int giver(void *arg, uint64_t now)
{
	giver_fd = open((const char *)arg, O_WRONLY | O_CREAT, 0);
	giver_child = task_pid(task_create("keeper", worker, NULL));
	giver_gave = giver_give ? ioctl(giver_fd, LETS_IOC_GIVE, giver_child) : 1;
	return -1; /* ends: what it still owns is closed */
}

/* a task whose stdout is a handle another task opened (it holds it as its stream) */
static int streamer(void *arg, uint64_t now)
{
	return 50;
}

/* `std NODE` typed in a session that is killed later */
static int session_ran;
static int session(void *arg, uint64_t now)
{
	session_ran = (system("std sink2") == 0);
	return 1000;
}

/* /sys: a writer killed before its line's end (the line must not run), and one that closes */
static const char *sys_text;
static int sys_writer(void *arg, uint64_t now)
{
	static int fd = -1;

	if (arg != NULL) {
		int f = open("sys", O_WRONLY, 0);

		write(f, (void *)sys_text, (unsigned int)strlen(sys_text));
		close(f); /* a close(): the line runs as it is */
		return -1;
	}
	fd = open("sys", O_WRONLY, 0);
	write(fd, (void *)sys_text, (unsigned int)strlen(sys_text));
	return 1000; /* left open: killed below */
}

static int resets;

/* reboot() ends in the port's reset */
void port_wdt_reset_now(void)
{
	resets++;
	fprintf(stderr, "proc: %s\n", failures ? "FAILED" : "ok");
	exit(failures != 0 || resets != 1);
}

/* the slot of the task called @p name, by its row in /proc (or vfs_proc_line()) */
static int slot_of(const char *name)
{
	char row[96];

	for (int id = 0; id < TASKS_MAX_COUNT; id++) {
		char path[16];
		snprintf(path, sizeof(path), "/proc/%d", id);
		int fd = open(path, O_RDONLY, 0);
		int n = (fd < 0) ? -1 : read(fd, row, sizeof(row) - 1);
		close(fd);
		row[n < 0 ? 0 : n] = '\0';
		if (n > 0 && strncmp(row + 4, name, strlen(name)) == 0 && row[4 + strlen(name)] == ' ') {
			return id;
		}
	}
	return -1;
}

/* a row of `top`: "%3u %-15s %-5s %5s %7s %7s %7s %5s" without the blanks at its end */
static bool row_ok(const char *row, int slot, const char *name)
{
	char expect[24];

	snprintf(expect, sizeof(expect), "%3d %-15s ", slot, name);

	return strncmp(row, expect, 20) == 0 && strlen(row) > 50 && row[strlen(row) - 1] == '\n' &&
	       row[strlen(row) - 2] != ' ' && (strstr(row, " run ") || strstr(row, " sleep "));
}

static int step;

static int checks(void *arg, uint64_t now)
{
	char buf[256];
	struct stat st;

	if (step == 0) {
		/* stat and meminfo: top's first two lines */
		int fd = open("/proc/stat", O_RDONLY, 0);
		int n = (fd < 0) ? -1 : read(fd, buf, sizeof(buf));
		close(fd);
		CHECK(n > 30 && strncmp(buf, "up 0d 00:00:01  tasks 3  loop ", 30) == 0);
		fd = open("/proc/mem", O_RDONLY, 0);
		CHECK(fd >= 0 && read(fd, buf, 5) == 5 && strncmp(buf, "heap ", 5) == 0 && close(fd) == 0);
		/* the whole text, as the printf it was made with before (now without printf: fast on a PIC24) */
		{
			char want[64];
			size_t used, largest;
			unsigned int count;

			fd = open("/proc/mem", O_RDONLY, 0);
			n = (fd < 0) ? -1 : read(fd, buf, sizeof(buf) - 1);
			buf[(n < 0) ? 0 : n] = '\0';
			close(fd);
			alloc_stats(&used, &count, &largest);
			snprintf(want, sizeof(want), "heap %u B used ", (unsigned)alloc_heap_size());
			CHECK(strncmp(buf, want, strlen(want)) == 0);
			snprintf(want, sizeof(want), "/%u largest free ", (unsigned)MAX_BLOCK_COUNT);
			CHECK(strstr(buf, " B\nblocks ") != NULL && strstr(buf, want) != NULL);
			snprintf(want, sizeof(want), "reset %04X", task_reset_cause());
			CHECK(strstr(buf, want) != NULL && n > 0 && buf[n - 1] == '\n');
		}
		CHECK(open("/proc/stat", O_WRONLY, 0) < 0 && open("/proc/99", O_RDONLY, 0) < 0);
		CHECK(remove("/proc/stat") == -1 && umount("/proc") == 0 && mount("proc", "/proc", "proc", 0, NULL) == 0);
		struct statvfs sv;
		fd = open("/proc/mounts", O_RDONLY, 0);
		n = (fd < 0) ? -1 : read(fd, buf, sizeof(buf) - 1);
		buf[(n < 0) ? 0 : n] = '\0';
		CHECK(close(fd) == 0 && strcmp(buf, "proc /proc proc\n") == 0);
		CHECK(statvfs("/proc", &sv) == -1 && statvfs("/nothing", &sv) == -1);
		CHECK(vfs_proc_line(0, buf, sizeof(buf)) > 0 && strncmp(buf, "up 0d 00:00:01  tasks 3  loop ", 30) == 0);
		CHECK(strstr(buf, "  reset -\n") != NULL);
		CHECK(vfs_proc_line(1, buf, sizeof(buf)) > 0 && strncmp(buf, "heap ", 5) == 0 &&
		      strstr(buf, " of 8192 B used (") != NULL);
		CHECK(vfs_proc_line(2u + TASKS_MAX_COUNT, buf, sizeof(buf)) == -1);

		/* a task's row, and kill() by its ID */
		int w = slot_of("worker");
		CHECK(w >= 0 && vfs_proc_line(2u + (unsigned int)w, buf, sizeof(buf)) > 0 &&
		      row_ok(buf, w, "worker"));
		CHECK(kill(w, 0) == 0 && kill(w, SIGTERM) == 0 && kill(w, 0) == -1 && kill(w, SIGTERM) == -1);
		CHECK(slot_of("worker") == -1 && vfs_proc_line(2u + (unsigned int)w, buf, sizeof(buf)) == 0);
		CHECK(kill(-1, 0) == -1 && kill(TASKS_MAX_COUNT, 0) == -1);
		snprintf(buf, sizeof(buf), "/proc/%d", w);
		CHECK(open(buf, O_RDONLY, 0) < 0 && open("/proc/x1", O_RDONLY, 0) < 0); /* a free slot */

		/* what a task opened is closed with it, when it ends or is killed */
		task_create("opener", worker, NULL);
		CHECK(kill(slot_of("opener"), SIGTERM) == 0);
		task_create("opener", opener, NULL);
		step = -1;
		return 1;
	}

	if (step == -1) {
		if (opener_fd < 0) {
			return 1;
		}
		CHECK(remove("/tmp/held") == -1); /* open: busy */
		CHECK(kill(slot_of("opener"), SIGTERM) == 0);
		CHECK(remove("/tmp/held") == 0 && close(opener_fd) == -1);

		/* given to a child: it survives the giver's end, and the child's kill closes it */
		giver_give = true;
		CHECK(task_create("giver", giver, "/tmp/g1") != NULL);
		step = -10;
		return 1;
	}

	if (step == -10) {
		if (slot_of("giver") >= 0) {
			return 1;
		}
		CHECK(giver_child >= 0 && giver_gave == 0 && slot_of("keeper") == giver_child);
		CHECK(remove("/tmp/g1") == -1);	   /* still open: the keeper's */
		CHECK(ioctl(giver_fd, LETS_IOC_GIVE, -1) == -1); /* not ours to give */
		CHECK(kill(giver_child, SIGTERM) == 0 && remove("/tmp/g1") == 0 && close(giver_fd) == -1);

		/* not given: closed with the task that opened it, the child has nothing */
		giver_give = false;
		CHECK(task_create("giver", giver, "/tmp/g2") != NULL);
		step = -11;
		return 1;
	}

	if (step == -11) {
		if (slot_of("giver") >= 0) {
			return 1;
		}
		CHECK(remove("/tmp/g2") == 0 && close(giver_fd) == -1);
		CHECK(kill(giver_child, SIGTERM) == 0);

		/* the rules: only to a running task, -1 is nobody, nobody's handle anyone may give */
		int g = open("/tmp/g3", O_WRONLY | O_CREAT, 0);
		int free_slot = giver_child; /* the keeper's slot, free again */
		CHECK(g >= 0 && ioctl(g, LETS_IOC_GIVE, free_slot) == -1 && ioctl(g, LETS_IOC_GIVE, TASKS_MAX_COUNT) == -1);
		CHECK(ioctl(g, LETS_IOC_GIVE, -2) == -1 && ioctl(99, LETS_IOC_GIVE, -1) == -1);
		CHECK(ioctl(g, LETS_IOC_GIVE, -1) == 0 && ioctl(g, LETS_IOC_GIVE, task_get_current()) == 0);
		CHECK(task_pid(NULL) == -1 && close(g) == 0 && remove("/tmp/g3") == 0);

		/* held by two: a child holds the handle as its stdout; the owner's close gives up only its
		   own reference (and the ownership), so its end later closes nothing of the child's */
		g = open("/tmp/g4", O_WRONLY | O_CREAT, 0);
		task_streams_t *ts = task_streams();
		int8_t saved = ts->out;
		ts->out = (int8_t)g;
		task_t *child = task_create("streamer", streamer, NULL);
		ts->out = saved;
		CHECK(g >= 0 && child != NULL && close(g) == 0 && remove("/tmp/g4") == -1);
		CHECK(write(g, "x", 1) == 1); /* the child's reference: open */
		CHECK(kill(task_pid(child), SIGTERM) == 0 && remove("/tmp/g4") == 0);

		/* the same with nobody's handle: its close leaves the child's hold */
		g = open("/tmp/g5", O_WRONLY | O_CREAT, 0);
		CHECK(ioctl(g, LETS_IOC_GIVE, -1) == 0);
		ts->out = (int8_t)g;
		child = task_create("streamer", streamer, NULL);
		ts->out = saved;
		CHECK(child != NULL && close(g) == 0 && remove("/tmp/g5") == -1); /* the stream's hold */
		CHECK(kill(task_pid(child), SIGTERM) == 0 && remove("/tmp/g5") == 0);

		/* `std` typed in a session: the console is nobody's, the session's kill leaves it */
		CHECK(vfs_node_create("sink2", false, NULL, &sink_node) >= 0);
		CHECK(task_create("session", session, NULL) != NULL);
		step = -12;
		return 1;
	}

	if (step == -12) {
		if (!session_ran) {
			return 1;
		}
		int console = vfs_console();
		CHECK(console >= 0 && kill(slot_of("session"), SIGTERM) == 0);
		CHECK(vfs_console() == console && vfs_fd_node(console) != NULL);

		/* /sys: a half line of a killed writer is dropped; a close() runs it */
		CHECK(sys_initialize() == 0 && task_create("keepme", worker, NULL) != NULL);
		sys_text = "kill keepme";
		CHECK(task_create("sysw", sys_writer, NULL) != NULL);
		step = -13;
		return 1;
	}

	if (step == -13) {
		static int calls;

		if (++calls == 2) {
			CHECK(slot_of("sysw") >= 0 && kill(slot_of("sysw"), SIGTERM) == 0);
			return 1;
		}
		if (calls < 6) {
			return 1;
		}
		CHECK(slot_of("keepme") >= 0 && slot_of("sys") < 0); /* the half line did not run */
		CHECK(task_create("sysw", sys_writer, "close") != NULL);
		step = -14;
		return 1;
	}

	if (step == -14) {
		static int calls;

		if (++calls < 6) {
			return 1;
		}
		CHECK(slot_of("keepme") < 0); /* closed: the line ran */

		/* poll(): ready now, or a task woken when the node gets ready */
		CHECK(vfs_node_create("gate", false, NULL, &gate_node) >= 0);
		waiter_fd = open("gate", O_RDONLY, 0);
		struct pollfd pf[3] = {{waiter_fd, POLLIN, 0}, {99, POLLIN, 0}, {-1, POLLIN, 0}};
		CHECK(poll(pf, 3, 0) == 1 && pf[0].revents == 0 && pf[1].revents == POLLNVAL && pf[2].revents == 0);
		task_create("waiter", waiter, NULL);
		step = -2;
		return 1;
	}

	if (step == -2) {
		static int calls;

		if (++calls == 20) {
			CHECK(waiter_runs == 1 && waiter_woken == 0); /* asleep: 30 s */
			gate_ready = 1;
			return 1;
		}
		if (calls < 25) {
			return 1;
		}
		CHECK(waiter_runs == 2 && waiter_woken != 0); /* woken at once, not after 30 s */
		CHECK(waiter_own >= 0 && waiter_kept);	      /* its handle survived the wake */
		CHECK(close(waiter_fd) == 0);

		/* a file of a file system with a poll op: ready as the type says */
		CHECK(vfs_fs_register(&pfs_type) == 0 && mount("x", "/pfs", "pfs", 0, NULL) == 0);
		int pfd = open("/pfs/a", O_RDWR, 0);
		struct pollfd pp = {pfd, POLLIN | POLLOUT, 0};
		CHECK(pfd >= 0 && poll(&pp, 1, 0) == 1 && pp.revents == POLLOUT);
		pfs_ready = 1;
		pp.events = POLLIN;
		CHECK(poll(&pp, 1, 0) == 1 && pp.revents == POLLIN);
		CHECK(close(pfd) == 0 && umount("/pfs") == 0);
		step = -3;
	}

	if (step == -3) {
		/* the command: by name, through the rows */
		task_create("victim", worker, NULL);
		CHECK(slot_of("victim") >= 0 && system("kill victim") == 0 && slot_of("victim") == -1);
		CHECK(system("kill victim") == -1 && system("kill") == -1);

		/* a slot of two digits (its /proc path made by hand): the slots below it taken first */
		if (TASKS_MAX_COUNT > 11) {
			task_t *pad[12] = {NULL};
			int k = 0;

			while (k < 12 && slot_of("far") < 10) {
				if (slot_of("far") >= 0)
					system("kill far");
				pad[k++] = task_create("pad", worker, NULL);
				task_create("far", worker, NULL);
			}
			CHECK(slot_of("far") >= 10 && system("kill far") == 0 && slot_of("far") == -1);
			while (slot_of("pad") >= 0)
				system("kill pad");
			(void)pad;
		}

		/* getcwd, chdir, isatty */
		CHECK(chdir("/tmp") == 0 && getcwd(buf, sizeof(buf)) == buf && strcmp(buf, "/tmp") == 0);
		CHECK(getcwd(buf, 4) == NULL && chdir("/nowhere") == -1 && chdir("/") == 0);
		CHECK(mkdir("/tmp/d", 0) == 0 && rename("/tmp/d", "/tmp/e") == 0 && remove("/tmp/e") == 0);
		CHECK(isatty(0) == 0 && isatty(1) == 0 && isatty(7) == 0);

		/* errno: what went wrong */
		CHECK(open("/nothing", O_RDONLY, 0) == -1 && errno == ENOENT);
		CHECK(open("/", O_RDONLY, 0) == -1 && errno == EISDIR);
		CHECK(read(99, buf, 1) == -1 && errno == EBADF && close(99) == -1 && errno == EBADF);
		CHECK(kill(TASKS_MAX_COUNT - 1, 0) == -1 && errno == ESRCH);
		CHECK(mkdir("/tmp", 0) == -1 && errno == EEXIST && chdir("/nothing") == -1 && errno == ENOENT);
		CHECK(opendir("/bin/ls") == NULL && errno == ENOTDIR && stat("/x/y", &st) == -1 && errno == ENOENT);
		CHECK(malloc(100000) == NULL && errno == ENOMEM && system("nothing") == -1 && errno == ENOENT);

		/* the clocks: monotonic from the board's clock, realtime set, slewed, rate-corrected */
		struct timespec ts;
		struct timeval tv = {1700000000, 250000};
		struct timex tx = {0, 0, 0, 0};
		CHECK(clock_gettime(CLOCK_MONOTONIC, &ts) == 0 && ts.tv_sec == 1 && ts.tv_nsec % 1000 == 0);
		CHECK(adjtimex(&tx) == TIME_OK && (tx.status & STA_UNSYNC) && !date_is_set());
		CHECK(settimeofday(&tv, NULL) == 0 && date_is_set() && date_now() == 1700000000u);
		CHECK(gettimeofday(&tv, NULL) == 0 && tv.tv_sec == 1700000000 && tv.tv_usec >= 250000);
		CHECK(clock_gettime(CLOCK_REALTIME, &ts) == 0 && ts.tv_sec == 1700000000);
		CHECK(clock_settime(CLOCK_MONOTONIC, &ts) == -1);
		/* the seconds counted on, not divided each time: set back, set far ahead, the same */
		{
			struct timespec back = {1600000000, 999000000}, ahead = {1900000000, 1000}, r;

			CHECK(clock_settime(CLOCK_REALTIME, &back) == 0 && clock_gettime(CLOCK_REALTIME, &r) == 0 &&
			      (r.tv_sec == 1600000000 || r.tv_sec == 1600000001) && r.tv_nsec < 1000000000);
			CHECK(clock_settime(CLOCK_REALTIME, &ahead) == 0 && clock_gettime(CLOCK_REALTIME, &r) == 0 &&
			      r.tv_sec == 1900000000 && r.tv_nsec >= 1000 && r.tv_nsec < 1000000000);
			CHECK(gettimeofday(&tv, NULL) == 0 && tv.tv_sec == 1900000000 && tv.tv_usec < 1000000);
			CHECK(settimeofday(&(struct timeval){1700000000, 250000}, NULL) == 0);
		}
		for (int ppb = -3000; ppb <= 3000; ppb += 7) {
			date_set_rate_ppb(ppb);
			if (date_rate_ppb() != ppb) {
				CHECK(date_rate_ppb() == ppb);
				break;
			}
		}
		date_set_rate_ppb(0);
		date_adjust_us(-4000);
		CHECK(date_pending_us() <= -3990 && date_pending_us() >= -4000);
		struct timeval dt = {0, 1000}, old;
		CHECK(adjtime(&dt, &old) == 0 && adjtime(NULL, &old) == 0);
		CHECK((long)old.tv_sec * 1000000 + old.tv_usec <= -2990 && (long)old.tv_sec * 1000000 + old.tv_usec >= -3000);

		/* stat, fstat, opendir / readdir / telldir / seekdir, ioctl */
		struct stat st2;
		CHECK(stat("/", &st) == 0 && S_ISDIR(st.st_mode) && (st.st_mode & S_IXUSR));
		CHECK(stat("/bin/ls", &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0700) == S_IXUSR);
		CHECK(stat("/dev/sink", &st) == 0 && S_ISCHR(st.st_mode) && (st.st_mode & 0700) == S_IWUSR);
		CHECK(stat("sink", &st2) == 0 && st2.st_ino == st.st_ino && st.st_dev == 0);
		CHECK(stat("/nothing", &st) == -1 && stat("/bin/nothing", &st) == -1);
		int f = open("/tmp/r", O_WRONLY | O_CREAT, 0);
		CHECK(f >= 0 && write(f, "abc", 3) == 3 && fstat(f, &st) == 0 && S_ISREG(st.st_mode));
		CHECK(close(f) == 0 && stat("/tmp/r", &st) == 0 && S_ISREG(st.st_mode) && st.st_size == 3);
		CHECK(fstat(1, &st) == 0 && S_ISCHR(st.st_mode) && fstat(99, &st) == -1);
		CHECK(ioctl(99, LETS_IOC_ABORT) == -1 && remove("/tmp/r") == 0);
		DIR *d = opendir("/");
		struct dirent *e;
		int entries = 0, dirs = 0;
		long second = 0;
		while (d != NULL && (e = readdir(d)) != NULL) {
			entries++;
			dirs += (e->d_type == DT_DIR);
			if (entries == 1) {
				second = telldir(d);
			}
		}
		CHECK(d != NULL && entries == dirs && entries >= 5);
		seekdir(d, second);
		CHECK((e = readdir(d)) != NULL && strcmp(e->d_name, "dev") == 0 && closedir(d) == 0);
		CHECK(opendir("/bin/ls") == NULL && opendir("/nothing") == NULL);
		d = opendir("/bin");
		bool hidden = false;
		while (d != NULL && (e = readdir(d)) != NULL) {
			hidden |= (strcmp(e->d_name, "ls") == 0 && e->d_hidden && e->d_type == DT_REG);
		}
		CHECK(hidden && closedir(d) == 0);
		CHECK(system("std -t sink") == 0 && isatty(1) == 1 && isatty(3) == 0);

		/* top: in a task, line by line */
		sink_len = 0;
		CHECK(system("top") == 0);
		step = 1;
		return 1;
	}

	if (step == 1) {
		if (slot_of("top") >= 0) {
			return 1; /* still writing */
		}

		/* "up ...\r\n" "heap ...\r\n" header, a row a task (shell, checks, top) */
		const char *p = sink;
		int lines = 0;

		CHECK(strncmp(p, "up 0d ", 6) == 0);
		while ((p = strstr(p, "\r\n")) != NULL) {
			p += 2;
			lines++;
		}
		CHECK(lines == 6);
		CHECK(strstr(sink, "heap ") != NULL); /* the shell may ask its password in between */
		CHECK(strstr(sink, "\r\n ID NAME            STATE   RAM    LAST     MAX  PERIOD   CPU\r\n") != NULL);
		CHECK(strstr(sink, "\r\n  0 shell           ") != NULL && strstr(sink, " top             run ") != NULL);

		sink_len = 0;
		CHECK(system("top mem") == 0 && strncmp(sink, "heap 8192 B used ", 17) == 0 &&
		      strstr(sink, "\r\nblocks ") != NULL && strstr(sink, "\r\nreset 0000\r\n") != NULL);
		CHECK(system("top x") == -1);

		/* reboot: the command syncs, waits for the ttys, resets through the port's hook */
		CHECK(system("reboot") == 0 && resets == 0);
		step = 2;
		return 1;
	}

	if (fake_us > 60000000u) {
		CHECK(resets == 1); /* reboot never came */
		fprintf(stderr, "proc: FAILED\n");
		exit(1);
	}

	return 1;
}

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	CHECK(vfs_node_create("sink", false, NULL, &sink_node) >= 0);
	shell_initialize();
	vfs_bin_initialize();
	CHECK(system("std sink") == 0);
	task_create("checks", checks, NULL);
	task_create("worker", worker, NULL);
	tasks_start();
	return 1;
}
