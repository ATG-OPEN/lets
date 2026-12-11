/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * ArgScript interpreter (the language: docs/argscript.md).
 *
 * A script is a task. Each call runs lines for about AS_BUDGET_US, then returns, so the other
 * tasks keep running. The interpreter works directly on the source text: `pos` is the offset of
 * the next line, and blocks (if / case / while / repeat) are a small stack of offsets to jump
 * back to. Nothing is compiled or stored per line: one as_state_t per running script, with a
 * small jump cache (the targets of skips and gotos, found once, by the offset they start from).
 *
 * The source is a text in memory (argscript_start(): a string in flash), or a file read a line
 * at a time (`as`): only its path is kept, and each line is read from the file when it runs. Each
 * kind has its own reader, so a build that never calls argscript_start() does not link the first.
 * Variables take heap only once they exist: one block, grown by one entry per new variable. A
 * message port (recv / take / pack / send) takes one buffer while the script holds it; recv on
 * any other node (a tty, /dev/spi1) reads it as a stream into the same buffer.
 *
 * Each line goes through these steps:
 *   as_fetch()   copies the line to as_raw, without indentation and comment
 *   as_words()   a keyword line: its words, each $x expanded inside its word, into as_line
 *   as_expand()  a shell line: $x replaced in the text, into as_line
 *   as_step()    runs the keyword, or passes the line to system()
 */

#include "argscript.h"

#include <lets/task.h>
#include <lets/args.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#ifndef VFS_POLL
#define VFS_POLL 1 /* poll() wakes a task (LETS's default, lets/posix.h) */
#endif

/* -------------------------------------------------------------------------- */

#define AS_WAIT_MAX  30000u  /* longest single task sleep in ms */
#define AS_FILE_MAX  0xFFFFu /* a file is read where it is: offsets are 16 bits */
#define AS_BUDGET_US 4000u   /* a task call runs lines for about this long */
#define AS_JUMPS     8u	     /* jump cache entries per script (a power of 2) */
#define AS_WORDS     16u     /* most words in a keyword line */
#define AS_ARGS	     9u	     /* $1..$9 */
#define AS_MSG_MAX   160u    /* a message (a DRN payload is 1..160 bytes) */
#define AS_PATH_MAX  64u     /* the longest working directory a relative script path is put after */
#define AS_FREED     (-2)    /* as_step(): the script's state is freed already */
#define AS_REPEAT_MAX 65535u /* most rounds of a repeat (its count is 16 bits) */

#if ARGSCRIPT_LINE_SIZE > 256
#error "ARGSCRIPT_LINE_SIZE: words are found by 8-bit offsets"
#endif

/* kinds of block on the block stack */
enum {
	AS_IF = 0,
	AS_WHILE,
	AS_REPEAT,
	AS_CASE,
	AS_ELSE /* the plain else part of an if or case: no else or of may follow */
};

/* as_state_t.flags */
#define AS_F_ANSWER 1u /* the buffer holds an answer (pack): the message is gone */
#define AS_F_RECV   2u /* recv is waiting: `since` is when it started */

/* a variable; an empty name marks a free entry */
typedef struct {
	char name[ARGSCRIPT_NAME_SIZE];
	char text[ARGSCRIPT_TEXT_SIZE];
} as_var_t;

/* an open if / case / while / repeat */
typedef struct {
	uint16_t pos;	/* while: its own line, repeat: first body line */
	uint16_t count; /* repeat: rounds left */
	uint8_t type;	/* AS_IF, AS_WHILE, AS_REPEAT, AS_CASE or AS_ELSE */
} as_block_t;

/* a jump found once: from the line at `from` to the line at `to` (0: a free entry) */
typedef struct {
	uint16_t from;
	uint16_t to;
} as_jump_t;

typedef struct as_state as_state_t;

/* up to `n` bytes of the source from offset `at`, fewer at its end */
typedef unsigned int (*as_reader_t)(as_state_t *s, uint16_t at, char *buf, unsigned int n);

/* one running script: the task's argument, freed when the script ends */
struct as_state {
	as_reader_t read; /* as_read_text() or as_read_file() */
	const char *src;  /* the source in memory (a string in flash) */
	as_var_t *var;	  /* the variables: one heap block the task owns, NULL while there are none,
			     or (`run`) the copy at the end of this block */
	char *msg;	  /* the message buffer: AS_MSG_MAX bytes, then the held port's path */
	uint32_t wait;	  /* ms left to sleep */
	uint32_t since;	  /* recv: when it began to wait (ms, the clock's low 32 bits) */
	int result;	  /* $? */
	uint16_t pos;	  /* next line */
	uint16_t line;	  /* current line, for while, jumps and errors */
	int8_t port;	  /* the held port's handle, -1: none */
	int8_t dev;	  /* recv from a stream node (not a port): its handle while it waits, -1: none */
	uint8_t len;	  /* bytes in msg */
	uint8_t cur;	  /* take's cursor in msg */
	uint8_t keep;	  /* an answer under way: the message's bytes kept at the buffer's end */
	uint8_t flags;	  /* AS_F_* */
	uint8_t depth;	  /* open blocks */
	uint8_t vars;	  /* entries in var */
	uint8_t stalled;  /* reads in a row the file could not be opened for */
	uint8_t args;	  /* $# */
	uint8_t jumps;	  /* the next jump entry to fill */
	as_block_t block[ARGSCRIPT_DEPTH];
	as_jump_t jump[AS_JUMPS];
	char path[]; /* the file, from / (a file's script), then $0, $1, ... each with its 0
			(`run`: the variables' copy after them) */
};

/* one script line runs to the end within a task call, so all scripts share these */
static char as_raw[ARGSCRIPT_LINE_SIZE];
static char as_line[ARGSCRIPT_LINE_SIZE];
static uint8_t as_w[AS_WORDS]; /* a keyword line's words: their offsets in as_line */
static uint8_t as_n;	       /* how many */
static uint16_t as_lit;	       /* bit i: word i is literal (no $, no quotes): an operator can be */
static bool as_cut;	       /* the line in as_raw was longer than ARGSCRIPT_LINE_SIZE - 1 */

static int as_task(void *args, uint64_t system_time);

/* ---------------------------------- text ---------------------------------- */
/* letters, digits and '_' make a variable name */
static bool as_name_char(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
	       c == '_';
}

static bool as_blank(char c)
{
	return c == ' ' || c == '\t';
}

/* a blank or a line end: what parts the words of a text message */
static bool as_sep(uint8_t c)
{
	return as_blank((char)c) || c == '\r' || c == '\n';
}

/* whether `line` starts with the whole word `word` (the first character decides most) */
static bool as_is(const char *line, const char *word)
{
	while (*word != '\0') {
		if (*line++ != *word++) {
			return false;
		}
	}

	return *line == '\0' || as_blank(*line);
}

/* word i of the keyword line, "" past the last */
static char *as_word(unsigned int i)
{
	return (i < as_n) ? as_line + as_w[i] : as_line + ARGSCRIPT_LINE_SIZE - 1;
}

/* whether word i is the literal `t` (an operator or keyword written in the script) */
static bool as_lit_is(unsigned int i, const char *t)
{
	return i < as_n && ((as_lit >> i) & 1u) != 0u && strcmp(as_word(i), t) == 0;
}

/* words i.. as one text, a blank between them */
static char *as_join(unsigned int i)
{
	for (unsigned int j = i + 1u; j < as_n; j++) {
		as_line[as_w[j] - 1u] = ' ';
	}

	return as_word(i);
}

/* `u` as decimal text, '-' first when `minus`; in buf (12 bytes) */
static char *as_dec(char *buf, uint32_t u, bool minus)
{
	char *p = buf + 11;

	*p = '\0';

	do {
		*--p = (char)('0' + u % 10u);
		u /= 10u;
	} while (u != 0u);

	if (minus) {
		*--p = '-';
	}

	return p;
}

static char *as_itoa(char *buf, int32_t v)
{
	return as_dec(buf, (v < 0) ? 0u - (uint32_t)v : (uint32_t)v, v < 0);
}

