/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * nn: a small neural network that reads a command in plain words and answers what it asks,
 * as words a script can take (README.md). The model is a file (on the DiRo6: /user/nn.bin, the
 * SPI flash) read piece by piece; the work between layers is kept in RAM when the heap has
 * room, else in a work file (on the DiRo6: /tmp/nn.w, the SPI SRAM). In the MCU's RAM: one
 * nn_t (about 450 B with NN_CMAX 32), only while it runs.
 *
 *   "turn led1 on"                                -> on led1
 *   "give me voltage"                             -> get voltage
 *   "set ch3 limit to 6.5 A"                      -> set ch3_limit 6.5
 *   "blink relay 2 for half a second" (0.5 s)     -> pulse relay2 for 500
 *   "if voltage is higher than 5V turn off led"   -> off led if voltage > 5
 *   "switch the fan on when it is over 30 C"      -> on fan if @C > 30
 *   "toggle pp1 ten times"                        -> toggle pp1 x 10
 *   "turn off the pump in 5 minutes"              -> off pump after 300000
 *   "check pp1 and put inverse on pp2"            -> inverse pp2 pp1
 *   "turn pp2 off if pp1 is on"                   -> off pp2 if pp1 = 1
 *
 * The answer: ACTION OBJECT [VALUE] [x COUNT] [for MS] [after MS] [if SUBJECT CMP VALUE], words
 * parted by one blank; follow / inverse: ACTION OBJECT SOURCE; cancel and list: the word alone.
 * ACTION: on off toggle get set pulse list follow inverse cancel, or unknown. OBJECT and SUBJECT: the words naming
 * the thing, joined by "_" ("led 1" -> led1), "-" when none, "@U" (U a unit: V A C %) for a
 * subject given only by its unit. Values in V, A, C, %, ms ("500 mV" -> 0.5, "2 s" -> 2000).
 *
 * Portable C (open/read/lseek/write): the same file builds on LETS and on Linux / macOS.
 * The model's layout is in nn.c (and train/export.py, which writes it).
 */
#ifndef NN_H
#define NN_H

#include <stdint.h>

#ifndef NN_CMAX
#define NN_CMAX 32              /* the widest model this build runs (channels) */
#endif
#define NN_TMAX 20              /* words (tokens) read; more are dropped */
#define NN_TEXT_MAX 96          /* bytes of the sentence */
#define NN_ANSWER_MAX 64
#define NN_GROUP 8              /* outputs worked out per nn_step() (keeps each call short) */

enum { NN_O, NN_OBJ, NN_VAL, NN_UNIT, NN_COBJ, NN_CVAL, NN_CUNIT, NN_DVAL, NN_DUNIT, NN_COUNT, NN_WVAL, NN_WUNIT,
       NN_TAGS };
enum { NN_A_NONE, NN_A_ON, NN_A_OFF, NN_A_TOGGLE, NN_A_GET, NN_A_SET, NN_A_PULSE, NN_A_LIST, NN_A_FOLLOW,
       NN_A_INVERSE, NN_A_CANCEL, NN_ACTS };
enum { NN_C_NONE, NN_C_GT, NN_C_LT, NN_C_EQ, NN_CONDS };

typedef struct {
	uint16_t v;             /* hash buckets of the word table */
	uint8_t c, l;           /* channels, layers */
	uint8_t dil[4];         /* each layer's step between the 3 words it looks at */
	int16_t m0;             /* the word table's sum to the first layer: * m0 >> s0 */
	uint8_t s0;
	uint32_t size;          /* the file's */
} nn_head_t;

typedef struct {
	char text[NN_TEXT_MAX + 1];     /* first: nn_start() may be given its own text */
	nn_head_t h;
	int model, work;        /* handles; work -1: rows in RAM (act) */
	int8_t *act;            /* 2 x NN_TMAX x c, or NULL */
	uint8_t at[NN_TMAX], len[NN_TMAX], tags[NN_TMAX], n;
	uint8_t stage, layer, t, o;
	uint8_t act_class, cond_class;
	int8_t g[NN_CMAX];      /* the sentence: the last layer's highest per channel */
	int8_t out[NN_CMAX];
	union {
		int16_t e[NN_CMAX];             /* a word's table rows summed */
		int8_t win[3 * NN_CMAX];        /* the 3 rows a layer looks at */
	} u;
	int8_t w[3 * NN_CMAX + 7];      /* one output's weights (+ bias, scale) */
	char answer[NN_ANSWER_MAX];
} nn_t;

/* Opens MODEL (checks it) and starts on TEXT (which may be n->text); WORK: the work file used
   when the heap has no room for the rows (NULL: RAM only). 0, or -1 with the reason in n->answer. */
int nn_start(nn_t *n, const char *model, const char *work, const char *text);

/* A short piece of the work: 1 more to do, 0 done (n->answer), -1 failed (n->answer says why).
   Closes the files when it returns 0 or -1. */
int nn_step(nn_t *n);

/* nn_start() + nn_step() until done: 0 or -1 (n->answer) */
int nn_run(nn_t *n, const char *model, const char *work, const char *text);

/* nn_stop(): closes what nn_start() opened (after an nn_step() that returned 1) */
void nn_stop(nn_t *n);

/* token I of the sentence into BUF (lower case, at most SIZE - 1 bytes) */
void nn_token(const nn_t *n, unsigned i, char *buf, unsigned size);

extern const char *const nn_tag_names[NN_TAGS];
extern const char *const nn_act_names[NN_ACTS]; /* "unknown" "on" ... "cancel", by NN_A_* */

/* nn -x (act.c): does ANSWER on the board's nodes (/cfg/nn.words). YES 0: what changes something
   is only said and kept in PENDING (NN_ANSWER_MAX + 1) for `nn -y`. SCRATCH: NN_ACT_SCRATCH bytes
   the caller lends (nn's finished nn_t). 0 done or asked, -1 not done (said why). */
#define NN_ACT_SCRATCH 300
int nn_act(const char *answer, int yes, char *pending, void *scratch);

#endif
