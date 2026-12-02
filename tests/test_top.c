/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * `top -d S [-n N]` (bin/top.c): full screen, a round every S s, in a task that sleeps between
 * rounds, on a LINK shell (as netsh: its input is no terminal). Ctrl-C as a 0x03 byte in the
 * link's input stops it and the bytes after it are lines for later; `q` alone on its line stops it
 * too; -n N ends by itself after N rounds; the heap is the same after as before.
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"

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

/* the link: input bytes queued by the test, output kept */
static char in_b[256], out_b[16384];
static unsigned in_n, out_n;

static int lin_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	n = (n < in_n) ? n : in_n;
	memcpy(buf, in_b, n);
	memmove(in_b, in_b + n, in_n - n);
	in_n -= n;
	return (int)n;
}

static int lout_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (n > sizeof(out_b) - 1u - out_n)
		n = sizeof(out_b) - 1u - out_n;
	memcpy(out_b + out_n, buf, n);
	out_n += n;
	out_b[out_n] = 0;
	return (int)n;
}

static const vfs_handler_t lin = {.read_handler = lin_read};
static const vfs_handler_t lout = {.write_handler = lout_write};

static void feed(const char *s, unsigned n)
{
	memcpy(in_b + in_n, s, n);
	in_n += n;
}

static int count(const char *what)
{
	int k = 0;

	for (const char *p = out_b; (p = strstr(p, what)) != NULL; p++)
		k++;
	return k;
}

static int top_running(void)
{
	for (unsigned i = 0; i < task_table_max; i++)
		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, "top") == 0)
			return 1;
	return 0;
}

static int stage;
static uint64_t t0;
static size_t heap0;

static int checks_task(void *arg, uint64_t now)
{
	(void)arg, (void)now;
	switch (stage) {
	case 0:
		CHECK(vfs_node_create("lin", false, NULL, &lin) >= 0 && vfs_node_create("lout", false, NULL, &lout) >= 0);
		CHECK(system("shell < /dev/lin > /dev/lout") == 0);
		CHECK(system("top -d 0") == -1 && system("top -d 61") == -1 && system("top -x 1") == -1 &&
		      system("top -d") == -1);
		heap0 = alloc_free_size();
		feed("123456\ntop -d 1\n", 16); /* the default shell password first (never off) */
		t0 = fake_us;
		stage = 1;
		return 100;
	case 1:
		if (fake_us - t0 < 3500000u)
			return 100;
		/* ~4 rounds in 3.5 s, the screen cleared once, every round from home and to the end */
		CHECK(top_running());
		CHECK(count("\x1b[H\x1b[2J") == 1 && count("\x1b[J") >= 3 && count("\x1b[J") <= 5);
		CHECK(count(" ID NAME            STATE") >= 3 && count("largest block") >= 3 && strstr(out_b, "\x1b[K\n"));
		CHECK(strstr(out_b, "\r\n") == NULL); /* a link: "\n" only */
		/* Ctrl-C in a payload, a line after it in the same payload */
		out_n = 0;
		out_b[0] = 0;
		feed("\x03" "echo after\n", 12);
		stage = 2;
		return 200;
	case 2:
		CHECK(!top_running());
		CHECK(strstr(out_b, "after\n") != NULL);
		CHECK(alloc_free_size() == heap0);
		/* -n 3: three rounds, then the end by itself (the prompt follows) */
		out_n = 0;
		out_b[0] = 0;
		feed("top -d 1 -n 3\n", 14);
		t0 = fake_us;
		stage = 3;
		return 100;
	case 3:
		if (top_running() && fake_us - t0 < 10000000u)
			return 100;
		CHECK(!top_running() && fake_us - t0 > 1900000u && fake_us - t0 < 3500000u);
		CHECK(count("\x1b[J") == 3 && count(" ID NAME ") == 3);
		CHECK(alloc_free_size() == heap0);
		/* q alone on its line */
		feed("top -d 2\n", 9);
		t0 = fake_us;
		stage = 4;
		return 500;
	case 4:
		CHECK(top_running());
		out_n = 0;
		feed("q\necho q-ok\n", 12);
		stage = 5;
		return 300;
	default:
		CHECK(!top_running() && strstr(out_b, "q-ok\n") != NULL);
		CHECK(alloc_free_size() == heap0);
		fprintf(stderr, "top: %d checks, %d failed\n", checks, fails);
		exit(fails ? 1 : 0);
	}
}

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
