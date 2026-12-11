/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * See top.h. The lines are the kernel's (/proc: stat, meminfo, then one file per task), read
 * one at a time and written as lines.h does: a packet port takes only so many packets (one per
 * line) before its queue is full and a write returns 0; then the line is written again a little
 * later, so no line is lost however many tasks there are. It all happens in a task of its own,
 * which shows among the others; the shell waits for it, so the prompt comes after the last line.
 */

#include "top.h"
#include "shell.h"
#include "../kernel/alloc.h"
#include "../kernel/task.h"
#include <lets/lines.h>

#include <unistd.h>

#include <fcntl.h>
#include <sys/stat.h>

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#define TOP_HEADER " ID NAME            STATE   RAM    LAST     MAX  PERIOD   CPU\n"
#define TOP_IDS	   100u /* /proc/0 .. /proc/99: the task slots there can be */

typedef struct {
	lines_t lines;
	uint8_t step; /* 0 stat, 1 meminfo, 2 the header, 3 + k task slot k */
} top_t;

/* "/proc/N" into @p buf (8 bytes or more), N < 100, by hand: snprintf() is slow on a small MCU
   (a PIC24: ~10 ms a number), and top and kill try every slot in one call: through netsh that was
   over a second and the watchdog reset the board */
char *top_proc_path(char *buf, unsigned int k)
{
	char *p = buf + 6;

	strcpy(buf, "/proc/");
	if (k >= 10u) {
		*p++ = (char)('0' + k / 10u % 10u);
	}
	*p++ = (char)('0' + k % 10u);
	*p = '\0';

	return buf;
}

/* line @p i of `top` but the header (0 stat, 1 meminfo, 2 + k slot k): its length, 0 or -1 */
static int top_line(unsigned int i, char *piece, unsigned int max)
{
	char path[16];

	if (i < 2u) {
		strcpy(path, (i == 0u) ? "/proc/stat" : "/proc/meminfo");
	} else {
		top_proc_path(path, i - 2u);
	}

	int fd = open(path, O_RDONLY, 0);
	int n = (fd < 0) ? 0 : read(fd, piece, max);

	close(fd);

	return (i - 2u >= TOP_IDS && i >= 2u) ? -1 : n;
}

static unsigned int top_next(lines_t *l, char *piece, unsigned int max)
{
	top_t *s = (top_t *)l;

	for (int n = 0; n >= 0; s->step++) {
		if (s->step == 2u) {
			s->step++;
			strcpy(piece, TOP_HEADER);
			return sizeof(TOP_HEADER) - 1u;
		}

		n = top_line(s->step - ((s->step > 2u) ? 1u : 0u), piece, max);

		if (n > 0) {
			s->step++;
			piece[n - 1] = '\n'; /* a line cut short ends too */
			return (unsigned int)n;
		}
	}

	return 0;
}

/* ---- top -d S [-n N]: full screen, again every S s (as Linux top) ---- */

#define TOP_PIECE 96u

typedef struct {
	char piece[TOP_PIECE];
	uint8_t length, at;
	uint8_t step;	   /* 0 home, 1 stat, 2 meminfo, 3 largest block, 4 header, 5 + k slot k, end */
	bool cleared;	   /* the screen was cleared (the first round) */
	uint16_t rounds;   /* rounds drawn */
	uint16_t n;	   /* -n: rounds, then the end; 0 forever */
	uint16_t delay_ms; /* -d */
} top_full_t;

/* a line with what is left of the screen's old line cleared ("\x1b[K"), "\r\n" on a terminal */
static unsigned int top_eol(char *piece, unsigned int n)
{
	if (n > 0 && piece[n - 1] == '\n')
		n--;
	strcpy(piece + n, isatty(1) ? "\x1b[K\r\n" : "\x1b[K\n");
	return n + (isatty(1) ? 5u : 4u);
}

