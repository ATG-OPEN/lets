/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * nn: the network of nn.h, worked out in short steps.
 *
 * The model file (train/export.py writes it; all numbers little endian):
 *
 *   0   "NN1T", u16 V, u8 C, u8 L, u8 tags (12), u8 actions (11), u8 conditions (4), u8 words
 *       trained on, u8 dil[4], i16 m0, u8 s0, 13 bytes 0                         (32 bytes)
 *   32  the word table: V rows of C int8
 *       L layers, each C outputs of: 3C int8 (the 3 rows, each C), i32 bias, i16 m, u8 s
 *       the word head: 12 x (2C int8, i32 bias)     [the word's row, the sentence]
 *       the action head: 11 x (C int8, i32 bias)    [the sentence]
 *       the condition head: 4 x (C int8, i32 bias)
 *
 * Words: the sentence in lower case is cut at blanks and punctuation; a run of < > = ! is a word
 * of its own; "5v" is two words (5, v), "led1" one. Each word is 4 rows of the table summed
 * (FNV-1a of a salt and: the word or "#" for a number; its first 3 letters; its last 3; its
 * shape, letters a, digits 9), then * m0 >> s0 into int8. Each layer: per output, the 3 rows
 * (word - d, word, word + d; 0 outside the sentence) times the weights, plus the bias, * m >> s
 * (rounded), 0..127. The sentence: the last layer's highest of each channel. The word head
 * tags each word (nn.h NN_O...), the action and condition heads the sentence. Integer only.
 */
#define _DEFAULT_SOURCE
#include "nn.h"

#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define HEAD 32u

#ifndef NN_MALLOC
#define NN_MALLOC malloc
#else
void *NN_MALLOC(size_t size);
#endif

enum { S_EMBED, S_CONV, S_WORDS, S_SENTENCE, S_DONE };

const char *const nn_tag_names[NN_TAGS] = { "O", "OBJ", "VAL", "UNIT", "COBJ", "CVAL", "CUNIT", "DVAL", "DUNIT",
					     "COUNT", "WVAL", "WUNIT" };
const char *const nn_act_names[NN_ACTS] = { "unknown", "on", "off", "toggle", "get", "set", "pulse", "list",
						"follow", "inverse", "cancel" };
static const char *const cond_names[NN_CONDS] = { "", ">", "<", "=" };

/* ---- the file ---- */

static uint32_t le32(const int8_t *b)
{
	const uint8_t *u = (const uint8_t *)b;

	return (uint32_t)u[0] | (uint32_t)u[1] << 8 | (uint32_t)u[2] << 16 | (uint32_t)u[3] << 24;
}

static uint32_t at_conv(const nn_t *n, uint8_t layer)
{
	uint32_t c = n->h.c;

	return HEAD + (uint32_t)n->h.v * c + (uint32_t)layer * c * (3u * c + 7u);
}

static uint32_t at_words(const nn_t *n)
{
	return at_conv(n, n->h.l);
}

static uint32_t at_sentence(const nn_t *n)
{
	return at_words(n) + (uint32_t)NN_TAGS * (2u * n->h.c + 4u);
}

static int get(nn_t *n, uint32_t at, void *buf, unsigned size)
{
	if (lseek(n->model, (off_t)at, SEEK_SET) != (off_t)at)
		return -1;
	return read(n->model, buf, size) == (int)size ? 0 : -1;
}

static int next(nn_t *n, void *buf, unsigned size)
{
	return read(n->model, buf, size) == (int)size ? 0 : -1;
}

/* ---- the rows between layers: RAM or the work file ---- */

static int row_get(nn_t *n, uint8_t buf, int t, int8_t *dst)
{
	uint32_t at = ((uint32_t)buf * NN_TMAX + (uint32_t)t) * n->h.c;

	if (t < 0 || t >= n->n) {
		memset(dst, 0, n->h.c);
		return 0;
	}
	if (n->act) {
		memcpy(dst, n->act + at, n->h.c);
		return 0;
	}
	if (lseek(n->work, (off_t)at, SEEK_SET) != (off_t)at)
		return -1;
	return read(n->work, dst, n->h.c) == (int)n->h.c ? 0 : -1;
}

static int row_put(nn_t *n, uint8_t buf, int t, const int8_t *src)
{
	uint32_t at = ((uint32_t)buf * NN_TMAX + (uint32_t)t) * n->h.c;

	if (n->act) {
		memcpy(n->act + at, src, n->h.c);
		return 0;
	}
	if (lseek(n->work, (off_t)at, SEEK_SET) != (off_t)at)
		return -1;
	return write(n->work, (void *)src, n->h.c) == (int)n->h.c ? 0 : -1;
}

/* acc * m >> s, rounded, into lo..127 */
static int8_t rq(int32_t acc, int16_t m, uint8_t s, int8_t lo)
{
	int64_t p = (int64_t)acc * m;

	if (s > 0)
		p = (p + ((int64_t)1 << (s - 1))) >> s;
	if (p > 127)
		return 127;
	if (p < lo)
		return lo;
	return (int8_t)p;
}

/* ---- words ---- */

static int kind(char ch)
{
	if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '.' || ch == '_' || ch == '%' ||
	    ch == '-')
		return 1;
	if (ch == '<' || ch == '>' || ch == '=' || ch == '!')
		return 2;
	return 0;
}

