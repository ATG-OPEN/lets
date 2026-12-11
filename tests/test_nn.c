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

static uint64_t fake_us = 1000000u, t_said;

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

/* a shell's line (as netsh's /dev/sh250, or a terminal): bytes in, everything it writes out */
typedef struct {
	char in[256], out[2048];
	unsigned in_n, out_n;
} io_t;

static io_t link_io, term_io, *io = &link_io;

static int sh_read(void *args, void *buf, unsigned int n)
{
	io_t *d = args;

	n = n < d->in_n ? n : d->in_n;
	memcpy(buf, d->in, n);
	memmove(d->in, d->in + n, d->in_n - n);
	d->in_n -= n;
	return (int)n;
}

static int sh_write(void *args, void *buf, unsigned int n)
{
	io_t *d = args;

	if (n > sizeof(d->out) - 1 - d->out_n)
		n = sizeof(d->out) - 1 - d->out_n;
	memcpy(d->out + d->out_n, buf, n);
	d->out_n += n;
	d->out[d->out_n] = 0;
	return (int)n;
}

static const vfs_handler_t sh = {.read_handler = sh_read, .write_handler = sh_write};

/* LINE to the shell, what it wrote cleared */
static void say(const char *line)
{
	io->out_n = 0;
	io->out[0] = 0;
	t_said = fake_us;
	memcpy(io->in + io->in_n, line, strlen(line));
	io->in_n += (unsigned)strlen(line);
}

/* the shell wrote PROMPT last (the line is done), or 10 s went by */
static int prompted(const char *prompt)
{
	size_t n = strlen(prompt);

	return (io->out_n >= n && strcmp(io->out + io->out_n - n, prompt) == 0) || fake_us - t_said > 10000000u;
}

static int stage;
static uint64_t t0;
static char scratch[NN_ACT_SCRATCH], pending[NN_ANSWER_MAX + 1];

