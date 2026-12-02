/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* The I2C1 registers port/pic24/i2c1.c uses, as plain memory: `make test` compiles it on the PC
   (-fsyntax-only) so that a change to it is checked without XC16. */
#ifndef TEST_XC_I2C_H
#define TEST_XC_I2C_H

#include <stdint.h>

extern volatile uint16_t I2C1CONL, I2C1STAT, I2C1BRG, I2C1TRN, I2C1RCV;
#define I2C1CONL I2C1CONL
#define I2C1BRG	 I2C1BRG

#endif /* TEST_XC_I2C_H */
