/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The `pin` command (opt/pin.h): points made by a line of the startup script, each a pin node
 * (opt/pin.c). The library (pin_add() and the others) only checks and records: plain C, no MCU;
 * the MCU port (pin_port_t, e.g. port/pic24/pin.c) touches the pins. From drn-boards
 * common/pinio (2026-12-02), without its carrier guard: a carrier's script checks its own
 * analog point and stops before its outputs.
 */

#include "pin.h"

#include "../vfs/vfs.h"
#include "../lib/args.h"
#include <lets/lines.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* -------------------------------- library -------------------------------- */

void pin_set_init(pin_set_t *p, const pin_caps_t *caps, pin_point_t *pt, uint8_t max)
{
	memset(p, 0, sizeof(*p));
	p->caps = caps;
	p->pt = pt;
	p->max = max;
}

int pin_parse(const char *s, uint8_t *port, uint8_t *bit)
{
	unsigned int b = 0;
	char c;

	if (s == NULL || (s[0] != 'R' && s[0] != 'r'))
		return -1;

	c = s[1];
	if (c >= 'a' && c <= 'z')
		c = (char)(c - 'a' + 'A');
	if (c < 'A' || c >= 'A' + PIN_PORTS || s[2] < '0' || s[2] > '9')
		return -1;

	for (s += 2; *s != '\0'; s++) {
		if (*s < '0' || *s > '9')
			return -1;
		b = b * 10u + (unsigned int)(*s - '0');
		if (b > 15u)
			return -1;
	}

	*port = (uint8_t)(c - 'A');
	*bit = (uint8_t)b;
	return 0;
}

int pin_find(const pin_set_t *p, const char *name)
{
	for (int i = 0; i < p->n; i++)
		if (strcmp(p->pt[i].name, name) == 0)
			return i;
	return -1;
}

/* a number word (decimal, a sign, an exponent: 1, -0.5, 2e3); 0, -1 not one. args_float(), not
   strtod(): that links the C library's float scanner (~9 KB on a PIC24); no hex, inf or nan */
static int number(const char *s, float *v)
{
	char *end;
	float f;

	if (s == NULL || *s == '\0')
		return -1;
	f = args_float(s, &end);
	if (*end != '\0')
		return -1;
	*v = f;
	return 0;
}

uint16_t pin_point_mask(const pin_point_t *pt)
{
	unsigned int w = (pt->mode == PIN_MODE_BUS) ? pt->width : 1u;

	return (uint16_t)((w >= 16u ? 0xFFFFu : ((1u << w) - 1u)) << pt->bit);
}

