/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The PIC24 clock guard (port/pic24/clkguard.c) on the host: fake registers (tests/pic24clk),
 * a fake time with two clocks - the CPU's (Fcy, which the scheduler's microseconds count) and
 * the LPRC on Timer1 - and the real kernel. A reset is a longjmp() back to main(), which boots
 * again as the chip does: the SFRs start over, RAM the guard keeps (LETS_NOINIT) does not.
 *
 *   1 power-on, a good clock: the ~1 s wait (timed by the LPRC, the reset clock 4 MHz), the
 *     clock before the switch, the first check, the checks every ~1 s, no reset
 *   2 MCLR: the record kept; the clock goes 3.3 x fast while a task is in a long task_busy()
 *     call (a flash rewrite): no reset inside it, one after it, at the next loop: top says
 *     `reset software`
 *   3 the clock is fast at every boot: reset at clkguard_start() until 5 in a row, then the
 *     board stays up with one fault record a boot
 *   4 MCLR, a good clock with the LPRC 20 % fast: no fault, the row starts again
 *   5 the clock half as fast: a fault
 *   6 power-on: the record starts again
 *   7 the LPRC never counts: the wait is bounded, no measurement, no reset
 *   8 the record corrupted (no POR): started again; `clk`, `clk clear`
 * The OFF build (-DTEST_OFF): the calls touch nothing.
 */
#undef clock_gettime /* the PC's own clock (port/host/prelude.h renamed the kernel's) */

#include "../port/pic24/clkguard.c" /* its statics: the record */

#include "../kernel/alloc.h"
#include "../vfs/vfs.h"

#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

LETS_STORAGE(0, 0, 0, 0, 0, 4096);
#ifdef TEST_OFF
LETS_CLKGUARD_OFF();
#else
LETS_CLKGUARD(16000000, 0, 0, 0); /* 16 MIPS, 40 %, 5 resets, 1 s */
#endif

static int failures;

