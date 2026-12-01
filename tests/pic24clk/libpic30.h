/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* XC16's busy wait, for tests/test_clkguard.c: the test advances its fake time by the cycles */
#ifndef TEST_CLK_LIBPIC30_H
#define TEST_CLK_LIBPIC30_H

void __delay32(unsigned long cycles);

#endif /* TEST_CLK_LIBPIC30_H */
