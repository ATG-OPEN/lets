/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Host test for ArgScript: the interpreter on the PC with fake nodes, a fake message port, a fake
 * clock and a fake task loop (make build/as_test; the Makefile has the flags). Every example of
 * docs/argscript.md runs here too (the "doc:" cases).
 */

#include "../argscript.h"
#include "../../kernel/task.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <unistd.h>
#include <poll.h>

/* argscript.c gets malloc, free and printf as t_malloc, t_free and t_printf (below); here they
 * are the C library's */
#undef malloc
#undef free
#undef printf
void *malloc(size_t size);
void free(void *p);
int printf(const char *format, ...);

static void log_add(const char *text);

/* ------------------------------- fake heap -------------------------------- */
/* blocks with their size and owner, as the kernel's: a stopped task's blocks are freed */

#define BLOCKS 64

static struct {
	void *p;
	size_t size;
	int owner;
} blocks[BLOCKS];
static size_t heap_used, heap_peak;

void *t_malloc(size_t size)
{
	for (int i = 0; i < BLOCKS; i++) {
		if (blocks[i].p == NULL) {
			blocks[i].p = malloc(size);
			blocks[i].size = size;
			blocks[i].owner = -1;
			heap_used += size;
			heap_peak = (heap_used > heap_peak) ? heap_used : heap_peak;
			return blocks[i].p;
		}
	}

	return NULL;
}

void t_free(void *p)
{
	for (int i = 0; p != NULL && i < BLOCKS; i++) {
		if (blocks[i].p == p) {
			free(p);
			blocks[i].p = NULL;
			heap_used -= blocks[i].size;
			return;
		}
	}
}

int alloc_change_owner(void *p, int owner)
{
	for (int i = 0; p != NULL && i < BLOCKS; i++) {
		if (blocks[i].p == p) {
			blocks[i].owner = owner;
			return 0;
		}
	}

	return -1;
}

static void free_owner(int owner)
{
	for (int i = 0; i < BLOCKS; i++) {
		if (blocks[i].p != NULL && blocks[i].owner == owner) {
			t_free(blocks[i].p);
		}
	}
}

/* what the script prints (errors) goes to the log too, in braces */
int t_printf(const char *format, ...)
{
	char text[128] = "{";
	va_list list;

	va_start(list, format);
	int n = vsnprintf(text + 1, sizeof(text) - 2, format, list);
	va_end(list);

	text[strcspn(text, "\n")] = '\0';
	strcat(text, "}");
	log_add(text);

	return n;
}

/* ------------------------------ fake kernel ------------------------------- */

static task_t tasks[TASKS_MAX_COUNT];
static int current = -1;
static uint64_t now = 0;      /* ms */
static uint64_t clock_us;     /* the clock: on with `now`, and tick_us more at each read */
static unsigned tick_us = 20;
static unsigned script_calls; /* task calls */

uint64_t task_get_system_time(void)
{
	clock_us = (clock_us < now * 1000u) ? now * 1000u : clock_us;
	clock_us += tick_us;
	return clock_us;
}

task_t *task_get_data(void)
{
	return tasks;
}

bool task_stopping(void)
{
	return current >= 0 && tasks[current].state == TASK_STOPPING;
}

int task_get_current(void)
{
	return current;
}

static task_streams_t streams_main = {-1, -1, -1, 0};

task_streams_t *task_streams(void)
{
	return (current >= 0 && current < (int)TASKS_MAX_COUNT) ? &tasks[current].streams : &streams_main;
}

void *task_alloc(size_t size)
{
	void *p = t_malloc(size);

	alloc_change_owner(p, current);

	return p;
}

task_t *task_create(const char *name, int (*entry)(void *arg, uint64_t system_time), void *arg)
{
	for (int i = 0; i < (int)TASKS_MAX_COUNT; i++) {
		if (tasks[i].state == TASK_UNUSED) {
			tasks[i].entry = entry;
			tasks[i].arg = arg;
			tasks[i].state = TASK_RUNNING;
			tasks[i].wake_tick = now;
			tasks[i].streams = *task_streams();
			memset(tasks[i].info.name, 0, TASK_NAME_SIZE);
			strncpy(tasks[i].info.name, name, TASK_NAME_SIZE - 1);
			alloc_change_owner(arg, i);
			return &tasks[i];
		}
	}

	return NULL;
}

/* the kernel: a handle belongs to the task that opened it and is closed when that task ends or is
   killed (modelled for the message port, fd 20); LETS_IOC_GIVE gives it to another task or nobody */
static int owned_fd[8], owned_by[8], owned_n;

static void own(int fd, int slot)
{
	for (int k = 0; k < owned_n; k++) {
		if (owned_fd[k] == fd) {
			owned_fd[k] = owned_fd[--owned_n];
			owned_by[k] = owned_by[owned_n];
			break;
		}
	}
	if (slot >= 0 && owned_n < 8) {
		owned_fd[owned_n] = fd;
		owned_by[owned_n++] = slot;
	}
}

int t_ioctl(int fd, unsigned long request, ...)
{
	va_list ap;
	int slot;

	if (request != LETS_IOC_GIVE) {
		return -1;
	}
	va_start(ap, request);
	slot = va_arg(ap, int);
	va_end(ap);
	own(fd, slot);
	return 0;
}

static void stop(int i)
{
	tasks[i].state = TASK_UNUSED;
	free_owner(i);
	for (int k = 0; k < owned_n; k++) {
		if (owned_by[k] == i) {
			int fd = owned_fd[k];

			owned_fd[k] = owned_fd[--owned_n];
			owned_by[k] = owned_by[owned_n];
			k--;
			t_close(fd); /* the kernel's close: the script did not */
		}
	}
}

static bool task_named(const char *name)
{
	for (int i = 0; i < (int)TASKS_MAX_COUNT; i++) {
		if (tasks[i].state != TASK_UNUSED && strcmp(tasks[i].info.name, name) == 0) {
			return true;
		}
	}

	return false;
}

static void deliver(void);

static void run_tasks(uint64_t until)
{
	for (; now <= until; now++) {
		deliver();

		for (current = 0; current < (int)TASKS_MAX_COUNT; current++) {
			task_t *t = &tasks[current];

			if (t->state == TASK_UNUSED || now < t->wake_tick) {
				continue;
			}

			script_calls++;

			int r = t->entry(t->arg, now * 1000u);

			if (r < 0 || t->state == TASK_STOPPING) {
				stop(current);
				continue;
			}

			t->wake_tick = now + r;
		}
	}

	current = -1;
}

/* ---------------------------- fake message port ---------------------------- */
/*
 * /drn/193 with its companion /drn/.193: payloads arrive at a time from a sender (a letter); a
 * read takes the next one that has arrived (0: none, as router-fs on LETS), a write answers the
 * sender of the last one read (AUTO), logged as [>A 80 01]; N opens once.
 * /drn/194 has no companion (not a port); /drn/195's N is held by someone else.
 */
typedef struct {
	uint64_t at;
	char from;
	uint8_t len;
	uint8_t b[200];
} msg_t;

static msg_t inbox[16];
static int inbox_n, inbox_next;
static char last_from;
static bool port_open;
static int port_closes, port_waiter = -1, polls;

/* a payload from `from` at `at` ms, given as hex bytes ("00 0c ...") */
static void msg(uint64_t at, char from, const char *hex)
{
	msg_t *m = &inbox[inbox_n++];
	unsigned v;
	int k;

	m->at = at;
	m->from = from;
	m->len = 0;

	while (sscanf(hex, " %x%n", &v, &k) == 1) {
		m->b[m->len++] = (uint8_t)v;
		hex += k;
	}
}

static bool arrived(void)
{
	return inbox_next < inbox_n && inbox[inbox_next].at <= now;
}

/* a payload has come: the task poll() registered runs again */
static bool tty_arrived(void);
static int tty_waiter;

static void deliver(void)
{
	if (port_waiter >= 0 && arrived()) {
		tasks[port_waiter].wake_tick = now;
		port_waiter = -1;
	}

	if (tty_waiter >= 0 && tty_arrived()) {
		tasks[tty_waiter].wake_tick = now;
		tty_waiter = -1;
	}
}

