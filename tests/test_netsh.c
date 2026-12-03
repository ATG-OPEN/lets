/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The shell behind a network port, as drn-programs' netsh drives it (tests of the board findings
 * 2026-12-02 on a PIC24 SCU-IO): a link shell (`shell < /dev/sh > /dev/sh`) on a node that works
 * as netsh's /dev/sh250 - input in payloads, a new party marked with vfs_peer_new() when its
 * first bytes are read, output into a 256-byte buffer that takes only what fits (a write may
 * return 0: the DRN "full way") and that a port task drains while the way is open.
 *
 * Every board finding has its stage: a line over 127 characters refused whole; top -d stopped by
 * q / Q / Ctrl-C with a clean line, by a whole line, by `logout` and by a new party (the session's
 * end), also with the buffer full; the shell's password the built-in default (no `passwd`).
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../argscript/argscript.h"
#include "../include/lets-app.h"

#include <sys/ioctl.h>

#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LETS_STORAGE(0, 32, 0, 0, 0, 8192);

static int fails, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			fails++;                                                     \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static uint64_t fake_us = 1000000u;

static uint64_t fake_clock(void)
{
	return fake_us += 50u;
}

/* ---- the netsh model ---- */

#define WAY_ROOM 256u /* netsh's NETSH_OUT */

static char in_b[1024], out_b[32768], way[WAY_ROOM];
static unsigned in_n, out_n, way_n;
static int peer_next, way_open = 1;

static int sh_hup; /* netsh ended: its node says EIO (a hang-up) */

static int sh_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (sh_hup) {
		errno = EIO;
		return -1;
	}
	if (in_n == 0)
		return 0;
	if (peer_next) {
		peer_next = 0;
		vfs_peer_new(); /* netsh: the new party's first bytes */
	}
	n = (n < in_n) ? n : in_n;
	memcpy(buf, in_b, n);
	memmove(in_b, in_b + n, in_n - n);
	in_n -= n;
	return (int)n;
}

/* what fits, maybe 0 */
static int sh_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (n > WAY_ROOM - way_n)
		n = WAY_ROOM - way_n;
	memcpy(way + way_n, buf, n);
	way_n += n;
	return (int)n;
}

static const vfs_handler_t sh = {.read_handler = sh_read, .write_handler = sh_write};

/* the port: 128 B a call to the party while the way is open */
static int port_task(void *arg, uint64_t now)
{
	(void)arg, (void)now;
	if (way_open && way_n > 0) {
		unsigned k = way_n < 128u ? way_n : 128u;

		if (k > sizeof(out_b) - 1u - out_n)
			k = sizeof(out_b) - 1u - out_n;
		memcpy(out_b + out_n, way, k);
		out_n += k;
		out_b[out_n] = 0;
		memmove(way, way + k, way_n - k);
		way_n -= k;
	}
	return 5;
}

static void feed(const char *s)
{
	unsigned n = (unsigned)strlen(s);

	memcpy(in_b + in_n, s, n);
	in_n += n;
}

static void feed_n(const char *s, unsigned n)
{
	memcpy(in_b + in_n, s, n);
	in_n += n;
}

static void clear(void)
{
	out_n = 0;
	out_b[0] = 0;
}

static int count(const char *what)
{
	int k = 0;

	for (const char *p = out_b; (p = strstr(p, what)) != NULL; p++)
		k++;
	return k;
}

static int ends(const char *what)
{
	size_t n = strlen(what);

	return out_n >= n && memcmp(out_b + out_n - n, what, n) == 0;
}

static int running(const char *name)
{
	for (unsigned i = 0; i < task_table_max; i++)
		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, name) == 0)
			return 1;
	return 0;
}

/* ---- an app port of the router (/drn/196 with its /drn/.196): one owner at a time ---- */

static int port_holders, port_closes;

static int port_open(void *args, int flags)
{
	(void)args, (void)flags;
	if (port_holders > 0)
		return -1; /* busy: one owner */
	port_holders++;
	return 0;
}

static int port_close(void *args)
{
	(void)args;
	port_holders--;
	port_closes++;
	return 0;
}

static int port_read(void *args, void *buf, unsigned int n)
{
	(void)args, (void)buf, (void)n;
	return 0; /* nothing yet */
}

static int port_write(void *args, void *buf, unsigned int n)
{
	(void)args, (void)buf;
	return (int)n;
}