/* -------------------------------- numbers --------------------------------- */
/*
 * A number: whole (decimal or 0x hex, int32) or not (a float). A whole number over INT32_MAX
 * (up to 0xFFFFFFFF, a u32 field) counts as a float for math, and keeps its exact bits in i
 * for pack and & |.
 */
typedef struct {
	int32_t i;
	float f;
	bool real;
	bool whole; /* written as a whole number (then real: over INT32_MAX, i its u32 bits) */
} as_num_t;

/* whether `t` is a number (and nothing else); its value in *n */
static bool as_num(const char *t, as_num_t *n)
{
	const char *p = t;
	bool minus = (*p == '-');

	p += (*p == '-' || *p == '+') ? 1 : 0;

	uint32_t u = 0;
	bool ok = (*p != '\0');
	bool hex = (p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && p[2] != '\0');

	for (p += hex ? 2 : 0; ok && *p != '\0'; p++) {
		char c = (*p >= 'A' && *p <= 'F') ? (char)(*p + ('a' - 'A')) : *p; /* A-F as a-f */
		unsigned int d = (c >= '0' && c <= '9') ? (unsigned int)(c - '0') :
				 (hex && c >= 'a' && c <= 'f') ? (unsigned int)(c - 'a' + 10) : 16u;

		ok = hex ? (d < 16u && u <= 0x0FFFFFFFu) :
			   (d < 10u && (u < 429496729u || (u == 429496729u && d <= 5u)));
		u = u * (hex ? 16u : 10u) + d;
	}

	if (ok && !(minus && u > 0x80000000u)) {
		n->i = (int32_t)(minus ? 0u - u : u);
		n->real = !minus && u > 0x7FFFFFFFu;
		n->whole = true;
		n->f = n->real ? (float)u : (float)n->i;

		return true;
	}

	char *e;

	n->f = args_float(t, &e);
	n->real = true;
	n->whole = false;
	n->i = (n->f > -2147483648.0f && n->f < 4294967296.0f) ?
		       ((n->f < 0) ? (int32_t)n->f : (int32_t)(uint32_t)n->f) : 0;

	return e != t && *e == '\0' && !as_blank(*t);
}

/* -1, 0, 1: numbers compared as numbers, anything else as text */
static int as_cmp(const char *a, const char *b)
{
	as_num_t x;
	as_num_t y;

	if (as_num(a, &x) && as_num(b, &y)) {
		/* whole numbers exactly: one over INT32_MAX (real) is above every int32 */
		if (x.whole && y.whole) {
			if (x.real != y.real) {
				return x.real ? 1 : -1;
			}

			if (x.real) {
				return ((uint32_t)x.i > (uint32_t)y.i) - ((uint32_t)x.i < (uint32_t)y.i);
			}

			return (x.i > y.i) - (x.i < y.i);
		}

		return (x.f > y.f) - (x.f < y.f);
	}

	int c = strcmp(a, b);

	return (c > 0) - (c < 0);
}

/* ------------------------------- variables -------------------------------- */
/* the i-th text after the file's path: $i ($0 the name); i = args + 1: the end of them */
static char *as_tail(const as_state_t *s, unsigned int i)
{
	char *p = (char *)s->path;

	if (s->src == NULL) {
		p += strlen(p) + 1u;
	}

	while (i-- > 0u) {
		p += strlen(p) + 1u;
	}

	return p;
}

#if ARGSCRIPT_VARS > 0
/* the size of the state with its path and arguments (a script `run` keeps its variables after) */
static size_t as_size(const as_state_t *s)
{
	return (size_t)(as_tail(s, s->args + 1u) - (const char *)s);
}

/* frees the variables' block: not the copy `run` put in the state's own block */
static void as_var_free(as_state_t *s)
{
	if ((char *)s->var != (char *)s + as_size(s)) {
		free(s->var);
	}
}
#else
#define as_var_free(s) ((void)(s)) /* no variables */
#endif

/* the variable `name`; with `create`, a new empty one when there is none */
static as_var_t *as_var(as_state_t *s, const char *name, bool create)
{
	if (ARGSCRIPT_VARS == 0) {
		return NULL; /* built without variables */
	}

	for (int i = 0; i < s->vars; i++) {
		if (strcmp(s->var[i].name, name) == 0) {
			return &s->var[i];
		}
	}

	/* a name starts with a letter or '_': $1 is an argument */
	if (!create || s->vars >= ARGSCRIPT_VARS || name[0] == '\0' || (name[0] >= '0' && name[0] <= '9') ||
	    strlen(name) >= ARGSCRIPT_NAME_SIZE) {
		return NULL;
	}

	for (const char *c = name; *c != '\0'; c++) {
		if (!as_name_char(*c)) {
			return NULL;
		}
	}

	/* one entry more: a new block for all of them, owned by the script's task */
	as_var_t *v = task_alloc((s->vars + 1u) * sizeof(as_var_t));

	if (v == NULL) {
		return NULL;
	}

	if (s->var != NULL) {
		memcpy(v, s->var, s->vars * sizeof(as_var_t));
		as_var_free(s);
	}

	s->var = v;
	v += s->vars++;
	strcpy(v->name, name);
	v->text[0] = '\0';

	return v;
}

/* stores text, cut to the variable size */
static void as_var_text(as_var_t *v, const char *text)
{
	strncpy(v->text, text, ARGSCRIPT_TEXT_SIZE - 1);
	v->text[ARGSCRIPT_TEXT_SIZE - 1] = '\0';
}

/* a float as text: the fewest digits (7, 8 or 9) that args_float() reads back as the same float,
   so a value carried from line to line in a variable stays the float C would have. The last try
   is 9 digits with an exponent: XC16's %g below 1 counts the zeros after the point as digits */
static void as_ftoa(char *t, float f)
{
	int d = 7;

	do {
		/* literal formats: XC16's smart-io then links only the %e/%g printer, not all of vfprintf */
		if (d < 10) {
			snprintf(t, ARGSCRIPT_TEXT_SIZE, "%.*g", d, (double)f);
		} else {
			snprintf(t, ARGSCRIPT_TEXT_SIZE, "%.8e", (double)f);
		}
	} while (args_float(t, NULL) != f && ++d <= 10);
}

/* stores a number as text: a whole one exactly, a float by as_ftoa() */
static void as_var_num(as_var_t *v, const as_num_t *n)
{
	char b[12];

	if (n->real) {
		as_ftoa(v->text, n->f);
	} else {
		as_var_text(v, as_itoa(b, n->i));
	}
}

/* --------------------------------- source --------------------------------- */

#ifndef ARGSCRIPT_NO_TEXT
/* the source in memory (a board that never calls argscript_start() defines ARGSCRIPT_NO_TEXT:
   XC16 keeps this function, a handle target, even when its only user is dropped) */
static unsigned int as_read_text(as_state_t *s, uint16_t at, char *buf, unsigned int n)
{
	unsigned int k = 0;

	for (const char *p = s->src + at; k < n && p[k] != '\0'; k++) {
		buf[k] = p[k];
	}

	return k;
}
#endif

/*
 * The file is open only inside one task call of its script, by the path it had where the script
 * started: opened at the first line read, closed at the call's end and before a command runs
 * (the command may change the file, or need the handle). So the lines one call reads - and every
 * line a first skip or goto passes - cost one open, and a file system that keeps its place in an
 * open file (tfs: the block chain) reads them in order instead of finding each one from the
 * file's start; between calls the script holds no handle. A read brings a whole line's room
 * (ARGSCRIPT_LINE_SIZE - 1 bytes); the short lines it holds are not read again. One script line
 * runs at a time, so one handle and one read-ahead serve all scripts.
 */
static int as_fd = -1;
static const as_state_t *as_fd_of;

/* what the last read brought (a line is asked for whole, ARGSCRIPT_LINE_SIZE - 1 bytes, but most
   lines are short): the next lines come from here while they end in it */
static char as_ahead[ARGSCRIPT_LINE_SIZE];
static uint16_t as_ahead_at;
static uint16_t as_ahead_n;

static void as_file_close(void)
{
	if (as_fd >= 0) {
		close(as_fd);
		as_fd = -1;
	}

	as_fd_of = NULL;
	as_ahead_n = 0;
}

