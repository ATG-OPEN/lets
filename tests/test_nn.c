/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * nn (opt/nn) on the kernel: the model (opt/nn/train/nn.bin) in /user, a TFS on a RAM disk;
 * /opt/nn makes /dev/nn on its first use; a write to /dev/nn starts a sentence (a second one
 * meanwhile is refused), a read gives the answer; nn -x (act.c) on float nodes named by a words
 * file: asked, done (-y), a rule, a count, a delay, inverse, follow, cancel; `nn -x -y WORDS` the
 * whole way.
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/ramdisk.h"
#include "../opt/nn/nn.h"

#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef NN_WORDS
#define NN_WORDS "/user/nn.words"
#endif
#ifndef NN_CARD_SRC
#define NN_CARD_SRC "help/nn.txt"
#endif
#ifndef NN_MODEL_SRC
#define NN_MODEL_SRC "opt/nn/train/nn.bin"
#endif

LETS_STORAGE(0, 40, 0, 0, 0, 16384);

int nn_lets_initialize(void);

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

/* float nodes, as pins and vals are: 4 bytes read / written */
#define FLOATS 6
static float vals[FLOATS];
static const char *const names[FLOATS] = {"ch1en", "ch2en", "ch3en", "ch4en", "vout", "led1"};

static int f_read(void *args, void *buffer, unsigned int length)
{
	if (length < sizeof(float))
		return -1;
	memcpy(buffer, args, sizeof(float));
	return sizeof(float);
}

static int f_write(void *args, void *buffer, unsigned int length)
{
	if (length != sizeof(float))
		return -1;
	memcpy(args, buffer, sizeof(float));
	return sizeof(float);
}

static const vfs_handler_t float_node = {.read_handler = f_read, .write_handler = f_write};

/* a task called NAME runs (its row in /proc, as kill finds it) */
static int task_runs(const char *name)
{
	char path[12], row[40];

	for (int id = 0; id < 100; id++) {
		int fd, n;

		snprintf(path, sizeof(path), "/proc/%d", id);
		fd = open(path, O_RDONLY, 0);
		n = fd < 0 ? -1 : read(fd, row, sizeof(row) - 1);
		if (fd >= 0)
			close(fd);
		if (n > 4) {
			row[n] = 0;
			if (strncmp(row + 4, name, strlen(name)) == 0 && row[4 + strlen(name)] == ' ')
				return 1;
		}
	}
	return 0;
}

static int put_file(const char *path, const void *data, unsigned size)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0), n = -1;

	if (fd >= 0) {
		n = write(fd, (void *)data, size);
		close(fd);
	}
	return n == (int)size ? 0 : -1;
}

/* the model from the PC's file into /user/nn.bin */
static int copy_model(void)
{
	static uint8_t buf[48 * 1024];
	FILE *f = fopen(NN_MODEL_SRC, "rb");
	size_t n;

	if (f == NULL)
		return -1;
	n = fread(buf, 1, sizeof(buf), f);
	fclose(f);
	return n > 1000 && n < sizeof(buf) ? put_file("/user/nn.bin", buf, (unsigned)n) : -1;
}

/* help/nn.txt as /user/help.txt's one card (helpgen.py --cards) */
static int copy_card(void)
{
	static char buf[16 * 1024];
	FILE *f = fopen(NN_CARD_SRC, "rb");
	size_t n;

	if (f == NULL)
		return -1;
	strcpy(buf, "\fnn\n");
	n = fread(buf + 4, 1, sizeof(buf) - 5, f);
	fclose(f);
	return n > 100 ? put_file("/user/help.txt", buf, (unsigned)n + 4) : -1;
}

static int write_nn(const char *text)
{
	int fd = open("/dev/nn", O_WRONLY, 0), n;

	if (fd < 0)
		return -1;
	n = write(fd, (void *)text, strlen(text));
	close(fd);
	return n;
}

/* the answer, or "" while it is worked out */
static const char *read_nn(void)
{
	static char a[NN_ANSWER_MAX + 2];
	int fd = open("/dev/nn", O_RDONLY, 0), n;

	a[0] = 0;
	if (fd >= 0) {
		n = read(fd, a, sizeof(a) - 1);
		a[n < 0 ? 0 : n] = 0;
		close(fd);
	}
	return a;
}

static int stage;
static uint64_t t0;
static char scratch[NN_ACT_SCRATCH], pending[NN_ANSWER_MAX + 1];

