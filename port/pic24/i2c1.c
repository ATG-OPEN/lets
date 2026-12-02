/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * I2C1 master on the PIC24FJ GA6xx / GB6xx (i2c1.h), polled. I2C1CONL: I2CEN 15, ACKDT 5, ACKEN 4,
 * RCEN 3, PEN 2, RSEN 1, SEN 0; I2C1STAT: ACKSTAT 15, TRSTAT 14, BCL 10, IWCOL 7 (DS30010074).
 */
#include "i2c1.h"

#include <xc.h>

#if !defined(I2C1CONL) || !defined(I2C1BRG)
#error "port/pic24/i2c1.c: written for the I2C of the PIC24FJ GA6xx/GB6xx (I2C1CONL)"
#endif

#define CON_EN	  0x8000u
#define CON_ACKDT 0x0020u
#define CON_ACKEN 0x0010u
#define CON_RCEN  0x0008u
#define CON_PEN	  0x0004u
#define CON_RSEN  0x0002u
#define CON_SEN	  0x0001u
#define CON_STEPS 0x001Fu
#define ST_ACK	  0x8000u /* ACKSTAT: 1 = not acknowledged */
#define ST_TR	  0x4000u /* TRSTAT: a byte going out */
#define ST_BCL	  0x0400u
#define ST_IWCOL  0x0080u

/* a step's bound: ~10 cycles a round, so ~20 ms at 16 MIPS (a byte at 10 kHz is 0.9 ms) */
#define SPIN 30000u

static unsigned long i2c_fcy;

static int wait_con(uint16_t bits)
{
	for (unsigned int n = SPIN; n > 0; n--)
		if (!(I2C1CONL & bits))
			return 0;
	return -1;
}

static int wait_tx(void)
{
	for (unsigned int n = SPIN; n > 0; n--)
		if (!(I2C1STAT & ST_TR))
			return 0;
	return -1;
}

static int put(uint8_t b)
{
	I2C1TRN = b;
	if (I2C1STAT & (ST_IWCOL | ST_BCL))
		return -1;
	if (wait_tx() < 0)
		return -1;
	return (I2C1STAT & ST_ACK) ? -1 : 0;
}

static int get(uint8_t *b, int last)
{
	I2C1CONL |= CON_RCEN;
	if (wait_con(CON_RCEN) < 0)
		return -1;
	*b = (uint8_t)I2C1RCV;
	if (last)
		I2C1CONL |= CON_ACKDT;
	else
		I2C1CONL &= (uint16_t)~CON_ACKDT;
	I2C1CONL |= CON_ACKEN;
	return wait_con(CON_ACKEN);
}

/* the module off and on again: a stuck step or a collision */
static void reset(void)
{
	uint16_t con = I2C1CONL & (uint16_t)~CON_STEPS;

	I2C1CONL = 0;
	I2C1STAT = 0;
	I2C1CONL = con;
}

int i2c1_setup(unsigned long hz)
{
	unsigned long brg;

	if (i2c_fcy == 0 || hz < 10000ul || hz > 1000000ul)
		return -1;
	brg = i2c_fcy / hz;
	brg -= i2c_fcy / 8333333ul + 2ul; /* the 120 ns pulse gobbler delay, and 2 */
	if (brg < 2ul || brg > 0xFFFFul)
		return -1;
	I2C1CONL = 0;
	I2C1BRG = (uint16_t)brg;
	I2C1STAT = 0;
	I2C1CONL = CON_EN;
	return 0;
}

void i2c1_initialize(unsigned long fcy)
{
	i2c_fcy = fcy;
}

int i2c1_transfer(uint8_t addr, const uint8_t *wr, unsigned int nw, uint8_t *rd, unsigned int nr)
{
	int r = 0;

	if (!(I2C1CONL & CON_EN) || wait_con(CON_STEPS) < 0 || wait_tx() < 0) {
		reset();
		return -1;
	}
	I2C1STAT &= (uint16_t)~(ST_BCL | ST_IWCOL);

	I2C1CONL |= CON_SEN;
	if (wait_con(CON_SEN) < 0) {
		reset();
		return -1;
	}
	if (nw > 0 || nr == 0) {
		r = put((uint8_t)(addr << 1));
		for (unsigned int i = 0; r == 0 && i < nw; i++)
			r = put(wr[i]);
		if (r == 0 && nr > 0) {
			I2C1CONL |= CON_RSEN;
			r = wait_con(CON_RSEN);
		}
	}
	if (r == 0 && nr > 0) {
		r = put((uint8_t)((addr << 1) | 1u));
		for (unsigned int i = 0; r == 0 && i < nr; i++)
			r = get(&rd[i], i + 1u == nr);
	}
	I2C1CONL |= CON_PEN;
	if (wait_con(CON_PEN) < 0 || (I2C1STAT & ST_BCL)) {
		reset();
		return -1;
	}
	return r;
}
