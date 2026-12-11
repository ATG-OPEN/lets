/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * nn on LETS: the command /opt/nn and the node /dev/nn (README.md).
 *
 *   nn [-v] WORDS...         the answer to WORDS (-v: each word's tag too) and the time it took: a
 *                            usual command (the shell waits, Ctrl-C stops it); the first one takes
 *                            /user/nn.bin (work file /tmp/nn.w) and makes /dev/nn
 *   nn -m MODEL [-w WORK]    another model or work file (the work file is used only when the heap
 *                            has no room for the rows; on the DiRo6 /tmp is the SPI SRAM)
 *   nn                       the model, the last answer
 *   nn -i [-y]               a chat: each typed line is a sentence for nn -x (-y: done at once,
 *                            else asked: y does it, n drops it); exit or Ctrl-C leaves
 *   /dev/nn                  write a sentence (one write); read the answer: nothing while it is
 *                            worked out, then the answer and "\n" (poll: POLLIN when it is there)
 *
 * In a script:  write /dev/nn turn led1 on        (starts it)
 *               recv /dev/nn 3000                 (waits for the answer; $? its length)
 *               take a word                       (on)
 *               take b word                       (led1)
 *
 * The work runs as the task "nn", one short step per call (nn.c), so the links and the other
 * tasks go on meanwhile. Its memory (nn_t, ~450 B, and the rows when the heap has room) is taken
 * when it starts and given back when it ends. One sentence at a time: a write while one is worked
 * out is refused. The board registers the command with nn_lets_initialize().
 */
#include "nn.h"

#include "bin/shell.h"
#include "kernel/task.h"
#include "vfs/vfs.h"

#include <fcntl.h>
#include <lets-app.h>
#include <poll.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define PATH_MAX_NN 24
#define NN_DEFAULT_MODEL "/user/nn.bin"
#define NN_DEFAULT_WORK "/tmp/nn.w"     /* used only when the heap has no room for the rows */

typedef struct {
	char model[PATH_MAX_NN], work[PATH_MAX_NN];
	char answer[NN_ANSWER_MAX + 1];         /* with its "\n" */
	char pending[NN_ANSWER_MAX + 1];        /* nn -x: the answer asked, done by nn -y */
	uint8_t busy, done;
	uint16_t ms;                            /* the last one took */
} node_t;

typedef struct {
	nn_t n;
	uint8_t started, print, verbose, act, yes;
	struct timespec t0;
} run_t;

/* nn -x works in the finished nn_t below its answer (act.c): no heap while it is still taken. The
   scratch may cover every field before answer (model, work, act too: finish() clears them) */
typedef char act_scratch_fits[offsetof(nn_t, answer) >= NN_ACT_SCRATCH ? 1 : -1];

static node_t *node;

static uint16_t ms_since(const struct timespec *t0)
{
	struct timespec t;
	long ms;

	clock_gettime(CLOCK_MONOTONIC, &t);
	ms = (long)(t.tv_sec - t0->tv_sec) * 1000L + (t.tv_nsec - t0->tv_nsec) / 1000000L;
	return ms < 0 ? 0 : ms > 65535L ? 65535u : (uint16_t)ms;
}

static void finish(run_t *r, int ok)
{
	size_t len = strlen(r->n.answer);

	node->ms = ms_since(&r->t0);
	memcpy(node->answer, r->n.answer, len);
	node->answer[len] = '\n';
	node->answer[len + 1] = 0;
	if (r->print) {
		if (r->verbose) {
			char w[24];

			for (unsigned i = 0; i < r->n.n; i++) {
				nn_token(&r->n, i, w, sizeof(w));
				printf("%s/%s ", w, nn_tag_names[r->n.tags[i]]);
			}
			printf("\n");
		}
		printf("%s   (%u ms)\n", r->n.answer, (unsigned)node->ms);
	}
	if (r->act && ok) {
		nn_act(node->answer, r->yes, node->pending, &r->n);
		/* nn_act() used the nn_t as its scratch, model, work and act too (a long words-file line
		   reaches them): ended()'s nn_stop() must not close or free what is there now. nn_step()
		   closed and freed them before the answer, so nothing is lost */
		r->n.model = r->n.work = -1;
		r->n.act = NULL;
	}
	node->done = 1;
	node->busy = 0;
}

static int step(void *ctx)
{
	run_t *r = ctx;
	int k;

	if (!r->started) {
		r->started = 1;
		clock_gettime(CLOCK_MONOTONIC, &r->t0);
		/* the files are opened here, by this task: they are its, closed if it is killed */
		if (nn_start(&r->n, node->model, node->work[0] ? node->work : NULL, r->n.text) < 0) {
			finish(r, 0);
			return -1;
		}
		return 0;
	}
	k = nn_step(&r->n);
	if (k == 1)
		return 0;
	finish(r, k == 0);
	return -1;
}

/* killed (kill nn, Ctrl-C) or ended: the node takes a sentence again */
static void ended(void *ctx)
{
	run_t *r = ctx;

	nn_stop(&r->n);
	if (node->busy) {
		strcpy(node->answer, "nn: stopped\n");
		node->busy = 0;
		node->done = 1;
	}
}

/* a run for a sentence the caller writes into r->n.text; NULL (said in node->answer) */
static run_t *alloc_run(void)
{
	run_t *r;

	if (!node || node->busy)
		return NULL;
	r = malloc(sizeof(*r));
	if (!r) {
		strcpy(node->answer, "nn: no memory\n");
		node->done = 1;
		return NULL;
	}
	memset(r, 0, sizeof(*r));
	r->n.model = r->n.work = -1;     /* nn_stop() before nn_start() (killed at once) closes nothing */
	return r;
}

/* runs R as the task "nn": its ID, or -1 (R freed, said in node->answer) */
static int start(run_t *r, int print, int verbose)
{
	int pid;

	r->n.text[strcspn(r->n.text, "\r\n")] = 0;
	r->print = (uint8_t)print;
	r->verbose = (uint8_t)verbose;
	node->busy = 1;
	node->done = 0;
	pid = lets_spawn_end("nn", step, ended, r);
	if (pid < 0) {
		free(r);
		node->busy = 0;
		strcpy(node->answer, "nn: no task\n");
		node->done = 1;
	}
	return pid;
}

/* ---- the node ---- */

static int n_write(void *args, void *buffer, unsigned int length)
{
	run_t *r = alloc_run();

	(void)args;
	if (!r)
		return -1;
	if (length > NN_TEXT_MAX)
		length = NN_TEXT_MAX;
	memcpy(r->n.text, buffer, length);
	r->n.text[length] = 0;
	return start(r, 0, 0) < 0 ? -1 : (int)length;
}

static int n_read(void *args, void *buffer, unsigned int length)
{
	unsigned *at = vfs_position(), size;

	(void)args;
	if (!node->done)
		return 0;
	size = (unsigned)strlen(node->answer);
	if (*at >= size)
		return 0;
	if (length > size - *at)
		length = size - *at;
	memcpy(buffer, node->answer + *at, length);
	*at += length;
	return (int)length;
}

static int n_lseek(void *args, off_t offset, int whence)
{
	(void)args;
	return vfs_position_seek((unsigned)strlen(node->answer), offset, whence);
}

static int n_poll(void *args, int events)
{
	(void)args;
	return node->done ? (events & POLLIN) : 0;
}

/* WORDS joined into the run's own text (nothing big on the caller's stack: the DiRo6's is small) */
static int ask(int argc, char *argv[], int verbose, int act, int yes)
{
	run_t *r;
	unsigned len = 0;
	int pid;

	if (node->busy) {
		printf("nn: busy (one sentence at a time)\n");
		return -1;
	}
	r = alloc_run();
	if (!r) {
		printf("%s", node->answer);
		return -1;
	}
	for (int i = 0; i < argc; i++) {
		size_t l = strlen(argv[i]);

		if (len + l + 1 > NN_TEXT_MAX)
			break;
		if (len)
			r->n.text[len++] = ' ';
		memcpy(r->n.text + len, argv[i], l);
		len += (unsigned)l;
	}
	r->n.text[len] = 0;
	fsync(1);
	r->act = (uint8_t)act;
	r->yes = (uint8_t)yes;
	pid = start(r, 1, verbose);
	if (pid < 0) {
		printf("%s", node->answer);
		return -1;
	}
	shell_wait(&task_table[pid]);
	return 0;
}

static int nn_command(void *args, int argc, char *argv[]);

/* `nn ...` typed once /dev/nn exists runs the node (as a pin's name does): the same command */
static int n_execute(void *args, int argc, char *argv[])
{
	return nn_command(args, argc, argv);
}

static const vfs_handler_t handlers = {
	.write_handler = n_write,
	.read_handler = n_read,
	.lseek_handler = n_lseek,
	.execute_handler = n_execute,
	.poll_handler = n_poll,
};

/* ---- the chat: nn -i [-y] (shell_take()) ---- */

/* a typed LINE: exit / quit / q ends the chat (0); y / n do or drop what was asked; else the
   sentence goes to nn -x [-y] (the shell waits for its answer as for a typed nn) */
static int chat(char *line, int yes)
{
	char *av[NN_TMAX + 3];
	int k = 0;

	av[k++] = "nn";
	av[k++] = "-x";
	if (yes)
		av[k++] = "-y";
	for (char *p = line; *p && k < (int)(sizeof(av) / sizeof(av[0]));) {
		while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
			*p++ = 0;
		if (!*p)
			break;
		av[k++] = p;
		while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n')
			p++;
	}
	if (k == 2 + yes)
		return 1;
	if (k == 3 + yes) {
		const char *w = av[2 + yes];

		if (strcmp(w, "exit") == 0 || strcmp(w, "quit") == 0 || strcmp(w, "q") == 0) {
			printf("nn: chat ended\n");
			return 0;
		}
		if (!yes && (strcmp(w, "y") == 0 || strcmp(w, "yes") == 0)) {
			av[1] = "-y";
			nn_command(NULL, 2, av);
			return 1;
		}
		if (!yes && (strcmp(w, "n") == 0 || strcmp(w, "no") == 0)) {
			if (node)
				node->pending[0] = 0;
			printf("nn: dropped\n");
			return 1;
		}
	}
	if (av[2 + yes][0] == '-') {
		printf("nn: a sentence, not an option (exit leaves)\n");
		return 1;
	}
	nn_command(NULL, k, av);
	return 1;
}

static int chat_ask(char *line)
{
	return chat(line, 0);
}

static int chat_yes(char *line)
{
	return chat(line, 1);
}

/* ---- the command ---- */

static int nn_command(void *args, int argc, char *argv[])
{
	(void)args;
	if (argc >= 3 && strcmp(argv[1], "-m") == 0) {
		const char *work = argc == 5 && strcmp(argv[3], "-w") == 0 ? argv[4] : "";
		char magic[4];
		int fd;

		if ((argc != 3 && argc != 5) || strlen(argv[2]) >= PATH_MAX_NN || strlen(work) >= PATH_MAX_NN) {
			printf("usage: nn -m MODEL [-w WORK] (paths up to %d characters)\n", PATH_MAX_NN - 1);
			return -1;
		}
		fd = open(argv[2], O_RDONLY, 0);
		if (fd < 0 || read(fd, magic, 4) != 4 || memcmp(magic, "NN1T", 4) != 0) {
			if (fd >= 0)
				close(fd);
			printf("nn: %s is not a model (NN1T)\n", argv[2]);
			return -1;
		}
		close(fd);
		if (!node) {
			node = malloc(sizeof(*node));
			if (!node) {
				printf("nn: no memory\n");
				return -1;
			}
			memset(node, 0, sizeof(*node));
			if (vfs_node_create("nn", false, NULL, &handlers) < 0) {
				free(node);
				node = NULL;
				printf("nn: no node (LETS_STORAGE nodes?)\n");
				return -1;
			}
		} else if (node->busy) {
			printf("nn: busy\n");
			return -1;
		}
		strcpy(node->model, argv[2]);
		strcpy(node->work, work);
		return 0;
	}
	if (!node) {
		/* a usual command: the first `nn WORDS` takes the model where every board keeps it */
		char *m[] = { "nn", "-m", NN_DEFAULT_MODEL, "-w", NN_DEFAULT_WORK };

		if (nn_command(args, 5, m) < 0)
			return -1;
	}
	if (argc == 1) {
		printf("nn: model %s, work file %s; last: %s%s(%u ms)\n", node->model,
		       node->work[0] ? node->work : "none (RAM only)", node->busy ? "working " : "",
		       node->done ? node->answer : "none\n", (unsigned)node->ms);
		return 0;
	}
	{
		int i = 1, verbose = 0, act = 0, yes = 0, talk = 0;

		for (; i < argc && argv[i][0] == '-' && argv[i][1] && !argv[i][2]; i++) {
			if (argv[i][1] == 'v')
				verbose = 1;
			else if (argv[i][1] == 'x')
				act = 1;
			else if (argv[i][1] == 'y')
				yes = 1;
			else if (argv[i][1] == 'i')
				talk = 1;
			else
				break;
		}
		if (talk) {
			/* nn -i [-y]: a chat; each typed line is a sentence for nn -x (-y: done at once) */
			if (i < argc || verbose) {
				printf("usage: nn -i [-y]\n");
				return -1;
			}
			if (shell_take(yes ? chat_yes : chat_ask, yes ? "nn -y$ " : "nn$ ") < 0) {
				printf("nn -i: only typed at a shell\n");
				return -1;
			}
			/* "%s": a literal format, so smart-io links no full vfprintf */
			printf("%s", yes ? "nn: chat, each sentence done at once; exit or Ctrl-C leaves\n"
					 : "nn: chat, each sentence asked first (y does it, n drops it); exit or Ctrl-C leaves\n");
			return 0;
		}
		if (i < argc && argv[i][0] == '-') {
			printf("usage: nn [-v] [-x [-y]] WORDS... | nn -y | nn -i [-y] | nn -m MODEL [-w WORK] | nn\n");
			return -1;
		}
		if (i == argc && yes) {
			/* nn -y: do what nn -x asked */
			void *scratch;
			int k;

			if (!node->pending[0]) {
				printf("nn: nothing asked (nn -x WORDS first)\n");
				return -1;
			}
			scratch = malloc(NN_ACT_SCRATCH);
			if (!scratch) {
				printf("nn: no memory\n");
				return -1;
			}
			k = nn_act(node->pending, 1, node->pending, scratch);
			free(scratch);
			return k;
		}
		if (i == argc) {
			printf("usage: nn [-v] [-x [-y]] WORDS...\n");
			return -1;
		}
		return ask(argc - i, argv + i, verbose, act || yes, yes);
	}
}

int nn_lets_initialize(void)
{
	return vfs_register_app("/opt/nn", nn_command);
}