static int is_digit(char ch)
{
	return ch >= '0' && ch <= '9';
}

static int is_number(const char *s, unsigned len)
{
	unsigned i = 0;

	while (i < len && is_digit(s[i]))
		i++;
	if (i == 0)
		return 0;
	if (i == len)
		return 1;
	if (s[i] != '.' || i + 1 == len)
		return 0;
	for (i++; i < len; i++)
		if (!is_digit(s[i]))
			return 0;
	return 1;
}

static void add_word(nn_t *n, unsigned at, unsigned len)
{
	if (len == 0 || n->n >= NN_TMAX)
		return;
	n->at[n->n] = (uint8_t)at;
	n->len[n->n] = (uint8_t)len;
	n->n++;
}

static void words(nn_t *n)
{
	const char *s = n->text;
	unsigned size = (unsigned)strlen(s), i = 0;

	n->n = 0;
	while (i < size) {
		int k = kind(s[i]);
		unsigned j = i, d;

		if (k == 0) {
			i++;
			continue;
		}
		while (j < size && kind(s[j]) == k)
			j++;
		if (k == 2) {
			add_word(n, i, j - i);
			i = j;
			continue;
		}
		{
			unsigned a = i, b = j;

			while (a < b && (s[a] == '.' || s[a] == '-'))
				a++;
			while (b > a && (s[b - 1] == '.' || s[b - 1] == '-'))
				b--;
			/* a number and its unit: 5v, 6.5a, 500ms, 10% */
			d = a;
			while (d < b && is_digit(s[d]))
				d++;
			if (d > a && d + 1 < b && s[d] == '.' && is_digit(s[d + 1])) {
				d++;
				while (d < b && is_digit(s[d]))
					d++;
			}
			if (d > a && d < b) {
				unsigned e = d;

				while (e < b && ((s[e] >= 'a' && s[e] <= 'z') || s[e] == '%'))
					e++;
				if (e == b) {
					add_word(n, a, d - a);
					add_word(n, d, b - d);
					i = j;
					continue;
				}
			}
			add_word(n, a, b - a);
		}
		i = j;
	}
}

static uint32_t fnv(char salt, const char *s, unsigned len)
{
	uint32_t h = 2166136261u;

	h = (h ^ (uint8_t)salt) * 16777619u;
	for (unsigned i = 0; i < len; i++)
		h = (h ^ (uint8_t)s[i]) * 16777619u;
	return h;
}

/* the 4 rows of word T */
static void features(const nn_t *n, unsigned t, uint32_t f[4])
{
	const char *s = n->text + n->at[t];
	unsigned len = n->len[t], k = 0;
	char shape[16];

	if (len > 15)
		len = 15;
	for (unsigned i = 0; i < len && k < sizeof(shape); i++) {
		char ch = s[i] >= 'a' && s[i] <= 'z' ? 'a' : is_digit(s[i]) ? '9' : s[i];

		if (k == 0 || shape[k - 1] != ch)
			shape[k++] = ch;
	}
	if (is_number(s, len)) {
		f[0] = fnv('w', "#", 1);
		f[1] = fnv('p', "#", 1);
		f[2] = fnv('s', "#", 1);
	} else {
		unsigned m = len < 3 ? len : 3;

		f[0] = fnv('w', s, len);
		f[1] = fnv('p', s, m);
		f[2] = fnv('s', s + len - m, m);
	}
	f[3] = fnv('h', shape, k);
	for (int i = 0; i < 4; i++)
		f[i] %= n->h.v;
}

