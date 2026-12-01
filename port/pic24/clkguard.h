/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file clkguard.h
 * @brief PIC24: the clock guard - the system clock checked against the LPRC, a software reset
 * when it is far off (docs/porting.md "Clock guard").
 *
 * A supply transient can leave the oscillator running several times too fast with every clock
 * register as it should be (a PIC24FJ1024GA606 board on a 24 V switch-on: 3.3 x). Nothing in the
 * chip notices; the guard does, by counting the 31 kHz LPRC on Timer1 against the scheduler's
 * clock (task_get_system_time(), which runs on Fcy):
 *
 *  - clkguard_early(), the first call in main() (before SYSTEM_Initialize()): Timer1 on the
 *    LPRC, then about DELAY_MS (1 s) of busy waiting, timed by the LPRC, before the clock switch
 *    and any pin or peripheral is set up, so the supply settles. The boot is recorded.
 *  - clkguard_start(), after task_initialize() and vfs_initialize(), before the rc: the clock is
 *    measured (~66 ms), then about every second from the scheduler loop (no task of its own: the
 *    port's watchdog kick calls it). Off by more than PERCENT from the nominal: a fault record,
 *    then a software reset (top: `reset software`); at most RESETS in a row (no good
 *    measurement between them), then the board stays up and records one fault a boot.
 *    It registers the command `clk` (`clk clear`).
 *
 * The record (a boot counter, the last 4 boots, the last 4 faults) is in RAM a reset keeps
 * (MCLR, brown-out, watchdog, software, trap); a power-on reset (RCON POR) starts it again.
 * The guard owns Timer1: the project must not use it (MCC: no tmr1.c).
 *
 * Settings: once, at file scope in main.c, like LETS_STORAGE():
 * @code
 * #include "port/pic24/clkguard.h"
 *
 * LETS_CLKGUARD(16000000, 0, 0, 0); // nominal Fcy (Hz, 0: shown in % only), %, resets, delay ms (0: default)
 * // or LETS_CLKGUARD_OFF();         // the calls do nothing
 *
 * int main(void)
 * {
 *     clkguard_early();
 *     SYSTEM_Initialize();
 *     ...
 *     task_initialize(system_time_get);
 *     vfs_initialize();
 *     clkguard_start();       // best before file systems and board set-up
 *     system("/boot/rc");
 *     tasks_start();
 * }
 * @endcode
 * Chips: PIC24FJ1024GA610/GB610 family (PIC24FJ128..1024 GA606/GA610/GB606/GB610), where
 * T1CON TECS 10 is the LPRC (DS30010074H, Register 12-1); another chip stops the build until its
 * Timer1 source is checked (docs/porting.md).
 */

#ifndef LETS_CLKGUARD_H
#define LETS_CLKGUARD_H

#include <stdint.h>

#define CLKGUARD_PERCENT  40   /**< Default: a fault when off by more than 40 % (the LPRC is +-20 %). */
#define CLKGUARD_RESETS	  5    /**< Default: software resets in a row at most, then stay up. */
#define CLKGUARD_DELAY_MS 1000 /**< Default: the wait at every start, before the clock switch. */

/** The settings, from LETS_CLKGUARD() in the project's main.c. */
typedef struct {
	uint32_t fcy;	   /**< Nominal Fcy in Hz, only to show Hz (0: shown as % of nominal). */
	uint16_t delay_ms; /**< Busy wait in clkguard_early(). */
	uint8_t percent;   /**< Off by more than this: a fault. */
	uint8_t resets;	   /**< Software resets in a row at most. */
	uint8_t on;	   /**< 0: LETS_CLKGUARD_OFF(), the calls do nothing. */
} clkguard_config_t;

extern const clkguard_config_t clkguard_config;

/** @p N, or @p DEFAULT when @p N is 0. */
#define CLKGUARD_OR(N, DEFAULT) ((N) > 0 ? (N) : (DEFAULT))

/**
 * @brief The clock guard's settings. Use exactly once, at file scope in main.c (or
 * LETS_CLKGUARD_OFF()). A 0 is the default. Out of range stops the build.
 * @param FCY_HZ   Nominal Fcy in Hz, for `clk` only (0: shown as % of nominal).
 * @param PERCENT  A fault when off by more (0: 40), 5..90.
 * @param RESETS   Software resets in a row at most (0: 5), up to 100.
 * @param DELAY_MS The busy wait in clkguard_early() (0: 1000), up to 4000.
 */
#define LETS_CLKGUARD(FCY_HZ, PERCENT, RESETS, DELAY_MS)                                          \
	typedef char lets_clkguard_ok[((FCY_HZ) >= 0 && CLKGUARD_OR(PERCENT, CLKGUARD_PERCENT) >= 5 &&  \
				       CLKGUARD_OR(PERCENT, CLKGUARD_PERCENT) <= 90 && (RESETS) >= 0 &&  \
				       (RESETS) <= 100 && (DELAY_MS) >= 0 && (DELAY_MS) <= 4000) ? 1 : -1]; \
	const clkguard_config_t clkguard_config = {(FCY_HZ), CLKGUARD_OR(DELAY_MS, CLKGUARD_DELAY_MS),      \
						   CLKGUARD_OR(PERCENT, CLKGUARD_PERCENT),               \
						   CLKGUARD_OR(RESETS, CLKGUARD_RESETS), 1}

/** @brief The clock guard off: clkguard_early() and clkguard_start() do nothing. */
#define LETS_CLKGUARD_OFF() const clkguard_config_t clkguard_config = {0, 0, 0, 0, 0}

/** @brief First in main(), before SYSTEM_Initialize(): Timer1 on the LPRC, the wait, the boot record. */
void clkguard_early(void);

/** @brief After task_initialize() and vfs_initialize(), before the rc: the first check, the periodic one, `clk`. */
void clkguard_start(void);

/**
 * @brief The periodic check: called by port_wdt_kick() (port/pic24/wdt.c) through
 * port_wdt_kick_hook once clkguard_start() has set it; measures about once a second, and
 * only outside a task (a kick from task_busy() inside a flash rewrite is left alone).
 */
void clkguard_poll(void);

/** Called by port_wdt_kick() when set (port/pic24/wdt.c; NULL: nothing). */
extern void (*port_wdt_kick_hook)(void);

#endif /* LETS_CLKGUARD_H */