static const vfs_handler_t app_port = {.open_handler = port_open, .close_handler = port_close,
				       .read_handler = port_read, .write_handler = port_write};
static const vfs_handler_t app_dot = {.read_handler = port_read, .write_handler = port_write};

static int fds_used(void)
{
	int k = 0;

	for (unsigned i = 0; i < vfs_fds_max; i++)
		k += vfs_fds[i].holders > 0;
	return k;
}

/* ---- a C program as tty-link, netsh, io: main() opens its DRN port and gives it to its task ---- */

static int cprog_port = -1, cprog_dot = -1, cprog_ends;

/* its state (as io's `running`): set while it runs, cleared by its end function */
typedef struct {
	char *more; /* a block main() allocated for the task too (lets_give()) */
	char buf[100];
} cprog_t;
static cprog_t *cprog;

static int cprog_step(void *ctx)
{
	(void)ctx;
	return 50;
}

/* once, when its task ends or is killed: a second start works then */
static void cprog_end(void *ctx)
{
	if (cprog == ctx)
		cprog = NULL;
	cprog_ends++;
}

/* cprog [-n]: -n does not give the port (it stays the typing session's) */
static int cprog_main(void *args, int argc, char *argv[])
{
	(void)args;
	if (cprog != NULL) {
		printf("cprog: running\n");
		return -1;
	}
	cprog_dot = open("/drn/.196", O_RDWR, 0);
	cprog_port = open("/drn/196", O_RDWR, 0);
	if (cprog_port < 0 || cprog_dot < 0) {
		printf("cprog: busy\n");
		close(cprog_port);
		close(cprog_dot);
		return -1;
	}
	cprog_t *c = malloc(sizeof(*c));
	char *more = malloc(64);
	int pid = (c && more) ? lets_spawn_end("cprog", cprog_step, cprog_end, c) : -1;
	if (pid < 0) {
		free(c);
		free(more);
		close(cprog_port);
		close(cprog_dot);
		return -1;
	}
	c->more = more;
	CHECK(lets_give(more, pid) == 0 && lets_give(more, 99) == -1);
	cprog = c;
	if (argc == 1) {
		ioctl(cprog_port, LETS_IOC_GIVE, pid);
		ioctl(cprog_dot, LETS_IOC_GIVE, pid);
	}
	printf("cprog %d\n", pid);
	return 0;
}

/* the session: the shell task whose input is /dev/sh */
static int session_slot(void)
{
	for (unsigned i = 0; i < task_table_max; i++) {
		vfs_node_t *n = vfs_fd_node(task_table[i].streams.in);

		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, "shell") == 0 &&
		    n != NULL && strcmp(n->name, "sh") == 0)
			return (int)i;
	}
	return -1;
}

/* ---- the stages ---- */

static int stage;
static uint64_t t0;
static size_t heap0;
static char line[300];

#define LATER(ms) \
	do { \
		stage++; \
		return (ms); \
	} while (0)