static int checks_task(void *arg, uint64_t now)
{
	const char *a;

	if (stage == 0) {
		static const char words[] = "# test\nskip pdu board\nchannel# ch#en\nall_channels ch1en ch2en\n"
					    "voltage vout\n@V vout\n";

		CHECK(copy_model() == 0 && copy_card() == 0 && put_file(NN_WORDS, words, sizeof(words) - 1) == 0);
		CHECK(open("/dev/nn", O_RDONLY, 0) < 0);
		CHECK(system("nn -h") == 0);  /* its card (help/nn.txt) in /user/help.txt */
		CHECK(system("nn") == 0 && open("/dev/nn", O_RDONLY, 0) >= 0);   /* no setup: the default model; makes /dev/nn */
		CHECK(write_nn("Turn LED1 on") == 12 && write_nn("toggle fan") < 0);
		stage = 1;
		return 1;
	}
	if (stage == 1 || stage == 2) {
		a = read_nn();
		if (a[0] == 0 && fake_us < 60000000u)
			return 1;
		fprintf(stderr, "nn: %s", a);
		if (stage == 1) {
			CHECK(strcmp(a, "on led1\n") == 0);
			CHECK(write_nn("if voltage is higher than 5V turn off led") == 41);
			stage = 2;
			return 1;
		}
		CHECK(strcmp(a, "off led if voltage > 5\n") == 0);
		CHECK(system("nn -m /user/none.bin") != 0 && system("nn") == 0);

		/* nn -x: asked first, then done; names through the words file, else a node in /dev */
		vals[4] = 6.0f;
		CHECK(nn_act("on channel1", 0, pending, scratch) == 0 && strcmp(pending, "on channel1") == 0 &&
		      vals[0] == 0.0f);
		CHECK(nn_act(pending, 1, pending, scratch) == 0 && pending[0] == 0 && vals[0] == 1.0f);
		CHECK(nn_act("on pdu_board_channel2", 1, pending, scratch) == 0 && vals[1] == 1.0f);
		CHECK(nn_act("off all_channels", 1, pending, scratch) == 0 && vals[0] == 0.0f && vals[1] == 0.0f);
		CHECK(nn_act("set ch2en 2.5", 1, pending, scratch) == 0 && vals[1] == 2.5f);
		CHECK(nn_act("toggle led1", 1, pending, scratch) == 0 && vals[5] == 1.0f);
		CHECK(nn_act("get voltage", 0, pending, scratch) == 0 && nn_act("list", 0, pending, scratch) == 0);
		CHECK(nn_act("unknown", 1, pending, scratch) < 0 && nn_act("on heater", 1, pending, scratch) < 0 &&
		      nn_act("set channel1", 1, pending, scratch) < 0);
		/* tasks: a rule, a count, a delay, inverse, follow */
		vals[0] = 1.0f;
		CHECK(nn_act("off channel1 if @V > 5", 1, pending, scratch) == 0 && task_runs("rule"));
		CHECK(nn_act("toggle channel3 x 3 for 100", 1, pending, scratch) == 0 && vals[2] == 1.0f);
		CHECK(nn_act("inverse ch2en channel3", 1, pending, scratch) == 0);
		CHECK(nn_act("on led1 after 1000", 0, pending, scratch) == 0);
		vals[5] = 0.0f;
		CHECK(nn_act(pending, 1, pending, scratch) == 0 && vals[5] == 0.0f);
		CHECK(nn_act("toggle ch3en x 0", 1, pending, scratch) < 0 && nn_act("follow ch2en -", 1, pending, scratch) < 0 &&
		      nn_act("inverse ch2en nothing9", 1, pending, scratch) < 0);
		/* the whole way: the command, the model, the words file, at once */
		CHECK(system("nn -x -y please turn pdu channel 4 on") == 0);
		t0 = fake_us;
		stage = 3;
		return 1;
	}
	if (stage == 3) {
		if (fake_us - t0 < 2000000u)
			return 1;
		CHECK(vals[0] == 0.0f);         /* the rule switched it off */
		CHECK(vals[2] == 1.0f);         /* toggle x 3: 1 0 1 */
		CHECK(vals[1] == 0.0f);         /* ch2en = not ch3en */
		CHECK(vals[5] == 1.0f);         /* on after 1 s */
		CHECK(vals[3] == 1.0f);         /* nn -x -y ... channel 4 on */
		CHECK(!task_runs("pulse") && task_runs("follow") && task_runs("rule"));
		vals[2] = 0.0f;
		t0 = fake_us;
		stage = 4;
		return 1;
	}
	if (fake_us - t0 < 500000u)
		return 1;
	CHECK(vals[1] == 1.0f);                 /* inverse follows ch3en (0 now) */
	CHECK(nn_act("cancel", 0, pending, scratch) == 0 && !task_runs("follow") && !task_runs("rule"));
	fprintf(stderr, "nn: %d checks, %d failed\n", checks, fails);
	exit(fails ? 1 : 0);
	return 0;
}

int main(void)
{
	static uint8_t user_mem[96 * 1024];
	static ramdisk_t user;

	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	CHECK(ramdisk_init(&user, user_mem, sizeof(user_mem)) == 0 && vfs_blk_register("ram0", &user.blk) == 0);
	CHECK(system("mount -f ram0 /user") == 0);
	for (int i = 0; i < FLOATS; i++)
		CHECK(vfs_node_create(names[i], false, &vals[i], &float_node) >= 0);
	CHECK(nn_lets_initialize() == 0);
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
