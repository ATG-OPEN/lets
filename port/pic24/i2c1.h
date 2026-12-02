/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file i2c1.h
 * @brief I2C1 master on the PIC24FJ GA6xx / GB6xx (SCL1 RG2, SDA1 RG3 on the 64-pin parts: fixed
 * pins, no PPS), polled: a transaction runs to its STOP in one call (100 kHz: ~0.1 ms a byte),
 * each step bounded by a timeout (a stuck bus: -1, the module reset). For the I2C node
 * (vfs/dev/i2cdev.h):
 *
 * @code
 * i2c1_initialize(FCY);                          // nothing touched yet
 * static i2cdev_t i2c1 = {.transfer = i2c1_transfer, .setup = i2c1_setup};
 * i2cdev_register("i2c1", &i2c1);                // /dev/i2c1; 100 kHz at its first use
 * @endcode
 * The module is enabled by the first i2c1_setup(): until then RG2 / RG3 stay what the board
 * made them (inputs). Enabled, it drives them open drain (the bus needs its pull-ups).
 */

#ifndef LETS_PIC24_I2C1_H
#define LETS_PIC24_I2C1_H

#include <stdint.h>

/** @brief The instruction clock @p fcy (Hz) for the baud rate; nothing else is done. */
void i2c1_initialize(unsigned long fcy);

/**
 * @brief Enables I2C1 as master at @p hz (10 kHz..1 MHz): I2C1BRG = Fcy / hz - Fcy x 120 ns - 2
 * (DS30010074, as MCC computes it: 157 for 100 kHz at Fcy 16 MHz). @return 0, -1 out of range.
 */
int i2c1_setup(unsigned long hz);

/**
 * @brief One transaction with @p addr (7 bits): START, @p nw bytes of @p wr, then (@p nr > 0) a
 * repeated START and @p nr bytes into @p rd, the last not acknowledged; STOP. @p nw 0: the read
 * alone; both 0: the address alone. @return 0, -1 no acknowledge, a collision or a timeout.
 */
int i2c1_transfer(uint8_t addr, const uint8_t *wr, unsigned int nw, uint8_t *rd, unsigned int nr);

#endif /* LETS_PIC24_I2C1_H */