/* the mode's words after NAME PIN MODE; 0, -1 with *why */
static int mode_args(pin_set_t *p, pin_point_t *pt, const char *m, int argc, char *const argv[],
		     const char **why)
{
	const pin_caps_t *c = p->caps;
	uint16_t mask = (uint16_t)(1u << pt->bit);
	int i;

	if (strcmp(m, "in") == 0) {
		pt->mode = PIN_MODE_IN;
		for (i = 0; i < argc; i++) {
			if (strcmp(argv[i], "pu") == 0)
				pt->flags |= PIN_F_PU;
			else if (strcmp(argv[i], "pd") == 0)
				pt->flags |= PIN_F_PD;
			else
				return *why = "in: pu or pd", -1;
		}
		if ((pt->flags & (PIN_F_PU | PIN_F_PD)) == (PIN_F_PU | PIN_F_PD))
			return *why = "in: pu or pd, not both", -1;
	} else if (strcmp(m, "out") == 0) {
		pt->mode = PIN_MODE_OUT;
		for (i = 0; i < argc; i++) {
			if (strcmp(argv[i], "0") == 0)
				pt->flags &= (uint8_t)~PIN_F_HIGH;
			else if (strcmp(argv[i], "1") == 0)
				pt->flags |= PIN_F_HIGH;
			else if (strcmp(argv[i], "od") == 0)
				pt->flags |= PIN_F_OD;
			else
				return *why = "out: 0, 1 or od", -1;
		}
	} else if (strcmp(m, "adc") == 0 || strcmp(m, "rms") == 0) {
		pt->mode = (m[0] == 'a') ? PIN_MODE_ADC : PIN_MODE_RMS;
		if (!(c->analog[pt->port] & mask) || c->an == NULL)
			return *why = "not an analog pin", -1;
		pt->an = c->an(pt->port, pt->bit);
		if (pt->mode == PIN_MODE_ADC) {
			if (argc > 2 || (argc > 0 && number(argv[0], &pt->k) < 0) ||
			    (argc > 1 && number(argv[1], &pt->offset) < 0))
				return *why = "adc: [K [OFFSET]]", -1;
		} else {
			float ms = 200.0f;

			if (argc > 2 || (argc > 0 && number(argv[0], &ms) < 0) ||
			    (argc > 1 && number(argv[1], &pt->k) < 0) || ms < 20.0f || ms > 2000.0f)
				return *why = "rms: [MS (20-2000) [K]]", -1;
			pt->arg = (uint16_t)ms;
		}
		if (pt->k == 0.0f)
			return *why = "K 0", -1;
	} else if (strcmp(m, "pwm") == 0) {
		float hz;

		pt->mode = PIN_MODE_PWM;
		if (argc != 1 || number(argv[0], &hz) < 0 || hz < 125.0f || hz > 100000.0f)
			return *why = "pwm: HZ (125-100000)", -1;
		pt->k = hz;
		pt->rp = (c->rp != NULL) ? c->rp(pt->port, pt->bit) : PIN_NONE;
		if (pt->rp == PIN_NONE)
			return *why = "pwm: not a remappable (RPn) pin", -1;
		for (i = 0; i < c->pwm_units; i++)
			if (!(p->pwm_used & (1u << i)))
				break;
		if (i >= c->pwm_units)
			return *why = "pwm: no OC unit left", -1;
		pt->unit = (uint8_t)i;
	} else if (strcmp(m, "bus") == 0) {
		/* at most 15 pins: the value goes through a 16-bit int (the port's read/write), so
		   0..32767; a 16th pin made the top value negative */
		float w = 0, v = 0;

		pt->mode = PIN_MODE_BUS;
		if (argc < 1 || number(argv[0], &w) < 0 || w < 1.0f || w > 15.0f || (float)(int)w != w ||
		    pt->bit + (int)w > 16)
			return *why = "bus: N (1-15 pins from PIN, one port)", -1;
		pt->width = (uint8_t)w;
		/* an output: N [VALUE] [od]; an input: N in [pu|pd] (no value, no od) */
		for (i = 1; i < argc; i++) {
			if (i == 1 && strcmp(argv[i], "in") == 0)
				pt->flags |= PIN_F_IN;
			else if ((pt->flags & PIN_F_IN) && strcmp(argv[i], "pu") == 0)
				pt->flags |= PIN_F_PU;
			else if ((pt->flags & PIN_F_IN) && strcmp(argv[i], "pd") == 0)
				pt->flags |= PIN_F_PD;
			else if (!(pt->flags & PIN_F_IN) && strcmp(argv[i], "od") == 0)
				pt->flags |= PIN_F_OD;
			else if (i == 1 && number(argv[i], &v) == 0 && v >= 0.0f && (float)(long)v == v &&
				 (long)v < (1L << pt->width))
				pt->arg = (uint16_t)v;
			else
				return *why = "bus: N [VALUE (0..2^N-1)] [od] | N in [pu|pd]", -1;
		}
		if ((pt->flags & (PIN_F_PU | PIN_F_PD)) == (PIN_F_PU | PIN_F_PD))
			return *why = "bus: in pu or pd, not both", -1;
		mask = pin_point_mask(pt);
		if ((c->usable[pt->port] & mask) != mask)
			return *why = "bus: a pin not free on this board", -1;
		if (p->taken[pt->port] & mask)
			return *why = "bus: a pin taken by another point", -1;
	} else {
		return -1;
	}
	return 0;
}

int pin_add(pin_set_t *p, int argc, char *const argv[], const char **why)
{
	pin_point_t pt;
	uint16_t mask;

	*why = "usage: pin NAME PIN in|out|adc|rms|pwm|bus [ARGS]";
	if (argc < 3)
		return -1;

	memset(&pt, 0, sizeof(pt));
	pt.an = pt.rp = pt.unit = PIN_NONE;
	pt.k = 1.0f;
	pt.width = 1;

	if (strlen(argv[0]) > PIN_NAME_MAX || argv[0][0] == '-' || argv[0][0] == '\0')
		return *why = "bad name (1-11 characters)", -1;
	if (pin_find(p, argv[0]) >= 0)
		return *why = "name in use", -1;
	if (pin_parse(argv[1], &pt.port, &pt.bit) < 0)
		return *why = "bad pin (e.g. RE0)", -1;

	mask = (uint16_t)(1u << pt.bit);
	if (!(p->caps->usable[pt.port] & mask))
		return *why = "pin not free on this board", -1;
	if (p->taken[pt.port] & mask)
		return *why = "pin taken by another point", -1;
	if (mode_args(p, &pt, argv[2], argc - 3, argv + 3, why) < 0)
		return -1;
	if (p->n >= p->max)
		return *why = "no room for more points (PIN_MAX)", -1;

	strcpy(pt.name, argv[0]);
	p->taken[pt.port] |= pin_point_mask(&pt);
	if (pt.mode == PIN_MODE_PWM)
		p->pwm_used |= (uint8_t)(1u << pt.unit);
	p->pt[p->n] = pt;
	*why = NULL;
	return p->n++;
}