/* fd 25 (the SPI node) has no poll handler: always ready */
/* the shell's wait for a typed `as` (bin/shell.c): no shell here */
void shell_wait(task_t *t)
{
	(void)t;
}

int t_poll(struct pollfd *fds, nfds_t n, int timeout)
{
	polls++;
	fds[0].revents = ((fds[0].fd == 20 && arrived()) || (fds[0].fd == 24 && tty_arrived()) || fds[0].fd == 25) ?
				 POLLIN :
				 0;

	if (n == 1 && fds[0].revents == 0 && timeout != 0) {
		if (fds[0].fd == 24) {
			tty_waiter = current;
		} else {
			port_waiter = current;
		}
	}

	return fds[0].revents != 0;
}

/* ------------------------------- fake tty -------------------------------- */
/*
 * /dev/ttyS3 (no companion: a stream): bytes arrive at a time; a read takes those that have
 * arrived (0: none, as LETS's ttys), a write is logged as [tty ..]. The device: in loopback what
 * is written comes back at once; else each write takes the next scripted reply (dev_reply()), its
 * bytes arriving from `delay` ms after the write, `gap` ms apart. /dev/nodev does not open.
 */
static struct {
	uint64_t at;
	uint8_t b;
} tty_in[512];
static int tty_n, tty_next, tty_waiter = -1, tty_opens, tty_open_now;
static bool tty_loop;

typedef struct {
	unsigned delay, gap;
	uint8_t len;
	uint8_t b[64];
} reply_t;

static reply_t replies[8];
static int replies_n, replies_next;

static int hex_bytes(const char *hex, uint8_t *b)
{
	unsigned v;
	int k, n = 0;

	while (sscanf(hex, " %x%n", &v, &k) == 1) {
		b[n++] = (uint8_t)v;
		hex += k;
	}

	return n;
}

/* bytes on the line at `at` ms (stale bytes, a device talking by itself) */
static void tty_bytes(uint64_t at, const char *hex)
{
	uint8_t b[64];
	int n = hex_bytes(hex, b);

	for (int i = 0; i < n; i++) {
		tty_in[tty_n].at = at;
		tty_in[tty_n++].b = b[i];
	}
}

/* the device's answer to the next write */
static void dev_reply(unsigned delay, unsigned gap, const char *hex)
{
	reply_t *r = &replies[replies_n++];

	r->delay = delay;
	r->gap = gap;
	r->len = (uint8_t)hex_bytes(hex, r->b);
}

static bool tty_arrived(void)
{
	return tty_next < tty_n && tty_in[tty_next].at <= now;
}

static void log_hex(const char *head, const void *buf, size_t len)
{
	char line[700];
	int k = snprintf(line, sizeof(line), "[%s", head);

	for (size_t i = 0; i < len; i++) {
		k += snprintf(line + k, sizeof(line) - k, " %02x", ((const uint8_t *)buf)[i]);
	}

	snprintf(line + k, sizeof(line) - k, "]");
	log_add(line);
}

/* ------------------------------- fake nodes ------------------------------- */

static char out[4096]; /* everything the script did, in order */
static uint8_t spi_rx[64];
static size_t spi_n;
static char file_a[128] = "hello file";
static char file_b[128];
static float pot = 0.5f;
static unsigned tick_calls; /* the commands `tick` and `slow` */

static void log_add(const char *text)
{
	strncat(out, text, sizeof(out) - strlen(out) - 1);
}

static long long_pos; /* the read position of the file open now */
static int flaky_fails;
static unsigned big_opens, open_files; /* opens of `big`; files open now */
static int flaky_lose;		       /* what `lose` sets flaky_fails to */
static unsigned jumps_bytes;	       /* bytes read of the file `jumps` */

/* a working directory of 63 characters: the longest getcwd() gives into 64 bytes */
#define LONG_DIR "/dir-with-a-name-of-sixty-three-characters-for-the-cwd-test-xyz"

/* the working directory, as a path: directory 5 is /d5, 6 LONG_DIR */
char *t_getcwd(char *buf, size_t size)
{
	const char *d = (task_streams()->cwd == 5) ? "/d5" : (task_streams()->cwd == 6) ? LONG_DIR : "/";

	if (strlen(d) >= size)
		return NULL;
	snprintf(buf, size, "%s", d);
	return buf;
}

int t_open(const char *path, int flags, ...)
{
	(void)flags;
	/* the message ports */
	if (strcmp(path, "/drn/193") == 0) {
		if (port_open)
			return -1; /* one owner */
		port_open = true;
		own(20, current); /* the opener's */
		return 20;
	}
	if (strcmp(path, "/drn/.193") == 0 || strcmp(path, "/drn/.195") == 0)
		return 21;
	if (strcmp(path, "/drn/194") == 0)
		return 23;
	if (strcmp(path, "/hex") == 0)
		return 22;
	if (strcmp(path, "/dev/ttyS3") == 0) {
		tty_opens++;
		tty_open_now++;
		return 24;
	}
	if (strcmp(path, "/dev/spi1") == 0)
		return 25;
	/* a script's file is opened by its whole path, from where it started */
	if (strcmp(path, "/d5/here") == 0 || (strcmp(path, "here") == 0 && (task_streams()->cwd == 5 || task_streams()->cwd == 6)) ||
	    strcmp(path, LONG_DIR "/here") == 0)
		return 10;
	path += (path[0] == '/') ? 1 : 0;
	if (strcmp(path, "pot") == 0)
		return 3;
	if (strcmp(path, "led") == 0)
		return 4;
	if (strcmp(path, "fa") == 0)
		return 5;
	if (strcmp(path, "fb") == 0 || strcmp(path, "lcd") == 0)
		return 6;
	if (strcmp(path, "status") == 0)
		return 15;
	if (strcmp(path, "script") == 0)
		return 7;
	if (strcmp(path, "long") == 0)
		return 8;
	if (strcmp(path, "big") == 0) {
		big_opens++;
		open_files++;
		return 9;
	}
	/* opens after flaky_fails more tries (as with a full heap) */
	if (strcmp(path, "flaky") == 0 && flaky_fails > 0) {
		flaky_fails--;
		return -1;
	}
	if (strcmp(path, "flaky") == 0)
		return 11;
	if (strcmp(path, "shrinks") == 0) {
		long_pos = 0;
		return 12;
	}
	if (strcmp(path, "jumps") == 0)
		return 13;
	if (strcmp(path, "args") == 0)
		return 14;
	return -1;
}

/* files: they have a size, and are read a line at a time */
static const char long_script[] =
	"# a script longer than 127 bytes, read whole because the file has a size\n"
	"set n 0\n"
	"repeat 4\n"
	"    set n $n + 1\n"
	"end\n"
	"echo long $n\n";

/* made shorter by the command `cut` while it runs */
static char shrinks[64];

/* larger than the heap of a small board: built by test_files() / test_jumps() */
static char big_script[4096];
static char jumps_script[8192];

static const char here_script[] = "cd 0\necho a\n  echo b\n";
static const char args_script[] = "echo $0 $# [$1] [$2] [$3]\nif $2 == \"b c\"\n  echo one word\nend\n";

static const char *file_text(int fd)
{
	static const char script[] = "set n 3\nwhile $n > 0\necho file $n\nset n $n - 1\nend\n";

	static const char flaky[] = "echo one\nlose\necho two\n";

	return (fd == 7) ? script : (fd == 8) ? long_script : (fd == 9) ? big_script : (fd == 10) ? here_script :
	       (fd == 11) ? flaky : (fd == 12) ? shrinks : (fd == 13) ? jumps_script : (fd == 14) ? args_script : NULL;
}

off_t t_lseek(int fd, off_t offset, int whence)
{
	if (file_text(fd) == NULL)
		return -1; /* a node without a size */
	long size = (long)strlen(file_text(fd));
	long to = (whence == SEEK_END) ? size + offset : (whence == SEEK_SET) ? offset : long_pos + offset;
	if (to < 0 || to > size)
		return -1; /* as a file system: not past the end */
	long_pos = to;
	return long_pos;
}