static int checks_task(void *arg, uint64_t now)
{
	(void)arg, (void)now;
	switch (stage) {
	case 0:
		CHECK(vfs_node_create("sh", true, NULL, &sh) >= 0);
		CHECK(system("shell < /dev/sh > /dev/sh") == 0);
		task_create("port", port_task, NULL);
		/* no `passwd`: the built-in default */
		feed("123456\n");
		LATER(100);
	case 1:
		CHECK(strcmp(out_b, "/$ ") == 0);
		/* 4: a line over 127 characters is refused whole; the line after it runs */
		clear();
		strcpy(line, "echo ");
		memset(line + 5, 'A', 195);
		strcpy(line + 200, "\necho ok1\n");
		feed(line);
		LATER(200);
	case 2:
		CHECK(count("line too long\n") == 1 && strchr(out_b, 'A') == NULL);
		CHECK(strstr(out_b, "ok1\n") != NULL);
		/* 127 characters run; 128 do not */
		clear();
		strcpy(line, "echo ");
		memset(line + 5, 'B', 122);
		strcpy(line + 127, "\n");
		feed(line);
		strcpy(line, "echo ");
		memset(line + 5, 'C', 123);
		strcpy(line + 128, "\necho ok2\n");
		feed(line);
		LATER(200);
	case 3:
		CHECK(count("BBBBBBBBBB") >= 1 && strchr(out_b, 'C') == NULL);
		CHECK(count("line too long\n") == 1 && strstr(out_b, "ok2\n") != NULL && ends("$ "));
		/* the same in pieces, and one with no end at all (the input stops) */
		clear();
		memset(line, 'D', 100);
		feed_n(line, 100);
		LATER(30);
	case 4:
		feed_n(line, 100);
		LATER(30);
	case 5:
		feed("DDD\necho ok3\n");
		LATER(100);
	case 6:
		CHECK(count("line too long\n") == 1 && strchr(out_b, 'D') == NULL && strstr(out_b, "ok3\n"));
		clear();
		memset(line, 'E', 200);
		feed_n(line, 200);
		LATER(300);
	case 7:
		CHECK(strcmp(out_b, "line too long\n/$ ") == 0);

		/* 3: top -d stopped by Q alone on its line, a clean line before the prompt */
		heap0 = alloc_free_size();
		clear();
		feed("top -d 1\n");
		LATER(1500);
	case 8:
		CHECK(running("top") && count("\x1b[J") >= 1);
		feed("Q\n");
		LATER(100);
	case 9:
		CHECK(!running("top") && ends("\n/$ ") && alloc_free_size() == heap0);
		/* by Ctrl-C */
		feed("top -d 1\n");
		LATER(1200);
	case 10:
		CHECK(running("top"));
		clear();
		feed("\x03");
		LATER(100);
	case 11:
		CHECK(!running("top") && ends("\n/$ "));
		/* by any whole line, which runs after it (drn-sh's blank line of a new session) */
		feed("top -d 1\n");
		LATER(1200);
	case 12:
		clear();
		feed("echo back\n");
		LATER(100);
	case 13:
		CHECK(!running("top") && strstr(out_b, "back\n") && ends("$ "));
		/* the session ends: `logout` stops it and locks the shell */
		feed("top -d 1\n");
		LATER(1200);
	case 14:
		feed("logout\n");
		LATER(100);
	case 15:
		CHECK(!running("top"));
		clear();
		feed("echo locked\n");
		LATER(2500);
	case 16:
		CHECK(strstr(out_b, "Password:\n") && !strstr(out_b, "locked\n"));
		feed("123456\n");
		LATER(100);
	case 17:
		/* a new party (netsh: another sender, or 10 min idle) while top runs: it stops, the old
		   party's bytes go, the new one's line is its password, no more top output */
		feed("top -d 1\n");
		LATER(1200);
	case 18:
		way_open = 0; /* the old party went away: the way fills */
		feed("x"); /* the old party's half line */
		LATER(2000);
	case 19:
		CHECK(running("top"));
		way_open = 1;
		LATER(200);
	case 20:
		clear();
		peer_next = 1;
		feed("123456\necho new\n");
		LATER(300);
	case 21:
		CHECK(!running("top") && strstr(out_b, "new\n") != NULL && strstr(out_b, "Password:") == NULL);
		t0 = (uint64_t)count("\x1b[J");
		LATER(2500);
	case 22:
		CHECK((uint64_t)count("\x1b[J") == t0 && alloc_free_size() == heap0);
		/* a new party with a wrong word: locked, top gone */
		feed("top -d 1\n");
		LATER(1200);
	case 23:
		clear();
		peer_next = 1;
		feed("guess\necho no\n");
		LATER(300);
	case 24:
		CHECK(!running("top") && strstr(out_b, "Password:\n") && !strstr(out_b, "no\n"));
		LATER(2500);
	case 25:
		feed("123456\n");
		LATER(100);
	case 26:
		/* the way full, the shell's buffer full of a waiting party's lines: Ctrl-C still stops it */
		feed("top -d 1\n");
		LATER(1200);
	case 27:
		way_open = 0;
		LATER(1500);
	case 28:
		for (int i = 0; i < 40; i++)
			feed("abcdefghi");
		feed("\x03");
		LATER(700);
	case 29:
		CHECK(!running("top"));
		way_open = 1;
		clear();
		feed("\necho alive\n");
		LATER(300);
	case 30:
		CHECK(strstr(out_b, "alive\n") != NULL && ends("$ "));
		CHECK(alloc_free_size() == heap0);
		/* 5: the way full when the prompt is due: it comes once the way takes it (it was lost,
		   and drn-sh waited for it for ever) */
		way_open = 0;
		memset(way, '.', WAY_ROOM);
		way_n = WAY_ROOM;
		clear();
		feed("cd /\n");
		LATER(300);
	case 31:
		CHECK(out_n == 0);
		way_open = 1;
		LATER(300);
	case 32:
		CHECK(ends("/$ "));

		/* 6: a script serving a port, killed: its handle closed (the task's own), the port free
		   for the next owner, no handle left */
		CHECK(mkdir("/drn", 0) == 0);
		CHECK(vfs_node_create("/drn/196", false, NULL, &app_port) >= 0 &&
		      vfs_node_create("/drn/.196", false, NULL, &app_dot) >= 0);
		t0 = (uint64_t)fds_used();
		CHECK(argscript_start("srv", "recv /drn/196\necho got") == 0);
		LATER(300);
	case 33:
		CHECK(running("srv") && port_holders == 1 && fds_used() == (int)t0 + 1);
		CHECK(system("kill srv") == 0);
		LATER(100);
	case 34:
		CHECK(!running("srv") && port_holders == 0 && port_closes == 1 && fds_used() == (int)t0);
		CHECK(argscript_start("srv2", "recv /drn/196 50\nrecv /drn/196 50") == 0);
		LATER(300);
	case 35:
		/* the next owner got it, and its normal end closes it once */
		CHECK(!running("srv2") && port_holders == 0 && port_closes == 2 && fds_used() == (int)t0);

		/* 7: `as FILE` typed: its output on the session, the prompt after it; `as FILE &` at once */
		{
			int fd = open("/tmp/s1", O_WRONLY | O_CREAT | O_TRUNC, 0);

			CHECK(fd >= 0 && write(fd, "echo one\nwait 300\necho two\n", 28) == 28);
			close(fd);
			fd = open("/tmp/s2", O_WRONLY | O_CREAT | O_TRUNC, 0);
			CHECK(fd >= 0 && write(fd, "while 1\nwait 100\nend\n", 22) == 22);
			close(fd);
		}
		clear();
		feed("as /tmp/s1\n");
		LATER(150);
	case 36:
		CHECK(strstr(out_b, "one\n") && !ends("$ ") && running("s1"));
		LATER(400);
	case 37:
		CHECK(!running("s1") && strstr(out_b, "one\ntwo\n/$ ") != NULL);
		clear();
		feed("as /tmp/s1 &\n");
		LATER(150);
	case 38:
		CHECK(strstr(out_b, "/$ ") != NULL && running("s1"));
		LATER(400);
	case 39:
		CHECK(!running("s1") && strstr(out_b, "two\n") != NULL);
		/* a script that never ends: Ctrl-C stops it */
		clear();
		feed("as /tmp/s2\n");
		LATER(300);
	case 40:
		CHECK(running("s2") && !ends("$ "));
		feed("\x03");
		LATER(100);
	case 41:
		CHECK(!running("s2") && ends("/$ "));
		/* `&` of any command; a word ending in '&' is not it */
		clear();
		feed("echo a& ; echo b &\n");
		LATER(100);
	case 42:
		CHECK(strstr(out_b, "a&\nb\n/$ ") != NULL);
		/* 8: `shell` typed on the session: no second, resident shell on its input */
		clear();
		t0 = (uint64_t)task_count();
		feed("shell\nshell < /dev/sh > /dev/sh\n");
		LATER(200);
	case 43:
		CHECK(count("shell: this input has its shell") == 2 && (uint64_t)task_count() == t0);
		/* 9: ls /dev with many nodes through the full way: each name once */
		for (int i = 0; i < 20; i++) {
			char name[16];

			snprintf(name, sizeof(name), "node%02d", i);
			CHECK(vfs_node_create(name, false, NULL, &app_dot) >= 0);
		}
		clear();
		feed("ls /dev\nls -l /dev\n");
		LATER(1500);
	case 44:
		CHECK(count("node07") == 2 && count("null") == 2 && ends("$ "));
		/* a second node of a name is refused (a bare name finds only the first; ls showed both) */
		CHECK(vfs_node_create("node07", false, NULL, &app_dot) < 0 && vfs_node_create("null", false, NULL, &sh) < 0);
		clear();
		feed("ls /dev\n");
		LATER(500);
	case 45:
		CHECK(count("node07") == 1 && count("null") == 1);
		/* `as` with nothing: its usage; a script's error names the script, not "-as" */
		{
			int fd = open("/tmp/bad", O_WRONLY | O_CREAT | O_TRUNC, 0);

			CHECK(fd >= 0 && write(fd, "echo x\nend\n", 11) == 11);
			close(fd);
		}
		clear();
		feed("as\nas /tmp/bad\n");
		LATER(300);
	case 46:
		CHECK(strstr(out_b, "usage: as FILE") != NULL && strstr(out_b, "bad line 2: end without block\n") != NULL);
		CHECK(strstr(out_b, "-as") == NULL && ends("$ "));
		/* 10: kill semantics (owner 2026-12-03): a C program started on the session owns its port
		   (given by main()); the session's kill leaves it, the program's kill frees it */
		vfs_register_app("cprog", cprog_main);
		t0 = (uint64_t)fds_used();
		CHECK(port_holders == 0);
		clear();
		feed("cprog\n");
		LATER(200);
	case 47:
		CHECK(running("cprog") && port_holders == 1 && strstr(out_b, "cprog ") != NULL);
		/* the session ends (killed): the console is not its, the sh streams go, the port stays */
		CHECK(session_slot() >= 0 && kill(session_slot(), 9) == 0 && session_slot() < 0);
		CHECK(running("cprog") && port_holders == 1);
		/* a new session: password, the program killed, started again on the free port */
		CHECK(system("shell < /dev/sh > /dev/sh") == 0 && session_slot() >= 0);
		peer_next = 1;
		clear();
		feed("123456\nkill cprog\n");
		LATER(300);
	case 48:
		CHECK(!running("cprog") && port_holders == 0);
		clear();
		feed("cprog\n");
		LATER(200);
	case 49:
		CHECK(running("cprog") && port_holders == 1 && strstr(out_b, "busy") == NULL);
		/* logout and in again: the program keeps running, killed after that */
		clear();
		feed("logout\n");
		LATER(200);
	case 50:
		feed("123456\nkill cprog\necho done\n");
		LATER(2500);
	case 51:
		CHECK(strstr(out_b, "done\n") != NULL && !running("cprog") && port_holders == 0);
		/* not given (-n): the port is the session's and goes with the session's kill */
		clear();
		feed("cprog -n\n");
		LATER(200);
	case 52:
		CHECK(running("cprog") && port_holders == 1);
		CHECK(kill(session_slot(), 9) == 0 && port_holders == 0 && running("cprog"));
		CHECK(system("kill cprog") == 0 && !running("cprog"));
		CHECK(fds_used() == (int)t0 - 2); /* the killed session's two sh streams */
		/* 11: kill and start again (owner 2026-12-03): the state, the memory and the port follow
		   the task; its end function once each time; the heap the same after every kill */
		t0 = (uint64_t)alloc_free_size();
		{
			int ends0 = cprog_ends;

			for (int i = 0; i < 20; i++) {
				CHECK(system("cprog") == 0 && running("cprog") && cprog != NULL);
				CHECK(system("cprog") != 0); /* running: refused */
				CHECK(alloc_free_size() < (size_t)t0);
				CHECK(system("kill cprog") == 0 && !running("cprog") && cprog == NULL);
				CHECK(port_holders == 0 && alloc_free_size() == (size_t)t0);
			}
			CHECK(cprog_ends == ends0 + 20);
			fprintf(stderr, "  INFO: cprog killed and started 20 times: heap free %u B after each kill\n",
				(unsigned)t0);
		}
		/* 12: a hang-up: the program behind the session's node ended (netsh killed): its reads say
		   EIO, the session ends, its streams and memory go */
		heap0 = alloc_free_size();
		t0 = (uint64_t)fds_used();
		CHECK(system("shell < /dev/sh > /dev/sh") == 0 && session_slot() >= 0);
		CHECK(fds_used() == (int)t0 + 2);
		sh_hup = 1;
		LATER(100);
	case 53:
		CHECK(session_slot() < 0 && fds_used() == (int)t0 && alloc_free_size() == heap0);
		sh_hup = 0;
		fprintf(stderr, "netsh: %d checks, %d failed\n", checks, fails);
		exit(fails ? 1 : 0);
	}
	return 100;
}

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	vfs_register_app("as", argscript_execute);
	vfs_interpreter_set(argscript_execute);
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
