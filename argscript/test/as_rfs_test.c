/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * ArgScript's message port on the real router files: LETS (its host port: kernel, vfs, shell)
 * with router-fs's LETS driver mounting a drn router at /drn (make as-rfs RFS=../router-fs; the
 * router sources from RFS/../drn2 and RFS/../drn-router). A script serves the app port 193
 * (`touch /drn/.193` first, as a board's rc does); a C task is its clients on the app ports 200
 * and 201 of the same router (their .N hold the path "193"), through LETS open / read / write
 * only. Exits with the number of failures.
 */
#include "kernel/task.h"
#include "kernel/alloc.h"
#include "bin/shell.h"
#include "vfs/vfs.h"
#include "port/host/host_tty.h"

#include "rfs-lets.h"
#include "argscript/argscript.h"

#include "kernel/storage.h"

LETS_STORAGE(0, 0, 16, 0, 0, 32768); /* LETS: 16 handles, a 32 KB heap */
RFS_LETS_STORAGE(1, 8192, 10);	     /* one router, its pool, 10 open router files */

static int fails, checks;
#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			fails++;                                                     \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

/* the server: the camera's protocol, cut short (docs/argscript.md, "A message port server") */
static const char server[] =
	"set port /drn/193\n"
	"while 1\n"
	"    recv $port\n"
	"    take type u8\n"
	"    case $type\n"
	"    of 0x00\n"
	"        send $port 0x80 str8:am.atg.pelco u16:0x0100 u8:1 str8:Camera\n"
	"    of 0x02\n"
	"        take dir u8\n"
	"        if $? < 0\n"
	"            send $port 0xFF $type 2         # too short\n"
	"        else if $dir in 0..2\n"
	"            set zoom $dir\n"
	"            send $port 0x82 0\n"
	"        else\n"
	"            send $port 0xFF $type 3         # out of range\n"
	"        end\n"
	"    of 0x09\n"
	"        repeat 20\n"
	"            pack str8:abcdefghij           # 220 bytes: the script stops\n"
	"        end\n"
	"    of 0x0F\n"
	"        exit\n"
	"    else\n"
	"        send $port 0xFF $type 1\n"
	"    end\n"
	"end\n";

static const uint8_t identify[] = {0x80, 0x0c, 'a', 'm', '.', 'a', 't', 'g', '.', 'p', 'e', 'l', 'c',
				   'o',	 0x01, 0x00, 0x01, 0x06, 'C', 'a', 'm', 'e', 'r', 'a'};

static int fd200 = -1, fd201 = -1;
static uint8_t buf[200];
static int step, got;
static uint32_t since;

static uint32_t now_ms(void)
{
	return (uint32_t)(task_get_system_time() / 1000u);
}

/* a client port N: .N holds the path to 193 */
static int client(const char *dot, const char *n)
{
	int d = open(dot, O_RDWR | O_CREAT, 0);

	CHECK(d >= 0 && write(d, "193", 3) == 3);
	close(d);

	return open(n, O_RDWR, 0);
}

/* the answer on fd: 1 (run again) while none has come, else checked against want[0..n) */
#define AWAIT(fd, want, n)                         \
	do {                                       \
		if (!answer(fd, want, n)) {        \
			if (got == 0)              \
				return 1;          \
			CHECK(!"the answer");      \
		}                                  \
	} while (0)

static int send_hex(int fd, const uint8_t *b, unsigned n)
{
	return write(fd, (void *)b, n);
}

/* the answer on fd equals want[0..n) */
static bool answer(int fd, const uint8_t *want, unsigned n)
{
	got = read(fd, buf, sizeof(buf));

	if (got > 0 && (got != (int)n || memcmp(buf, want, n) != 0)) {
		fprintf(stderr, "answer:");
		for (int i = 0; i < got; i++)
			fprintf(stderr, " %02x", buf[i]);
		fprintf(stderr, "\n");
	}

	return got == (int)n && memcmp(buf, want, n) == 0;
}

static int test_task(void *arg, uint64_t time)
{
	(void)arg;
	(void)time;

	if ((uint32_t)(now_ms() - since) > 3000u) {
		fprintf(stderr, "FAIL step %d: no answer in 3 s\n", step);
		fails++;
		step = 100;
	}

	switch (step) {
	case 0:
		fd200 = client("/drn/.200", "/drn/200");
		fd201 = client("/drn/.201", "/drn/201");
		CHECK(fd200 >= 0 && fd201 >= 0);
		CHECK(open("/drn/193", O_RDWR, 0) < 0); /* the script holds it */
		CHECK(send_hex(fd200, (const uint8_t *)"\x00", 1) == 1);
		break;

	case 1: /* IDENTIFY, byte-exact */
		AWAIT(fd200, identify, sizeof(identify));
		break;

	case 2: /* 100 ms with no message: the server sleeps until poll() wakes it, it does not spin */
		if ((uint32_t)(now_ms() - since) < 100u)
			return 10;
		for (unsigned i = 0; i < task_table_max; i++) {
			const task_t *t = &task_get_data()[i];

			if (t->state != TASK_UNUSED && strcmp(t->info.name, "srv") == 0)
				CHECK((uint32_t)task_get_system_time() - t->info.last_call_time > 90000u);
		}
		/* two senders in a row, each answered (AUTO) */
		CHECK(send_hex(fd200, (const uint8_t *)"\x02\x01", 2) == 2);
		CHECK(send_hex(fd201, (const uint8_t *)"\x07", 1) == 1);
		break;

	case 3:
		AWAIT(fd200, (const uint8_t *)"\x82\x00", 2);
		break;

	case 4:
		AWAIT(fd201, (const uint8_t *)"\xff\x07\x01", 3);
		/* take past the end: a ZOOM without its byte */
		CHECK(send_hex(fd201, (const uint8_t *)"\x02", 1) == 1);
		break;

	case 5:
		AWAIT(fd201, (const uint8_t *)"\xff\x02\x02", 3);
		CHECK(send_hex(fd200, (const uint8_t *)"\x02\x05", 2) == 2);
		break;

	case 6:
		AWAIT(fd200, (const uint8_t *)"\xff\x02\x03", 3);
		/* over 160 bytes: the script stops, its port is let go */
		CHECK(send_hex(fd200, (const uint8_t *)"\x09", 1) == 1);
		break;

	case 7: {
		int fd = open("/drn/193", O_RDWR, 0);

		if (fd < 0)
			return 1; /* not yet */
		close(fd);
		CHECK(argscript_start("srv", server) == 0);
		CHECK(send_hex(fd201, (const uint8_t *)"\x00", 1) == 1);
		break;
	}

	case 8: /* the new server answers, then exit lets the port go */
		AWAIT(fd201, identify, sizeof(identify));
		CHECK(send_hex(fd201, (const uint8_t *)"\x0f", 1) == 1);
		break;

	case 9: {
		int fd = open("/drn/193", O_RDWR, 0);

		if (fd < 0)
			return 1;
		close(fd);
		step = 100;
		break;
	}

	default:
		break;
	}

	if (step >= 100) {
		close(fd200);
		close(fd201);
		fprintf(stderr, "as_rfs_test: %d checks, %d failed\n", checks, fails);
		exit(fails != 0);
	}

	step++;
	since = now_ms();

	return 0;
}

static uint64_t system_time_get(void)
{
	return (uint64_t)host_time_us();
}

static int idle(void *args, uint64_t system_time)
{
	(void)args;
	(void)system_time;
	host_idle(200);
	return 0;
}

int main(void)
{
	task_initialize(system_time_get);
	vfs_initialize();
	shell_initialize();
	vfs_bin_initialize();
	CHECK(rfs_lets_initialize() == 0);
	CHECK(system("drn-fs -r public -n alpha -a 4 /drn") == 0);
	CHECK(system("touch /drn/.193") == 0); /* 193 is a message port */
	CHECK(argscript_start("srv", server) == 0);
	since = now_ms();
	task_create("test", test_task, NULL);
	task_create("idle", idle, NULL);
	tasks_start();
	return 1;
}