int t_close(int fd)
{
	for (int k = 0; k < owned_n; k++) {
		if (owned_fd[k] == fd) { /* closed: nothing for the kernel to close at the end */
			owned_fd[k] = owned_fd[--owned_n];
			owned_by[k] = owned_by[owned_n];
			break;
		}
	}
	if (fd == 9)
		open_files--;
	if (fd == 20) {
		port_open = false;
		port_closes++;
	}
	if (fd == 24)
		tty_open_now--;
	return 0;
}

ssize_t t_read(int fd, void *buf, size_t len)
{
	const char *src = NULL;

	if (fd == 3) {
		memcpy(buf, &pot, sizeof(pot));
		return sizeof(pot);
	}

	/* the tty: the bytes that have arrived */
	if (fd == 24) {
		size_t n = 0;

		while (n < len && tty_arrived())
			((uint8_t *)buf)[n++] = tty_in[tty_next++].b;
		return (ssize_t)n;
	}

	/* the SPI node: the bytes of the last transaction, once */
	if (fd == 25) {
		size_t n = (spi_n < len) ? spi_n : len;

		memcpy(buf, spi_rx, n);
		spi_n = 0;
		return (ssize_t)n;
	}

	/* the next payload that has arrived; 0: none */
	if (fd == 20) {
		if (!arrived())
			return 0;
		msg_t *m = &inbox[inbox_next++];
		memcpy(buf, m->b, m->len);
		last_from = m->from;
		return m->len;
	}

	if (fd == 5)
		src = file_a;
	if (fd == 15)
		src = "ready\n";
	if (file_text(fd) != NULL)
		src = file_text(fd) + long_pos;

	if (src == NULL) {
		return -1;
	}

	size_t n = strlen(src);
	n = (n < len) ? n : len;
	memcpy(buf, src, n);
	jumps_bytes += (fd == 13) ? (unsigned)n : 0u;

	return n;
}

ssize_t t_write(int fd, const void *buf, size_t len)
{
	char line[160];

	if (fd == 4) {
		snprintf(line, sizeof(line), "[led %g]", (double)*(const float *)buf);
		log_add(line);
		return len;
	}

	if (fd == 6) {
		strncat(file_b, buf, len);
		return len;
	}

	/* the port: 1..160 bytes, to the sender of the last payload read (AUTO) */
	if (fd == 20) {
		char head[4] = {'>', last_from, '\0'};
		if (len == 0 || len > 160 || last_from == 0)
			return -1;
		log_hex(head, buf, len);
		return len;
	}

	if (fd == 22) {
		log_hex("hex", buf, len);
		return len;
	}

	if (fd == 24) {
		const uint8_t *b = buf;

		log_hex("tty", buf, len);
		if (tty_loop) {
			for (size_t i = 0; i < len; i++) {
				tty_in[tty_n].at = now;
				tty_in[tty_n++].b = b[i];
			}
		} else if (replies_next < replies_n) {
			reply_t *r = &replies[replies_next++];

			for (int i = 0; i < r->len; i++) {
				tty_in[tty_n].at = now + r->delay + (uint64_t)i * r->gap;
				tty_in[tty_n++].b = r->b[i];
			}
		}
		return len;
	}

	/* the SPI node: one transaction, a chip that answers each byte with its complement */
	if (fd == 25) {
		const uint8_t *b = buf;

		log_hex("spi", buf, len);
		for (size_t i = 0; i < len && i < sizeof(spi_rx); i++)
			spi_rx[i] = (uint8_t)~b[i];
		spi_n = len;
		return len;
	}

	return -1;
}

int t_system(const char *cmd)
{
	char line[160];

	if (strncmp(cmd, "kill ", 5) == 0) {
		for (int i = 0; i < (int)TASKS_MAX_COUNT; i++) {
			if (tasks[i].state != TASK_UNUSED &&
			    strcmp(tasks[i].info.name, cmd + 5) == 0) {
				if (i == current) {
					tasks[i].state = TASK_STOPPING;
				} else {
					stop(i);
				}
				return 0;
			}
		}
		return -1;
	}

	if (strncmp(cmd, "cd ", 3) == 0) {
		task_streams()->cwd = (uint8_t)atoi(cmd + 3);
		return 0;
	}

	/* the heap the scripts hold now, against the last `heap` */
	if (strcmp(cmd, "heap") == 0) {
		static size_t last;

		snprintf(line, sizeof(line), "[heap %+d]", (int)(heap_used - last));
		log_add(strstr(out, "[heap") == NULL ? "[heap]" : line);
		last = heap_used;
		return 0;
	}

	if (strcmp(cmd, "lose") == 0) {
		flaky_fails = flaky_lose;
		return 0;
	}

	if (strcmp(cmd, "cut") == 0) {
		strcpy(shrinks, "x\n");
		return 0;
	}

	if (strcmp(cmd, "mount ee0 /mnt/ee") == 0) {
		log_add("[mount failed]");
		return -1;
	}

	if (strcmp(cmd, "fail") == 0) {
		log_add("[fail]");
		return -1;
	}

	/* counted, not logged: the time budget test */
	if (strcmp(cmd, "tick") == 0) {
		tick_calls++;
		return 0;
	}

	/* a command that takes 5 ms */
	if (strcmp(cmd, "slow") == 0) {
		tick_calls++;
		clock_us += 5000;
		return 0;
	}

	/* the time */
	if (strcmp(cmd, "when") == 0) {
		snprintf(line, sizeof(line), "[@%d]", (int)now);
		log_add(line);
		return 0;
	}

	/* whether the script still holds its state (a block it owns) while this command runs */
	if (strcmp(cmd, "state") == 0) {
		bool held = false;

		for (int i = 0; i < BLOCKS; i++) {
			held |= (current >= 0 && blocks[i].p != NULL && blocks[i].owner == current);
		}
		log_add(held ? "[held]" : "[freed]");
		return 0;
	}

	/* whether the port is open */
	if (strcmp(cmd, "port") == 0) {
		log_add(port_open ? "[port open]" : "[port closed]");
		return 0;
	}

	if (strncmp(cmd, "as ", 3) == 0) {
		static char buf[128];
		char *argv[16];
		int argc = 0;
		strcpy(buf, cmd);
		for (char *w = strtok(buf, " "); w != NULL && argc < 16; w = strtok(NULL, " "))
			argv[argc++] = w;
		return argscript_execute(NULL, argc, argv);
	}

	snprintf(line, sizeof(line), "[%s]", cmd);
	log_add(line);

	return 0;
}

/* --------------------------------- tests ---------------------------------- */

static int failed = 0;

static void reset(void)
{
	for (int i = 0; i < (int)TASKS_MAX_COUNT; i++) {
		if (tasks[i].state != TASK_UNUSED) {
			stop(i);
		}
	}

	out[0] = '\0';
	file_b[0] = '\0';
	now = 0;
	clock_us = 0;
	tick_us = 20;
	heap_peak = heap_used;
	streams_main.cwd = 0;
	inbox_n = inbox_next = 0;
	last_from = 0;
	port_open = false;
	port_closes = 0;
	port_waiter = -1;
	polls = 0;
	tty_n = tty_next = 0;
	tty_waiter = -1;
	tty_opens = tty_open_now = 0;
	tty_loop = false;
	replies_n = replies_next = 0;
	spi_n = 0;
	script_calls = 0;
	tick_calls = 0;
}

static void expect(const char *name, const char *got, const char *want)
{
	if (strcmp(got, want) != 0) {
		printf("FAIL %s\n  got    %s\n  expect %s\n", name, got, want);
		failed++;
	} else {
		printf("ok   %s\n", name);
	}
}

static void verify(const char *name, bool ok, const char *detail)
{
	if (!ok) {
		printf("FAIL %s: %s\n", name, detail);
		failed++;
	} else {
		printf("ok   %s (%s)\n", name, detail);
	}
}

/* runs `script` from the start for `ms`; NULL `want`: the caller looks at out */
static void check(const char *name, const char *script, uint64_t ms, const char *want)
{
	reset();
	argscript_start("t", script);
	run_tasks(ms);

	if (want != NULL) {
		expect(name, out, want);
	}
}