static int checks_task(void *arg, uint64_t now)
{
	const char *a;

	if (stage == 0) {
		/* a long line first (54+ characters): nn -x's scratch line then reaches the whole
		   finished nn_t below its answer (model, work, act on a PIC24), which the task's end
		   must not close or free */
		static const char words[] = "# test\nskip pdu board\n"
					    "spare_group spare1 spare2 spare3 spare4 spare5 spare6 spare7 spare8\n"
					    "channel# ch#en\nall_channels ch1en ch2en\n"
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
	if (stage == 4) {
		if (fake_us - t0 < 500000u)
			return 1;
		CHECK(vals[1] == 1.0f);         /* inverse follows ch3en (0 now) */
		CHECK(nn_act("cancel", 0, pending, scratch) == 0 && !task_runs("follow") && !task_runs("rule"));
		/* a delay longer than an int of ms on a PIC24 (32.767 s): slept 30 s at a time, done on
		   time (a 16-bit int made it negative and the task ended at once, nothing done) */
		vals[2] = 0.0f;
		CHECK(nn_act("on channel3 after 40000", 1, pending, scratch) == 0 && task_runs("pulse"));
		t0 = fake_us;
		stage = 40;
		return 1;
	}
	if (stage == 40) {
		if (task_runs("pulse") && fake_us - t0 < 120000000u) {
			fake_us += 1000000u; /* a second a call: the kernel sleeps in fake time */
			return 1;
		}
		CHECK(vals[2] == 1.0f && fake_us - t0 > 38000000u && fake_us - t0 < 45000000u);
		vals[2] = 0.0f;
		/* node descriptions (/cfg/nodes here /user/nodes; desc): help, and nn finding nodes by
		   their words ("port power" -> every port power node; "port power 4" -> that one) */
		CHECK(system("desc ch3en port power 3, DB9 link 3") == 0 && system("desc ch4en port power 4, DB9 link 4") == 0 &&
		      system("desc vout input voltage V") == 0 && system("desc ch4en port power 4, DB9 J10") == 0);
		CHECK(system("desc ch4en") == 0 && system("desc nothing") == -1 && system("help ch3en") == 0);
		{
			char d[40];

			CHECK(vfs_node_desc("ch4en", d, sizeof(d)) > 0 && strcmp(d, "port power 4, DB9 J10") == 0);
			CHECK(vfs_node_desc("ch3", d, sizeof(d)) < 0);  /* the whole name only */
		}
		vals[2] = vals[3] = 1.0f;
		CHECK(nn_act("off port_power", 1, pending, scratch) == 0 && vals[2] == 0.0f && vals[3] == 0.0f);
		CHECK(nn_act("on port_power4", 1, pending, scratch) == 0 && vals[3] == 1.0f && vals[2] == 0.0f);
		CHECK(nn_act("on port_power9", 1, pending, scratch) < 0 && nn_act("on garden_light", 1, pending, scratch) < 0);
		CHECK(system("desc ch3en -") == 0 && nn_act("on port_power3", 1, pending, scratch) < 0 && vals[2] == 0.0f);
		/* nn -i: a chat at a shell (here a link shell, as drn-sh's); not from a program */
		CHECK(system("nn -i") != 0);
		CHECK(vfs_node_create("sh", true, &link_io, &sh) >= 0);
		CHECK(vfs_node_create("tt", true, &term_io, &sh) >= 0);
		CHECK(system("shell < /dev/sh > /dev/sh") == 0);
		say("123456\n");
		stage = 5;
		return 1;
	}
	/* each line: wait for its prompt, check what it wrote, say the next */
	static const struct {
		const char *line, *prompt, *wrote;
	} talk[] = {
		{"nn -i\n", "nn$ ", "nn: chat, each sentence asked first"},
		{"turn off channel 4\n", "nn$ ", "ch4en 0 ? (nn -y does it)"},     /* asked: not done */
		{"y\n", "nn$ ", "ch4en 0.00 (was 1.00)"},
		{"switch channel 4 on\n", "nn$ ", "ch4en 1 ?"},
		{"n\n", "nn$ ", "nn: dropped"},
		{"give me voltage\n", "nn$ ", "vout 6.00"},
		{"-v hello\n", "nn$ ", "a sentence, not an option"},
		{"exit\n", "/$ ", "nn: chat ended"},
		{"echo back\n", "/$ ", "back"},                                  /* the shell's again */
		{"nn -i -y\n", "nn -y$ ", "done at once"},
		{"turn on channel 3\n", "nn -y$ ", "ch3en 1.00 (was 0.00)"},
		{"\x03", "/$ ", ""},                                              /* Ctrl-C leaves */
		{"echo again\n", "/$ ", "again"},
		/* logout typed in a chat logs out (the shell's own word): the next login gets the shell */
		{"nn -i\n", "nn$ ", "asked first"},
		{"logout\n", "", ""},
		{"123456\n", "/$ ", ""},
		{"echo shell\n", "/$ ", "shell"},
		/* a terminal (shell -t, the console): keys, echo, Enter "\r", Ctrl-C at the prompt */
		{"\001", "", ""},                                                /* the terminal from here */
		{"", "/$ ", ""},
		{"nn -i\r", "nn$ ", "each sentence asked first"},
		{"give me voltage\r", "nn$ ", "vout 6.00"},
		{"turn channel 3 off\r", "nn$ ", "ch3en 0 ?"},
		{"yes\r", "nn$ ", "ch3en 0.00 (was 1.00)"},
		{"\x03", "/$ ", "^C"},
		{"echo t\r", "/$ ", "t"},
	};
	unsigned k = (unsigned)stage - 5;      /* talk[k - 1] was said */

	if (k > 0 && strcmp(talk[k - 1].line, "\001") == 0) {
		/* the link shell is done with; a terminal shell from here */
		io = &term_io;
		CHECK(system("shell -t < /dev/tt > /dev/tt") == 0);
		say("123456\r");
		stage++;
		return 1;
	}
	if (k == 0) {
		if (!prompted("/$ "))
			return 1;
	} else {
		if (!prompted(talk[k - 1].prompt))
			return 1;
		if (strstr(io->out, talk[k - 1].wrote) == NULL || !prompted(talk[k - 1].prompt) ||
		    fake_us - t_said > 10000000u) {
			fails++;
			fprintf(stderr, "FAIL chat \"%s\": wrote \"%s\"\n", talk[k - 1].line, io->out);
		}
		checks++;
		if (k == 2)
			CHECK(vals[3] == 1.0f);
		if (k == 3)
			CHECK(vals[3] == 0.0f);
		if (k == 5)
			CHECK(vals[3] == 0.0f);
		if (k == 11)
			CHECK(vals[2] == 1.0f);
		if (k == 23)
			CHECK(vals[2] == 0.0f);
	}
	if (k < sizeof(talk) / sizeof(talk[0])) {
		say(talk[k].line);
		stage++;
		return 1;
	}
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
