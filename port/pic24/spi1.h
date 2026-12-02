/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file spi1.h
 * @brief SPI1 master on the PIC24FJ GA6xx / GB6xx: 8-bit exchange, mode 0..3, MSB first, its
 * pins through PPS. The exchange a vfs_spi_t takes (vfs/dev/spi.h): the memory drivers and the
 * SPI node (vfs/dev/spidev.h) share it.
 *
 * @code
 * spi1_initialize(FCY, 17, 29, 10);           // SCK RP17 (RF5), SDO RP29 (RB15), SDI RP10 (RF4)
 * static spidev_t spi1 = {{NULL, spi1_exchange}, spi1_setup};
 * spidev_register("spi1", &spi1);             // /dev/spi1; its chip select by `spi1 -c NODE`
 * @endcode
 * Starts at 1 MHz, mode 0. The chip selects are the board's (pins, or pin nodes for -c).
 */

#ifndef LETS_PIC24_SPI1_H
#define LETS_PIC24_SPI1_H

#include <stdint.h>

/**
 * @brief Maps SCK and SDO out and SDI in (RPn numbers; PPS unlocked: before the board locks
 * it) and starts SPI1 as master for the instruction clock @p fcy (Hz).
 */
void spi1_initialize(unsigned long fcy, uint8_t rp_sck, uint8_t rp_sdo, uint8_t rp_sdi);

/**
 * @brief The clock (the nearest not above @p hz, fcy / 2 at most) and SPI mode @p mode 0..3
 * (CPOL = mode >> 1, CPHA = mode & 1). @return 0, -1 out of range.
 */
int spi1_setup(unsigned long hz, int mode);

/** @brief Sends @p byte, returns the byte received. */
uint8_t spi1_exchange(uint8_t byte);

#endif /* LETS_PIC24_SPI1_H */