/* the reviewer's server (the target style): the camera's request types */
static const char camera[] =
	"set port /drn/193\n"
	"set tty ttyS1\n"
	"set h 1\n"
	"set c2 20\n"
	"while 1\n"
	"    recv $port\n"
	"    take type u8\n"
	"    case $type\n"
	"    of 0x00\n"
	"        send $port 0x80 str8:am.atg.pelco u16:256 u8:1 str8:Camera\n"
	"    of 0x02\n"
	"        take dir u8\n"
	"        if $dir in 0..2\n"
	"            frame $tty $h 00 #$c2 00 00\n"
	"            send $port 0x82 $?\n"
	"        else\n"
	"            send $port 0xFF $type 2\n"
	"        end\n"
	"    else\n"
	"        send $port 0xFF $type 1\n"
	"    end\n"
	"end\n";

static void test_bugs(void)
{
	/* the bugs the review found with the interpreter */
	/* 1.1 x 30.3 in float is 33.329998, not the float of 33.33: kept (and shown) exactly */
	check("bug: a comment after set", "set v 1.1\nset pc $v * 30.3   # volts\necho $pc", 5, "[echo 33.329998]");
	check("bug: a counter past 1e7",
	      "set i 9999999\nset i $i + 1\nset i $i + 1\necho $i\nset j 16777217\nset j $j + 1\necho $j", 5,
	      "[echo 10000001][echo 16777218]");
	check("bug: if with an empty variable",
	      "if $x == zoom\necho yes\nelse\necho no\nend\nif $x != zoom\necho differs\nend", 5,
	      "[echo no][echo differs]");
	check("bug: math with an empty variable", "set n $c + 1\necho never", 5, "{t line 1: not a number}");
	check("bug: hex numbers",
	      "set a 0x10 + 1\necho $a\nif 0x10 == 16\necho same\nend\nset b 0xff\nif $b == 255\necho ff\nend", 5,
	      "[echo 17][echo same][echo ff]");
}

/* what the independent tester found (argscript/test/as_attack.c) */
static void test_tester(void)
{
	char script[256];

	/* a "" after words that filled the line exactly: its 0 does not fit (ASan: no write past) */
	for (int pad = 85; pad < 96; pad++) {
		char lit[96];

		memset(lit, 'x', (size_t)pad - 50);
		lit[pad - 50] = '\0';
		snprintf(script, sizeof(script), "set a 12345678901234567890123\nset v $a $a %s \"\"\necho ok", lit);
		check("tester: an empty word at the line's end", script, 5, NULL);
	}

	check("tester: a cut keyword line stops",
	      "send /hex str8:am.atg.pelco u16:0x0100 u8:1 str8:Camera str8:abcdefghijklmnopqrstuvwxyz u16:1234", 5,
	      "{t line 1: line too long}");
	check("tester: a cut command line stops",
	      "echo 0123456789012345678901234567890123456789012345678901234567890123456789012345678901234567890123", 5,
	      "{t line 1: line too long}");
	check("tester: blanks cut off a line do not matter",
	      "echo 012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789        ", 5,
	      "[echo 012345678901234567890123456789012345678901234567890123456789012345678901234567890123456789]");

	check("tester: u32 equal", "if 4294967295 == 4294967294\necho EQUAL\nelse\necho differ\nend", 5, "[echo differ]");
	check("tester: u32 above int32", "if 2147483647 < 2147483648\necho less\nend\nif -1 < 4294967295\necho less\nend", 5,
	      "[echo less][echo less]");
	check("tester: u32 of", "case 4294967294\nof 4294967295\necho WRONG\nof 4294967294\necho right\nend", 5,
	      "[echo right]");
	check("tester: u32 against a float", "if 4294967295 > 1.5\necho more\nend", 5, "[echo more]");

	check("tester: repeat 40000", "set n 0\nrepeat 40000\nset n $n + 1\nend\necho $n", 5000, "[echo 40000]");
	check("tester: repeat over its most", "repeat 65536\necho bad\nend", 5, "{t line 1: bad argument}");

	check("tester: else if in a case", "case 5\nof 1\necho one\nelse if 0\necho elseif-ran\nend", 5,
	      "{t line 4: else without if}");
	check("tester: of after a case's else", "case 5\nof 1\necho one\nelse\necho e\nof 5\necho five\nend", 5,
	      "{t line 6: of without case}");
	check("tester: of after a case's else, a matching of ran", "case 1\nof 1\necho one\nelse\necho e\nof 5\nend", 5,
	      "[echo one]{t line 6: of without case}");
	check("tester: a second plain else", "if 0\necho a\nelse\necho b\nelse\necho c\nend", 5,
	      "{t line 5: else without if}");
	check("tester: a second plain else, the if ran", "if 1\necho a\nelse\necho b\nelse\necho c\nend", 5,
	      "[echo a]{t line 5: else without if}");
	check("tester: of in an if", "if 0\necho a\nof 1\necho b\nend", 5, "{t line 3: of without case}");
	check("tester: a plain else after else if is fine",
	      "set r 3\nif $r == 1\necho a\nelse if $r == 2\necho b\nelse\necho c\nend", 5, "[echo c]");
	check("tester: break out of an else part", "while 1\nif 0\necho a\nelse\nbreak\nend\nend\necho out", 5,
	      "[echo out]");
	check("tester: if without a condition", "if\necho never\nend\necho after", 5, "{t line 1: bad argument}");
	check("tester: while without a condition", "while\nend", 5, "{t line 1: bad argument}");

	check("tester: a quote inside a word does not hide a comment", "echo it\"s # c", 5, "[echo it\"s]");
	check("tester: a name over 7 letters is unknown", "set abcdefg 5\necho [$abcdefgh]", 5, "[echo []]");
	check("tester: $0 of a run child is its task", "run kid kid\nwait 5\nexit\n:kid\necho $0", 10, "[echo kid]");

	/* a text request: its last word without the line end */
	reset();
	msg(0, 'A', "7a 6f 6f 6d 20 69 6e 0d 0a");
	argscript_start("t", "recv /drn/193\ntake a word\ntake b word\ntake c word\necho [$a] [$b] [$c] $?");
	run_tasks(5);
	expect("tester: take word in a text line with a line end", out, "[echo [zoom] [in] [] -1]");

	/* an MS over 71.6 min (32 bits of us) still times out */
	reset();
	argscript_start("t", "recv /drn/193 4300000\necho $?\nwhen\nwait 1");
	run_tasks(4400000);
	expect("tester: recv MS of 72 min", out, "[echo -1][@4300001]");
	port_open = false;
}

