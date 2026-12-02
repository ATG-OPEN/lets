/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * A board's pin capabilities for the host tests: the PIC24M module on the DiRo4 v3.0 (drn-boards
 * diro-pic24m/caps.c, 2026-12-02): free RE0-RE7, RD4-RD7, RB2-RB15 (analog), RC15,
 * RF0 RF1 RF4 RF5, RG2 RG3 RG6-RG9; RPn of the module's pins.
 */
#include "../../opt/pin.h"

static uint8_t an(uint8_t port, uint8_t bit)
{
	return (port == 1) ? bit : PIN_NONE;
}

static uint8_t rp(uint8_t port, uint8_t bit)
{
	static const uint8_t b[16] = {0, 1, 13, 0xFF, 28, 18, 6, 7, 8, 9, 0xFF, 0xFF, 0xFF, 0xFF, 14, 29};
	static const uint8_t d[16] = {11, 24, 23, 22, 25, 20, 0xFF, 0xFF, 2, 4, 3, 12, 0xFF, 0xFF, 0xFF, 0xFF};
	static const uint8_t f[8] = {0xFF, 0xFF, 30, 16, 10, 17, 0xFF, 0xFF};
	static const uint8_t g[10] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 21, 26, 19, 27};

	switch (port) {
	case 1:
		return b[bit & 15u];
	case 3:
		return d[bit & 15u];
	case 5:
		return (bit < 8u) ? f[bit] : PIN_NONE;
	case 6:
		return (bit < 10u) ? g[bit] : PIN_NONE;
	}
	return PIN_NONE;
}

const pin_caps_t test_caps = {
	/*          A  B        C        D        E        F        G */
	.usable = {0, 0xFFFCu, 0x8000u, 0x00F0u, 0x00FFu, 0x0033u, 0x03CCu},
	.analog = {0, 0xFFFCu, 0, 0, 0, 0, 0},
	.an = an,
	.rp = rp,
	.pwm_units = 2,
	.vref = 3.3f,
	.adc_max = 4095,
};