#define CHECK(c)                                                                                   \
	do {                                                                                       \
		if (!(c)) {                                                                        \
			fprintf(stderr, "clkguard: FAILED line %d: %s\n", __LINE__, #c);           \
			failures++;                                                                \
		}                                                                                  \
	} while (0)

/* ---- the fake chip -------------------------------------------------------------------- */

volatile uint16_t RCON, OSCCON, CLKDIV, OSCTUN, T1CON, PR1;
struct fake_iec0 IEC0bits;

#define NOMINAL 16e6

static double now_s;	   /* real time */
static double cpu_hz;	   /* Fcy now */
static double sys_us;	   /* what the scheduler's timer counted, in nominal microseconds */
static double lprc = 1.0;  /* the LPRC: 31 kHz x this, 0: it never counts */
static double t1_frac;	   /* Timer1 ticks not counted yet */
static uint16_t tmr1;
static unsigned long clrwdts;

static void advance(double s)
{
	now_s += s;
	sys_us += s * cpu_hz / NOMINAL * 1e6;
	if ((T1CON & 0x8302u) == 0x8202u) /* TON, TECS LPRC, TCS */
		t1_frac += s * 31000.0 * lprc / 64.0;
}

volatile uint16_t *fake_tmr1(void)
{
	double whole;

	advance(16.0 / cpu_hz); /* a read takes a few cycles */
	whole = floor(t1_frac);
	tmr1 = (uint16_t)(tmr1 + (uint16_t)whole);
	t1_frac -= whole;
	return &tmr1;
}

void fake_clrwdt(void)
{
	clrwdts++;
}

void __delay32(unsigned long cycles)
{
	advance((double)cycles / cpu_hz);
}

/* the scheduler's clock: every read takes 160 cycles */
static uint64_t now_us(void)
{
	advance(160.0 / cpu_hz);
	return (uint64_t)sys_us;
}

/* ---- the port, as port/pic24/wdt.c --------------------------------------------------- */

static jmp_buf chip;
enum { BOOT_FIRST, BOOT_RESET, BOOT_NEXT };

void (*port_wdt_kick_hook)(void);
static unsigned long kicks;

void port_wdt_kick(void)
{
	kicks++;
	if (port_wdt_kick_hook != NULL)
		port_wdt_kick_hook();
}

task_reset_t port_wdt_reset_cause(uint16_t *raw)
{
	uint16_t r = RCON;

	*raw = r;
	RCON &= (uint16_t)~0xC2DFu;
	return (r & 0x0010u)   ? TASK_RESET_WATCHDOG
	       : (r & 0x0040u) ? TASK_RESET_SOFTWARE
	       : (r & 0x0080u) ? TASK_RESET_PIN
	       : (r & 0x0001u) ? TASK_RESET_POWER_ON
	       : (r & 0x0002u) ? TASK_RESET_BROWN_OUT
			       : TASK_RESET_OTHER;
}

void port_wdt_reset_now(void)
{
	RCON |= 0x0040u; /* SWR */
	longjmp(chip, BOOT_RESET);
}

/* the SFRs after a reset, and the reset clock: FRC 8 MHz, Fcy 4 MHz */
static void chip_reset(uint16_t rcon_flags)
{
	RCON |= rcon_flags;
	OSCCON = 0x0000u;
	CLKDIV = 0x3000u;
	OSCTUN = 0;
	T1CON = 0;
	PR1 = 0xFFFFu;
	tmr1 = 0;
	t1_frac = 0;
	cpu_hz = 4e6;
	sys_us = 0; /* the scheduler's timer starts again */
}

/* ---- the scenarios -------------------------------------------------------------------- */

static int phase = 1;
static int in_phase;	    /* boots in this phase */
static double fcy_switch;   /* Fcy after SYSTEM_Initialize() */
static uint64_t run_us;	    /* the phase ends after this much system time */
static bool writer_done;

static int end_task(void *arg, uint64_t now)
{
	if (now < run_us)
		return 100;
	longjmp(chip, BOOT_NEXT);
}

/* phase 2: at 3 s the clock goes fast; then one long call (3 s) with task_busy() */
static __attribute__((unused)) int writer(void *arg, uint64_t now)
{
	uint64_t t0;

	if (now < 3000000u)
		return 100;
	cpu_hz = 3.3 * NOMINAL;
	t0 = task_get_system_time();
	while (task_get_system_time() - t0 < 3000000u)
		task_busy();
	writer_done = true;
	return -1;
}

static __attribute__((unused)) int clk(const char *arg)
{
	char *argv[] = {"clk", (char *)arg, NULL};

	return clk_command(NULL, arg ? 2 : 1, argv);
}

static __attribute__((unused)) double near(double a, double b)
{
	return fabs(a - b) / b;
}

int main(void)
{
	double t_start;
	int why;

	signal(SIGALRM, SIG_DFL);
	alarm(60);
	setvbuf(stdout, NULL, _IOLBF, 0);

	chip_reset(0x0003u); /* POR, BOR */

	why = setjmp(chip);
	if (why == BOOT_RESET && phase == 2) {
		/* the periodic check after the long call: phase 3 boots from this reset */
		CHECK(writer_done); /* not inside it */
		CHECK(cg.faults == 1 && cg.row == 1 && cg.resets == 1 && cg.fault[0].n == 2);
		CHECK(cg.fault[0].ratio > 1400 && cg.fault[0].ratio < 3400);
		CHECK(cg.fault[0].up >= 6 && cg.fault[0].up <= 9);
		fprintf(stderr, "clkguard: phase 2 fault %u per mille at %lu s (system time)\n",
			cg.fault[0].ratio, (unsigned long)cg.fault[0].up);
		phase = 3;
		in_phase = 0;
		chip_reset(0);
	} else if (why == BOOT_RESET) {
		chip_reset(0);
		in_phase++;
	} else if (why == BOOT_NEXT) {
		phase++;
		in_phase = 0;
		switch (phase) {
		case 2:
		case 4:
		case 5:
			chip_reset(0x0080u); /* MCLR */
			break;
		case 6:
		case 7:
			chip_reset(0x0003u); /* power-on */
			break;
		case 8:
			cg.check = 0x1234u; /* a corrupted record */
			chip_reset(0x0080u);
			break;
		default:
			goto done;
		}
	}
	lprc = (phase == 4) ? 1.2 : (phase == 7) ? 0.0 : 1.0;
	fcy_switch = (phase == 3) ? 3.3 * NOMINAL : (phase == 5) ? 0.5 * NOMINAL : NOMINAL;
	run_us = (phase == 2) ? 20000000u : 5000000u;

	/* ---- main() of a board ---- */
	t_start = now_s;
	clkguard_early();
	double waited = now_s - t_start;

	cpu_hz = fcy_switch; /* SYSTEM_Initialize(): the clock switch */
	OSCCON = 0x1120u;    /* FRCPLL, LOCK */
	vfs_initialize();
	task_initialize(now_us);
	clkguard_start(); /* may reset */
	task_create("end", end_task, NULL);

#ifdef TEST_OFF
	CHECK(waited < 0.001 && T1CON == 0 && port_wdt_kick_hook == NULL && cg_b == NULL);
	CHECK(cg.magic == 0 && cg.boots == 0);
	if (phase > 1)
		goto done;
#else
	switch (phase) {
	case 1:
		CHECK(task_reset_reason() == TASK_RESET_POWER_ON);
		CHECK(near(waited, 1.0) < 0.01);	      /* LPRC-timed: 484 ticks of 64 / 31 kHz */
		CHECK(near(cg_b->pre, 4000) < 0.03);	      /* the reset clock, Fcy 4 MHz */
		CHECK(near(cg_b->ratio, 1000) < 0.01);
		CHECK(cg.boots == 1 && cg.faults == 0 && cg.row == 0);
		CHECK(cg_b->osccon == 0x1120u && cg_b->rcon == 0x0003u);
		CHECK(clrwdts >= 10);
		break;
	case 2:
		if (in_phase == 0) {
			CHECK(task_reset_reason() == TASK_RESET_PIN);
			CHECK(cg.boots == 2 && cg_last > 990 && cg_last < 1010);
			task_create("writer", writer, NULL);
		}
		break;
	case 3:
		/* fast at every boot: clkguard_start() reset it (rows 2..5), the 5th boot stays up */
		CHECK(task_reset_reason() == TASK_RESET_SOFTWARE);
		CHECK(in_phase == 4);
		CHECK(cg.row == 5 && cg.resets == 5 && cg.faults == 6 && cg_faulted);
		CHECK(near(cg_b->ratio, 3300) < 0.02);
		break;
	case 4:
		CHECK(task_reset_reason() == TASK_RESET_PIN);
		CHECK(near(cg_b->ratio, 1000 / 1.2) < 0.02); /* the LPRC +20 %: inside 40 % */
		CHECK(cg.row == 0 && cg.faults == 6 && !cg_faulted);
		CHECK(near(waited, 1.0 / 1.2) < 0.02);
		break;
	case 5:
		/* half the clock: 5 resets from clkguard_start(), the 6th boot stays up */
		CHECK(in_phase == 5 && task_reset_reason() == TASK_RESET_SOFTWARE);
		CHECK(cg.faults == 12 && cg.row == 5 && cg.resets == 10);
		CHECK(near(cg.fault[(cg.fi + 3) % 4].ratio, 500) < 0.02);
		break;
	case 6:
		CHECK(task_reset_reason() == TASK_RESET_POWER_ON);
		CHECK(cg.boots == 1 && cg.faults == 0 && cg.row == 0 && cg.resets == 0);
		break;
	case 7:
		CHECK(waited > 3.9 && waited < 4.2); /* 16,000 steps of 1,000 cycles at 4 MHz */
		CHECK(cg_b->pre == 0 && cg_b->ratio == 0 && cg.faults == 0);
		break;
	case 8:
		CHECK(cg.boots == 1 && cg_b->rcon == 0x0080u);
		CHECK(clk(NULL) == 0);
		CHECK(clk("clear") == 0 && cg.boots == 0 && cg.magic == CG_MAGIC);
		CHECK(clk("x") == -1);
		break;
	}
#endif
	tasks_start();

done:
#ifndef TEST_OFF
	CHECK(phase == 9);
	CHECK(kicks > 1000);
#endif
	if (failures) {
		fprintf(stderr, "clkguard: %d FAILED\n", failures);
		return 1;
	}
	printf("clkguard%s: ok\n",
#ifdef TEST_OFF
	       " (off)"
#else
	       ""
#endif
	);
	return 0;
}