static void test_syntax(void)
{
	check("plain commands", "ttyS1 -b 115200\n\n   # comment\nstd ttyS1", 5, "[ttyS1 -b 115200][std ttyS1]");

	check("set and math",
	      "set a 7\nset b $a * 3\nset c $b % 4\nset d $a / 2\nset e $a / 2.0\necho $a $b $c $d $e\n"
	      "set t hi there\necho $t!",
	      5, "[echo 7 21 1 3 3.5][echo hi there!]");

	check("set: math only with three words",
	      "set m pump on\nset e 5*2\nset y 1 + 2 + 3\nset z -5\nset w \"a  b\"\necho $m|$e|$y|$z|$w", 5,
	      "[echo pump on|5*2|1 + 2 + 3|-5|a  b]");
	check("set: a word that is not a number", "set x a + b\necho never", 5, "{t line 1: not a number}");
	check("set: & | and negative %", "set f 0x0F & 6\nset g 0x80 | 1\nset h -7 % 3\nset k 1.5 + 1\necho $f $g $h $k",
	      5, "[echo 6 129 -1 2.5]");
	check("set: int32 wraps", "set i 2147483647\nset i $i + 1\necho $i", 5, "[echo -2147483648]");
	check("set: an operator from a variable is text", "set op +\nset x 1 $op 2\necho $x", 5, "[echo 1 + 2]");

	check("comments",
	      "echo a # a comment\necho a#b\necho x #$t\necho \"a # b\"\necho $#\n:l # a label\ngoto l\n",
	      5, "[echo a][echo a#b][echo x #][echo \"a # b\"][echo 0]");

	check("words: a value is one word",
	      "set s \"a  b\"\nif $s == \"a  b\"\necho same\nend\nset e \"\"\n"
	      "if $e == \"\"\necho empty\nend\nif \"$e\" == \"\"\necho quoted\nend",
	      5, "[echo same][echo empty][echo quoted]");
	check("words: an operator must be written", "set op ==\nif 1 $op 1\necho never\nend", 5,
	      "{t line 2: bad argument}");

	check("if else",
	      "set x 5\nif $x > 3\necho big\nelse\necho small\nend\nif $x == 9\necho "
	      "nine\nelse\necho other\nend\nif abc == abc\necho text\nend",
	      5, "[echo big][echo other][echo text]");

	check("if truth", "if $nope\necho bad\nend\nif 0\necho bad\nend\nif 0x0\necho bad\nend\nif 2\necho two\nend", 5,
	      "[echo two]");

	check("else if",
	      "set n 0\nrepeat 4\nset n $n + 1\nif $n == 1\necho one\nelse if $n == 2\necho two\n"
	      "else if $n == 2\necho again\nelse\necho other $n\nend\nend",
	      5, "[echo one][echo two][echo other 3][echo other 4]");
	check("else if without else", "if 0\necho a\nelse if 0\necho b\nend\necho c", 5, "[echo c]");

	check("in, and, or",
	      "if 5 in 0..9\necho a\nend\nif -3 in -5..-1\necho b\nend\nif abc in 0..9\necho bad\nend\n"
	      "if 0x7F in 0x00..0x7F\necho c\nend\nif 1 == 1 and 2 == 3\necho bad\nend\n"
	      "if 1 == 1 and 2 == 3 or 4 == 4\necho d\nend\nif 0 or 1\necho e\nend\nif 10 in 0..9\necho bad\nend",
	      5, "[echo a][echo b][echo c][echo d][echo e]");
	check("in needs a range", "if 1 in 0\necho never\nend", 5, "{t line 1: bad argument}");

	check("case",
	      "set n 0\nrepeat 5\nset n $n + 1\ncase $n\nof 1\necho one\nof 2 0x03\necho two-three\n"
	      "of 4\nif 1\necho four\nend\nelse\necho other\nend\nend\necho after",
	      5, "[echo one][echo two-three][echo two-three][echo four][echo other][echo after]");
	check("case without else", "case zoom\nof a b\necho bad\nend\ncase $nope\nof 1\necho bad\nend\necho after", 5,
	      "[echo after]");
	check("case: break from a loop", "set i 0\nwhile 1\nset i $i + 1\ncase $i\nof 3\nbreak\nend\nend\necho $i", 5,
	      "[echo 3]");
	check("of without case", "of 1", 5, "{t line 1: of without case}");
	check("else without if", "repeat 1\nelse\nend", 5, "{t line 2: else without if}");

	check("nested if skip", "if 0\nif 1\necho a\nelse\necho b\nend\necho c\nelse\necho d\nend\necho e", 5,
	      "[echo d][echo e]");

	check("while", "set i 0\nwhile $i < 3\n  echo $i\n  set i $i + 1\nend\necho done", 5,
	      "[echo 0][echo 1][echo 2][echo done]");

	check("repeat nested", "repeat 2\n  repeat 2\n    echo x\n  end\n  echo y\nend\nrepeat 0\necho never\nend", 5,
	      "[echo x][echo x][echo y][echo x][echo x][echo y]");

	check("break",
	      "set i 0\nwhile 1\n  set i $i + 1\n  if $i == 3\n    break\n  else\n    echo $i\n  end\nend\necho "
	      "$i\nrepeat 5\nbreak\nend\necho out",
	      5, "[echo 1][echo 2][echo 3][echo out]");

	check("goto", "set n 0\n:top\nset n $n + 1\nif $n < 3\ngoto top\nend\necho $n", 5, "[echo 3]");
	check("goto a label from a variable", "set to b\ngoto $to\n:a\necho a\n:b\necho b", 5, "[echo b]");

	check("wait", "echo a\nwait 100\necho b", 50, "[echo a]");
	check("wait long", "echo a\nwait 40000\necho b", 40002, "[echo a][echo b]");

	check("result", "fail\necho $?\nok\necho $?", 5, "[fail][echo -1][ok][echo 0]");

	check("get put", "get p pot\nset q $p * 4\nput led $q\necho $p", 5, "[led 2][echo 0.5]");
	check("put needs a number", "put led $none", 5, "{t line 1: not a number}");

	check("read write files", "read t fa\nwrite fb $t\\n$?\necho $t", 5, "[echo hello file]");
	expect("read write files: the copy", file_b, "hello file\n10");

	check("missing node", "read t none\necho $?", 5, "[echo -1]");

	check("run task",
	      "set v 1\nrun blink blink\nwait 25\nkill blink\necho stop\nexit\n:blink\nwhile "
	      "1\nput led $v\nwait 10\nend",
	      100, "[led 1][led 1][led 1][echo stop]");
	check("run copies the variables",
	      "set v 7\nrun child c\nset v 1\nwait 5\necho parent $v\nexit\n:c\necho child $v $0", 20,
	      "[echo child 7 child][echo parent 1]"); /* $0: its own task's name */
	check("run in a loop (its label from the jump cache)", "repeat 3\nrun c c\nend\nwait 5\necho done\nexit\n:c\necho child",
	      20, "[echo child][echo child][echo child][echo done]");
	check("run: the label without a colon", "run c :c\n:c\necho a", 5, "{t line 1: not found}");

	check("exit", "echo a\nexit\necho b", 5, "[echo a]");
	check("self kill", "echo a\nkill t\necho b", 5, "[echo a]");

	check("arguments of a text script", "echo [$0] [$#] [$1]", 5, "[echo [t] [0] []]");
	check("a variable name starts with a letter", "set 1 x", 5, "{t line 1: bad variable}");
}

