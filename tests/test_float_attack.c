/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Independent tester (2026-12-02, retest): ArgScript's floats kept exactly between lines and
 * args_float() rounded once.
 * 1. args_float() against strtof() on random decimal text of up to 9 significant digits from 0.001
 *    to 1e19 (the range lib/args.c promises exact): every one equal. Longer or smaller text: no
 *    crash, at most 2 ulp off (counted, not failed: documented as "the last digit may differ").
 * 2. Hostile text: huge and tiny exponents, 40-digit mantissas, many leading zeros, a lone point,
 *    signs: no crash, finite where the value is finite, end pointer right.
 * 3. Random float chains through real ArgScript `set` lines (* + - /, literals and variables):
 *    each line's float must be the C float of the same steps, read back from the variable's text.
 */
#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../argscript/argscript.h"
#include "lets/args.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LETS_STORAGE(0, 40, 0, 0, 0, 16384);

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

static char res[8192];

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

static uint32_t seed = 12345u;

static uint32_t rnd(void)
{
	seed = seed * 1103515245u + 12345u;
	return (seed >> 8) & 0xFFFFFFu;
}

static int32_t ulps(float a, float b)
{
	int32_t x, y;

	memcpy(&x, &a, 4);
	memcpy(&y, &b, 4);
	return abs(x - y);
}

/* a random decimal of 1..digits significant digits with exponent e10 (value about 10^e10) */
static void decimal(char *t, int digits, int e10)
{
	char m[24];
	int n = 1 + (int)(rnd() % (unsigned)digits);

	m[0] = (char)('1' + rnd() % 9u);
	for (int i = 1; i < n; i++)
		m[i] = (char)('0' + rnd() % 10u);
	m[n] = '\0';
	/* m x 10^(e10 - n + 1) */
	int k = e10 - n + 1;

	if (k >= 0) {
		snprintf(t, 48, "%s", m);
		for (int i = 0; i < k; i++)
			strcat(t, "0");
	} else if (-k < n) {
		snprintf(t, 48, "%.*s.%s", n + k, m, m + n + k);
	} else {
		strcpy(t, "0.");
		for (int i = 0; i < -k - n; i++)
			strcat(t, "0");
		strcat(t, m);
	}
}

static void part1(void)
{
	int bad = 0, far = 0, near = 0, out = 0;
	char t[64];

	for (int i = 0; i < 2000000; i++) {
		int e10 = -3 + (int)(rnd() % 22u); /* 0.001 .. 1e18 */

		decimal(t, 9, e10);
		float a = args_float(t, NULL), b = strtof(t, NULL);

		if (a != b) {
			if (bad < 5)
				fprintf(stderr, "  args_float(%s) %.9g, strtof %.9g\n", t, a, b);
			bad++;
		}
	}
	CHECK(bad == 0);
	/* outside the promise: smaller, or longer text */
	for (int i = 0; i < 500000; i++) {
		int e10 = -30 + (int)(rnd() % 27u);

		decimal(t, (i & 1) ? 9 : 18, (i & 1) ? e10 : -3 + (int)(rnd() % 20u));
		float a = args_float(t, NULL), b = strtof(t, NULL);

		out++;
		if (a != b)
			near++;
		if (ulps(a, b) > 2) {
			if (far < 5)
				fprintf(stderr, "  outside: args_float(%s) %.9g, strtof %.9g (%d ulp)\n", t, a, b, ulps(a, b));
			far++;
		}
	}
	fprintf(stderr, "float attack: outside the exact range %d of %d differ from strtof, %d by more than 2 ulp\n",
		near, out, far);
	CHECK(far == 0);
}