static unsigned int as_read_file(as_state_t *s, uint16_t at, char *buf, unsigned int n)
{
	if (as_fd_of != s) {
		as_file_close();
		as_fd = open(s->path, O_RDONLY, 0);
		as_fd_of = (as_fd >= 0) ? s : NULL;
		/* one cache for every script: nobody's, closed here when another script reads (owned by
		   this task, a kill would close it and leave as_fd naming a handle someone reopens) */
		ioctl(as_fd, LETS_IOC_GIVE, -1);
	}

	/* gone, or no heap for the handle now: counted, as_task() tries again */
	s->stalled = (as_fd < 0) ? (uint8_t)(s->stalled + 1u) : 0u;

	if (as_fd < 0) {
		return 0;
	}

	/* a whole line already read */
	if (at >= as_ahead_at && at < as_ahead_at + as_ahead_n) {
		unsigned int k = (unsigned int)(as_ahead_at + as_ahead_n - at);
		const char *p = as_ahead + (at - as_ahead_at);

		if (memchr(p, '\n', k) != NULL) {
			k = (k < n) ? k : n;
			memcpy(buf, p, k);

			return k;
		}
	}

	/* a file that became shorter than where the script is: its end (not its start again) */
	n = (n < sizeof(as_ahead)) ? n : (unsigned int)sizeof(as_ahead);

	int r = (lseek(as_fd, at, SEEK_SET) == (off_t)at) ? read(as_fd, as_ahead, n) : 0;

	as_ahead_at = at;
	as_ahead_n = (r > 0) ? (uint16_t)r : 0u;
	memcpy(buf, as_ahead, as_ahead_n);

	return as_ahead_n;
}

/* drops trailing blanks of as_raw[0..k) */
static unsigned int as_trim(unsigned int k)
{
	while (k > 0 && (as_raw[k - 1] == '\r' || as_blank(as_raw[k - 1]))) {
		k--;
	}

	as_raw[k] = '\0';

	return k;
}

/* the next line to as_raw without indentation, trailing blanks and a comment after it */
static bool as_fetch(as_state_t *s)
{
	uint16_t at = s->pos;
	unsigned int n = s->read(s, at, as_raw, ARGSCRIPT_LINE_SIZE - 1);

	if (n == 0) {
		return false;
	}

	s->line = at;

	unsigned int k = 0;

	while (k < n && as_raw[k] != '\n') {
		k++;
	}

	at += k;

	as_cut = false;

	if (k < n) {
		at++; /* the '\n' */
	} else if (n == ARGSCRIPT_LINE_SIZE - 1) {
		/* longer than as_raw: the rest of it is skipped; more than blanks there and the line
		   cannot run (as_words(), as_expand()), unless what was cut is a comment */
		char c = 0;

		while (c != '\n' && s->read(s, at, &c, 1) == 1) {
			at++;
			as_cut = as_cut || !(c == '\n' || c == '\r' || as_blank(c));
		}
	}

	k = as_trim(k);

	unsigned int b = 0;

	while (as_blank(as_raw[b])) {
		b++;
	}

	memmove(as_raw, as_raw + b, k - b + 1);
	k -= b;
	s->pos = at;

	/* a comment: '#' after a blank and before a blank or the end, not in quotes (so #$a and $#
	   are no comments); a line that starts with '#' is one whole. A quote opens only at a word's
	   start, as in as_words() */
	bool quoted = false;

	as_cut = as_cut && as_raw[0] != '#';

	for (unsigned int i = 0; as_raw[0] != '#' && i < k; i++) {
		if (as_raw[i] == '"' && (quoted || i == 0 || as_blank(as_raw[i - 1]))) {
			quoted = !quoted;
		}

		if (!quoted && as_raw[i] == '#' && as_blank(as_raw[i - 1]) &&
		    (as_raw[i + 1] == '\0' || as_blank(as_raw[i + 1]))) {
			as_trim(i);
			as_cut = false; /* what was cut is in the comment */
			break;
		}
	}

	return true;
}

/*
 * The value of the reference at *r - $name, $0..$9, $# or $? - with *r moved past it; NULL when
 * *r is no reference. `num` (12 bytes) holds a number's text.
 */
static const char *as_ref(as_state_t *s, const char **r, char *num)
{
	const char *p = *r;
	char c = p[1];

	if (p[0] != '$') {
		return NULL;
	}

	if (c == '?' || c == '#') {
		*r = p + 2;
		return as_itoa(num, (c == '?') ? s->result : s->args);
	}

	if (c >= '0' && c <= '9') {
		*r = p + 2;
		return ((unsigned int)(c - '0') <= s->args) ? as_tail(s, (unsigned int)(c - '0')) : "";
	}

	if (!as_name_char(c)) {
		return NULL;
	}

	char name[ARGSCRIPT_NAME_SIZE];
	unsigned int k = 0;
	bool longer = false; /* a name too long for a variable: none has it */

	for (p++; as_name_char(*p); p++) {
		if (k < ARGSCRIPT_NAME_SIZE - 1) {
			name[k++] = *p;
		} else {
			longer = true;
		}
	}

	name[k] = '\0';
	*r = p;

	as_var_t *v = longer ? NULL : as_var(s, name, false);

	return (v == NULL) ? "" : v->text;
}

/* adds `len` bytes to as_line at *n (and room for a 0 after them): -1 when they do not fit */
static int as_add(unsigned int *n, const char *add, size_t len)
{
	if (*n + len + 1u > ARGSCRIPT_LINE_SIZE) {
		return -1;
	}

	memcpy(as_line + *n, add, len);
	*n += (unsigned int)len;

	return 0;
}

/* a shell line: as_raw to as_line with each reference replaced by its text */
static int as_expand(as_state_t *s)
{
	const char *r = as_raw;
	unsigned int n = 0;
	char num[12];

	if (as_cut) {
		return -1;
	}

	while (*r != '\0') {
		const char *add = as_ref(s, &r, num);

		if ((add == NULL) ? as_add(&n, r++, 1) : as_add(&n, add, strlen(add))) {
			return -1;
		}
	}

	as_line[n] = '\0';

	return 0;
}

/*
 * A keyword line: as_raw split into words first, then each reference expanded inside its word,
 * into as_line (word after word, each with its 0). A "quoted" word may be empty or hold blanks;
 * the value of $x is one word whatever it holds.
 */
static int as_words(as_state_t *s)
{
	const char *r = as_raw;
	unsigned int n = 0;
	unsigned int k = 0;
	char num[12];

	as_lit = 0;

	if (as_cut) {
		return -1;
	}

	for (;;) {
		while (as_blank(*r)) {
			r++;
		}

		if (*r == '\0') {
			break;
		}

		if (k >= AS_WORDS) {
			return -1;
		}

		char end = ' ';
		bool lit = true;

		if (*r == '"') {
			end = '"';
			lit = false;
			r++;
		}

		as_w[k] = (uint8_t)n;

		while (*r != '\0' && *r != end && !(end == ' ' && *r == '\t')) {
			const char *add = as_ref(s, &r, num);

			lit = lit && (add == NULL);

			if ((add == NULL) ? as_add(&n, r++, 1) : as_add(&n, add, strlen(add))) {
				return -1;
			}
		}

		r += (*r != '\0') ? 1 : 0; /* the closing quote, or the blank */

		/* its 0: as_add() kept room for it only when it added (not for a "") */
		if (n >= ARGSCRIPT_LINE_SIZE) {
			return -1;
		}

		as_line[n++] = '\0';
		as_lit |= (uint16_t)((lit ? 1u : 0u) << k);
		k++;
	}

	as_n = (uint8_t)k;
	as_line[ARGSCRIPT_LINE_SIZE - 1] = '\0'; /* as_word() past the last */

	return 0;
}

/* -------------------------------- keywords -------------------------------- */

/* the keywords, in the order of the AS_K_* values below */
static const char *const as_keywords[] = {
	"set",	 "if",	 "else", "end",	 "while", "repeat", "break", "goto", "wait", "read", "get",
	"put",	 "write", "run", "exit", "case",  "of",	    "recv",  "take", "pack", "send",
};