void pin_drop_last(pin_set_t *p)
{
	pin_point_t *pt;

	if (p->n == 0)
		return;
	pt = &p->pt[--p->n];
	p->taken[pt->port] &= (uint16_t)~pin_point_mask(pt);
	if (pt->mode == PIN_MODE_PWM)
		p->pwm_used &= (uint8_t)~(1u << pt->unit);
}

void pin_scale(const pin_set_t *p, const pin_point_t *pt, float *k, float *raw_offset)
{
	float volt = p->caps->vref / (float)p->caps->adc_max; /* V per count */

	*raw_offset = 0;
	if (pt->mode == PIN_MODE_ADC) {
		*k = pt->k * volt;
		*raw_offset = pt->offset / volt;
	} else if (pt->mode == PIN_MODE_RMS) {
		*k = pt->k * volt / 16.0f;
	} else if (pt->mode == PIN_MODE_PWM) {
		*k = 1.0f / 1000.0f; /* raw: duty in 1/1000 */
	} else {
		*k = 1.0f;
	}
}

/* the integer square root of a 32-bit value (32-bit steps: 64-bit ones are slow on a PIC24) */
static uint32_t isqrt32(uint32_t v)
{
	uint32_t r = 0, bit = (uint32_t)1 << 30;

	while (bit > v)
		bit >>= 2;
	while (bit != 0) {
		if (v >= r + bit) {
			v -= r + bit;
			r = (r >> 1) + bit;
		} else {
			r >>= 1;
		}
		bit >>= 2;
	}
	return r;
}

uint16_t pin_acc_rms16(const pin_acc_t *a)
{
	uint64_t n = a->n, var256;

	if (n < 2)
		return 0;
	/* variance x 256 = 256 (n sq - sum^2) / n^2; n sq >= sum^2 always. n < 2^16 and 12-bit
	   samples keep n sq below 2^64. A root above 0xFFFF (var256 >= 2^32) is clamped anyway, so
	   only a smaller var256 needs the root */
	var256 = (n * a->sq - (uint64_t)a->sum * a->sum) / n * 256u / n;
	return (var256 > 0xFFFFFFFFull) ? 0xFFFFu : (uint16_t)isqrt32((uint32_t)var256);
}

uint16_t pin_rms16(const uint16_t *s, unsigned int n)
{
	pin_acc_t a = {0, 0, 0};

	for (unsigned int i = 0; i < n; i++)
		pin_acc_add(&a, s[i]);
	return pin_acc_rms16(&a);
}

uint16_t pin_duty(float duty, uint16_t period)
{
	if (!(duty > 0.0f)) /* also NaN */
		return 0;
	if (duty >= 1.0f)
		return (uint16_t)((period + 1u > 0xFFFFu) ? 0xFFFFu : period + 1u);
	return (uint16_t)(duty * (float)(period + 1u) + 0.5f);
}

int pin_describe(const pin_point_t *pt, char *buf, unsigned int size)
{
	static const char *const modes[] = {"?", "in", "out", "adc", "rms", "pwm", "bus"};
	unsigned int m = (pt->mode <= PIN_MODE_BUS) ? pt->mode : 0u;
	char pin[8];

	snprintf(pin, sizeof(pin), "R%c%u", 'A' + pt->port, pt->bit);

	int n = snprintf(buf, size, "%-15s %-5s %-3s", pt->name, pin, modes[m]);

	if (n < 0 || (unsigned int)n >= size)
		return n;

	char *e = buf + n;
	unsigned int left = size - (unsigned int)n;

	switch (pt->mode) {
	case PIN_MODE_IN:
		if (pt->flags & (PIN_F_PU | PIN_F_PD))
			n += snprintf(e, left, " %s", (pt->flags & PIN_F_PU) ? "pu" : "pd");
		break;
	case PIN_MODE_OUT:
		n += snprintf(e, left, " %c%s", (pt->flags & PIN_F_HIGH) ? '1' : '0',
			      (pt->flags & PIN_F_OD) ? " od" : "");
		break;
	case PIN_MODE_ADC:
		n += snprintf(e, left, " AN%u k %g off %g", pt->an, (double)pt->k, (double)pt->offset);
		break;
	case PIN_MODE_RMS:
		n += snprintf(e, left, " AN%u %u ms k %g", pt->an, pt->arg, (double)pt->k);
		break;
	case PIN_MODE_PWM:
		n += snprintf(e, left, " OC%u RP%u %g Hz", pt->unit + 1u, pt->rp, (double)pt->k);
		break;
	case PIN_MODE_BUS:
		/* "8 pins", "8 pins od", "8 pins in", "8 pins in pu" */
		n += snprintf(e, left, " %u pins%s%s", pt->width,
			      (pt->flags & PIN_F_IN) ? " in" : (pt->flags & PIN_F_OD) ? " od" : "",
			      (pt->flags & PIN_F_PU) ? " pu" : (pt->flags & PIN_F_PD) ? " pd" : "");
		break;
	}
	return n;
}