static void test_files(void)
{
	check("as from node", "as script", 5, "[echo file 3][echo file 2][echo file 1]");
	check("as long file", "as long", 20, "[echo long 4]");
	check("as needs a file", "as pot\necho $?", 20, "{not a file}[echo -1]");
	check("as with arguments", "as args a b c", 5, "[echo args 3 [a] [b] [c]]");
	check("as: too many arguments", "as args 1 2 3 4 5 6 7 8 9 10\necho $?", 5, "{bad argument}[echo -1]");

	/* the vfs interpreter: {"exec", path, name} */
	{
		char *argv[] = {"exec", "args", "nm", NULL};

		reset();
		argscript_execute(NULL, 3, argv);
		verify("vfs interpreter: the task's name", task_named("nm"), "the task nm");
		run_tasks(5);
		expect("vfs interpreter", out, "[echo nm 0 [] [] []]");
	}
	{
		char *argv[] = {"a", "b c"};

		reset();
		argscript_run("cmd", "args", 2, argv);
		run_tasks(5);
		expect("argscript_run: an argument with a blank is one word", out,
		       "[echo cmd 2 [a] [b c] []][echo one word]");
	}

	/* the last command runs with the script's memory already freed */
	check("last line frees", "echo a\nstate", 5, "[echo a][freed]");
	check("last line, comments after", "state\n\n  # done\n:label\n", 5, "[freed]");
	check("not the last line", "state\necho b", 5, "[held][echo b]");
	check("last line in a block", "if 1\nstate\nend", 5, "[held]");
	check("last line in a loop", "repeat 2\nstate\nend", 5, "[held][held]");
	check("last line kills the script", "echo a\nkill t", 5, "[echo a]");

	check("errors", "set a 1 / 0\necho never", 5, "{t line 1: divide by zero}");
	check("modulo of a fraction", "set a 5 % 0.5\necho never", 5, "{t line 1: divide by zero}");
	check("error end", "echo a\n\n  # x\nend", 5, "[echo a]{t line 4: end without block}");
	check("error missing end", "if 0\necho a", 5, "{t line 2: missing end}");
	check("error label", "set a 1\ngoto nowhere\necho never", 5, "{t line 2: not found}");

	/* variables take heap one entry at a time, and only once they exist */
	check("variables on the heap", "heap\nset a 1\nheap\nset b 2\nset a 3\nheap\necho $a $b", 5,
	      "[heap][heap +32][heap +32][echo 3 2]");
	check("variables, the most",
	      "set a 1\nset b 2\nset c 3\nset d 4\nset e 5\nset f 6\nset g 7\nset h 8\nset i 9\necho $a$h$i", 5,
	      "{t line 9: bad variable}");

	/* a file is read a line at a time: a script larger than a small board's heap */
	{
		char *p = big_script;
		char *end = big_script + sizeof(big_script);

		p += snprintf(p, end - p, "heap\nset n 0\n");
		for (int i = 0; i < 50; i++) {
			p += snprintf(p, end - p, "    # line %d of a script far longer than the heap of a small board\n", i);
		}
		p += snprintf(p, end - p, "repeat 3\n\tset n $n + 1\nend\n");
		/* indented, longer than a line, cut in its comment: it runs, its rest skipped */
		p += snprintf(p, end - p, "   echo 7 # %0120d\n", 7);
		snprintf(p, end - p, "echo big $n\nend\n");
	}
	big_opens = 0;
	check("as big file", "as big", 20, NULL);
	char d[128];
	snprintf(d, sizeof(d), "%u opens of the file for its ~190 line reads, %u left open", big_opens, open_files);
	verify("as big file: one open a task call", big_opens > 0 && big_opens <= 20 && open_files == 0, d);
	verify("as big file: its output",
	       strcmp(out, "[heap][echo 7][echo big 3]{big line 58: end without block}") == 0, out);
	/* the state (with its jump cache) and the path: 64-bit pointers here (PIC24: docs/argscript.md) */
	snprintf(d, sizeof(d), "%u B of heap for a %u B script", (unsigned)heap_peak, (unsigned)strlen(big_script));
	verify("as big file: its heap", heap_peak <= 200, d);

	/* a file that cannot be opened for a while (a full heap): the same line later; gone: an error */
	flaky_lose = 5;
	check("as file not opened for a while", "as flaky", 200, "[echo one][echo two]");
	flaky_lose = 1000;
	check("as file gone", "as flaky", 3000, "[echo one]{-as: cannot read}");
	flaky_fails = 0;

	/* a file cut short under the running script: it ends there, it does not start over */
	strcpy(shrinks, "echo a\ncut\necho b\necho c\n");
	check("as file cut short", "as shrinks", 20, "[echo a]");

	/* the path is relative to where the script started, also after a `cd` in it */
	reset();
	streams_main.cwd = 5;
	argscript_start("t", "as here");
	run_tasks(10);
	expect("as relative path", out, "[echo a][echo b]");
	/* from a working directory of 63 characters: its '/' and the 0 still fit */
	reset();
	streams_main.cwd = 6;
	argscript_start("t", "as here");
	run_tasks(10);
	expect("as relative path, 63-character directory", out, "[echo a][echo b]");
	streams_main.cwd = 0;
}

/* the jump cache: a loop over a long skipped block and a label after a long head reads them once */
static void test_jumps(void)
{
	char *p = jumps_script;
	char *end = jumps_script + sizeof(jumps_script);

	p += snprintf(p, end - p, "set n 0\n");
	for (int i = 0; i < 40; i++) {
		p += snprintf(p, end - p, "# head %02d: a long comment before the label, read by every goto\n", i);
	}
	p += snprintf(p, end - p, ":top\nset n $n + 1\nif $n > 99\n");
	for (int i = 0; i < 40; i++) {
		p += snprintf(p, end - p, "    # body %02d: a long block the if skips in every round\n", i);
	}
	p += snprintf(p, end - p, "    echo never\nend\nif $n < 20\n    goto top\nend\necho n $n\n");

	unsigned size = (unsigned)strlen(jumps_script);
	char d[96];

	jumps_bytes = 0;
	check("jump cache: a long script", "as jumps", 50, "[echo n 20]");
	/* without the cache each of the 20 rounds reads both long parts (~100 KB); with it they are read
	   once, then a round reads its few lines (a line's room of 95 B each) */
	snprintf(d, sizeof(d), "%u bytes read for 20 rounds of a %u B script", jumps_bytes, size);
	verify("jump cache: each long part read once", jumps_bytes < 4u * size, d);

	/* more jumps in a loop than the cache holds: still right */
	check("jump cache: more jumps than entries",
	      "set i 0\nwhile $i < 3\nset i $i + 1\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\n"
	      "if 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\nif 0\nend\ncase $i\nof 1\necho one\nof 2\necho two\n"
	      "else\necho $i\nend\nend",
	      5, "[echo one][echo two][echo 3]");
}

/* the time budget: lines for about 4 ms per task call, whatever they are */
static void test_budget(void)
{
	char d[80];

	reset();
	argscript_start("t", "while 1\n  tick\nend");
	run_tasks(0); /* one task call */
	snprintf(d, sizeof(d), "%u commands in one call, 20 us a clock read", tick_calls);
	verify("time budget: a busy loop yields after ~4 ms", tick_calls > 30 && tick_calls < 150, d);

	reset();
	argscript_start("t", "while 1\n  slow\nend");
	run_tasks(2); /* three calls */
	snprintf(d, sizeof(d), "%u slow commands in three calls", tick_calls);
	verify("time budget: a 5 ms command, then the others", tick_calls == 3, d);

	check("busy loop yields", "while 1\nend", 3, "");
}

