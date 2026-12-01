/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The PIC24 registers port/pic24/clkguard.c uses, for a host test (tests/test_clkguard.c): plain
 * memory, except TMR1, which the test plays (the LPRC counting while time passes).
 */
#ifndef TEST_CLK_XC_H
#define TEST_CLK_XC_H

#include <stdint.h>

extern volatile uint16_t RCON, OSCCON, CLKDIV, OSCTUN, T1CON, PR1;
extern struct fake_iec0 {
	unsigned T1IE : 1;
} IEC0bits;

volatile uint16_t *fake_tmr1(void); /* brings Timer1 up to the fake time */
#define TMR1 (*fake_tmr1())

void fake_clrwdt(void);
#define ClrWdt() fake_clrwdt()

#endif /* TEST_CLK_XC_H */
