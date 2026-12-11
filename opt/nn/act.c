/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * nn -x: do what nn's answer says (README.md "Acting"). The answer's names are matched to the
 * board's nodes by /cfg/nn.words; a node's value is a float (pins, vals: 4 bytes read / written).
 *
 *   get, list, cancel   at once (cancel: stops every task nn started: rule, pulse, follow)
 *   on off toggle set   asked first: "nn: ch1en 1 ? (nn -y does it)"; done by `nn -y` (or -x -y)
 *   pulse               on, then off after the time (a task "pulse")
 *   ... x N             toggle N times / pulse N times, a step each MS (for MS; 500 ms): "pulse"
 *   ... after MS        the action MS later (a task "pulse")
 *   follow O S          a task "follow": every 0.1 s O = S (inverse: O = 1 when S <= 0.5, else 0)
 *   ... if S CMP V      a task "rule": every 0.25 s it reads S; when the condition becomes true
 *                       it does the action (once per crossing); `kill rule` stops it
 *
 * /cfg/nn.words, one line each (# a comment):
 *   skip pdu pdu24 board          words dropped from the front of a name (pdu_channel1: channel1)
 *   channel# ch#en                a name and its node(s); # is a number (1 to 3 digits), the same
 *   all_channels ch1en ch2en ...  in the node; several nodes: each of them
 *   @V vout                       a subject given by its unit
 * A name not in the file that is a node in /dev (led1) is that node.
 */
#include "nn.h"

#include "vfs/vfs.h"
#include "lib/args.h" /* args_float(): no libc float scanner */

#include <ctype.h>
#include <fcntl.h>
#include <lets-app.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#ifndef VFS_NODES
#define VFS_NODES "/cfg/nodes"          /* the nodes' descriptions (`desc`; vfs.h vfs_node_desc) */
#endif
#ifndef NN_WORDS
#define NN_WORDS "/cfg/nn.words"
#endif
#define ACT_NODES 8                     /* nodes one name may stand for */
#define ACT_NAME 12                     /* a node name the words file gives, with its 0 */
#define ACT_LINE 64

typedef struct {
	char name[ACT_NODES][ACT_NAME];
	uint8_t n;
} nodes_t;

typedef struct {                        /* the task "pulse", "rule" or "follow" */
	nodes_t out;
	char subject[ACT_NAME];
	float value, limit;
	uint32_t at;                    /* ms: the next step (after a delay, a repeat), 0 now */
	uint32_t off_at;                /* ms: a rule's pulse's end, 0 none */
	uint32_t pulse_ms;              /* a pulse's length, a repeat's step */
	uint16_t steps, done;           /* the steps of a "pulse" task: all, done */
	uint8_t act, cmp, was, kind;
} job_t;

enum { K_STEPS, K_RULE, K_FOLLOW };
/* as NN_A_* of nn.h: the words are nn.c's nn_act_names[] */
enum { A_UNKNOWN, A_ON, A_OFF, A_TOGGLE, A_GET, A_SET, A_PULSE, A_LIST, A_FOLLOW, A_INVERSE, A_CANCEL };
static const char *const tasks[] = { "pulse", "rule", "follow" }; /* by kind */

#define ACT_COUNT_MAX 1000u

static uint32_t now_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000L);
}

static int node_get(const char *name, float *v)
{
	char path[5 + ACT_NAME] = "/dev/";
	int fd, k;

	strcat(path, name);
	fd = open(path, O_RDONLY, 0);
	if (fd < 0)
		return -1;
	k = read(fd, v, sizeof(*v));
	close(fd);
	return k == (int)sizeof(*v) ? 0 : -1;
}

static int node_put(const char *name, float v)
{
	char path[5 + ACT_NAME] = "/dev/";
	int fd, k;

	strcat(path, name);
	fd = open(path, O_WRONLY, 0);
	if (fd < 0)
		return -1;
	k = write(fd, &v, sizeof(v));
	close(fd);
	return k == (int)sizeof(v) ? 0 : -1;
}

/* PATTERN against NAME: # takes 1-3 digits (into DIGITS); 1 when it matches */
static int match(const char *pattern, const char *name, char *digits)
{
	digits[0] = 0;
	while (*pattern && *name) {
		if (*pattern == '#') {
			unsigned k = 0;

			while (name[k] >= '0' && name[k] <= '9' && k < 3) {
				digits[k] = name[k];
				k++;
			}
			if (k == 0)
				return 0;
			digits[k] = 0;
			name += k;
			pattern++;
		} else if (*pattern++ != *name++) {
			return 0;
		}
	}
	return *pattern == 0 && *name == 0;
}