static void test_port(void)
{
	char d[64];

	/* the reviewer's server, byte-exact */
	reset();
	msg(0, 'A', "00");
	msg(0, 'B', "02 01");
	msg(5, 'C', "02 05");
	msg(5, 'A', "07");
	argscript_start("cam", camera);
	run_tasks(10);
	expect("port: the camera server, IDENTIFY byte-exact", out,
	       "[>A 80 0c 61 6d 2e 61 74 67 2e 70 65 6c 63 6f 01 00 01 06 43 61 6d 65 72 61]"
	       "[frame ttyS1 1 00 #20 00 00][>B 82 00][>C ff 02 02][>A ff 07 01]");
	verify("port: held while the script runs", port_open, "open");

	/* two senders in a row: AUTO answers each */
	reset();
	msg(0, 'A', "01");
	msg(0, 'B', "02");
	argscript_start("t", "repeat 2\nrecv /drn/193\ntake t u8\nsend /drn/193 0x80 $t\nend\nport\nwait 1");
	run_tasks(5);
	expect("port: two senders in a row", out, "[>A 80 01][>B 80 02][port open]");
	verify("port: closed at the script's end", !port_open && port_closes == 1, "closed once");

	/* recv waits without spinning; a message wakes it */
	reset();
	msg(30, 'A', "09 08");
	argscript_start("t", "recv /drn/193\necho got $?\nwhen\nrecv /drn/193 50\necho $?\nwhen\nport");
	run_tasks(100);
	expect("port: recv waits, a message wakes it, MS times out", out, "[echo got 2][@30][echo -1][@81][port closed]");
	snprintf(d, sizeof(d), "%u task calls, %d polls", script_calls, polls);
	verify("port: no busy wait", script_calls < 8 && polls < 6, d);

	/* every field type, big-endian */
	reset();
	msg(0, 'A', "01 02 03 ff ff fe ff ff ff ff ff ff ff fb");
	argscript_start("t", "recv /drn/193\ntake a u8\ntake b u16\ntake c i8\ntake d i16\ntake e u32\n"
			     "take f i32\necho $a $b $c $d $e $f $?\ntake g u8\necho [$g] $?\ntake a u8 @1\necho $a");
	run_tasks(5);
	expect("take: numbers", out, "[echo 1 515 -1 -2 4294967295 -5 4][echo [] -1][echo 2]");

	reset();
	msg(0, 'A', "3f c0 00 00 02 61 62 20 20 68 69 20 74 68 65 72 65 0d 0a");
	argscript_start("t", "recv /drn/193\ntake g f32\ntake h str8\ntake i word\ntake j text\n"
			     "echo $g|$h|$i|$j|$?\ntake k word\necho [$k] $?\ntake k str8 @7\necho [$k] $?");
	run_tasks(5);
	expect("take: f32 str8 word text, past the end", out, "[echo 1.5|ab|hi|there|8][echo [] -1][echo [] -1]");

	/* a float 7 digits do not tell apart (1/3: 0.3333333 reads back as another float) */
	reset();
	msg(0, 'A', "3e aa aa ab");
	argscript_start("t", "recv /drn/193\ntake g f32\necho $g\nsend /hex f32:$g");
	run_tasks(5);
	expect("take: an f32 exactly", out, "[echo 0.33333334][hex 3e aa aa ab]");

	/* pack and send every item type, to a node that is not the port */
	check("send: items to a node",
	      "set v -1\nsend /hex 1 u16:0x0203 i8:$v i16:-2 u32:4294967295 i32:-5 f32:1.5 str8:ab\necho $?\n"
	      "pack 1 2\npack 3\nsend /hex u8:4\nsend /hex\necho $?",
	      5,
	      "[hex 01 02 03 ff ff fe ff ff ff ff ff ff ff fb 3f c0 00 00 02 61 62][echo 21]"
	      "[hex 01 02 03 04][hex][echo 0]");
	check("send: a word that is not a number", "send /hex zoom", 5, "{t line 1: not a number}");

	/* the answer overwrites the message */
	reset();
	msg(0, 'A', "05 06");
	argscript_start("t", "recv /drn/193\ntake a u8\npack 0x85\ntake b u8\necho never");
	run_tasks(5);
	expect("take after pack: the message is gone", out, "{t line 4: message gone}");
	verify("port: closed after an error", !port_open && port_closes == 1, "closed once");

	/* over 160 bytes */
	reset();
	msg(0, 'A', "01");
	argscript_start("t", "recv /drn/193\nrepeat 20\npack str8:abcdefghij\nend\necho never");
	run_tasks(5);
	expect("pack: over 160 bytes", out, "{t line 3: message too long}");

	/* an empty answer is refused by the port (a 0-byte write) */
	reset();
	msg(0, 'A', "01");
	argscript_start("t", "recv /drn/193\nsend /drn/193\necho $?\nwrite /drn/193 ok\necho $?\nexit");
	run_tasks(5);
	expect("send: empty refused, write answers on the held port", out, "[echo -1][>A 6f 6b][echo 2]");
	verify("port: closed at exit", !port_open && port_closes == 1, "closed once");

	/* not a port, busy, one port only */
	check("recv: no companion .N: a stream, its read fails", "recv /drn/194 5\necho $?", 10, "[echo -1]");
	check("recv: N held by another", "recv /drn/195", 5, "{t line 1: port busy}");
	reset();
	msg(0, 'A', "01");
	argscript_start("t", "recv /drn/193\nrecv /drn/195");
	run_tasks(5);
	expect("recv: one port per script", out, "{t line 2: one port only}");

	/* a server stopped by kill: the kernel closes its port (the script task's own; it stayed open
	   until a reset before, board 2026-12-02), once */
	reset();
	port_closes = 0;
	argscript_start("srv", "recv /drn/193");
	argscript_start("t", "wait 5\nkill srv\nport");
	run_tasks(10);
	expect("kill: the port is closed", out, "[port closed]");
	verify("kill: closed once", port_closes == 1, "once");
	port_open = false;
}

/* send / recv / take on a stream node: a tty (fake above), the SPI node */
static void test_stream(void)
{
	char d[80];

	/* Pelco-D: FF ADDR C1 C2 D1 D2 SUM(ADDR..D2); Pelco-P: A0 ADDR-1 C1 C2 D1 D2 AF XOR(A0..AF) */
	check("send: sum8 from index 1 (Pelco-D)", "set addr 1\nset z 0x1234\nsend /dev/ttyS3 0xFF $addr 0x00 0x4F u16:$z sum8:1",
	      5, "[tty ff 01 00 4f 12 34 96]");
	check("send: xor8 of all (Pelco-P)", "send /dev/ttyS3 0xA0 0 0 0x20 0 0 0xAF xor8", 5, "[tty a0 00 00 20 00 00 af 2f]");
	check("send: sum8 of all, over pack lines, wraps", "pack 0xFF 0xFF\npack 3 sum8\nsend /hex xor8:3 sum8:9",
	      5, "[hex ff ff 03 01 01 00]");
	check("send: a float to u16 (truncated)", "set z 1000 * 1.5\nset y $z + 0.75\nsend /hex u16:$y u8:$y", 5,
	      "[hex 05 dc dc]");
	/* a float result is kept as the fewest digits (7..9) that read back as the same float, so a
	   chain of steps is C's float math: exp.c's zoom position of 2.892 deg is 64908 (7-digit text
	   between the steps gave 64909), its beam value of 1.0848 deg 7999 - 6972 = 1027 (gave 1028) */
	check("float: steps keep the float", "set a 2.892 * -980.562\nset a $a + 67744.78\nsend /hex u16:$a", 5,
	      "[hex fd 8c]");
	check("float: beam steps", "set b 1.0848 - 72\nset b $b * -7000\nset b $b / -71.2\nset b $b + 8000\n"
	      "send /hex u16:$b", 5, "[hex 04 03]");
	check("float: shortest text", "set a 0.1 * 3\nset b 1 / 3.0\nset c 2.892 * -980.562\necho $a $b $c", 5,
	      "[echo 0.3 0.33333334 -2835.7854]");
	check("send: an unknown type", "send /hex u24:5 sum9", 5, "{t line 1: not a number}");
	check("send: sum8 bad argument", "send /hex 1 sum8:x", 5, "{t line 1: bad argument}");
	check("pack: msg, the message after the answer's start", "send /hex 1 2 3 4\npack 9\nsend /hex msg", 5,
	      "[hex 01 02 03 04]{t line 3: message gone}");
	reset();
	msg(0, 'A', "00 01 02 03 04 05");
	msg(0, 'B', "0a 0b 0c 0d 0e 0f");
	argscript_start("t", "recv /drn/193\npack 0x80 msg:4 msg\npack 7 msg:2\nsend /drn/193\n"
			     "recv /drn/193 0\nrepeat 26\npack 1 2 3 4 5 6\nend\npack msg:1");
	run_tasks(5);
	expect("pack: msg, msg:N, the answer grows over it", out,
	       "[>A 80 04 05 00 01 02 03 04 05 07 02 03 04 05]{t line 9: message gone}");
	check("take: sum8 is not a field", "pack 1\ntake a sum8", 5, "{t line 2: bad argument}");

	/* loopback: what is sent comes back */
	reset();
	tty_loop = true;
	argscript_start("t", "send /dev/ttyS3 0xFF 1 0 0x20 0 0 sum8:1\nrecv /dev/ttyS3 50 7\necho $?\n"
			     "take a u8\ntake b u8 @6\necho $a $b\ntake c u8\necho [$c] $?");
	run_tasks(10);
	expect("tty: loopback", out, "[tty ff 01 00 20 00 00 21][echo 7][echo 255 33][echo [] -1]");
	verify("tty: closed after recv", tty_open_now == 0, "no handle left");

	/* a device that answers 7 bytes, 20 ms after the request, 2 ms apart: recv waits for all */
	reset();
	dev_reply(20, 2, "ff 01 00 59 12 34 a0");
	argscript_start("t", "send /dev/ttyS3 0xFF 1 0 0x51 0 0 sum8:1\nwhen\nrecv /dev/ttyS3 300 7\nset r $?\nwhen\n"
			     "echo $r\ntake p u16 @4\necho $p");
	run_tasks(400);
	expect("tty: a reply in pieces, N bytes", out, "[tty ff 01 00 51 00 00 52][@0][@32][echo 7][echo 4660]");
	snprintf(d, sizeof(d), "%u task calls, %d polls", script_calls, polls);
	verify("tty: no busy wait", script_calls < 16 && polls < 12, d);

	/* nothing comes: -1 after MS */
	reset();
	argscript_start("t", "recv /dev/ttyS3 100 4\nset r $?\nwhen\necho $r");
	run_tasks(200);
	expect("tty: timeout", out, "[@101][echo -1]");
	snprintf(d, sizeof(d), "%u task calls", script_calls);
	verify("tty: the timeout sleeps", script_calls < 6, d);

	/* a short reply: what came in MS */
	reset();
	dev_reply(10, 1, "06 07 08");
	argscript_start("t", "send /dev/ttyS3 1\nrecv /dev/ttyS3 50 7\nset r $?\nwhen\necho $r\ntake a u8 @2\n"
			     "echo $a\ntake b u8\necho [$b] $?");
	run_tasks(100);
	expect("tty: a short reply", out, "[tty 01][@51][echo 3][echo 8][echo [] -1]");

	/* without N: the first bytes that come */
	reset();
	dev_reply(5, 10, "41 42");
	argscript_start("t", "send /dev/ttyS3 0x3F\nrecv /dev/ttyS3 100\nset r $?\nwhen\necho $r\ntake w text\necho $w");
	run_tasks(100);
	expect("tty: without N, the first bytes", out, "[tty 3f][@5][echo 1][echo A]");

	/* MS 0: what is there now (drain stale bytes before a request), then nothing */
	reset();
	tty_bytes(0, "aa bb cc");
	argscript_start("t", "recv /dev/ttyS3 0 160\necho $?\nrecv /dev/ttyS3 0 160\necho $?");
	run_tasks(5);
	expect("tty: MS 0 drains", out, "[echo 3][echo -1]");

	check("recv: a node that does not open", "recv /dev/nodev 10\necho $?", 20, "[echo -1]");

	/* a port server driving a tty: the port is held, the tty read into the same buffer */
	reset();
	msg(0, 'A', "09 00 51 00 00");
	msg(50, 'B', "00");
	dev_reply(20, 1, "ff 01 00 59 12 34 a0");
	argscript_start("cam", "while 1\n    recv /drn/193\n    take type u8\n"
			       "    if $type == 9\n        take c1 u8\n        take c2 u8\n        take d1 u8\n"
			       "        take d2 u8\n        recv /dev/ttyS3 0 160\n"
			       "        send /dev/ttyS3 0xFF 1 $c1 $c2 $d1 $d2 sum8:1\n        recv /dev/ttyS3 300 7\n"
			       "        set n $?\n        send /drn/193 0x89 0 $n msg\n"
			       "    else\n        send /drn/193 0x80 0\n    end\nend");
	run_tasks(100);
	expect("tty: a port server with a device", out,
	       "[tty ff 01 00 51 00 00 52][>A 89 00 07 ff 01 00 59 12 34 a0][>B 80 00]");
	verify("tty: the port stays held", port_open && tty_open_now == 0, "port open, tty closed");

	/* the SPI node: one send = one transaction, recv its bytes (no poll: always ready) */
	check("spi: send, recv, take",
	      "send /dev/spi1 0x9F 0 0\nrecv /dev/spi1 10\necho $?\ntake a u8 @1\ntake b u16 @1\necho $a $b", 20,
	      "[spi 9f 00 00][echo 3][echo 255 65535]");
	reset();
	argscript_start("t", "recv /dev/spi1 20\nset r $?\nwhen\necho $r");
	run_tasks(50);
	snprintf(d, sizeof(d), "%u task calls", script_calls);
	expect("spi: nothing to read times out", out, "[@21][echo -1]");
	verify("spi: no spin without poll", script_calls < 30, d);
}