enum {
	AS_K_SET = 0,
	AS_K_IF,
	AS_K_ELSE,
	AS_K_END,
	AS_K_WHILE,
	AS_K_REPEAT,
	AS_K_BREAK,
	AS_K_GOTO,
	AS_K_WAIT,
	AS_K_READ,
	AS_K_GET,
	AS_K_PUT,
	AS_K_WRITE,
	AS_K_RUN,
	AS_K_EXIT,
	AS_K_CASE,
	AS_K_OF,
	AS_K_RECV,
	AS_K_TAKE,
	AS_K_PACK,
	AS_K_SEND,
	AS_K_COUNT
};

/* the keyword `line` starts with, -1: none (a command) */
static int as_keyword(const char *line)
{
	for (int k = 0; k < AS_K_COUNT; k++) {
		if (as_is(line, as_keywords[k])) {
			return k;
		}
	}

	return -1;
}

/* ---------------------------------- jumps --------------------------------- */

/* where the jump from the line at `from` goes, 0: not known yet */
static uint16_t as_jump_get(const as_state_t *s, uint16_t from)
{
	for (unsigned int i = 0; i < AS_JUMPS; i++) {
		if (s->jump[i].to != 0u && s->jump[i].from == from) {
			return s->jump[i].to;
		}
	}

	return 0;
}

/* a jump found: it takes the oldest entry */
static void as_jump_put(as_state_t *s, uint16_t from, uint16_t to)
{
	as_jump_t *j = &s->jump[s->jumps++ & (AS_JUMPS - 1u)];

	j->from = from;
	j->to = to;
}

/*
 * From the current line on to the next else / of / end of its block (the blocks inside passed
 * over), which is then in as_raw: its keyword, or -1 at the end of the script. Found once per
 * line, then taken from the jump cache.
 */
static int as_hop(as_state_t *s)
{
	uint16_t from = s->line;
	uint16_t to = as_jump_get(s, from);

	if (to != 0u) {
		s->pos = to;
		return as_fetch(s) ? as_keyword(as_raw) : -1;
	}

	int depth = 0;

	while (as_fetch(s)) {
		int k = as_keyword(as_raw);

		if (k == AS_K_IF || k == AS_K_WHILE || k == AS_K_REPEAT || k == AS_K_CASE) {
			depth++;
		} else if (k == AS_K_END && depth > 0) {
			depth--;
		} else if ((k == AS_K_END || k == AS_K_ELSE || k == AS_K_OF) && depth == 0) {
			as_jump_put(s, from, s->line);
			return k;
		}
	}

	return -1;
}

/* prints the line number and the message; returns -1 (stops the script) */
static int as_error(as_state_t *s, const char *msg)
{
	uint16_t at = s->line;
	unsigned int line = 1;

	/* the lines before it, read again from the start (the script stops here) */
	for (s->pos = 0; s->pos < at && as_fetch(s); line++) {
	}

	printf("%s line %u: %s\n", as_tail(s, 0), line, msg); /* the script's name ($0), not "-as" */

	return -1;
}

/* whether the else line in as_raw is an `else if` */
static bool as_else_if(void)
{
	const char *p = as_raw + 4;

	while (as_blank(*p)) {
		p++;
	}

	return as_is(p, "if");
}

/* the else / of (keyword k) just fetched in a block of `type`: an error where it cannot be (an of
   outside a case, an else if in a case, anything after the plain else) */
static int as_part(as_state_t *s, int k, uint8_t type)
{
	bool ok = (k == AS_K_OF) ? type == AS_CASE : (type == AS_IF || (type == AS_CASE && !as_else_if()));

	return ok ? 0 : as_error(s, (k == AS_K_OF) ? "of without case" : "else without if");
}

/* the block type after the part (keyword k) just fetched in a block of `type` */
static uint8_t as_after(int k, uint8_t type)
{
	return (k == AS_K_ELSE && !as_else_if()) ? AS_ELSE : type;
}

/* the next else / of / end of a block of `type` (fetched): its keyword, or -1 after the error
   (missing end, or a part that cannot be there) */
static int as_next_part(as_state_t *s, uint8_t type)
{
	int k = as_hop(s);

	if (k == AS_K_END) {
		return k;
	}

	if (k < 0) {
		return as_error(s, "missing end");
	}

	return (as_part(s, k, type) < 0) ? -1 : k;
}

/* past the end of the current block of `type` (its else / of parts passed over) */
static int as_over(as_state_t *s, uint8_t type)
{
	for (;;) {
		int k = as_next_part(s, type);

		if (k == AS_K_END || k < 0) {
			return (k < 0) ? -1 : 0;
		}

		type = as_after(k, type);
	}
}

/* moves to the line after :name; drops the open blocks. A literal name is kept in the jump cache */
static int as_label(as_state_t *s, const char *name, bool lit)
{
	uint16_t from = s->line;
	uint16_t to = lit ? as_jump_get(s, from) : 0u;

	s->depth = 0;

	if (to != 0u) {
		s->pos = to;
		return 0;
	}

	s->pos = 0;

	while (as_fetch(s)) {
		if (as_raw[0] == ':' && strcmp(as_raw + 1, name) == 0) {
			if (lit) {
				as_jump_put(s, from, s->pos);
			}

			return 0;
		}
	}

	s->line = from; /* the error names the goto */

	return -1;
}

/* ------------------------------- statements ------------------------------- */

/* one term from word *i on: A, A OP B, A in LO..HI. 1 true, 0 false, -1 bad */
static int as_term(unsigned int *i)
{
	unsigned int k = *i;
	const char *a = as_word(k);
	as_num_t x;

	/* a truth test: not empty and not 0 */
	if (k + 1u >= as_n || as_lit_is(k + 1u, "and") || as_lit_is(k + 1u, "or")) {
		*i = k + 1u;
		return a[0] != '\0' && !(as_num(a, &x) && x.f == 0);
	}

	*i = k + 3u;

	if (k + 2u >= as_n || ((as_lit >> (k + 1u)) & 1u) == 0u) {
		return -1; /* an operator is written, not expanded */
	}

	const char *op = as_word(k + 1u);
	char *b = as_word(k + 2u);

	if (strcmp(op, "in") == 0) {
		/* the first "..": strchr, as strstr links ~1.1 KB of libc for this one search */
		char *d = b;

		while ((d = strchr(d, '.')) != NULL && d[1] != '.') {
			d++;
		}
		as_num_t lo;

		if (d == NULL) {
			return -1;
		}

		*d = '\0';

		if (!as_num(b, &lo) || !as_num(d + 2, &lo)) {
			return -1;
		}

		return as_num(a, &x) && as_cmp(b, a) <= 0 && as_cmp(a, d + 2) <= 0;
	}

	/* the operators, and the outcomes each is true for: bit 0 less, bit 1 equal, bit 2 greater */
	static const char ops[][3] = {"==", "!=", "<", ">", "<=", ">="};
	static const uint8_t when[] = {2u, 5u, 1u, 4u, 3u, 6u};

	int c = as_cmp(a, b);

	for (unsigned int j = 0; j < sizeof(when); j++) {
		if (strcmp(op, ops[j]) == 0) {
			return (when[j] >> (c + 1)) & 1u;
		}
	}

	return -1;
}

/* the condition from word i: terms joined by and / or, left to right. 1, 0, -1 bad */
static int as_cond(unsigned int i)
{
	if (i >= as_n) {
		return -1; /* no condition */
	}

	int r = as_term(&i);

	while (r >= 0 && i < as_n) {
		bool and = as_lit_is(i, "and");

		if (!and && !as_lit_is(i, "or")) {
			return -1;
		}

		i++;

		int t = (i < as_n) ? as_term(&i) : -1;

		if (t < 0) {
			return -1;
		}

		r = and ? (r & t) : (r | t);
	}

	return r;
}

/* opens a block */
static int as_push(as_state_t *s, uint8_t type, uint16_t pos, uint16_t count)
{
	if (s->depth >= ARGSCRIPT_DEPTH) {
		return as_error(s, "too deep");
	}

	as_block_t *b = &s->block[s->depth++];

	b->type = type;
	b->pos = pos;
	b->count = count;

	return 0;
}

