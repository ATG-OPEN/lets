/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

#include "args.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

int args_parse(char *input, char *argv[], int max_args)
{
	int argc = 0;
	char *p = input;

	while (*p != '\0' && argc < max_args) {
		/* skip the blanks before the word */
		while (*p == ' ' || *p == '\t') {
			p++;
		}

		if (*p == '\0') {
			break;
		}

		if (*p == '"') {
			/* quoted word: up to the closing quote, blanks included */
			p++;
			argv[argc++] = p;

			while (*p != '\0' && *p != '"') {
				p++;
			}

			if (*p == '"') {
				*p = '\0';
				p++;
			}
		} else {
			/* plain word: up to the next blank */
			argv[argc++] = p;

			while (*p != '\0' && *p != ' ' && *p != '\t') {
				p++;
			}

			if (*p != '\0') {
				*p = '\0';
				p++;
			}
		}
	}

	return argc;
}

int args_parse_path(char *input, uint8_t *path, int max_length)
{
	int count = 0;
	char *p = input;

	while (*p != '\0' && count < max_length) {
		while (*p == ' ' || *p == '.') {
			p++;
		}

		if (*p == '\0') {
			break;
		}

		/* a long: 65537 is not 1 on a 16-bit int; no digits ("1.x") is no 0 */
		char *end;
		long value = strtol(p, &end, 10);

		if (end == p || value < 0 || value > 255) {
			return -1;
		}

		p = end;

		path[count++] = (uint8_t)value;
	}

	return count;
}

/*
 * m x 10^k as a float, rounded once as strtod() would when m x 10^k fits 64 bits or 10^-k fits
 * the 64-bit division (k -11..-1: every 9-digit number from 0.001 up). Else the last digit may
 * differ: a smaller number is divided further in float, a longer fraction drops digits past the
 * 9th first.
 */
static float args_scale(uint64_t m, int k)
{
	int j = (k < 0) ? -k : k;
	float place = 1;

	if (m == 0) {
		return 0;
	}

	if (k >= 0) {
		for (; j > 0 && m <= UINT64_MAX / 10u; j--) {
			m *= 10u;
		}

		while (j-- > 0) {
			place *= 10;
		}

		return (float)m * place;
	}

	for (; j > 11 && m >= 1000000000u; j--) {
		m /= 10u;
	}

	for (; j > 11; j--) {
		place *= 10;
	}

	/* m x 2^s / 10^j: a quotient of 27+ bits, its last bit set when anything is left, so (float)
	   rounds it as the exact value; x 2^-s is exact */
	uint64_t p = 1;
	float two = 1;

	while (j-- > 0) {
		p *= 10u;
	}

	for (; (m >> 63) == 0u; m <<= 1) {
		two *= 0.5f;
	}

	return (float)(m / p | ((m % p != 0u) ? 1u : 0u)) * two / place;
}

float args_float(const char *text, char **end)
{
	const char *p = text;
	bool minus = false;
	bool digits = false;
	uint64_t m = 0; /* the first 18 digits */
	int k = 0;	/* the number: m x 10^k */

	while (*p == ' ' || *p == '\t') {
		p++;
	}

	if (*p == '-' || *p == '+') {
		minus = (*p++ == '-');
	}

	for (; *p >= '0' && *p <= '9'; p++, digits = true) {
		if (m < 100000000000000000u) {
			m = m * 10u + (unsigned int)(*p - '0');
		} else {
			k++;
		}
	}

	if (*p == '.') {
		for (p++; *p >= '0' && *p <= '9'; p++, digits = true) {
			if (m < 100000000000000000u) {
				m = m * 10u + (unsigned int)(*p - '0');
				k--;
			}
		}
	}

	if (!digits) {
		if (end != NULL) {
			*end = (char *)text;
		}

		return 0;
	}

	if (*p == 'e' || *p == 'E') {
		const char *e = p + 1;
		bool small = (*e == '-');
		int exponent = 0;

		e += (*e == '-' || *e == '+') ? 1 : 0;

		if (*e >= '0' && *e <= '9') {
			for (; *e >= '0' && *e <= '9'; e++) {
				exponent = (exponent < 100) ? exponent * 10 + (*e - '0') : exponent;
			}

			k += small ? -exponent : exponent;
			p = e;
		}
	}

	if (end != NULL) {
		*end = (char *)p;
	}

	float value = args_scale(m, k);

	return minus ? -value : value;
}