/* NODE with # replaced by DIGITS into OUT; -1 too long */
static int fill(const char *node, const char *digits, char *out)
{
	unsigned n = 0;

	for (; *node; node++) {
		const char *s = *node == '#' ? digits : NULL;
		size_t l = s ? strlen(s) : 1;

		if (n + l >= ACT_NAME)
			return -1;
		if (s)
			memcpy(out + n, s, l);
		else
			out[n] = *node;
		n += (unsigned)l;
	}
	out[n] = 0;
	return 0;
}

/* the next line of FD into LINE (without "\n"); 0 at the end */
static int line_of(int fd, char *line)
{
	unsigned n = 0;
	char c;
	int any = 0;

	while (read(fd, &c, 1) == 1) {
		any = 1;
		if (c == '\n')
			break;
		if (c != '\r' && n < ACT_LINE - 1)
			line[n++] = c;
	}
	line[n] = 0;
	return any;
}

/* the words of LINE (cut in place): their count */
static unsigned split(char *line, char **w, unsigned max)
{
	unsigned n = 0;
	char *p = line;

	while (n < max) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == 0 || *p == '#')
			break;
		w[n++] = p;
		while (*p && *p != ' ' && *p != '\t')
			p++;
		if (*p)
			*p++ = 0;
	}
	return n;
}

/* W (lower case) is a word of TEXT: TEXT cut at what is not a letter or digit, any case */
static int has_word(const char *text, const char *w)
{
	size_t n = strlen(w);

	while (*text) {
		const char *t = text;
		size_t k = 0;

		while (isalnum((unsigned char)*t))
			t++;
		k = (size_t)(t - text);
		if (k == n) {
			size_t i = 0;

			while (i < n && tolower((unsigned char)text[i]) == w[i])
				i++;
			if (i == n)
				return 1;
		}
		text = *t ? t + 1 : t;
	}
	return 0;
}

/* NAME by the nodes' descriptions (/cfg/nodes, `desc`; owner 2026-12-11: "turn off port power"
   without knowing the node is pp1): NAME's words (cut at '_' and between letters and digits:
   port_power2 is port, power, 2) must all be words of a node's description; every such node
   that is in /dev */
static void by_desc(const char *name, nodes_t *out, char *line)
{
	char q[32], *w[6];
	unsigned nw = 0, k = 0;
	int fd;
	float v;

	for (const char *p = name; *p && k + 2u < sizeof(q); p++) {
		int digit = isdigit((unsigned char)*p) != 0;

		if (*p == '_' || (k > 0 && q[k - 1] && digit != (isdigit((unsigned char)q[k - 1]) != 0)))
			q[k++] = 0;             /* a word ends */
		if (*p != '_')
			q[k++] = (char)tolower((unsigned char)*p);
	}
	q[k] = 0;
	/* "all" asks for every match, as no word does: all_port_power is port_power */
	for (unsigned i = 0; i < k && nw < 6u; i++)
		if (q[i] && (i == 0 || q[i - 1] == 0) && strcmp(&q[i], "all") != 0)
			w[nw++] = &q[i];
	if (nw == 0)
		return;
	fd = open(VFS_NODES, O_RDONLY, 0);
	if (fd < 0)
		return;
	while (out->n < ACT_NODES && line_of(fd, line)) {
		char *d = line;
		unsigned i;

		if (*d == '#' || *d == 0)
			continue;
		while (*d && *d != ' ' && *d != '\t')
			d++;
		if (!*d || d - line >= ACT_NAME)
			continue;
		*d++ = 0;               /* line: the node, d: its description */
		for (i = 0; i < nw && has_word(d, w[i]); i++)
			;
		if (i == nw && node_get(line, &v) == 0)
			strcpy(out->name[out->n++], line);
	}
	close(fd);
}

/* NAME's nodes: from /cfg/nn.words (skip words dropped first), else the node /dev/NAME, else the
   nodes whose descriptions have NAME's words (/cfg/nodes) */
