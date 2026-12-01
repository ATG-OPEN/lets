/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * PIC24: the clock guard (clkguard.h, docs/porting.md "Clock guard"). From the bench diagnostic
 * of drn-boards diag-clock-20261201 (923db78), owner 2026-12-01: into the LETS PIC24 port,
 * universal, on by default.
 *
 * Two clocks: Timer1 on the LPRC (31 kHz +-20 %, independent of the FRC, the primary
 * oscillator and the PLL) and the scheduler's microseconds (task_get_system_time(), a timer on
 * Fcy). Their ratio, in per mille of nominal, is what is checked: 1000 = the clock the project
 * believes it has. The nominal Fcy of LETS_CLKGUARD() only turns it into Hz for `clk`.
 *
 * RCON is only read here (the boot record, POR): LETS reads and clears it in task_initialize()
 * (port_wdt_reset_cause(), top's `reset ...`). The guard resets only after that, so the next
 * boot sees SWR alone: top says `reset software`, and a POR flag never survives into a boot
 * that did not power up (it would start the record again and the limit of resets in a row
 * would never hold).
 */
#include "clkguard.h"

#include "../../kernel/task.h"
#include "../../include/lets/node.h"

#include <xc.h>
#include <libpic30.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/*
 * Timer1 from the LPRC: T1CON TECS = 10 is the LPRC on the PIC24FJ1024GA610/GB610 family
 * (DS30010074H, Register 12-1: 11 TxCK, 10 LPRC, 01 T1CK, 00 SOSC). Other chips: the TECS
 * meanings differ (dsPIC33CK: no LPRC; PIC24FJ GA0xx, PIC24E, dsPIC33E/F: no TECS at all).
 */
#if defined(__PIC24FJ128GA606__) || defined(__PIC24FJ256GA606__) || defined(__PIC24FJ512GA606__) ||       \
	defined(__PIC24FJ1024GA606__) || defined(__PIC24FJ128GA610__) || defined(__PIC24FJ256GA610__) ||  \
	defined(__PIC24FJ512GA610__) || defined(__PIC24FJ1024GA610__) || defined(__PIC24FJ128GB606__) ||  \
	defined(__PIC24FJ256GB606__) || defined(__PIC24FJ512GB606__) || defined(__PIC24FJ1024GB606__) ||  \
	defined(__PIC24FJ128GB610__) || defined(__PIC24FJ256GB610__) || defined(__PIC24FJ512GB610__) ||   \
	defined(__PIC24FJ1024GB610__) || defined(CLKGUARD_HOST_TEST)
#define CG_TECS_LPRC 2u
#else
#error "clkguard: Timer1's LPRC source (T1CON TECS) is not checked for this chip: docs/porting.md, Clock guard"
#endif

#if defined(__XC16__)
/* CG_T1CON's bits where the device header has them (XC16's gcc has no _Static_assert) */
typedef char cg_t1con_layout[(_T1CON_TON_POSITION == 15 && _T1CON_TECS_POSITION == 8 && _T1CON_TCKPS_POSITION == 4 &&
			      _T1CON_TSYNC_POSITION == 2 && _T1CON_TCS_POSITION == 1) ? 1 : -1];
#endif

/* TON, TECS LPRC, TCKPS 1:64, TSYNC, TCS (the extended source) */
#define CG_T1CON   (0x8000u | (CG_TECS_LPRC << 8) | 0x0020u | 0x0004u | 0x0002u)
#define CG_LPRC	   31000ul /* Hz, nominal */
#define CG_PRE	   64u	   /* Timer1 prescaler: a tick ~2.06 ms, 16 bits wrap after ~135 s */
#define CG_TICKS_S 484u	   /* ticks in ~1 s: the periodic check */
#define CG_GATE	   32u	   /* ticks of one boot measurement, ~66 ms */
#define CG_CHUNK   1000u   /* cycles of one step of the early wait */
#define CG_MAX_US  60000000ul /* a sample over more (a stalled loop): not used */

#define CG_MAGIC  0xC1D6u
#define CG_BOOTS  4u
#define CG_FAULTS 4u

#define CG_POR	 0x0001u /* RCON POR */
#define CG_OSWEN 0x0001u /* OSCCON: a clock switch still pending */
#define CG_LOCK	 0x0020u /* OSCCON: PLL locked */

typedef struct {
	uint16_t n;	 /* boot number, 0: an empty slot */
	uint16_t rcon;	 /* at reset, before LETS clears it */
	uint16_t osccon; /* at clkguard_start(), after the clock switch */
	uint16_t clkdiv;
	uint16_t osctun;
	uint16_t pre;	 /* kHz before the clock switch (the early wait against the LPRC), 0: none */
	uint16_t ratio;	 /* per mille of nominal at clkguard_start(), 0: no measurement */
} cg_boot_t;

typedef struct {
	uint32_t up;	/* s since boot (on the system clock: off as much as the clock) */
	uint16_t n;	/* boot number */
	uint16_t ratio; /* per mille of nominal */
	uint16_t rcon, osccon, clkdiv, osctun;
} cg_fault_t;

static LETS_NOINIT struct {
	uint16_t magic, check;
	uint16_t boots, faults, resets; /* resets: the guard's own, all */
	uint8_t row;			/* the guard's resets in a row */
	uint8_t bi, fi;			/* the next slots */
	cg_boot_t boot[CG_BOOTS];
	cg_fault_t fault[CG_FAULTS];
} cg;

/* this boot's (set in clkguard_early(): the host test starts boots without a C start-up) */
static cg_boot_t *cg_b;
static bool cg_faulted; /* a fault recorded this boot */
static uint16_t cg_t;	/* the last periodic sample: Timer1, system time */
static uint64_t cg_s;
static uint16_t cg_last; /* the last ratio */

static void cg_clear(void)
{
	memset(&cg, 0, sizeof(cg));
	cg.magic = CG_MAGIC;
	cg.check = (uint16_t)~CG_MAGIC;
}

void clkguard_early(void)
{
	uint16_t r = RCON, n = 0, t;
	uint16_t max = (uint16_t)(clkguard_config.delay_ms * 16u); /* steps: 1 s at 16 MIPS */

	cg_b = NULL;
	cg_faulted = false;
	cg_last = 0;
	port_wdt_kick_hook = NULL;
	if (!clkguard_config.on)
		return;

	if (cg.magic != CG_MAGIC || cg.check != (uint16_t)~CG_MAGIC || (r & CG_POR) || cg.bi >= CG_BOOTS ||
	    cg.fi >= CG_FAULTS)
		cg_clear();
	cg.boots++;
	cg_b = &cg.boot[cg.bi];
	cg.bi = (uint8_t)((cg.bi + 1u) % CG_BOOTS);
	memset(cg_b, 0, sizeof(*cg_b));
	cg_b->n = cg.boots;
	cg_b->rcon = r;

	T1CON = 0;
	TMR1 = 0;
	PR1 = 0xFFFFu;
	IEC0bits.T1IE = 0;
	T1CON = CG_T1CON;

	/* the wait, timed by the LPRC whatever the reset clock is; bounded if the LPRC never counts
	   (FWDTEN = ON_SWDTEN: the watchdog is off now; clrwdt anyway) */
	do {
		__delay32(CG_CHUNK);
		ClrWdt();
		t = TMR1;
	} while (++n < max && t < (uint16_t)((uint32_t)clkguard_config.delay_ms * CG_LPRC / CG_PRE / 1000u));
	if (t > 0)
		cg_b->pre = (uint16_t)((uint32_t)n * CG_CHUNK / 1000u * (CG_LPRC / CG_PRE) / t);
}

/* per mille of nominal: system microseconds over LPRC microseconds; 0: none */
static uint16_t cg_ratio(uint64_t us, uint16_t ticks)
{
	uint32_t r;

	if (ticks == 0 || us > CG_MAX_US)
		return 0;
	r = (uint32_t)us * (CG_LPRC / 1000u) / ((uint32_t)ticks * CG_PRE); /* 1000 us / (t 64 / 31 kHz) */
	return r == 0 ? 1u : (r > 0xFFFFu ? 0xFFFFu : (uint16_t)r);
}

/* a measurement over CG_GATE ticks, from a tick's edge; 0 when the LPRC or the system clock
   does not count (bounded: at most ~2 s of system time) */
static uint16_t cg_measure(void)
{
	uint16_t t0 = TMR1;
	uint64_t s0 = task_get_system_time(), s;

	if (s0 == 0)
		return 0; /* before task_initialize() */
	while (TMR1 == t0)
		if (task_get_system_time() - s0 > 2000000u)
			return 0;
	t0 = TMR1;
	s0 = task_get_system_time();
	do {
		s = task_get_system_time();
		if (s - s0 > 2000000u)
			return 0;
	} while ((uint16_t)(TMR1 - t0) < CG_GATE);
	return cg_ratio(s - s0, CG_GATE);
}

static bool cg_ok(uint16_t ratio)
{
	return ratio > 10u * (100u - clkguard_config.percent) && ratio < 10u * (100u + clkguard_config.percent);
}

static void cg_check(uint16_t ratio)
{
	cg_fault_t *f;

	if (ratio == 0)
		return;
	cg_last = ratio;
	if (cg_ok(ratio)) {
		cg.row = 0;
		return;
	}
	if (cg_faulted && cg.row >= clkguard_config.resets)
		return; /* staying up: one record a boot */
	f = &cg.fault[cg.fi];
	cg.fi = (uint8_t)((cg.fi + 1u) % CG_FAULTS);
	cg.faults++;
	cg_faulted = true;
	f->up = (uint32_t)(task_get_system_time() / 1000000u);
	f->n = cg.boots;
	f->ratio = ratio;
	f->rcon = cg_b->rcon;
	f->osccon = OSCCON;
	f->clkdiv = CLKDIV;
	f->osctun = OSCTUN;
	if (cg.row < clkguard_config.resets) {
		cg.row++;
		cg.resets++;
		port_wdt_reset_now(); /* RCON was cleared by task_initialize(): `reset software` */
	}
}

void clkguard_poll(void)
{
	int c = task_get_current();
	uint16_t t = TMR1, dt = (uint16_t)(t - cg_t);
	uint64_t s;

	if (dt < CG_TICKS_S || (c >= 0 && c < (int)task_table_max))
		return;
	s = task_get_system_time();
	cg_check(cg_ratio(s - cg_s, dt));
	cg_t = t;
	cg_s = s;
}

static void cg_hz(uint16_t ratio)
{
	if (clkguard_config.fcy)
		printf(" %luHz", (unsigned long)((uint64_t)clkguard_config.fcy * ratio / 1000u));
	else
		printf(" %u.%u%%", ratio / 10u, ratio % 10u);
}

static void cg_regs(uint16_t rcon, uint16_t osccon, uint16_t clkdiv, uint16_t osctun)
{
	printf(" R%04X O%04X D%04X T%04X%s%s\n", rcon, osccon, clkdiv, osctun, (osccon & CG_OSWEN) ? " oswen" : "",
	       (osccon & CG_LOCK) ? " lock" : "");
}

static int clk_command(void *args, int argc, char *argv[])
{
	uint16_t i;

	(void)args;
	if (argc == 2 && strcmp(argv[1], "clear") == 0) {
		cg_clear();
		printf("clk: cleared\n");
		return 0;
	}
	if (argc != 1) {
		printf("usage: clk [clear]\n");
		return -1;
	}
	printf("now");
	cg_hz(cg_measure());
	printf(" last");
	cg_hz(cg_last);
	printf(" nominal %luHz +-%u%%\n", (unsigned long)clkguard_config.fcy, clkguard_config.percent);
	printf("boots %u resets %u row %u/%u faults %u\n", cg.boots, cg.resets, cg.row, clkguard_config.resets,
	       cg.faults);
	for (i = 0; i < CG_BOOTS; i++) {
		const cg_boot_t *b = &cg.boot[(cg.bi + CG_BOOTS - 1u - i) % CG_BOOTS];

		if (b->n == 0)
			continue;
		printf("b%u", b->n);
		cg_hz(b->ratio);
		printf(" pre %ukHz", b->pre);
		cg_regs(b->rcon, b->osccon, b->clkdiv, b->osctun);
	}
	for (i = 0; i < CG_FAULTS && i < cg.faults; i++) {
		const cg_fault_t *f = &cg.fault[(cg.fi + CG_FAULTS - 1u - i) % CG_FAULTS];

		printf("F b%u up %lus", f->n, (unsigned long)f->up);
		cg_hz(f->ratio);
		cg_regs(f->rcon, f->osccon, f->clkdiv, f->osctun);
	}
	return 0;
}

void clkguard_start(void)
{
	if (cg_b == NULL)
		return; /* off, or clkguard_early() was not called */
	cg_b->osccon = OSCCON;
	cg_b->clkdiv = CLKDIV;
	cg_b->osctun = OSCTUN;
	if (T1CON != CG_T1CON) { /* the project's start-up touched Timer1 (PMD, MCC): take it back */
		T1CON = 0;
		PR1 = 0xFFFFu;
		IEC0bits.T1IE = 0;
		T1CON = CG_T1CON;
	}
	vfs_register_app("clk", clk_command);
	cg_b->ratio = cg_measure();
	cg_check(cg_b->ratio);
	cg_t = TMR1;
	cg_s = task_get_system_time();
	port_wdt_kick_hook = clkguard_poll;
}