/* into the plain else part just fetched: an error first when more than its end follows */
static int as_else(as_state_t *s)
{
	uint16_t pos = s->pos;
	uint16_t line = s->line;
	int k = as_hop(s);

	if (k != AS_K_END) {
		return (k < 0) ? as_error(s, "missing end") : as_part(s, k, AS_ELSE);
	}

	s->pos = pos;
	s->line = line;

	return as_push(s, AS_ELSE, 0, 0);
}

/* an if whose condition is false: the first else if that holds, or the else, or past the end */
static int as_if_false(as_state_t *s)
{
	for (;;) {
		int k = as_next_part(s, AS_IF);

		if (k == AS_K_END || k < 0) {
			return (k < 0) ? -1 : 0;
		}

		if (as_words(s) < 0) {
			return as_error(s, "line too long");
		}

		int c = as_lit_is(1, "if") ? as_cond(2) : 1;

		if (c < 0) {
			return as_error(s, "bad argument");
		}

		if (c > 0) {
			return (as_after(k, AS_IF) == AS_ELSE) ? as_else(s) : as_push(s, AS_IF, 0, 0);
		}
	}
}

/* case VALUE: the first `of` that names it (as a condition compares), or the else, or past the end */
static int as_case(as_state_t *s)
{
	char x[ARGSCRIPT_TEXT_SIZE];

	strncpy(x, as_word(1), sizeof(x) - 1u);
	x[sizeof(x) - 1u] = '\0';

	for (;;) {
		int k = as_next_part(s, AS_CASE);

		if (k == AS_K_END || k < 0) {
			return (k < 0) ? -1 : 0;
		}

		if (k == AS_K_ELSE) {
			return as_else(s);
		}

		if (as_words(s) < 0) {
			return as_error(s, "line too long");
		}

		for (unsigned int i = 1; i < as_n; i++) {
			if (as_cmp(x, as_word(i)) == 0) {
				return as_push(s, AS_CASE, 0, 0);
			}
		}
	}
}

/* `end`: a repeat goes round again, a while re-checks, an if or case closes */
static int as_end(as_state_t *s)
{
	if (s->depth == 0) {
		return as_error(s, "end without block");
	}

	as_block_t *b = &s->block[s->depth - 1];

	if (b->type == AS_REPEAT && --b->count > 0) {
		s->pos = b->pos;
		return 0;
	}

	/* a while goes back to its own line and checks again */
	if (b->type == AS_WHILE) {
		s->pos = b->pos;
	}

	s->depth--;

	return 0;
}

/* leaves the innermost loop, with any ifs and cases inside it */
static int as_break(as_state_t *s)
{
	int k = s->depth - 1;

	while (k >= 0 && s->block[k].type != AS_WHILE && s->block[k].type != AS_REPEAT) {
		k--;
	}

	if (k < 0) {
		return as_error(s, "break without loop");
	}

	/* the open blocks from the innermost out to the loop, each passed to its end */
	for (int j = s->depth - 1; j >= k; j--) {
		if (as_over(s, s->block[j].type) < 0) {
			return -1;
		}
	}

	s->depth = (uint8_t)k;

	return 0;
}

/* + - * / % & |: whole numbers as int32, else float */
static int as_math(as_state_t *s, as_var_t *v, const char *a, char op, const char *b)
{
	as_num_t x;
	as_num_t y;

	if (!as_num(a, &x) || !as_num(b, &y)) {
		return as_error(s, "not a number");
	}

	if (op == '%' || op == '&' || op == '|' || (!x.real && !y.real)) {
		int32_t i = x.i;
		int32_t j = y.i;
		uint32_t u = (uint32_t)i;

		if ((op == '/' || op == '%') && j == 0) {
			return as_error(s, "divide by zero");
		}

		switch (op) {
		case '+':
			u += (uint32_t)j;
			break;
		case '-':
			u -= (uint32_t)j;
			break;
		case '*':
			u *= (uint32_t)j;
			break;
		case '/':
			u = (j == -1) ? 0u - u : (uint32_t)(i / j);
			break;
		case '%':
			u = (j == -1) ? 0u : (uint32_t)(i % j);
			break;
		case '&':
			u &= (uint32_t)j;
			break;
		default:
			u |= (uint32_t)j;
			break;
		}

		x.i = (int32_t)u;
		x.real = false;
	} else {
		if (op == '/' && y.f == 0) {
			return as_error(s, "divide by zero");
		}

		x.f = (op == '+') ? x.f + y.f : (op == '-') ? x.f - y.f : (op == '*') ? x.f * y.f : x.f / y.f;
		x.real = true;
	}

	as_var_num(v, &x);

	return 0;
}

/* set NAME A OP B (three words, a written operator in the middle) | set NAME text */
static int as_set(as_state_t *s)
{
	as_var_t *v = as_var(s, as_word(1), true);
	const char *op = as_word(3);

	if (v == NULL) {
		return as_error(s, "bad variable");
	}

	if (as_n == 5u && ((as_lit >> 3) & 1u) != 0u && op[0] != '\0' && op[1] == '\0' &&
	    strchr("+-*/%&|", op[0]) != NULL) {
		return as_math(s, v, as_word(2), op[0], as_word(4));
	}

	as_var_text(v, as_join(2));

	return 0;
}

/* the node's handle: the held port's, or one opened now (*own: close it after) */
static int as_open(as_state_t *s, const char *node, int flags, bool *own)
{
	*own = !(s->port >= 0 && strcmp(node, s->msg + AS_MSG_MAX) == 0);

	return *own ? open(node, flags, 0) : s->port;
}

/* read VAR NODE, get VAR NODE, put NODE VALUE, write NODE TEXT */
static int as_io(as_state_t *s, int k)
{
	bool in = (k == AS_K_READ || k == AS_K_GET);
	as_var_t *v = NULL;
	as_num_t f;

	if (in && (v = as_var(s, as_word(1), true)) == NULL) {
		return as_error(s, "bad variable");
	}

	if (k == AS_K_PUT && !as_num(as_word(2), &f)) {
		return as_error(s, "not a number");
	}

	bool own;
	int fd = as_open(s, as_word(in ? 2 : 1), in ? O_RDONLY : (k == AS_K_PUT) ? O_WRONLY : (O_WRONLY | O_APPEND),
			 &own);

	if (fd < 0) {
		s->result = -1;
		return 0;
	}

	if (k == AS_K_READ) {
		int n = read(fd, v->text, ARGSCRIPT_TEXT_SIZE - 1);

		s->result = n;
		n = (n < 0) ? 0 : n;

		while (n > 0 && (v->text[n - 1] == '\n' || v->text[n - 1] == '\r')) {
			n--;
		}

		v->text[n] = '\0';
	} else if (k == AS_K_GET) {
		s->result = read(fd, &f.f, sizeof(f.f));

		if (s->result == sizeof(f.f)) {
			f.real = true;
			as_var_num(v, &f);
		}
	} else if (k == AS_K_PUT) {
		s->result = write(fd, &f.f, sizeof(f.f));
	} else {
		/* decode \n in place, the text only gets shorter */
		char *t = as_join(2);
		unsigned int n = 0;

		for (char *c = t; *c != '\0'; c++) {
			if (c[0] == '\\' && c[1] == 'n') {
				t[n++] = '\n';
				c++;
			} else {
				t[n++] = *c;
			}
		}

		s->result = write(fd, t, n);
	}

	if (own) {
		close(fd);
	}

	return 0;
}

/* ------------------------------ message port ------------------------------ */

/* the field types of take and pack; 0..6 are numbers of 1 << (i / 2) bytes (f32: 4), odd ones
   signed */
static const char as_types[][5] = {"u8",   "i8",   "u16",  "i16",  "u32", "i32",
				   "f32",  "str8", "word", "text", "sum8", "xor8", "msg"};

enum {
	AS_T_F32 = 6,
	AS_T_STR8,
	AS_T_WORD,
	AS_T_TEXT,
	AS_T_SUM8, /* pack only: the sum of the bytes so far (from :N), modulo 256 */
	AS_T_XOR8, /* pack only: their XOR */
	AS_T_MSG,  /* pack only: the message received (from its byte :N), while the answer leaves it */
	AS_T_COUNT
};