static int resolve(const char *name, nodes_t *out, char *line)
{
	char digits[4], *w[ACT_NODES + 1];
	const char *n = name;
	int fd, pass;
	float v;

	out->n = 0;
	for (pass = 0; pass < 2; pass++) {
		fd = open(NN_WORDS, O_RDONLY, 0);
		if (fd < 0)
			break;
		while (line_of(fd, line)) {
			unsigned k = split(line, w, ACT_NODES + 1);

			if (k < 2)
				continue;
			if (pass == 0) {
				/* skip: drop each leading word of the name that is listed */
				if (strcmp(w[0], "skip") != 0)
					continue;
				for (int again = 1; again;) {
					again = 0;
					for (unsigned i = 1; i < k; i++) {
						size_t l = strlen(w[i]);

						if (strncmp(n, w[i], l) == 0 && n[l] == '_' && n[l + 1]) {
							n += l + 1;
							again = 1;
						}
					}
				}
			} else if (strcmp(w[0], "skip") != 0 && match(w[0], n, digits)) {
				for (unsigned i = 1; i < k && out->n < ACT_NODES; i++)
					if (fill(w[i], digits, out->name[out->n]) == 0)
						out->n++;
				break;
			}
		}
		close(fd);
	}
	if (out->n == 0 && strlen(name) < ACT_NAME && node_get(name, &v) == 0) {
		strcpy(out->name[0], name);
		out->n = 1;
	}
	if (out->n == 0)
		by_desc(name, out, line);
	return out->n ? 0 : -1;
}

static int act_of(const char *word)
{
	for (int i = 0; i < NN_ACTS; i++)
		if (strcmp(word, nn_act_names[i]) == 0)
			return i;
	return -1;
}

/* the action on every node (not pulse's end): prints each "NODE NEW (was OLD)" */
static void apply(const nodes_t *o, int act, float value, int print)
{
	for (unsigned i = 0; i < o->n; i++) {
		float old = 0, now;
		float v = act == A_ON || act == A_PULSE ? 1.0f : act == A_OFF ? 0.0f : value;

		node_get(o->name[i], &old);
		if (act == A_TOGGLE)
			v = old > 0.5f ? 0.0f : 1.0f;
		if (node_put(o->name[i], v) < 0) {
			if (print)
				printf("nn: %s cannot be written\n", o->name[i]);
			continue;
		}
		if (print && node_get(o->name[i], &now) == 0)
			printf("%s %.2f (was %.2f)\n", o->name[i], (double)now, (double)old);
	}
}

/* a "pulse" task's step DONE: a pulse is on (even) / off (odd), a toggle toggles, else the action */
static void step(job_t *j, int print)
{
	int a = j->act;

	if (a == A_PULSE)
		a = (j->done & 1u) ? A_OFF : A_ON;
	apply(&j->out, a, j->value, print);
}

static int job_step(void *ctx)
{
	job_t *j = ctx;
	uint32_t t = now_ms();

	if (j->kind == K_FOLLOW) {
		float s, v;

		if (node_get(j->subject, &s) == 0) {
			v = j->act == A_INVERSE ? (s > 0.5f ? 0.0f : 1.0f) : s;
			if (!j->was || v != j->value) {
				apply(&j->out, A_SET, v, 0);
				j->value = v;
				j->was = 1;
			}
		}
		return 100;
	}
	if (j->kind == K_RULE) {
		float s;
		int c = 0;

		if (j->off_at && (int32_t)(t - j->off_at) >= 0) {
			apply(&j->out, A_OFF, 0, 0);
			j->off_at = 0;
		}
		if (node_get(j->subject, &s) == 0)
			c = j->cmp == NN_C_GT ? s > j->limit : j->cmp == NN_C_LT ? s < j->limit :
			    (s - j->limit < 0.005f && j->limit - s < 0.005f);
		if (c && !j->was) {
			apply(&j->out, j->act, j->value, 0);
			if (j->act == A_PULSE)
				j->off_at = t + j->pulse_ms;
		}
		j->was = (uint8_t)c;
		return 250;
	}
	/* the sleep is an int, 16 bits on a PIC24 (a negative one ends the task): at most 30 s at a
	   time, j->at above says when the step is due */
	if (j->at && (int32_t)(t - j->at) < 0) {
		uint32_t d = j->at - t;

		return d > 30000u ? 30000 : (int)d;
	}
	step(j, 0);
	if (++j->done >= j->steps)
		return -1;
	j->at = t + j->pulse_ms;
	return j->pulse_ms > 30000u ? 30000 : (int)j->pulse_ms;
}