/* the examples of docs/argscript.md, as they are there (the nodes are this test's fakes) */
static void test_doc(void)
{
	check("doc: blink", "repeat 3\n    put led 1\n    wait 100\n    put led 0\n    wait 100\nend", 1000,
	      "[led 1][led 0][led 1][led 0][led 1][led 0]");
	check("doc: selftest (C)", "repeat 3\n    put led 1\n    wait 200\n    put led 0\n    wait 200\nend\n", 2000,
	      "[led 1][led 0][led 1][led 0][led 1][led 0]");
	check("doc: variables",
	      "set port ttyS1\nset baud 115200\n$port -b $baud           # runs: ttyS1 -b 115200\necho result was $?", 5,
	      "[ttyS1 -b 115200][echo result was 0]");
	check("doc: set",
	      "set i 0                  # i = 0\nset i $i + 1             # i = 1\n"
	      "set half 7 / 2           # 3: whole numbers\nset avg 7 / 2.0          # 3.5\n"
	      "set flags 0x80 | 3       # 131\nset msg pump on          # text: pump on\n"
	      "set e 5*2                # text: 5*2\necho $i $half $avg $flags $msg $e",
	      5, "[echo 1 3 3.5 131 pump on 5*2]");
	check("doc: conditions",
	      "set name \"\"\nset mode 2\nif $name == \"\"\n    echo no name yet\nend\n"
	      "if $mode in 1..3 and $name != admin\n    echo user mode $mode\nend",
	      5, "[echo no name yet][echo user mode 2]");
	check("doc: else if",
	      "set mode 2\nif $mode == 1\n    echo one\nelse if $mode == 2\n    echo two\nelse\n    echo other\nend", 5,
	      "[echo two]");
	check("doc: case",
	      "set key 0x0D\ncase $key\nof 0x0D 0x0A\n    echo enter\nof 0x1B\n    echo escape\nelse\n"
	      "    echo key $key\nend",
	      5, "[echo enter]");
	check("doc: while break",
	      "set n 0\nwhile $n < 10\n    set n $n + 1\n    if $n == 5\n        break\n    end\nend\n"
	      "echo stopped at $n       # prints: stopped at 5",
	      5, "[echo stopped at 5]");
	check("doc: goto retry",
	      "set tries 0\n:retry\nset tries $tries + 1\nmount ee0 /mnt/ee\nif $? < 0 and $tries < 3\n    wait 10\n    goto retry\n"
	      "end\necho tries $tries",
	      100, "[mount failed][mount failed][mount failed][echo tries 3]");
	check("doc: two scripts",
	      "run fast fast\nrun slow slow\nexit\n\n:fast\nwhile 1\n    put led 1\n    wait 100\nend\n\n:slow\n"
	      "while 1\n    put led 2\n    wait 250\nend",
	      260, "[led 1][led 2][led 1][led 1][led 2]");
	check("doc: monitor",
	      "while 1\n    get v pot\n    set pc $v * 30.3                # 0..3.3 V to 0..100 %\n    if $pc > 80\n"
	      "        put led 1\n    else\n        put led 0\n    end\n    write lcd $pc\\n\n    wait 200\nend",
	      500, "[led 0][led 0][led 0]");
	expect("doc: monitor writes", file_b, "15.15\n15.15\n15.15\n");
	check("doc: wait with a timeout",
	      "set t 0\nwhile $t < 50                   # 50 x 100 ms = 5 s\n    read s status\n"
	      "    if $s == ready\n        break\n    end\n    wait 100\n    set t $t + 1\nend\n"
	      "if $t >= 50\n    echo timeout\n    exit\nend\necho ready after $t",
	      5, "[echo ready after 0]");

	/* the server example, with two clients */
	reset();
	msg(0, 'A', "00");
	msg(0, 'A', "02 01");
	msg(0, 'B', "03 01");
	argscript_start("srv", "set port /drn/193\nwhile 1\n    recv $port\n    take type u8\n    case $type\n    of 0x00\n"
			       "        send $port 0x80 str8:am.atg.pelco u16:0x0100 u8:1 str8:Camera\n    of 0x02\n"
			       "        take dir u8\n        if $dir in 0..2\n            zoom $dir\n"
			       "            send $port 0x82 $?\n        else\n            send $port 0xFF $type 3\n"
			       "        end\n    else\n        send $port 0xFF $type 1\n    end\nend");
	run_tasks(5);
	expect("doc: server", out,
	       "[>A 80 0c 61 6d 2e 61 74 67 2e 70 65 6c 63 6f 01 00 01 06 43 61 6d 65 72 61][zoom 1][>A 82 00]"
	       "[>B ff 03 01]");
}

int main(void)
{
	test_bugs();
	test_tester();
	test_syntax();
	test_files();
	test_jumps();
	test_budget();
	test_port();
	test_stream();
	test_doc();

	/* the long run tasks left over from the last tests must not leak */
	reset();

	printf(failed ? "%d FAILED\n" : "all passed\n", failed);

	return failed != 0;
}