/* the type named by the `len` characters at `t`, -1: none */
static int as_type(const char *t, size_t len)
{
	for (int i = 0; i < AS_T_COUNT; i++) {
		if (strncmp(t, as_types[i], len) == 0 && as_types[i][len] == '\0') {
			return i;
		}
	}

	return -1;
}

static unsigned int as_type_size(int t)
{
	return (t == AS_T_F32) ? 4u : (1u << (t / 2));
}

/*
 * recv's node, at the first try of a recv: a message port (its companion .N exists: a '.' before
 * the last element of the path) is claimed and held by the script, its buffer taken (the path kept
 * after it); any other node is a stream, open while this recv waits (s->dev), read into the buffer
 * (the held port's, or one of its own). 1: the node does not open ($? -1).
 */
static int as_attach(as_state_t *s, const char *node)
{
	size_t n = strlen(node);
	char *m = task_alloc(AS_MSG_MAX + n + 1u);

	if (m == NULL) {
		return as_error(s, "out of memory");
	}

	const char *b = strrchr(node, '/');
	size_t at = (b == NULL) ? 0u : (size_t)(b - node) + 1u;

	memcpy(m, node, at);
	m[at] = '.';
	strcpy(m + at + 1u, node + at);

	int fd = open(m, O_RDONLY, 0);
	bool port = (fd >= 0);

	if (port) {
		close(fd);

		if (s->port >= 0) {
			free(m);
			return as_error(s, "one port only");
		}
	}

	fd = open(node, O_RDWR, 0); /* a port: one owner, N opens once */

	if (port && fd < 0) {
		free(m);
		return as_error(s, "port busy");
	}

	if (s->port >= 0) {
		free(m); /* a stream read into the held port's buffer */
	} else {
		free(s->msg); /* a client's message under way */
		strcpy(m + AS_MSG_MAX, port ? node : "");
		s->msg = m;
		s->len = 0;
	}

	if (fd < 0) {
		s->result = -1;
		return 1;
	}

	/* the script task's own (it opened it): the kernel closes it also when the script is killed
	   (its state is freed with no call); a port left open was held until a reset (2026-12-02) */
	if (port) {
		s->port = (int8_t)fd;
	} else {
		s->dev = (int8_t)fd;
	}

	return 0;
}

static void as_port_close(as_state_t *s)
{
	if (s->port >= 0) {
		close(s->port);
		s->port = -1;
	}

	if (s->dev >= 0) {
		close(s->dev);
		s->dev = -1;
	}
}

/*
 * recv NODE [MS [N]]: from a message port the next message; from any other node (a stream: a tty,
 * /dev/spi1) bytes: N of them (1..160; without N: the first that come), or fewer when MS ms are
 * over. $? the length, -1 when nothing came in MS ms.
 */
static int as_recv(as_state_t *s)
{
	const char *node = as_word(1);

	if ((s->flags & AS_F_RECV) == 0u && s->dev < 0 && (s->port < 0 || strcmp(node, s->msg + AS_MSG_MAX) != 0)) {
		int r = as_attach(s, node);

		if (r != 0) {
			return (r < 0) ? -1 : 0;
		}
	}

	/* in ms: 32 bits of us would last only 71 min, an MS can be longer */
	uint32_t now = (uint32_t)(task_get_system_time() / 1000u);

	if ((s->flags & AS_F_RECV) == 0u) {
		s->flags |= AS_F_RECV;
		s->since = now;
		s->len = 0;
	}

	s->flags &= (uint8_t)~AS_F_ANSWER;
	s->cur = 0;

	as_num_t x;
	int fd = (s->dev >= 0) ? s->dev : s->port;
	int n;
	bool done;

	if (s->dev < 0) {
		n = read(fd, s->msg, AS_MSG_MAX);
		s->len = (n > 0) ? (uint8_t)n : 0u;
		done = (n != 0);
	} else {
		/* without N: the first bytes that come (one read) */
		unsigned int want = (as_n > 3u && as_num(as_word(3), &x) && x.i > 0 && x.i < (int32_t)AS_MSG_MAX) ?
					    (unsigned int)x.i :
					    AS_MSG_MAX;

		n = read(fd, s->msg + s->len, want - s->len);
		s->len = (uint8_t)(s->len + ((n > 0) ? n : 0));
		done = (n < 0 || s->len >= want || (as_n < 4u && s->len > 0u));
	}

	if (!done) {
		uint32_t most = (as_num(as_word(2), &x) && x.i >= 0) ? (uint32_t)x.i : UINT32_MAX;
		uint32_t gone = now - s->since;

		/* not yet: this line again, when poll() wakes the task or the time is up (at least MS
		   ms: part of the ms it began in was gone already) */
		if (most != 0u && gone <= most) {
			uint32_t left = (most - gone < AS_WAIT_MAX) ? most - gone + 1u : AS_WAIT_MAX;

			s->pos = s->line;
#if VFS_POLL
			struct pollfd p = {fd, POLLIN, 0};

			/* ready but nothing read: a node without poll (always ready) waits a ms */
			if (poll(&p, 1, (int)left) == 0) {
				s->wait = left;
			} else if (s->dev >= 0) {
				s->wait = 1;
			}
#else
			s->wait = (left < 10u) ? left : 10u;
#endif
			return 0;
		}
	}

	if (s->dev >= 0) {
		close(s->dev);
		s->dev = -1;
		n = s->len;
	}

	s->flags &= (uint8_t)~AS_F_RECV;
	s->result = (n > 0) ? n : -1;

	return 0;
}

/* `n` bytes to the variable, cut to its size; `text`: as printable text */
static void as_var_bytes(as_var_t *v, const uint8_t *p, unsigned int n, bool text)
{
	unsigned int k = 0;

	for (; k < n && k < ARGSCRIPT_TEXT_SIZE - 1; k++) {
		v->text[k] = (char)((text && (p[k] < 0x20u || p[k] == 0x7Fu)) ? '.' : p[k]);
	}

	v->text[k] = '\0';
}

/* take VAR TYPE [@N]: the next field of the message; $? its bytes, -1 past the end */
static int as_take(as_state_t *s)
{
	as_var_t *v = as_var(s, as_word(1), true);
	int t = as_type(as_word(2), strlen(as_word(2)));
	as_num_t at;

	if (v == NULL) {
		return as_error(s, "bad variable");
	}

	if (t < 0 || t >= AS_T_SUM8 || (as_n > 3u && (as_word(3)[0] != '@' || !as_num(as_word(3) + 1, &at) || at.real || at.i < 0))) {
		return as_error(s, "bad argument");
	}

	if ((s->flags & AS_F_ANSWER) != 0u) {
		return as_error(s, "message gone");
	}

	if (as_n > 3u) {
		s->cur = (uint8_t)((at.i < (int32_t)AS_MSG_MAX) ? at.i : (int32_t)AS_MSG_MAX);
	}

	unsigned int left = (s->msg != NULL && s->cur < s->len) ? (unsigned int)(s->len - s->cur) : 0u;
	const uint8_t *p = (const uint8_t *)s->msg + ((left > 0u) ? s->cur : 0u);
	unsigned int n = 0;
	char b[16];

	v->text[0] = '\0';
	s->result = -1;

	if (t < AS_T_STR8) {
		n = as_type_size(t);

		if (left < n) {
			return 0;
		}

		/* big-endian */
		uint32_t u = 0;

		for (unsigned int i = 0; i < n; i++) {
			u = (u << 8) | p[i];
		}

		uint32_t sign = (uint32_t)1u << (8u * n - 1u);

		if (t == AS_T_F32) {
			float f;

			memcpy(&f, &u, sizeof(f));
			as_ftoa(v->text, f);
		} else if ((t & 1) != 0 && (u & sign) != 0u) {
			as_var_text(v, as_dec(b, (~u & (sign * 2u - 1u)) + 1u, true));
		} else {
			as_var_text(v, as_dec(b, u, false));
		}
	} else if (t == AS_T_STR8) {
		if (left < 1u || left < 1u + p[0]) {
			return 0;
		}

		n = 1u + p[0];
		as_var_bytes(v, p + 1, p[0], false);
	} else if (t == AS_T_WORD) {
		/* blanks and the line end part words */
		unsigned int w;

		while (n < left && as_sep(p[n])) {
			n++;
		}

		for (w = n; n < left && !as_sep(p[n]); n++) {
		}

		if (n == w) {
			return 0;
		}

		as_var_bytes(v, p + w, n - w, false);
	} else {
		/* the rest, without the blanks before it and the line end after it */
		unsigned int w = 0;
		unsigned int e = left;

		while (w < left && p[w] == ' ') {
			w++;
		}

		while (e > w && (p[e - 1] == '\n' || p[e - 1] == '\r')) {
			e--;
		}

		if (left == 0u) {
			return 0;
		}

		n = left;
		as_var_bytes(v, p + w, e - w, true);
	}

	s->cur = (uint8_t)(s->cur + n);
	s->result = (int)n;

	return 0;
}

