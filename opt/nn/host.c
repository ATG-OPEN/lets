/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * nn-host: nn.c on Linux / macOS, for the tests (Makefile) and to try a model before a board
 * gets it.
 *
 *   nn-host [-w WORK] [-v] [-s] MODEL [WORDS...]   the answer to WORDS, else to each line of stdin
 *   -w WORK   rows in the work file WORK (as a board short of RAM); default RAM
 *   -v        also each word and its tag, the action and the condition (for train/check.py)
 *   -s        the steps nn_step() took
 */
#define _POSIX_C_SOURCE 200112L
#include "nn.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -w: the rows' RAM refused, as on a board without heap room (nn.c NN_MALLOC) */
void *nn_host_malloc(size_t size)
{
	return getenv("NN_NO_RAM") ? NULL : malloc(size);
}

static int one(const char *model, const char *work, const char *text, int verbose, int steps)
{
	static nn_t n;
	int r = nn_start(&n, model, work, text), k = 0;

	while (r == 0 && (r = nn_step(&n)) == 1) {
		k++;
		r = 0;
	}
	if (verbose && r == 0) {
		char w[32];

		for (unsigned i = 0; i < n.n; i++) {
			nn_token(&n, i, w, sizeof(w));
			printf("%s%s/%s", i ? " " : "", w, nn_tag_names[n.tags[i]]);
		}
		printf(" | %u %u | ", n.act_class, n.cond_class);
	}
	printf("%s", n.answer);
	if (steps)
		printf("   (%d steps, rows in %s)", k, work ? "the work file" : "RAM");
	printf("\n");
	return r < 0 ? 1 : 0;
}

int main(int argc, char **argv)
{
	const char *work = NULL;
	int i = 1, verbose = 0, steps = 0, r = 0;
	char line[256];

	for (; i < argc && argv[i][0] == '-'; i++) {
		if (strcmp(argv[i], "-w") == 0 && i + 1 < argc)
			work = argv[++i];
		else if (strcmp(argv[i], "-v") == 0)
			verbose = 1;
		else if (strcmp(argv[i], "-s") == 0)
			steps = 1;
		else
			break;
	}
	if (i >= argc) {
		fprintf(stderr, "usage: nn-host [-w WORK] [-v] [-s] MODEL [WORDS...]\n");
		return 2;
	}
	if (work)
		setenv("NN_NO_RAM", "1", 1);
	if (i + 1 < argc) {
		size_t len = 0;

		line[0] = 0;
		for (int k = i + 1; k < argc; k++) {
			size_t l = strlen(argv[k]);

			if (len + l + 2 >= sizeof(line))
				break;
			if (len)
				line[len++] = ' ';
			memcpy(line + len, argv[k], l + 1);
			len += l;
		}
		return one(argv[i], work, line, verbose, steps);
	}
	while (fgets(line, sizeof(line), stdin)) {
		line[strcspn(line, "\r\n")] = 0;
		r |= one(argv[i], work, line, verbose, steps);
	}
	return r;
}