/* cancel: every task nn started (their rows in /proc, as kill finds them): how many */
static int cancel(void)
{
	int stopped = 0;

	for (unsigned id = 0; id < 100u; id++) {
		char row[24], *p = row + 6;
		int fd, k;

		strcpy(row, "/proc/");
		if (id >= 10u)
			*p++ = (char)('0' + id / 10u);
		*p++ = (char)('0' + id % 10u);
		*p = 0;
		fd = open(row, O_RDONLY, 0);
		k = fd < 0 ? -1 : read(fd, row, sizeof(row) - 1u);
		close(fd);
		if (k <= 4)
			continue;
		row[k] = 0;
		for (unsigned i = 0; i < sizeof(tasks) / sizeof(tasks[0]); i++) {
			size_t l = strlen(tasks[i]);

			if (strncmp(row + 4, tasks[i], l) == 0 && row[4 + l] == ' ' && kill((pid_t)id, SIGTERM) == 0) {
				stopped++;
				break;
			}
		}
	}
	return stopped;
}

static void list(char *line)
{
	int fd = open(NN_WORDS, O_RDONLY, 0);

	if (fd < 0) {
		printf("nn: no %s: names are the nodes in /dev\n", NN_WORDS);
		return;
	}
	while (line_of(fd, line))
		if (line[0] != '#' && line[0])
			printf("%s\n", line);
	close(fd);
}

typedef struct {                        /* nn_act()'s memory: the caller's (NN_ACT_SCRATCH) */
	char buf[NN_ANSWER_MAX + 1];
	char line[ACT_LINE];
	job_t j;
} scratch_t;
typedef char scratch_fits[sizeof(scratch_t) <= NN_ACT_SCRATCH ? 1 : -1];

/*
 * Does ANSWER (nn's: ACTION OBJECT [VALUE] [x N] [for MS] [after MS] [if SUBJECT CMP VALUE]; follow
 * and inverse: ACTION OBJECT SOURCE). YES: also what changes something; else that is kept in
 * PENDING (NN_ANSWER_MAX + 1) and asked. SCRATCH: NN_ACT_SCRATCH bytes of the caller's (nn's
 * finished nn_t: no heap while the network's memory is still taken). 0 done / asked, -1 not done.
 */
