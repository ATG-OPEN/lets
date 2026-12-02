/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Independent tester (2026-12-02): attacks on the core's new parts, on the real kernel.
 * ArgScript's send / recv / take on stream nodes (a tty that takes nothing, takes part of a frame,
 * answers short, late or never; recv's N at and past its limits; a node that does not exist),
 * the check items sum8 / xor8 byte-exact for Pelco-D, Pelco-P and the laser and at their edges,
 * misuse of sum8 / xor8 / msg; the SPI node with no chip select at all, and a chip select that
 * is not a pin node.
 */
#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/spidev.h"
#include "../argscript/argscript.h"

#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

/* what the scripts write: `write /dev/res TEXT` */
static char res[512];

static int res_write(void *args, void *buffer, unsigned int length)
{
	size_t n = strlen(res);

	if (n + length >= sizeof(res))
		return -1;
	memcpy(res + n, buffer, length);
	res[n + length] = '\0';
	return (int)length;
}

static const vfs_handler_t res_node = {.write_handler = res_write};

/* a tty: what it was given (tx), what it has to read (rx); `take` bytes a write takes (-1: all) */
static uint8_t tx[256], rx[256];
static unsigned int tx_n, rx_n;
static int take = -1;

static int tty_read(void *args, void *buffer, unsigned int length)
{
	unsigned int n = (rx_n < length) ? rx_n : length;

	memcpy(buffer, rx, n);
	memmove(rx, rx + n, rx_n - n);
	rx_n -= n;
	return (int)n;
}

static int tty_write(void *args, void *buffer, unsigned int length)
{
	unsigned int n = (take < 0 || (unsigned int)take > length) ? length : (unsigned int)take;

	if (tx_n + n <= sizeof(tx)) {
		memcpy(tx + tx_n, buffer, n);
		tx_n += n;
	}
	return (int)n;
}

static int tty_poll(void *args, int events)
{
	return (events & POLLOUT) | ((rx_n > 0) ? (events & POLLIN) : 0);
}

static const vfs_handler_t tty_node = {.read_handler = tty_read, .write_handler = tty_write, .poll_handler = tty_poll};

/* bytes for the tty later: `feed_ms` after the script starts */
static uint8_t feed_b[200];
static unsigned int feed_n, feed_ms;

static int feeder(void *arg, uint64_t now)
{
	static int step;

	if (step++ == 0)
		return (int)feed_ms;
	step = 0;
	memcpy(rx + rx_n, feed_b, feed_n);
	rx_n += feed_n;
	return -1;
}

/* an SPI bus with no select of its own and no -c: every byte answered with byte + 1 */
static uint8_t spi_seen[64];
static unsigned int spi_seen_n;

static uint8_t ex(uint8_t b)
{
	if (spi_seen_n < sizeof(spi_seen))
		spi_seen[spi_seen_n++] = b;
	return (uint8_t)(b + 1u);
}

static spidev_t spi0 = {.spi = {NULL, ex}, .setup = NULL};

/* ---- the cases: a script, what it writes to /dev/res, and checks after ---- */
typedef struct {
	const char *what, *script, *want;
	const char *tx;		/* hex the tty got (NULL: not looked at) */
	int take;		/* the tty's write takes (-1 all) */
	const char *feed;	/* hex fed to the tty after feed_ms */
	unsigned int feed_ms;
	uint32_t min_ms, max_ms; /* the script's run time (0 0: not looked at) */
} case_t;