static void part2(void)
{
	char *end;
	char z40[64];

	CHECK(isinf(args_float("1e999", NULL)) || args_float("1e999", NULL) > 3e38f);
	CHECK(args_float("1e-999", NULL) == 0);
	/* past 1e19: documented, the last digit may differ */
	CHECK(ulps(args_float("1e38", NULL), 1e38f) <= 2 && ulps(args_float("3.4028234e38", NULL), 3.4028234e38f) <= 2);
	CHECK(args_float("123456789012345678901234567890123456789", NULL) == strtof("123456789012345678901234567890123456789", NULL) ||
	      ulps(args_float("123456789012345678901234567890123456789", NULL), 1.2345679e38f) <= 2);
	memset(z40, '0', 40);
	strcpy(z40 + 40, "1.5");
	CHECK(args_float(z40, &end) == 1.5f && *end == '\0');
	CHECK(args_float("0.0000000000000000000000000000000000000000001", NULL) >= 0);
	CHECK(args_float("1.000000000000000000000000000001", NULL) == 1.0f);
	CHECK(args_float("16777217", NULL) == 16777216.0f); /* halfway: to even */
	CHECK(args_float("16777219", NULL) == 16777220.0f);
	CHECK(args_float("0.30000001192092896", NULL) == 0.3f);
	CHECK(args_float(".", &end) == 0);
	CHECK(args_float("-0", NULL) == 0 && signbit(args_float("-0", NULL)));
	CHECK(args_float("1e+5", NULL) == 100000.0f || args_float("1e+5", &end) == 1);
	CHECK(args_float("4294967296", NULL) == 4294967296.0f);
	CHECK(args_float("18446744073709551616", NULL) == 18446744073709551616.0f);
	CHECK(args_float("99999999999999999999", NULL) == 1e20f);
}

/* ---- part 3: chains through ArgScript ---- */
#define CHAINS 40
#define STEPS 6
static char script[CHAINS * STEPS * 48 + 64];
static float want[CHAINS];
static int rounds, ci_done;
static int started;

static float lit(char *t)
{
	/* a literal, never a whole number (so the line is float math) */
	int e10 = -2 + (int)(rnd() % 7u);

	decimal(t, 7, e10);
	if (strchr(t, '.') == NULL)
		strcat(t, ".5");
	return args_float(t, NULL);
}

static void build(void)
{
	char *p = script;
	char t[48];

	for (int c = 0; c < CHAINS; c++) {
		float a = lit(t);

		p += sprintf(p, "set a %s\n", t);
		for (int s = 0; s < STEPS; s++) {
			float b = lit(t);
			char op = "*+-/"[rnd() % 4u];

			a = (op == '*') ? a * b : (op == '+') ? a + b : (op == '-') ? a - b : a / b;
			p += sprintf(p, "set a $a %c %s\n", op, t);
		}
		want[c] = a;
		p += sprintf(p, "write /dev/res $a;\n");
	}
	strcpy(p, "write /dev/res .\n");
}

static int bad3, small3;

static int checks_task(void *arg, uint64_t now)
{
	if (!started) {
		char name[8];

		res[0] = '\0';
		build();
		snprintf(name, sizeof(name), "f%d", rounds);
		CHECK(argscript_start(name, script) == 0);
		started = 1;
		return 1;
	}
	if (strchr(res, '.') == NULL || res[strlen(res) - 1] != '.') {
		if (fake_us > 3000000000u) {
			fprintf(stderr, "FAIL float attack: a script did not end: [%.200s]\n", res);
			exit(1);
		}
		return 1;
	}

	char *p = res;

	for (int c = 0; c < CHAINS; c++) {
		char *e = strchr(p, ';');

		if (e == NULL) {
			fails++;
			fprintf(stderr, "FAIL float attack: chain %d missing in [%.200s]\n", c, res);
			break;
		}
		*e = '\0';
		float got = args_float(p, NULL);

		checks++;
		if (got != want[c] && !(isnan(got) && isnan(want[c]))) {
			/* below 0.001 the text may need more than args_float's exact range (documented) */
			if (fabsf(want[c]) < 0.001f || fabsf(want[c]) > 1e18f) {
				small3++;
			} else {
				if (bad3 < 5)
					fprintf(stderr, "  chain %d: ArgScript %s, C %.9g\n", c, p, want[c]);
				bad3++;
				fails++;
			}
		}
		p = e + 1;
	}
	ci_done += CHAINS;
	started = 0;
	if (++rounds < 250)
		return 1;
	fprintf(stderr, "float attack: %d chains of %d float lines, %d not C's float (%d more below 0.001 / over 1e18, documented)\n",
		ci_done, STEPS + 1, bad3, small3);
	fprintf(stderr, "float attack: %d checks, %d failed\n", checks, fails);
	exit(fails ? 1 : 0);
}

int main(void)
{
	part1();
	part2();
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	vfs_interpreter_set(argscript_execute);
	CHECK(vfs_node_create("res", false, NULL, &res_node) >= 0);
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
