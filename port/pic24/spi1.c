/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * SPI1 master on the PIC24FJ GA6xx / GB6xx (spi1.h): the enhanced SPI in its standard-buffer
 * mode (ENHBUF 0), 8 bit, clock from the peripheral clock Fcy (MCLKEN 0): Fsck = Fcy / (2 x
 * (BRG + 1)). PPS output codes SDO1 7, SCK1OUT 8; inputs RPINR20 SDI1R, SCK1R (DS30010074).
 */
#include "spi1.h"

#include <xc.h>

#if !defined(SPI1CON1L) || !defined(SPI1BRGL) || !defined(RPINR20)
#error "port/pic24/spi1.c: written for the enhanced SPI of the PIC24FJ GA6xx/GB6xx (docs/porting.md, SPI)"
#endif

#define PPS_SDO1    7u
#define PPS_SCK1OUT 8u

static unsigned long spi_fcy;

static void pps_out(uint8_t rp, uint8_t code)
{
	volatile uint16_t *r = &RPOR0 + rp / 2u;

	if (rp & 1u)
		*r = (uint16_t)((*r & 0x00FFu) | ((uint16_t)code << 8));
	else
		*r = (uint16_t)((*r & 0xFF00u) | code);
}

int spi1_setup(unsigned long hz, int mode)
{
	unsigned long brg;
	uint16_t con;

	if (mode < 0 || mode > 3 || hz == 0 || spi_fcy == 0)
		return -1;

	/* the nearest clock not above hz */
	brg = (spi_fcy / 2ul + hz - 1ul) / hz;
	brg = (brg > 0ul) ? brg - 1ul : 0ul;
	if (brg > 0x1FFFul)
		return -1;

	/* MSTEN; CKP = CPOL; CKE = !CPHA (data out on the active-to-idle edge in mode 0 and 2) */
	con = (uint16_t)(1u << 5);
	if (mode & 2)
		con |= (uint16_t)(1u << 6);
	if (!(mode & 1))
		con |= (uint16_t)(1u << 8);

	SPI1CON1Lbits.SPIEN = 0;
	SPI1CON1L = con;
	SPI1CON1H = 0;
	SPI1CON2L = 0;		/* 8 bit (MODE32/MODE16 0) */
	SPI1STATL = 0;
	SPI1BRGL = (uint16_t)brg;
	SPI1CON1Lbits.SPIEN = 1;
	return 0;
}

void spi1_initialize(unsigned long fcy, uint8_t rp_sck, uint8_t rp_sdo, uint8_t rp_sdi)
{
	spi_fcy = fcy;
	__builtin_write_OSCCONL(OSCCON & 0xBF); /* IOLOCK 0 (no effect once locked) */
	pps_out(rp_sck, PPS_SCK1OUT);
	pps_out(rp_sdo, PPS_SDO1);
	RPINR20bits.SDI1R = rp_sdi;
	RPINR20bits.SCK1R = rp_sck;
	spi1_setup(1000000ul, 0);
}

uint8_t spi1_exchange(uint8_t byte)
{
	uint8_t r;

	while (SPI1STATLbits.SPITBF)
		;
	SPI1BUFL = byte;
	while (SPI1STATLbits.SPIRBE)
		;
	r = (uint8_t)SPI1BUFL;
	return r;
}