/* the round's next piece: its length, 0 at the round's end */
static unsigned int top_full_next(top_full_t *s)
{
	char *p = s->piece;
	const unsigned int room = TOP_PIECE - 6u; /* for top_eol() */

	while (s->step < 5u + TOP_IDS + 1u) {
		uint8_t step = s->step++;
		int n;

		switch (step) {
		case 0:
			strcpy(p, s->cleared ? "\x1b[H" : "\x1b[H\x1b[2J");
			s->cleared = true;
			return (unsigned int)strlen(p);
		case 1:
		case 2:
			n = top_line(step - 1u, p, room);
			if (n > 0)
				return top_eol(p, (unsigned int)n);
			break;
		case 3: {
			size_t used, largest;
			unsigned int blocks;

			alloc_stats(&used, &blocks, &largest);
			n = snprintf(p, room, "heap free %u B, largest block %u B, %u blocks; every %u s, q to quit",
				     (unsigned)(alloc_heap_size() - used), (unsigned)largest, blocks,
				     (unsigned)(s->delay_ms / 1000u));
			return top_eol(p, (unsigned int)n);
		}
		case 4:
			strcpy(p, TOP_HEADER);
			return top_eol(p, sizeof(TOP_HEADER) - 1u);
		default:
			if (step == 5u + TOP_IDS) {
				strcpy(p, "\x1b[J"); /* what an older, longer screen had below */
				return 3u;
			}
			n = top_line(2u + (step - 5u), p, room);
			if (n > 0)
				return top_eol(p, (unsigned int)n);
			break;
		}
	}
	return 0;
}

static int top_full_task(void *arg, uint64_t system_time)
{
	top_full_t *s = arg;

	(void)system_time;
	for (int i = 0; i < 8; i++) {
		if (s->length == 0) {
			unsigned int n = top_full_next(s);

			if (n == 0) {
				/* the round is drawn: the cursor is below it */
				s->step = 0;
				if (s->n != 0 && ++s->rounds >= s->n)
					return -1; /* the task's end frees arg */
				return s->delay_ms; /* asleep until the next round */
			}
			s->length = (uint8_t)n;
			s->at = 0;
		}

		/* stderr: where stdout goes, unbuffered, and it says how much the stream took */
		int w = write(2, s->piece + s->at, (unsigned int)(s->length - s->at));

#if !defined(__XC16__)
		if (w < 0)
			w = printf("%.*s", (int)(s->length - s->at), s->piece + s->at) < 0 ? -1 : s->length - s->at;
#endif
		if (w < 0)
			return -1; /* no stream any more */
		if (w == 0)
			return 5; /* a full port: the same piece a little later */
		s->at = (uint8_t)(s->at + w);
		if (s->at >= s->length)
			s->length = 0;
	}
	return 0;
}

static int top_full(int argc, char *argv[])
{
	unsigned long d = 1, n = 0;

	for (int i = 1; i < argc; i += 2) {
		char *end = NULL;
		unsigned long v = (i + 1 < argc) ? strtoul(argv[i + 1], &end, 10) : 0;

		if (end == NULL || *end != '\0' || argv[i][0] != '-' || argv[i][2] != '\0')
			return -1;
		if (argv[i][1] == 'd' && v >= 1 && v <= 60)
			d = v;
		else if (argv[i][1] == 'n' && v >= 1 && v <= 65535)
			n = v;
		else
			return -1;
	}

	top_full_t *s = malloc(sizeof(top_full_t));

	if (s == NULL) {
		printf("out of memory\n");
		return -2;
	}
	memset(s, 0, sizeof(*s));
	s->delay_ms = (uint16_t)(d * 1000u);
	s->n = (uint16_t)n;
	fsync(1);

	task_t *t = task_create("top", top_full_task, s);

	if (t == NULL) {
		free(s);
		printf("out of memory\n");
		return -2;
	}
	shell_wait_key(t, 'q');
	return 0;
}

int top(void *args, int argc, char *argv[])
{
	(void)args;

	/* full screen: -d S or -n N, on a terminal and on a link (netsh); bare `top` prints once */
	if (argc > 1 && argv[1][0] == '-') {
		int r = top_full(argc, argv);

		if (r == -1)
			printf("usage: top [mem] | top [-d S] [-n N]   (S 1..60 s, N rounds)\n");
		return (r < 0) ? -1 : 0;
	}

	if (argc == 2 && strcmp(argv[1], "mem") == 0) {
		char buf[32];
		int fd = open("/proc/mem", O_RDONLY, 0);
		int n;

		while (fd >= 0 && (n = read(fd, buf, sizeof(buf))) > 0) {
			write(1, buf, (unsigned int)n);
		}

		return close(fd);
	}

	if (argc != 1) {
		printf("usage: top [mem] | top [-d S] [-n N]   (S 1..60 s, N rounds)\n");
		return -1;
	}

	top_t *s = lines_alloc(sizeof(top_t), top_next);

	return (s == NULL) ? -1 : lines_spawn("top", &s->lines);
}