void nn_token(const nn_t *n, unsigned i, char *buf, unsigned size)
{
	unsigned len = i < n->n ? n->len[i] : 0;

	if (size == 0)
		return;
	if (len > size - 1)
		len = size - 1;
	memcpy(buf, n->text + (i < n->n ? n->at[i] : 0), len);
	buf[len] = 0;
}

/* ---- the answer ---- */

static void put(nn_t *n, const char *s, unsigned len)
{
	unsigned have = (unsigned)strlen(n->answer);

	if (len > NN_ANSWER_MAX - 1 - have)
		len = NN_ANSWER_MAX - 1 - have;
	memcpy(n->answer + have, s, len);
	n->answer[have + len] = 0;
}

static void puts_(nn_t *n, const char *s)
{
	put(n, s, (unsigned)strlen(s));
}

/* the words tagged TAG joined: "led" "1" -> led1, "input" "voltage" -> input_voltage; 0 none */
static int join(nn_t *n, uint8_t tag)
{
	int last = -2, any = 0;

	for (int t = 0; t < n->n; t++) {
		const char *s = n->text + n->at[t];

		if (n->tags[t] != tag || n->len[t] == 0)
			continue;
		if (any && !(last == t - 1 && is_number(s, n->len[t]) && !is_number(n->text + n->at[last], n->len[last])))
			put(n, "_", 1);
		put(n, s, n->len[t]);
		any = 1;
		last = t;
	}
	return any;
}

typedef struct {
	const char *name;
	char unit;              /* V A C % W, or m: ms (a char, not a string: 4 B an entry, not 6) */
	int8_t scale;           /* 0: x1, -1: /1000, 1: x1000, 2: x60000, 3: x3600000 */
} unit_t;

static const unit_t units[] = {
	{ "v", 'V', 0 }, { "volt", 'V', 0 }, { "volts", 'V', 0 }, { "vdc", 'V', 0 }, { "vac", 'V', 0 },
	{ "mv", 'V', -1 }, { "millivolt", 'V', -1 }, { "millivolts", 'V', -1 },
	{ "a", 'A', 0 }, { "amp", 'A', 0 }, { "amps", 'A', 0 }, { "ampere", 'A', 0 }, { "amperes", 'A', 0 },
	{ "ma", 'A', -1 }, { "milliamp", 'A', -1 }, { "milliamps", 'A', -1 },
	{ "c", 'C', 0 }, { "deg", 'C', 0 }, { "degree", 'C', 0 }, { "degrees", 'C', 0 }, { "celsius", 'C', 0 },
	{ "%", '%', 0 }, { "percent", '%', 0 }, { "pct", '%', 0 },
	{ "w", 'W', 0 }, { "watt", 'W', 0 }, { "watts", 'W', 0 },
	{ "ms", 'm', 0 }, { "msec", 'm', 0 }, { "millisecond", 'm', 0 }, { "milliseconds", 'm', 0 },
	{ "s", 'm', 1 }, { "sec", 'm', 1 }, { "secs", 'm', 1 }, { "second", 'm', 1 }, { "seconds", 'm', 1 },
	{ "m", 'm', 2 }, { "min", 'm', 2 }, { "mins", 'm', 2 }, { "minute", 'm', 2 }, { "minutes", 'm', 2 },
	{ "h", 'm', 3 }, { "hr", 'm', 3 }, { "hour", 'm', 3 }, { "hours", 'm', 3 },
};

static const unit_t *unit_of(nn_t *n, uint8_t tag)
{
	for (int t = 0; t < n->n; t++) {
		if (n->tags[t] != tag)
			continue;
		for (unsigned i = 0; i < sizeof(units) / sizeof(units[0]); i++)
			if (strlen(units[i].name) == n->len[t] && memcmp(units[i].name, n->text + n->at[t], n->len[t]) == 0)
				return &units[i];
	}
	return NULL;
}

