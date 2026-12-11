/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The `pin` command's port (opt/pin.h) on the PIC24FJ GA6xx / GB6xx (64 pin): a point's registers
 * (TRIS, LAT, PORT, ANS, CNPU, CNPD, ODC), the 12-bit ADC sampled in the background (TMR4), PWM
 * on OC1/OC2 through PPS. From drn-boards common/pinio/pic24.c (2026-12-02), without the carrier
 * guard's measure.
 *
 * Order on every setup: the latch first, the direction last, so an output never shows a value it
 * was not given; analog and remapped pins are inputs until the step that makes them something else.
 */
#include "pin.h"

#include <xc.h>
#include <stddef.h>

#if !defined(__PIC24FJ1024GA606__) && !defined(__PIC24FJ512GA606__) && !defined(__PIC24FJ256GA606__) &&      \
	!defined(__PIC24FJ128GA606__) && !defined(__PIC24FJ1024GB606__) && !defined(__PIC24FJ512GB606__) &&   \
	!defined(__PIC24FJ256GB606__) && !defined(__PIC24FJ128GB606__)
#error "port/pic24/pin.c: registers, OC PPS codes and ADC set up for the PIC24FJ GA606/GB606 (docs/porting.md, Pins)"
#endif

typedef struct {
	volatile uint16_t *tris, *port, *lat, *odc, *ans, *cnpu, *cnpd;
} regs_t;

#define REGS(x) {&TRIS##x, &PORT##x, &LAT##x, &ODC##x, &ANS##x, &CNPU##x, &CNPD##x}
static const regs_t regs[PIN_PORTS] = {
	[1] = REGS(B), [2] = REGS(C), [3] = REGS(D), [4] = REGS(E), [5] = REGS(F), [6] = REGS(G),
};

/* OC1, OC2: CON1, CON2, RS (period), R (duty); PPS output codes 13, 14 (GA606 datasheet table
   "Selectable output sources"; the Odysseus AXIS port uses the same) */
typedef struct {
	volatile uint16_t *con1, *con2, *rs, *r;
	uint8_t pps;
} oc_t;
static const oc_t oc[] = {
	{&OC1CON1, &OC1CON2, &OC1RS, &OC1R, 13},
	{&OC2CON1, &OC2CON2, &OC2RS, &OC2R, 14},
};
#define OC_UNITS (sizeof(oc) / sizeof(oc[0]))

static unsigned long fcy;

static int ok(const pin_point_t *pt)
{
	return pt->port < PIN_PORTS && regs[pt->port].tris != NULL && pt->bit < 16;
}

static void pps_out(uint8_t rp, uint8_t code)
{
	volatile uint16_t *r = &RPOR0 + rp / 2u;

	__builtin_write_OSCCONL(OSCCON & 0xBF);         /* IOLOCK 0 (no effect once locked) */
	if (rp & 1u)
		*r = (uint16_t)((*r & 0x00FFu) | ((uint16_t)code << 8));
	else
		*r = (uint16_t)((*r & 0xFF00u) | code);
}

void pin_pic24_lock_pps(void)
{
	__builtin_write_OSCCONL(OSCCON | 0x40);
}

/* ---- the ADC: sampled in the background ----
   TMR4 interrupts every 250 us (IPL 1, below the UARTs); each tick takes the result of the
   conversion started at the last one (~67 us: 31 TAD sampling + 14 TAD, TAD = 12 Tcy) and starts
   the next analog point's. With N analog points each is sampled every N x 250 us. An adc point
   gives the mean of its samples over ADC_MEAN_MS, an rms point the RMS about the mean over its
   window: the sampling is not locked to the mains, but the mean of sin^2 over 3 or more spread
   phases is 1/2, so the RMS holds as long as a window has some tens of samples. Nothing waits in
   the caller: a read takes the last finished window (0 before the first). */
#define TICK_US 250u
#define ADC_MEAN_MS 64u
#define SLOTS 16

typedef struct {
	uint8_t used, an, rms, have;    /* the bytes together: no padding (have: done is set) */
	uint16_t window;                /* ticks */
	uint16_t start;                 /* tick of the window's start */
	pin_acc_t acc;
	pin_acc_t done;               /* the last finished window (read with T4IE off) */
} slot_t;

static slot_t slot[SLOTS];
static volatile uint16_t tick;
static uint8_t next, adc_on;
static volatile uint8_t current = 0xFF;

/* the ADC as MCC set it for the module: 12 bit, AVDD/AVSS, auto-convert */
static void adc_init(void)
{
	if (adc_on)
		return;
	AD1CON1 = 0;
	AD1CON2 = 0;
	AD1CON3 = 0x1F0B;
	AD1CHS = 0;
	AD1CSSL = 0;
	AD1CSSH = 0;
	ANCFG = 0;
	AD1CON1 = 0x8470;
	adc_on = 1;
}