/* pack ITEM...: the items from word i on, after the answer so far (big-endian) */
static int as_pack(as_state_t *s, unsigned int i)
{
	if (s->msg == NULL) {
		s->msg = task_alloc(AS_MSG_MAX + 1u);

		if (s->msg == NULL) {
			return as_error(s, "out of memory");
		}

		s->msg[AS_MSG_MAX] = '\0'; /* no port */
	}

	if ((s->flags & AS_F_ANSWER) == 0u) {
		/* the message moves to the buffer's end: the item msg copies it until the answer grows
		   over it */
		s->flags |= AS_F_ANSWER;
		memmove(s->msg + AS_MSG_MAX - s->len, s->msg, s->len);
		s->keep = s->len;
		s->len = 0;
	}

	for (; i < as_n; i++) {
		const char *w = as_word(i);
		const char *c = strchr(w, ':');
		int t = as_type(w, (c == NULL) ? strlen(w) : (size_t)(c - w));
		uint8_t *p = (uint8_t *)s->msg + s->len;
		unsigned int n;
		as_num_t x;

		t = (c == NULL && t < AS_T_SUM8) ? -1 : t; /* a bare word: a number, one byte */

		const char *val = (t < 0) ? w : (c != NULL) ? c + 1 : "0";

		if (t > AS_T_STR8 && t < AS_T_SUM8) {
			return as_error(s, "bad argument");
		}

		if (t >= AS_T_SUM8 && (!as_num(val, &x) || x.real || x.i < 0)) {
			return as_error(s, "bad argument");
		}

		if (t == AS_T_MSG) {
			n = (x.i < s->keep) ? (unsigned int)(s->keep - x.i) : 0u;

			if (s->keep == 0u) {
				return as_error(s, "message gone");
			}

			if (s->len + n > AS_MSG_MAX) {
				return as_error(s, "message too long");
			}

			memmove(p, s->msg + AS_MSG_MAX - s->keep + x.i, n);
		} else if (t >= AS_T_SUM8) {
			/* a check byte of the bytes from index :N (0) to here */
			if (s->len + 1u > AS_MSG_MAX) {
				return as_error(s, "message too long");
			}

			uint8_t sum = 0;

			for (int32_t k = x.i; k < (int32_t)s->len; k++) {
				sum = (t == AS_T_SUM8) ? (uint8_t)(sum + (uint8_t)s->msg[k]) : (uint8_t)(sum ^ (uint8_t)s->msg[k]);
			}

			*p = sum;
			n = 1;
		} else if (t == AS_T_STR8) {
			n = (unsigned int)strlen(val);

			if (s->len + 1u + n > AS_MSG_MAX) {
				return as_error(s, "message too long");
			}

			*p++ = (uint8_t)n;
			memcpy(p, val, n);
			n++;
		} else {
			if (!as_num(val, &x)) {
				return as_error(s, "not a number");
			}

			t = (t < 0) ? 0 : t; /* a bare number: one byte */
			n = as_type_size(t);

			if (s->len + n > AS_MSG_MAX) {
				return as_error(s, "message too long");
			}

			uint32_t u = (uint32_t)x.i;

			if (t == AS_T_F32) {
				memcpy(&u, &x.f, sizeof(u));
			}

			for (unsigned int k = n; k-- > 0u; u >>= 8) {
				p[k] = (uint8_t)u;
			}
		}

		/* the answer over the kept message: gone */
		s->keep = (s->len + n > AS_MSG_MAX - s->keep) ? 0u : s->keep;
		s->len = (uint8_t)(s->len + n);
	}

	return 0;
}

/* send NODE ITEM...: packed, written as one message (the held port answers the sender), cleared */
static int as_send(as_state_t *s)
{
	if (as_pack(s, 2) < 0) {
		return -1;
	}

	bool own;
	int fd = as_open(s, as_word(1), O_WRONLY, &own);

	s->result = (fd < 0) ? -1 : write(fd, s->msg, s->len);

	if (own && fd >= 0) {
		close(fd);
	}

	s->len = 0;
	s->keep = 0;

	/* no port held: the buffer goes until the next pack */
	if (s->port < 0) {
		free(s->msg);
		s->msg = NULL;
	}

	return 0;
}

/* ---------------------------------- run ----------------------------------- */

/* run TASK label - a new script task, starting at the label, with a copy of this script's
   variables (and arguments) */
static int as_run(as_state_t *s)
{
	const char *name = as_word(1);
	const char *label = as_word(2);
	bool lit = ((as_lit >> 2) & 1u) != 0u;

	if (name[0] == '\0' || label[0] == '\0') {
		return as_error(s, "bad argument");
	}

	/* one block, the new task's: the state with its name as $0, then a copy of the variables */
	const char *zero = as_tail(s, 0);
	const char *one = as_tail(s, 1);
	size_t head = (size_t)(zero - (const char *)s); /* the state and the file's path */
	size_t len = strlen(name) + 1u;
	size_t args = (size_t)(as_tail(s, s->args + 1u) - one);
	size_t size = head + len + args;
	size_t vars = (ARGSCRIPT_VARS > 0) ? s->vars * sizeof(as_var_t) : 0u;
	as_state_t *c = malloc(size + vars);

	if (c == NULL) {
		return as_error(s, "out of memory");
	}

	memcpy(c, s, head);
	memcpy((char *)c + head, name, len);
	memcpy((char *)c + head + len, one, args);
	c->wait = 0;
	c->msg = NULL;
	c->port = -1;
	c->dev = -1;
	c->len = 0;
	c->flags = 0;
	c->var = (vars > 0u) ? (as_var_t *)((char *)c + size) : NULL;

	if (vars > 0u) {
		memcpy(c->var, s->var, vars);
	}

	if (as_label(c, label, lit) < 0) {
		free(c);
		return as_error(s, "not found");
	}

	if (lit && as_jump_get(s, s->line) == 0u) {
		as_jump_put(s, s->line, c->pos);
	}

	if (task_create(name, as_task, c) == NULL) {
		free(c);
		return as_error(s, "out of memory");
	}

	s->result = 0;

	return 0;
}

/* true when only empty lines, comments and labels follow the line just fetched */
static bool as_last(as_state_t *s)
{
	uint16_t pos = s->pos;
	uint16_t line = s->line;
	bool last = true;

	while (last && as_fetch(s)) {
		last = (as_raw[0] == '\0' || as_raw[0] == '#' || as_raw[0] == ':');
	}

	s->pos = pos;
	s->line = line;

	return last && s->stalled == 0; /* a file not read now: more may follow */
}

/* a command line: system() */
static int as_command(as_state_t *s)
{
	if (as_expand(s) < 0) {
		return as_error(s, "line too long");
	}

	/*
	 * The script's last command, outside any block: nothing reads the state after it, so it is
	 * freed first. A boot script holds its copy of the text and its variables (half a KB on a
	 * small board) up to here; the last line often starts a task that needs that memory.
	 */
	bool last = s->depth == 0 && as_last(s);

	as_file_close(); /* the command may change the file, or need the handle */

	if (last) {
		as_port_close(s);
		free(s->msg);
		as_var_free(s);
		free(s);	  /* its block is gone: the task's end has nothing more to free */
		system(as_line); /* as_line is not in the state */

		return AS_FREED;
	}

	int r = system(as_line);

	/* the command may have stopped this script */
	if (task_stopping()) {
		return -1;
	}

	s->result = r;

	return 0;
}