/* ------------------------------ the command ------------------------------ */

static pin_set_t pins;
static pin_point_t point[PIN_MAX];
static pin_t node[PIN_MAX];
static const pin_port_t *port;

static int raw_read(int ch)
{
	return (ch >= 0 && ch < pins.n) ? port->read(&point[ch]) : -1;
}

static int raw_write(int ch, int raw)
{
	if (ch < 0 || ch >= pins.n)
		return -1;
	return (port->write(&point[ch], raw) < 0) ? -1 : 1;
}

/*
 * The list, a point a line through lines.h: a stream that takes only so much at once (netsh: a
 * write returns 0 while the way is full) gets every line, later from a task of its own; printf()
 * lost what did not fit, and then the shell's prompt (2026-12-02, a board over netsh).
 */
typedef struct {
	lines_t lines; /* first */
	uint8_t at;    /* the next point */
} pin_list_t;

static unsigned int pin_list_next(lines_t *l, char *piece, unsigned int max)
{
	pin_list_t *s = (pin_list_t *)l;
	int i = s->at;
	int n;
	float v;

	if (i >= pins.n)
		return 0;
	s->at++;
	n = pin_describe(&point[i], piece, max - 1u);
	n = (n < 0) ? 0 : (n >= (int)max - 1) ? (int)max - 2 : n;
	v = ((float)port->read(&point[i]) - node[i].read_offset) * node[i].read_k;
	n += snprintf(piece + n, max - 1u - (unsigned int)n, " = %g", (double)v);
	n = (n >= (int)max - 1) ? (int)max - 2 : n;
	piece[n++] = '\n';
	return (unsigned int)n;
}

static int list(void)
{
	pin_list_t *s = lines_alloc(sizeof(pin_list_t), pin_list_next);

	return (s == NULL) ? -1 : lines_run("pin", &s->lines);
}

static int pin_command(void *args, int argc, char *argv[])
{
	const char *why;
	pin_point_t *pt;
	pin_t *g;
	int i;

	(void)args;
	if (argc < 2)
		return list();
	if (argv[1][0] == '-') {
		printf("pin NAME PIN in [pu|pd] | out [0|1] [od] | adc [K [OFF]] | rms [MS [K]] | pwm HZ | "
		       "bus N [V] [od] | bus N in [pu|pd]; pin\n");
		return (argv[1][1] == 'h') ? 0 : -1;
	}

	i = pin_add(&pins, argc - 1, argv + 1, &why);
	pt = (i < 0) ? NULL : &point[i];
	/* a port that does not know an input bus would set it up as an output: it would drive the
	   lines that drive it */
	if (pt != NULL && pt->mode == PIN_MODE_BUS && (pt->flags & PIN_F_IN) && !port->bus_in) {
		pin_drop_last(&pins);
		why = "bus: no input bus on this board";
		i = -1;
	}
	if (i < 0) {
		printf("pin %s: %s\n", argv[1], why);
		return -1;
	}

	if (port->setup(pt) < 0) {
		port->release(pt);
		pin_drop_last(&pins);
		printf("pin %s: the port can't set it up\n", argv[1]);
		return -1;
	}

	g = &node[i];
	memset(g, 0, sizeof(*g));
	g->channel = i;
	g->read = raw_read;
	/* the outputs get a write; an input bus none: a write to it is refused, as to an in point */
	if (pt->mode == PIN_MODE_OUT || pt->mode == PIN_MODE_PWM ||
	    (pt->mode == PIN_MODE_BUS && !(pt->flags & PIN_F_IN))) {
		g->write = raw_write;
		g->write_k = (pt->mode == PIN_MODE_PWM) ? 1000.0f : 1.0f;
	}
	pin_scale(&pins, pt, &g->read_k, &g->read_offset);

	if (pin_register_node(pt->name, g) < 0) {
		port->release(pt);
		pin_drop_last(&pins);
		printf("pin %s: no node (LETS_STORAGE nodes in main.c?)\n", argv[1]);
		return -1;
	}
	return 0;
}

int pin_claim(const char *pin)
{
	uint8_t n, bit;

	if (pin_parse(pin, &n, &bit) < 0 || (pins.taken[n] & (1u << bit)))
		return -1;
	pins.taken[n] |= (uint16_t)(1u << bit);
	return 0;
}

pin_set_t *pin_points(void)
{
	return &pins;
}

int pin_initialize(const pin_caps_t *caps, const pin_port_t *p)
{
	port = p;
	pin_set_init(&pins, caps, point, PIN_MAX);
	return vfs_register_app("pin", pin_command);
}