static void timer_start(void)
{
	unsigned long pr = fcy / 8ul * TICK_US / 1000000ul;

	if (T4CONbits.TON || pr < 2u)
		return;
	T4CON = 0x0010;                 /* 1:8 */
	TMR4 = 0;
	PR4 = (uint16_t)(pr - 1u);
	IPC6bits.T4IP = 1;
	IFS1bits.T4IF = 0;
	IEC1bits.T4IE = 1;
	T4CONbits.TON = 1;
}

void __attribute__((interrupt, no_auto_psv)) _T4Interrupt(void)
{
	slot_t *s;
	uint8_t i;

	IFS1bits.T4IF = 0;
	tick++;
	if (current < SLOTS && AD1CON1bits.DONE) {
		s = &slot[current];
		if (s->used) {
			pin_acc_add(&s->acc, (uint16_t)(ADC1BUF0 & 0x0FFFu));
			if ((uint16_t)(tick - s->start) >= s->window) {
				s->done = s->acc;
				s->have = 1;
				s->acc.n = 0;
				s->acc.sum = 0;
				s->acc.sq = 0;
				s->start = tick;
			}
		}
	}
	current = 0xFF;
	for (i = 0; i < SLOTS; i++) {
		uint8_t k = (uint8_t)((next + i) % SLOTS);

		if (slot[k].used) {
			current = k;
			next = (uint8_t)(k + 1u);
			AD1CHS = slot[k].an;
			AD1CON1bits.DONE = 0;
			AD1CON1bits.SAMP = 1;
			break;
		}
	}
}

/* a slot for an analog point: its index, -1 none */
static int slot_add(uint8_t an, uint8_t rms, uint16_t ms)
{
	for (int i = 0; i < SLOTS; i++) {
		if (slot[i].used)
			continue;
		IEC1bits.T4IE = 0;
		/* a conversion started for this slot's last channel: its result must not land in the
		   new point's window (the next tick skips it) */
		if (current == i)
			current = 0xFF;
		slot[i].an = an;
		slot[i].rms = rms;
		slot[i].window = (uint16_t)((uint32_t)ms * 1000u / TICK_US);
		slot[i].start = tick;
		slot[i].acc.n = 0;
		slot[i].acc.sum = 0;
		slot[i].acc.sq = 0;
		slot[i].have = 0;
		slot[i].used = 1;
		if (T4CONbits.TON)
			IEC1bits.T4IE = 1;
		adc_init();
		timer_start();
		return i;
	}
	return -1;
}

static int slot_of(uint8_t an)
{
	for (int i = 0; i < SLOTS; i++)
		if (slot[i].used && slot[i].an == an)
			return i;
	return -1;
}

static int slot_read(uint8_t an)
{
	pin_acc_t d;
	int i = slot_of(an);
	uint8_t rms, have;

	if (i < 0)
		return -1;
	IEC1bits.T4IE = 0;
	d = slot[i].done;
	have = slot[i].have;
	rms = slot[i].rms;
	IEC1bits.T4IE = 1;
	if (!have || d.n == 0)
		return 0;
	if (rms)
		return pin_acc_rms16(&d);
	return (int)(d.sum / d.n);
}