/* one line from as_raw, < 0 stops the script */
static int as_step(as_state_t *s)
{
	if (as_raw[0] == '\0' || as_raw[0] == '#' || as_raw[0] == ':') {
		return 0;
	}

	int k = as_keyword(as_raw);

	if (k < 0) {
		return as_command(s);
	}

	if (as_words(s) < 0) {
		return as_error(s, "line too long");
	}

	int c;
	as_num_t n;
	uint8_t top = (s->depth > 0) ? s->block[s->depth - 1].type : AS_WHILE;

	switch (k) {
	case AS_K_SET:
		return as_set(s);

	case AS_K_IF:
	case AS_K_WHILE:
		c = as_cond(1);

		if (c < 0) {
			return as_error(s, "bad argument");
		}

		if (c > 0) {
			return as_push(s, (k == AS_K_IF) ? AS_IF : AS_WHILE, s->line, 0);
		}

		return (k == AS_K_IF) ? as_if_false(s) : as_over(s, AS_WHILE);

	case AS_K_ELSE:
	case AS_K_OF:
		/* the part before ran: leave over the others */
		if (as_part(s, k, top) < 0) {
			return -1;
		}

		s->depth--;

		return as_over(s, as_after(k, top));

	case AS_K_CASE:
		return as_case(s);

	case AS_K_END:
		return as_end(s);

	case AS_K_REPEAT:
		c = as_num(as_word(1), &n) ? 1 : 0;

		if (c > 0 && n.f > (float)AS_REPEAT_MAX) {
			return as_error(s, "bad argument");
		}

		c = (c > 0) ? (int)n.i : 0;

		if (c > 0) {
			return as_push(s, AS_REPEAT, s->pos, (uint16_t)c);
		}

		return as_over(s, AS_REPEAT);

	case AS_K_BREAK:
		return as_break(s);

	case AS_K_GOTO:
		return (as_label(s, as_word(1), ((as_lit >> 1) & 1u) != 0u) == 0) ? 0 : as_error(s, "not found");

	case AS_K_WAIT:
		s->wait = (as_num(as_word(1), &n) && n.i > 0) ? (uint32_t)n.i : 0u;
		return 0;

	case AS_K_RUN:
		return as_run(s);

	case AS_K_EXIT:
		return -1;

	case AS_K_RECV:
		return as_recv(s);

	case AS_K_TAKE:
		return as_take(s);

	case AS_K_PACK:
		return as_pack(s, 1);

	case AS_K_SEND:
		return as_send(s);

	default:
		return as_io(s, k);
	}
}

/* ---------------------------------- task ---------------------------------- */
/* sleeps at most AS_WAIT_MAX at a time: a task's return value is an int */
static int as_sleep(as_state_t *s)
{
	uint32_t ms = (s->wait > AS_WAIT_MAX) ? AS_WAIT_MAX : s->wait;

	s->wait -= ms;

	return (int)ms;
}

/* lines for about AS_BUDGET_US, then the other tasks */
static int as_calls(as_state_t *s)
{
	if (s->wait > 0) {
		return as_sleep(s);
	}

	uint32_t start = (uint32_t)task_get_system_time();

	do {
		/* a file that cannot be opened now (a full heap): the same line again later, for 2 s */
		if (!as_fetch(s)) {
			if (s->stalled > 0 && s->stalled < 200u) {
				return 10;
			}

			if (s->stalled > 0) {
				printf("-as: cannot read\n");
			}

			return -1;
		}

		int r = as_step(s);

		if (r < 0) {
			return r;
		}

		if (s->wait > 0) {
			return as_sleep(s);
		}
	} while ((uint32_t)task_get_system_time() - start < AS_BUDGET_US);

	return 0;
}

/* the script task; its file closed at the call's end, its port at the script's end */
static int as_task(void *args, uint64_t system_time)
{
	as_state_t *s = args;
	int r = as_calls(s);

	(void)system_time;
	as_file_close();

	if (r == -1) {
		as_port_close(s);
	}

	return (r < 0) ? -1 : r;
}

/*
 * A new script task: `src` a text in memory, or NULL and `path` the file. A relative path is
 * made whole with the working directory now: a `cd` in the script does not move its file.
 * `name` is $0, argv[0..argc) are $1...
 */
static task_t *as_started; /* the task as_new() made last */

static int as_new(const char *name, as_reader_t read, const char *src, const char *path, int argc,
		  char *const argv[])
{
	char cwd[AS_PATH_MAX + 1u]; /* up to AS_PATH_MAX - 1 characters, the '/' and the 0 */

	cwd[0] = '\0';

	if (src == NULL && path[0] != '/' && getcwd(cwd, AS_PATH_MAX) != NULL && cwd[1] != '\0') {
		strcat(cwd, "/"); /* not after "/" */
	}

	size_t size = (src == NULL) ? strlen(cwd) + strlen(path) + 1u : 0u;
	size_t tail = size + strlen(name) + 1u;

	for (int i = 0; i < argc; i++) {
		tail += strlen(argv[i]) + 1u;
	}

	as_state_t *s = malloc(sizeof(as_state_t) + tail);

	if (s == NULL) {
		return -1;
	}

	memset(s, 0, sizeof(as_state_t));
	s->read = read;
	s->src = src;
	s->port = -1;
	s->dev = -1;
	s->args = (uint8_t)argc;

	char *p = s->path;

	if (size != 0u) {
		strcpy(p, cwd);
		strcat(p, path);
		p += size;
	}

	strcpy(p, name);

	for (int i = 0; i < argc; i++) {
		p += strlen(p) + 1u;
		strcpy(p, argv[i]);
	}

	as_started = task_create(name, as_task, s);

	if (as_started == NULL) {
		free(s);
		return -1;
	}

	return 0;
}

/* --------------------------------- public --------------------------------- */

#ifndef ARGSCRIPT_NO_TEXT
int argscript_start(const char *name, const char *source)
{
	if (name == NULL || source == NULL) {
		return -1;
	}

	return as_new(name, as_read_text, source, NULL, 0, NULL);
}
#endif

int argscript_run(const char *name, const char *path, int argc, char *const argv[])
{
	if (argc < 0 || argc > (int)AS_ARGS) {
		printf("bad argument\n");
		return -1;
	}

	int fd = open(path, 0, 0);

	if (fd < 0) {
		printf("open failed\n");
		return -1;
	}

	/* a file (one lseek() can size): it is read a line at a time while the script runs */
	long end = (long)lseek(fd, 0, SEEK_END);

	close(fd);

	/*
	 * Not a file, or one of 64 KB or more (lines are found by 16-bit offsets). One constant
	 * text: XC16 makes it puts(), far less stack than printf() (two would become one printf).
	 */
	if ((unsigned long)end >= AS_FILE_MAX) {
		printf("not a file\n");
		return -1;
	}

	if (as_new(name, as_read_file, NULL, path, argc, argv) < 0) {
		printf("out of memory\n");
		return -1;
	}

	return 0;
}

int argscript_execute(void *args, int argc, char *argv[])
{
	(void)args;

	if (argc < 2 || argv[1][0] == '-') {
		/* one constant text (XC16: puts) */
		printf("usage: as FILE [ARGS] [&]   the script in FILE, ARGS as $1..$9; typed in a shell "
		       "it runs before the next prompt (Ctrl-C stops it), with & in the background\n");
		return (argc == 2 && strcmp(argv[1], "-help") == 0) ? 0 : -1;
	}

	/* vfs runs a script as a command with {"exec", path, name}; `as FILE ARGS` names the task
	   after the file */
	const char *b = strrchr(argv[1], '/');
	int first = (strcmp(argv[0], "exec") == 0 && argc >= 3) ? 3 : 2;
	const char *name = (first == 3) ? argv[2] : (b == NULL) ? argv[1] : b + 1;

	if (argscript_run(name, argv[1], argc - first, argv + first) < 0) {
		return -1;
	}

	/* typed in a shell: the prompt after the script, its output on the session (netsh lost it
	   behind the prompt); from rc or a script nothing waits, nor with `as FILE &` */
	shell_wait(as_started);

	return 0;
}