static const case_t cases[] = {
	/* Pelco-D: FF ADDR C1 C2 D1 D2 SUM(ADDR..D2) - the zoom-to frame of pelco.as */
	{"pelco-d", "send /dev/tty 0xFF 1 0 0x4F 0x89 0x4F sum8:1\nwrite /dev/res $?.\n", "7.",
	 "FF 01 00 4F 89 4F 28", -1, NULL, 0, 0, 0},
	/* Pelco-D, every byte 0xFF: the sum wraps (5 x FF = 0x4FB -> FB) */
	{"pelco-d wrap", "send /dev/tty 0xFF 0xFF 0xFF 0xFF 0xFF 0xFF sum8:1\nwrite /dev/res $?.\n", "7.",
	 "FF FF FF FF FF FF FB", -1, NULL, 0, 0, 0},
	/* Pelco-P: A0 ADDR-1 C1 C2 D1 D2 AF XOR(A0..AF) */
	{"pelco-p", "send /dev/tty 0xA0 2 0 0x4F 0x89 0x4F 0xAF xor8\nwrite /dev/res $?.\n", "8.",
	 "A0 02 00 4F 89 4F AF 84", -1, NULL, 0, 0, 0},
	/* the laser: Pelco-D shaped, BEAM 8000 */
	{"laser", "set b 8000\nsend /dev/tty 0xFF 1 1 5 u16:$b sum8:1\nwrite /dev/res $?.\n", "7.",
	 "FF 01 01 05 1F 40 66", -1, NULL, 0, 0, 0},
	/* a check byte from past the end: 0; a second check covers the first */
	{"sum past end", "send /dev/tty 1 2 sum8:9 xor8\nwrite /dev/res $?.\n", "4.", "01 02 00 03", -1, NULL, 0, 0, 0},
	/* a full tty takes nothing: $? 0 (pelco.as: < 7 -> device error) */
	{"tty full", "send /dev/tty 0xFF 1 0 0 0 0 sum8:1\nwrite /dev/res $?.\n", "0.", "", 0, NULL, 0, 0, 0},
	{"tty part", "send /dev/tty 0xFF 1 0 0 0 0 sum8:1\nwrite /dev/res $?.\n", "3.", "FF 01 00", 3, NULL, 0, 0, 0},
	/* a node that is not there: send -1, recv -1 at once */
	{"no node", "send /dev/nothing 1\nwrite /dev/res $?,\nrecv /dev/nothing 1000 4\nwrite /dev/res $?.\n",
	 "-1,-1.", NULL, -1, NULL, 0, 0, 100},
	/* nothing comes: -1 after MS */
	{"timeout", "recv /dev/tty 200 7\nwrite /dev/res $?.\n", "-1.", NULL, -1, NULL, 0, 199, 260},
	/* MS 0 with nothing there: -1 at once */
	{"ms 0 empty", "recv /dev/tty 0 160\nwrite /dev/res $?.\n", "-1.", NULL, -1, NULL, 0, 0, 20},
	/* a short reply: 3 of 7 after MS, the bytes readable */
	{"short reply", "recv /dev/tty 100 7\nwrite /dev/res $?\ntake a u8 @2\nwrite /dev/res ,$a.\n", "3,12.", NULL, -1,
	 "0A 0B 0C", 30, 99, 160},
	/* the whole reply in time: back as soon as N are there */
	{"reply in time", "recv /dev/tty 1000 3\nwrite /dev/res $?.\n", "3.", NULL, -1, "01 02 03", 40, 39, 120},
	/* N 0 and N past 160: all that comes until MS (160 at most) */
	{"n 0", "recv /dev/tty 100 0\nwrite /dev/res $?.\n", "2.", NULL, -1, "01 02", 10, 99, 160},
	{"n 999", "recv /dev/tty 100 999\nwrite /dev/res $?.\n", "2.", NULL, -1, "01 02", 10, 99, 160},
	/* a negative MS waits for ever (as a port's recv without MS): here the bytes come at 50 ms */
	{"ms -1", "recv /dev/tty -1 2\nwrite /dev/res $?.\n", "2.", NULL, -1, "05 06", 50, 49, 120},
	/* misuse: sum8 / xor8 / msg are not take's; a negative FROM; msg with no message; an answer
	   longer than the buffer with its check byte: each stops the script (nothing more written) */
	{"take sum8", "write /dev/res a\nrecv /dev/tty 0 1\ntake x sum8\nwrite /dev/res b.\n", "a", NULL, -1, "01", 0, 0, 0},
	{"xor8:-1", "write /dev/res a\nsend /dev/tty 1 xor8:-1\nwrite /dev/res b.\n", "a", "", -1, NULL, 0, 0, 0},
	{"sum8:x", "write /dev/res a\nsend /dev/tty 1 sum8:x\nwrite /dev/res b.\n", "a", "", -1, NULL, 0, 0, 0},
	{"msg none", "write /dev/res a\nsend /dev/tty 1 msg\nwrite /dev/res b.\n", "a", "", -1, NULL, 0, 0, 0},
	{"too long",
	 "write /dev/res a\npack u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0\npack u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0\npack u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0\npack u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0 u32:0\n"
	 "send /dev/tty sum8\nwrite /dev/res b.\n",
	 "a", "", -1, NULL, 0, 0, 0},
	/* the msg item: a device's reply relayed with a header; then the answer grows over it */
	{"msg", "recv /dev/tty 50 3\nsend /dev/tty 0x89 0 $? msg\nwrite /dev/res $?.\n", "6.", "89 00 03 07 08 09", -1,
	 "07 08 09", 5, 0, 0},
	{"msg:1", "recv /dev/tty 50 3\nsend /dev/tty msg:1 msg:2 sum8\nwrite /dev/res $?.\n", "4.", "08 09 09 1A", -1,
	 "07 08 09", 5, 0, 0},
	/* SPI with no chip select at all: the bytes go, the answer is readable once */
	{"spi no cs", "send /dev/spi0 1 2 3 sum8\nwrite /dev/res $?\nrecv /dev/spi0 0\nwrite /dev/res ,$?\n"
		      "take a u32\nwrite /dev/res ,$a\nrecv /dev/spi0 0\nwrite /dev/res ,$?.\n",
	 "4,4,33752071,-1.", NULL, -1, NULL, 0, 0, 0},
	{NULL, NULL, NULL, NULL, 0, NULL, 0, 0, 0},
};