int nn_act(const char *answer, int yes, char *pending, void *scratch)
{
	scratch_t *m = scratch;
	job_t *j = &m->j, *run;
	char *w[14];
	unsigned n, c = 0, count = 1;
	uint32_t after = 0;
	int act;

	memset(j, 0, sizeof(*j));
	strncpy(m->buf, answer, NN_ANSWER_MAX);
	m->buf[NN_ANSWER_MAX] = 0;
	m->buf[strcspn(m->buf, "\n")] = 0;
	n = split(m->buf, w, 14);
	act = n ? act_of(w[0]) : -1;
	if (act < 0 || act == A_UNKNOWN) {
		printf("nn: not a command (%s)\n", n ? answer : "nothing");
		return -1;
	}
	if (act == A_LIST) {
		list(m->line);
		return 0;
	}
	if (act == A_CANCEL) {
		printf("nn: stopped %d task(s) (rule, pulse, follow)\n", cancel());
		return 0;
	}
	/* the words after OBJECT [VALUE]: x N, for MS, after MS, if S CMP V */
	for (unsigned k = 2; k + 1 < n; k++) {
		if (strcmp(w[k], "x") == 0)
			count = (unsigned)atoi(w[k + 1]);
		else if (strcmp(w[k], "for") == 0)
			j->pulse_ms = (uint32_t)atol(w[k + 1]);
		else if (strcmp(w[k], "after") == 0)
			after = (uint32_t)atol(w[k + 1]);
		else if (strcmp(w[k], "if") == 0 && k + 3 < n)
			c = k;
	}
	if (count == 0 || count > ACT_COUNT_MAX) {
		printf("nn: %u times? (1 to %u)\n", count, ACT_COUNT_MAX);
		return -1;
	}
	/* the condition's subject, or follow's source, first (into j->out, then only its name is kept) */
	if (c || act == A_FOLLOW || act == A_INVERSE) {
		const char *s = c ? w[c + 1] : n > 2 ? w[2] : "-";

		if (strcmp(s, "-") == 0 || resolve(s, &j->out, m->line) < 0) {
			printf("nn: no node for %s (a description: desc NODE TEXT; %s; a name in /dev)\n", s, NN_WORDS);
			return -1;
		}
		strcpy(j->subject, j->out.name[0]);
		if (c) {
			j->cmp = w[c + 2][0] == '>' ? NN_C_GT : w[c + 2][0] == '<' ? NN_C_LT : NN_C_EQ;
			j->limit = args_float(w[c + 3], NULL); /* not atof(): no libc float scanner */
		}
	}
	if (n < 2 || strcmp(w[1], "-") == 0 || resolve(w[1], &j->out, m->line) < 0) {
		printf("nn: no node for %s (a description: desc NODE TEXT; %s; a name in /dev)\n", n < 2 ? "-" : w[1], NN_WORDS);
		return -1;
	}
	if (act == A_GET) {
		for (unsigned k = 0; k < j->out.n; k++) {
			float v;

			if (node_get(j->out.name[k], &v) == 0)
				printf("%s %.2f\n", j->out.name[k], (double)v);
			else
				printf("nn: %s cannot be read\n", j->out.name[k]);
		}
		return 0;
	}
	j->act = (uint8_t)act;
	if (act == A_SET) {
		if (n < 3 || strcmp(w[2], "for") == 0 || strcmp(w[2], "if") == 0 || strcmp(w[2], "x") == 0 ||
		    strcmp(w[2], "after") == 0) {
			printf("nn: set %s to what?\n", w[1]);
			return -1;
		}
		j->value = args_float(w[2], NULL);
	}
	if ((act == A_PULSE || count > 1) && j->pulse_ms == 0)
		j->pulse_ms = 500;
	j->kind = c ? K_RULE : (act == A_FOLLOW || act == A_INVERSE) ? K_FOLLOW : K_STEPS;
	j->steps = (uint16_t)(act == A_PULSE ? 2u * count : act == A_TOGGLE ? count : 1u);

	if (!yes) {
		/* what it will do, in the board's words; nn -y does it */
		strncpy(pending, answer, NN_ANSWER_MAX);
		pending[NN_ANSWER_MAX] = 0;
		pending[strcspn(pending, "\n")] = 0;
		printf("nn: ");
		if (c)
			printf("when %s %s %s: ", j->subject, w[c + 2], w[c + 3]);
		else if (after)
			printf("in %lu ms: ", (unsigned long)after);
		for (unsigned k = 0; k < j->out.n; k++) {
			if (j->kind == K_FOLLOW)
				printf("%s = %s%s ", j->out.name[k], act == A_INVERSE ? "not " : "", j->subject);
			else if (act == A_TOGGLE)
				printf("%s toggle ", j->out.name[k]);
			else if (act == A_PULSE)
				printf("%s 1 for %lu ms ", j->out.name[k], (unsigned long)j->pulse_ms);
			else
				printf("%s %s ", j->out.name[k], act == A_ON ? "1" : act == A_OFF ? "0" : w[2]);
		}
		if (count > 1 && !c)
			printf("x %u, every %lu ms ", count, (unsigned long)j->pulse_ms);
		printf("? (nn -y does it)\n");
		return 0;
	}
	pending[0] = 0;
	if (j->kind == K_STEPS && !after) {
		step(j, 1);                     /* the first step now, said */
		if (++j->done >= j->steps)
			return 0;
		j->at = now_ms() + j->pulse_ms;
	} else if (j->kind == K_STEPS) {
		j->at = now_ms() + after;
	}
	/* a rule, a follow, the rest of a pulse or a repeat, or a delay: a task of its own (the
	   kernel frees its block when it ends or is killed) */
	run = malloc(sizeof(*run));
	if (run)
		*run = *j;
	if (!run || lets_spawn(tasks[j->kind], job_step, run) < 0) {
		free(run);
		if (j->kind == K_STEPS && j->done)
			apply(&j->out, A_OFF, 0, 1);
		printf("nn: no %s: not done%s\n", run ? "task" : "memory", j->kind == K_STEPS && j->done ?
		       " (switched back off)" : "");
		return -1;
	}
	if (c)
		printf("nn: rule: when %s %s %s; kill rule stops it\n", j->subject, w[c + 2], w[c + 3]);
	else if (j->kind == K_FOLLOW)
		printf("nn: follow: %s = %s%s; kill follow stops it\n", j->out.name[0],
		       act == A_INVERSE ? "not " : "", j->subject);
	else if (after || j->steps > 1)
		printf("nn: pulse: %u step(s) left; kill pulse stops it\n", (unsigned)(j->steps - j->done));
	return 0;
}