/* the first number tagged TAG, in thousandths, scaled by its unit (DEF when it has none); 0 none */
static int value(nn_t *n, uint8_t tag, uint8_t unit_tag, int8_t def, int64_t *milli)
{
	for (int t = 0; t < n->n; t++) {
		const char *s = n->text + n->at[t];
		unsigned len = n->len[t], i = 0, f = 0;
		int64_t v = 0;
		const unit_t *u;
		int8_t scale;

		if (n->tags[t] != tag || !is_number(s, len))
			continue;
		while (i < len && s[i] != '.')
			v = v * 10 + (s[i++] - '0');
		v *= 1000;
		if (i < len)
			for (i++; i < len && f < 3; i++, f++)
				v += (s[i] - '0') * (f == 0 ? 100 : f == 1 ? 10 : 1);
		u = unit_of(n, unit_tag);
		scale = u ? u->scale : def;
		if (scale == -1)
			v /= 1000;
		else if (scale == 1)
			v *= 1000;
		else if (scale == 2)
			v *= 60000;
		else if (scale == 3)
			v *= 3600000;
		*milli = v;
		return 1;
	}
	return 0;
}

/* a word tagged TAG among WORDS (a "|" list, each "word=value"): its value, else -1 */
static int word_value(nn_t *n, uint8_t tag, const char *words)
{
	for (int t = 0; t < n->n; t++) {
		const char *p = words;

		if (n->tags[t] != tag)
			continue;
		while (*p) {
			const char *eq = strchr(p, '='), *end = strchr(p, '|');

			if (!end)
				end = p + strlen(p);
			if ((unsigned)(eq - p) == n->len[t] && memcmp(p, n->text + n->at[t], n->len[t]) == 0)
				return atoi(eq + 1);
			p = *end ? end + 1 : end;
		}
	}
	return -1;
}

static const char count_words[] = "once=1|twice=2|thrice=3|one=1|two=2|three=3|four=4|five=5|six=6|seven=7|"
				  "eight=8|nine=9|ten=10|eleven=11|twelve=12|thirteen=13|fourteen=14|"
				  "fifteen=15|sixteen=16|twenty=20|thirty=30|forty=40|fifty=50|hundred=100";
static const char state_words[] = "on=1|high=1|open=1|active=1|running=1|true=1|enabled=1|yes=1|"
				  "off=0|low=0|closed=0|inactive=0|stopped=0|false=0|disabled=0|no=0";

static void put_milli(nn_t *n, int64_t v)
{
	char b[24];
	int k = (int)sizeof(b);
	int64_t i = v / 1000, f = v % 1000;

	b[--k] = 0;
	if (f) {
		int d = 3;

		while (f % 10 == 0) {
			f /= 10;
			d--;
		}
		while (d-- > 0) {
			b[--k] = (char)('0' + f % 10);
			f /= 10;
		}
		b[--k] = '.';
	}
	do {
		b[--k] = (char)('0' + i % 10);
		i /= 10;
	} while (i && k > 0);
	puts_(n, b + k);
}

static void compose(nn_t *n)
{
	int64_t v;

	n->answer[0] = 0;
	if (n->act_class == NN_A_NONE && n->cond_class == NN_C_NONE) {
		puts_(n, "unknown");
		return;
	}
	puts_(n, nn_act_names[n->act_class]);
	if (n->act_class == NN_A_LIST || n->act_class == NN_A_CANCEL)
		return;
	put(n, " ", 1);
	if (!join(n, NN_OBJ))
		put(n, "-", 1);
	if (n->act_class == NN_A_FOLLOW || n->act_class == NN_A_INVERSE) {
		put(n, " ", 1);
		if (!join(n, NN_COBJ))
			put(n, "-", 1);
		return;
	}
	if (n->act_class != NN_A_GET && value(n, NN_VAL, NN_UNIT, 0, &v)) {
		put(n, " ", 1);
		put_milli(n, v);
	}
	if (n->act_class == NN_A_TOGGLE || n->act_class == NN_A_PULSE) {
		int k = value(n, NN_COUNT, NN_TAGS, 0, &v) ? (int)(v / 1000) : word_value(n, NN_COUNT, count_words);

		if (k > 0) {
			puts_(n, " x ");
			put_milli(n, (int64_t)k * 1000);
		}
	}
	if (value(n, NN_DVAL, NN_DUNIT, 1, &v)) {
		puts_(n, " for ");
		put_milli(n, v);
	}
	if (n->act_class != NN_A_GET && value(n, NN_WVAL, NN_WUNIT, 1, &v)) {
		puts_(n, " after ");
		put_milli(n, v);
	}
	if (n->cond_class != NN_C_NONE) {
		const unit_t *u = unit_of(n, NN_CUNIT);

		puts_(n, " if ");
		if (!join(n, NN_COBJ)) {
			if (u && u->unit != 'm') {
				put(n, "@", 1);
				put(n, &u->unit, 1);
			} else {
				put(n, "-", 1);
			}
		}
		put(n, " ", 1);
		puts_(n, cond_names[n->cond_class]);
		put(n, " ", 1);
		if (value(n, NN_CVAL, NN_CUNIT, 0, &v))
			put_milli(n, v);
		else if (word_value(n, NN_CVAL, state_words) >= 0)
			put_milli(n, (int64_t)word_value(n, NN_CVAL, state_words) * 1000); /* "is on": = 1 */
		else
			put(n, "-", 1);
	}
}