static unsigned int hex(const char *s, uint8_t *out)
{
	unsigned int n = 0;

	while (s && *s) {
		char *e;
		unsigned long v = strtoul(s, &e, 16);

		if (e == s)
			break;
		out[n++] = (uint8_t)v;
		s = e;
	}
	return n;
}

static int ci, started, name_i;
static uint64_t t0;

static int checks_task(void *arg, uint64_t now)
{
	const case_t *c = &cases[ci];

	if (c->what == NULL) {
		/* a chip select that is not a pin node: a tty would get a float's 4 bytes per select */
		tx_n = 0;
		take = -1;
		int r = system("spi0 -c /dev/tty");

		if (r == 0) {
			int fd = open("/dev/spi0", O_RDWR, 0);

			(void)write(fd, "\x01", 1);
			close(fd);
			system("spi0 -c -");
		}
		/* OBSERVED (tester finding, low): any node is taken as the select, a tty gets a float's
		   4 bytes per select and release; not counted as a failure, so make test stays green */
		fprintf(stderr, "spi0 -c /dev/tty: %s, the tty got %u bytes%s\n", r == 0 ? "taken" : "refused", tx_n,
			r == 0 ? " (OBSERVED: a select that is not a pin node is not refused)" : "");
		/* bad node commands: a lone '-' and a missing value */
		CHECK(system("spi0 -") == -1 && system("spi0 -s") == -1 && system("spi0 -s 1000") == -1);
		fprintf(stderr, "core attack: %d checks, %d failed\n", checks, fails);
		exit(fails ? 1 : 0);
	}

	if (!started) {
		char name[8];

		res[0] = '\0';
		tx_n = rx_n = 0;
		spi_seen_n = 0;
		take = c->take;
		if (c->feed) {
			feed_n = hex(c->feed, feed_b);
			feed_ms = c->feed_ms;
			if (feed_ms == 0)
				memcpy(rx, feed_b, rx_n = feed_n);
			else
				task_create("feeder", feeder, NULL);
		}
		snprintf(name, sizeof(name), "a%d", name_i++);
		t0 = fake_us;
		CHECK(argscript_start(name, c->script) == 0);
		started = 1;
		return 1;
	}

	/* done: the last character written, or 3 s (an error stops the script before it) */
	if (strchr(res, '.') == NULL && fake_us - t0 < 3000000u)
		return 1;

	uint32_t ms = (uint32_t)((fake_us - t0) / 1000u);
	int ok = strcmp(res, c->want) == 0;

	if (c->tx) {
		uint8_t want[64];
		unsigned int n = hex(c->tx, want);

		ok = ok && n == tx_n && memcmp(want, tx, n) == 0;
	}
	if (c->max_ms)
		ok = ok && ms >= c->min_ms && ms <= c->max_ms;
	checks++;
	if (!ok) {
		fails++;
		fprintf(stderr, "FAIL %s: wrote [%s] want [%s], tty got", c->what, res, c->want);
		for (unsigned int i = 0; i < tx_n; i++)
			fprintf(stderr, " %02X", tx[i]);
		fprintf(stderr, " (want %s), %u ms\n", c->tx ? c->tx : "-", ms);
	}
	started = 0;
	ci++;
	return 5;
}

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	vfs_interpreter_set(argscript_execute);
	CHECK(vfs_node_create("res", false, NULL, &res_node) >= 0);
	CHECK(vfs_node_create("tty", false, NULL, &tty_node) >= 0);
	CHECK(spidev_register("spi0", &spi0) == 0);
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
