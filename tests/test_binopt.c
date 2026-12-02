/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * /bin and /opt (owner rule 2026-12-02: everything in /bin is LETS's own code, every other
 * program is /opt/NAME): a bare name registers in /bin, "/opt/NAME" in /opt; `ls /bin` and
 * `ls /opt` show that split; a command line runs an /opt program by its plain name (as rc files
 * and scripts write them) and by its path. /dev/null is LETS's (vfs_initialize()). `rc FILE`
 * (opt/rc.c): a file's lines run, '#' and empty ones skipped, a missing file -1 and nothing else.
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../opt/rc.h"

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

LETS_STORAGE(0, 40, 0, 0, 0, 8192);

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

static int runs_app, runs_lets;

static int app(void *args, int argc, char *argv[])
{
	(void)args, (void)argv;
	runs_app += argc;
	return 7;
}

static int lets_cmd(void *args, int argc, char *argv[])
{
	(void)args, (void)argc, (void)argv;
	runs_lets++;
	return 0;
}

static char out[512];

static void text(const char *path)
{
	int fd = open(path, O_RDONLY, 0), n = 0, r;

	out[0] = 0;
	while (fd >= 0 && n < (int)sizeof(out) - 1 && (r = read(fd, out + n, sizeof(out) - 1u - (unsigned)n)) > 0)
		n += r;
	if (fd >= 0)
		close(fd);
	out[n] = 0;
}

static void put(const char *path, const char *s)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0);

	CHECK(fd >= 0 && write(fd, (void *)s, (unsigned)strlen(s)) == (int)strlen(s));
	if (fd >= 0)
		close(fd);
}

/* a directory's names into out, a blank between */
static void dir_words(const char *path)
{
	DIR *d = opendir(path);
	struct dirent *e;
	size_t n = 0;

	out[0] = 0;
	while (d != NULL && (e = readdir(d)) != NULL && n + strlen(e->d_name) + 2u < sizeof(out))
		n += (size_t)sprintf(out + n, "%s ", e->d_name);
	if (d != NULL)
		closedir(d);
}

/* @word is a whole word of out */
static int word(const char *w)
{
	size_t n = strlen(w);

	for (const char *p = out; (p = strstr(p, w)) != NULL; p++)
		if ((p == out || p[-1] == ' ' || p[-1] == '\n' || p[-1] == '\t') &&
		    (p[n] == 0 || p[n] == ' ' || p[n] == '\n' || p[n] == '\t'))
			return 1;
	return 0;
}

/* a file of rc lines longer than RAM files hold: a node read from its handle's position */
static char rc_text[400];

static int rc_read(void *args, void *buf, unsigned int n)
{
	unsigned int *at = vfs_position();
	unsigned int left = (unsigned int)strlen(rc_text) - *at;

	(void)args;
	n = n < left ? n : left;
	memcpy(buf, rc_text + *at, n);
	*at += n;
	return (int)n;
}

static const vfs_handler_t rc_node = {.read_handler = rc_read};

int main(void)
{
	char b[8];
	int fd;

	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();

	/* /dev/null: LETS's own */
	fd = open("/dev/null", O_RDWR, 0);
	CHECK(fd >= 0 && write(fd, "abc", 3) == 3 && read(fd, b, sizeof(b)) == 0);
	if (fd >= 0)
		close(fd);
	CHECK(system("echo gone > /dev/null") == 0);

	/* a LETS command (bare name: /bin), a program from outside LETS (/opt) */
	CHECK(vfs_register_app("rc", rc_command) == 0 && vfs_register_app("lcmd", lets_cmd) == 0);
	CHECK(vfs_register_app("/opt/app1", app) == 0);
	/* what `ls DIR` lists: its entries (a RAM file in /tmp is too small for `ls /bin > FILE`) */
	dir_words("/bin");
	CHECK(word("ls") && word("rc") && word("lcmd") && !word("app1") && !word("null"));
	dir_words("/opt");
	CHECK(word("app1") && !word("rc") && !word("lcmd") && !word("ls"));
	dir_words("/dev");
	CHECK(word("null") && !word("app1") && !word("rc"));
	CHECK(system("ls /opt") == 1 && system("ls /bin > /dev/null") > 20);

	/* by its plain name (rc files, scripts) and by its path */
	CHECK(system("app1 a b") == 7 && runs_app == 3);
	CHECK(system("/opt/app1") == 7 && runs_app == 4);
	CHECK(system("lcmd") == 0 && system("/bin/lcmd") == 0 && runs_lets == 2);
	CHECK(system("/bin/app1") == -1 && runs_app == 4);   /* not a LETS command */
	CHECK(system("nothing-here") == -1);

	/* rc FILE: its lines, '#' and empty lines skipped; an /opt program by its plain name */
	put("/tmp/rc1", "# a comment\n\napp1 x\nlcmd\r\necho done > /tmp/rcout");
	runs_app = runs_lets = 0;
	CHECK(system("rc /tmp/rc1") == 3 && runs_app == 2 && runs_lets == 1);
	text("/tmp/rcout");
	CHECK(strcmp(out, "done\n") == 0);
	/* a missing file: -1, nothing run (an rc line `rc /cfg/passwd` and the rc goes on) */
	CHECK(system("rc /tmp/none") == -1 && system("rc") == -1 && system("rc a b") == -1);

	/* a line over RC_LINE_MAX - 1: not run cut (its rest would be a command), the next one runs */
	strcpy(rc_text, "app1 ");
	memset(rc_text + 5, 'x', 200);
	strcpy(rc_text + 205, " ; lcmd\napp1 y\n");
	CHECK(vfs_node_create("rclong", false, NULL, &rc_node) >= 0);
	runs_app = runs_lets = 0;
	CHECK(system("rc /dev/rclong") == 1 && runs_app == 2 && runs_lets == 0);

	fprintf(stderr, "bin/opt: %d checks, %d failed\n", checks, fails);
	return fails ? 1 : 0;
}