/* ---- the steps ---- */

static int fail(nn_t *n, const char *why)
{
	nn_stop(n);
	n->answer[0] = 0;
	puts_(n, "nn: ");
	puts_(n, why);
	n->stage = S_DONE;
	return -1;
}

void nn_stop(nn_t *n)
{
	if (n->model >= 0)
		close(n->model);
	if (n->work >= 0)
		close(n->work);
	free(n->act);
	n->model = n->work = -1;
	n->act = NULL;
}

int nn_start(nn_t *n, const char *model, const char *work, const char *text)
{
	int8_t b[HEAD];
	unsigned i;
	off_t end;

	if (text != n->text) {
		for (i = 0; text[i] && i < NN_TEXT_MAX; i++)
			n->text[i] = text[i];
		n->text[i] = 0;
	}
	memset((char *)n + sizeof(n->text), 0, sizeof(*n) - sizeof(n->text));
	n->model = n->work = -1;
	n->model = open(model, O_RDONLY, 0);
	if (n->model < 0)
		return fail(n, "no model file");
	if (read(n->model, b, HEAD) != (int)HEAD || memcmp(b, "NN1T", 4) != 0)
		return fail(n, "not a model (NN1T)");
	n->h.v = (uint16_t)((uint8_t)b[4] | (uint8_t)b[5] << 8);
	n->h.c = (uint8_t)b[6];
	n->h.l = (uint8_t)b[7];
	if (n->h.v == 0 || n->h.c == 0 || n->h.c > NN_CMAX || n->h.l == 0 || n->h.l > 4 || b[8] != NN_TAGS ||
	    b[9] != NN_ACTS || b[10] != NN_CONDS)
		return fail(n, "a model this build cannot run (size)");
	memcpy(n->h.dil, b + 12, 4);
	n->h.m0 = (int16_t)((uint8_t)b[16] | (uint8_t)b[17] << 8);
	n->h.s0 = (uint8_t)b[18];
	end = lseek(n->model, 0, SEEK_END);
	n->h.size = at_sentence(n) + (uint32_t)(NN_ACTS + NN_CONDS) * (n->h.c + 4u);
	if (end != (off_t)n->h.size)
		return fail(n, "model file cut short");

	for (i = 0; n->text[i]; i++)
		if (n->text[i] >= 'A' && n->text[i] <= 'Z')
			n->text[i] = (char)(n->text[i] + 32);
	words(n);
	if (n->n == 0) {
		nn_stop(n);
		puts_(n, "unknown");
		n->stage = S_DONE;
		return 0;
	}

	n->act = NN_MALLOC(2u * NN_TMAX * n->h.c);
	if (!n->act) {
		if (!work)
			return fail(n, "no memory");
		n->work = open(work, O_RDWR | O_CREAT | O_TRUNC, 0644);
		if (n->work < 0)
			return fail(n, "no work file");
		memset(n->w, 0, sizeof(n->w));
		for (i = 0; i < 2u * NN_TMAX; i++)
			if (write(n->work, n->w, n->h.c) != (int)n->h.c)
				return fail(n, "work file full");
	}
	n->stage = S_EMBED;
	return 0;
}

static int step_embed(nn_t *n)
{
	uint32_t f[4];
	unsigned c = n->h.c;

	memset(n->u.e, 0, sizeof(n->u.e));
	features(n, n->t, f);
	for (int i = 0; i < 4; i++) {
		if (get(n, HEAD + f[i] * c, n->w, c) < 0)
			return -1;
		for (unsigned k = 0; k < c; k++)
			n->u.e[k] = (int16_t)(n->u.e[k] + n->w[k]);
	}
	for (unsigned k = 0; k < c; k++)
		n->out[k] = rq(n->u.e[k], n->h.m0, n->h.s0, -127);
	if (row_put(n, 0, n->t, n->out) < 0)
		return -1;
	if (++n->t == n->n) {
		n->t = 0;
		n->layer = 0;
		n->o = 0;
		n->stage = S_CONV;
	}
	return 0;
}