static int pt_setup(const pin_point_t *pt)
{
	const regs_t *r;
	uint16_t m;

	if (!ok(pt))
		return -1;
	r = &regs[pt->port];
	m = (uint16_t)(1u << pt->bit);
	switch (pt->mode) {
	case PIN_MODE_IN:
		*r->tris |= m;
		*r->ans &= (uint16_t)~m;
		*r->odc &= (uint16_t)~m;
		if (pt->flags & PIN_F_PU) *r->cnpu |= m; else *r->cnpu &= (uint16_t)~m;
		if (pt->flags & PIN_F_PD) *r->cnpd |= m; else *r->cnpd &= (uint16_t)~m;
		return 0;
	case PIN_MODE_OUT:
		*r->cnpu &= (uint16_t)~m;
		*r->cnpd &= (uint16_t)~m;
		*r->ans &= (uint16_t)~m;
		if (pt->flags & PIN_F_OD) *r->odc |= m; else *r->odc &= (uint16_t)~m;
		if (pt->flags & PIN_F_HIGH) *r->lat |= m; else *r->lat &= (uint16_t)~m;
		*r->tris &= (uint16_t)~m;       /* last */
		return 0;
	case PIN_MODE_BUS:
		m = pin_point_mask(pt);
		if (pt->flags & PIN_F_IN) {
			/* an input bus: no pin driven (first), digital, no open drain, the pull asked for */
			*r->tris |= m;
			*r->ans &= (uint16_t)~m;
			*r->odc &= (uint16_t)~m;
			if (pt->flags & PIN_F_PU) *r->cnpu |= m; else *r->cnpu &= (uint16_t)~m;
			if (pt->flags & PIN_F_PD) *r->cnpd |= m; else *r->cnpd &= (uint16_t)~m;
			return 0;
		}
		*r->cnpu &= (uint16_t)~m;
		*r->cnpd &= (uint16_t)~m;
		*r->ans &= (uint16_t)~m;
		if (pt->flags & PIN_F_OD) *r->odc |= m; else *r->odc &= (uint16_t)~m;
		*r->lat = (uint16_t)((*r->lat & ~m) | (((uint16_t)pt->arg << pt->bit) & m));
		*r->tris &= (uint16_t)~m;       /* last: all its pins at once */
		return 0;
	case PIN_MODE_ADC:
	case PIN_MODE_RMS:
		*r->tris |= m;
		*r->cnpu &= (uint16_t)~m;
		*r->cnpd &= (uint16_t)~m;
		*r->ans |= m;
		return slot_add(pt->an, pt->mode == PIN_MODE_RMS,
				pt->mode == PIN_MODE_RMS ? pt->arg : ADC_MEAN_MS) < 0 ? -1 : 0;
	case PIN_MODE_PWM: {
		const oc_t *o;
		unsigned long period;

		if (pt->unit >= OC_UNITS || fcy == 0)
			return -1;
		o = &oc[pt->unit];
		period = (unsigned long)((float)fcy / pt->k + 0.5f);
		if (period < 2u || period > 65536ul)
			return -1;
		*r->lat &= (uint16_t)~m;
		*r->ans &= (uint16_t)~m;
		*o->con1 = 0;
		*o->con2 = 0x001F;                      /* SYNCSEL: itself, period OCxRS */
		*o->rs = (uint16_t)(period - 1u);
		*o->r = 0;                              /* duty 0 */
		*o->con1 = (uint16_t)(7u << 10) | 6u;   /* OCTSEL Fcy, OCM edge-aligned PWM */
		pps_out(pt->rp, o->pps);
		*r->tris &= (uint16_t)~m;
		return 0;
	}
	}
	return -1;
}

static int pt_read(const pin_point_t *pt)
{
	const regs_t *r;
	uint16_t m;

	if (!ok(pt))
		return -1;
	r = &regs[pt->port];
	m = (uint16_t)(1u << pt->bit);
	switch (pt->mode) {
	case PIN_MODE_IN:
		return (*r->port & m) != 0;
	case PIN_MODE_OUT:
		return (*r->lat & m) != 0;
	case PIN_MODE_BUS:
		/* an input bus: the pins' levels, all from one PORT read; an output bus: its latch */
		return (int)((((pt->flags & PIN_F_IN) ? *r->port : *r->lat) & pin_point_mask(pt)) >> pt->bit);
	case PIN_MODE_ADC:
	case PIN_MODE_RMS:
		return slot_read(pt->an);
	case PIN_MODE_PWM:
		if (pt->unit >= OC_UNITS)
			return -1;
		return (int)((unsigned long)*oc[pt->unit].r * 1000ul / ((unsigned long)*oc[pt->unit].rs + 1ul));
	}
	return -1;
}

static int pt_write(const pin_point_t *pt, int raw)
{
	const regs_t *r;
	uint16_t m;

	if (!ok(pt))
		return -1;
	r = &regs[pt->port];
	m = (uint16_t)(1u << pt->bit);
	if (pt->mode == PIN_MODE_OUT) {
		if (raw > 0) *r->lat |= m; else *r->lat &= (uint16_t)~m;
		return 0;
	}
	if (pt->mode == PIN_MODE_BUS && !(pt->flags & PIN_F_IN)) {
		m = pin_point_mask(pt);
		if (raw < 0)
			raw = 0;
		*r->lat = (uint16_t)((*r->lat & ~m) | (((uint16_t)raw << pt->bit) & m));   /* one write */
		return 0;
	}
	if (pt->mode == PIN_MODE_PWM && pt->unit < OC_UNITS) {
		const oc_t *o = &oc[pt->unit];

		*o->r = pin_duty((float)raw / 1000.0f, *o->rs);
		return 0;
	}
	return -1;
}

static void pt_release(const pin_point_t *pt)
{
	const regs_t *r;
	uint16_t m;

	if (!ok(pt))
		return;
	r = &regs[pt->port];
	m = pin_point_mask(pt);
	*r->tris |= m;                          /* first: nothing driven from here on */
	if (pt->mode == PIN_MODE_ADC || pt->mode == PIN_MODE_RMS) {
		int i = slot_of(pt->an);

		if (i >= 0)
			slot[i].used = 0;
	}
	if (pt->mode == PIN_MODE_PWM && pt->unit < OC_UNITS) {
		*oc[pt->unit].con1 = 0;
		pps_out(pt->rp, 0);
	}
	*r->lat &= (uint16_t)~m;
	*r->odc &= (uint16_t)~m;
}

static const pin_port_t pic24 = {pt_setup, pt_read, pt_write, pt_release, 1}; /* bus_in: yes */

const pin_port_t *pin_pic24_port(unsigned long f)
{
	fcy = f;
	return &pic24;
}