static int step_conv(nn_t *n)
{
	unsigned c = n->h.c, r = 3u * c + 7u;
	uint8_t src = n->layer & 1u, d = n->h.dil[n->layer];
	int last = n->layer + 1 == n->h.l;

	if (n->o == 0) {
		if (row_get(n, src, n->t - d, n->u.win) < 0 || row_get(n, src, n->t, n->u.win + c) < 0 ||
		    row_get(n, src, n->t + d, n->u.win + 2 * c) < 0)
			return -1;
		if (lseek(n->model, (off_t)at_conv(n, n->layer), SEEK_SET) < 0)
			return -1;
		if (last && n->t == 0)
			memset(n->g, 0, sizeof(n->g));
	}
	for (int k = 0; k < NN_GROUP && n->o < c; k++, n->o++) {
		int32_t acc;
		int8_t y;

		if (next(n, n->w, r) < 0)
			return -1;
		acc = (int32_t)le32(n->w + 3 * c);
		for (unsigned i = 0; i < 3u * c; i++)
			acc += (int16_t)n->w[i] * n->u.win[i];
		y = rq(acc, (int16_t)((uint8_t)n->w[3 * c + 4] | (uint8_t)n->w[3 * c + 5] << 8), (uint8_t)n->w[3 * c + 6], 0);
		n->out[n->o] = y;
		if (last && y > n->g[n->o])
			n->g[n->o] = y;
	}
	if (n->o < c)
		return 0;
	if (row_put(n, src ^ 1u, n->t, n->out) < 0)
		return -1;
	n->o = 0;
	if (++n->t == n->n) {
		n->t = 0;
		if (++n->layer == n->h.l)
			n->stage = S_WORDS;
	}
	return 0;
}

static int step_words(nn_t *n)
{
	unsigned c = n->h.c;
	int32_t best = 0;

	if (row_get(n, n->h.l & 1u, n->t, n->out) < 0 || lseek(n->model, (off_t)at_words(n), SEEK_SET) < 0)
		return -1;
	for (int j = 0; j < NN_TAGS; j++) {
		int32_t s;

		if (next(n, n->w, 2 * c + 4) < 0)
			return -1;
		s = (int32_t)le32(n->w + 2 * c);
		for (unsigned i = 0; i < c; i++)
			s += (int16_t)n->w[i] * n->out[i] + (int16_t)n->w[c + i] * n->g[i];
		if (j == 0 || s > best) {
			best = s;
			n->tags[n->t] = (uint8_t)j;
		}
	}
	if (++n->t == n->n)
		n->stage = S_SENTENCE;
	return 0;
}

static int head(nn_t *n, int classes, uint8_t *out)
{
	unsigned c = n->h.c;
	int32_t best = 0;

	for (int j = 0; j < classes; j++) {
		int32_t s;

		if (next(n, n->w, c + 4) < 0)
			return -1;
		s = (int32_t)le32(n->w + c);
		for (unsigned i = 0; i < c; i++)
			s += (int16_t)n->w[i] * n->g[i];
		if (j == 0 || s > best) {
			best = s;
			*out = (uint8_t)j;
		}
	}
	return 0;
}

int nn_step(nn_t *n)
{
	int r = 0;

	switch (n->stage) {
	case S_EMBED:
		r = step_embed(n);
		break;
	case S_CONV:
		r = step_conv(n);
		break;
	case S_WORDS:
		r = step_words(n);
		break;
	case S_SENTENCE:
		if (lseek(n->model, (off_t)at_sentence(n), SEEK_SET) < 0 || head(n, NN_ACTS, &n->act_class) < 0 ||
		    head(n, NN_CONDS, &n->cond_class) < 0) {
			r = -1;
			break;
		}
		nn_stop(n);
		compose(n);
		n->stage = S_DONE;
		return 0;
	default:
		return n->answer[0] && memcmp(n->answer, "nn: ", 4) == 0 ? -1 : 0;
	}
	if (r < 0)
		return fail(n, "read error (model or work file)");
	return 1;
}

int nn_run(nn_t *n, const char *model, const char *work, const char *text)
{
	int r = nn_start(n, model, work, text);

	while (r == 0 && n->stage != S_DONE)
		r = nn_step(n) < 0 ? -1 : 0;
	return r;
}
