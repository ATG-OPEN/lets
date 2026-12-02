/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file i2cdev.h
 * @brief An I2C master bus as a node for programs and scripts, made as the SPI node
 * (vfs/dev/spidev.h): one write is one transaction (address, bytes out, bytes in), a read gives
 * the bytes the chip sent back in it.
 *
 * A write is `ADDR NREAD DATA...`: the 7-bit address of the chip, how many bytes to read back
 * (0..I2CDEV_MAX), then the bytes to write (any number, also none). The transaction: START,
 * ADDR+W, DATA..., then when NREAD > 0 a repeated START, ADDR+R and NREAD bytes (the last one
 * not acknowledged), STOP. No DATA: only the read (START, ADDR+R...). No DATA and NREAD 0: the
 * address alone (is a chip there?). A write returns its length, or -1 when the chip did not
 * acknowledge (errno EIO; nothing kept to read) or the bytes are not a transaction (EINVAL).
 * From ArgScript:
 * @code{.unparsed}
 *   i2c1 -s 400000                      # the clock (100 kHz until the first -s)
 *   send /dev/i2c1 0x48 2 0x00          # chip 0x48: write 00 (its register), read 2 bytes
 *   recv /dev/i2c1 0                    # the 2 bytes; $? 2
 *   take t i16
 *   send /dev/i2c1 0x48 0 0x01 0x60     # a write only: register 01 = 60
 *   if $? < 0                           # -1: no acknowledge
 * @endcode
 * The node's command: `NAME` the clock and the last result, `-s HZ` the clock (through the
 * port's setup: 10 kHz to 1 MHz), `-d` every address 0x08..0x77 that acknowledges (a scan).
 * The bus is not touched until the first transaction or -s (then at I2CDEV_HZ unless set).
 *
 * @code
 * static i2cdev_t i2c1 = {.transfer = i2c1_transfer, .setup = i2c1_setup}; // port/pic24/i2c1.h
 * i2cdev_register("i2c1", &i2c1);                           // /dev/i2c1
 * @endcode
 */

#ifndef VFS_I2CDEV_H
#define VFS_I2CDEV_H

#include <stdint.h>

#ifndef I2CDEV_MAX
#define I2CDEV_MAX 32 /**< Most bytes read back in one transaction. */
#endif
#ifndef I2CDEV_HZ
#define I2CDEV_HZ 100000ul /**< The clock before the first -s. */
#endif

/** An I2C node. Fill transfer and setup; the rest is the driver's (zero). */
typedef struct {
	/**
	 * One transaction with the chip @p addr (7 bits): @p nw bytes of @p wr written, then @p nr
	 * bytes read into @p rd (a repeated START between when both). @return 0, -1 no acknowledge
	 * or a bus error (the bus is left stopped).
	 */
	int (*transfer)(uint8_t addr, const uint8_t *wr, unsigned int nw, uint8_t *rd, unsigned int nr);
	/** The clock in Hz (-s); NULL: fixed. @return 0, -1 refused. */
	int (*setup)(unsigned long hz);
	unsigned long hz;	      /**< The clock set (0: not yet; I2CDEV_HZ at the first use). */
	int last;		      /**< The last transaction: 0 acknowledged, -1 not. */
	unsigned char n;	      /**< Bytes kept of the last transaction's read. */
	unsigned char rx[I2CDEV_MAX]; /**< Those bytes. */
} i2cdev_t;

/**
 * @brief Creates the node @p name for the bus @p d (kept: static memory).
 * @return 0, -1 on a NULL argument or when the node can't be created.
 */
int i2cdev_register(const char *name, i2cdev_t *d);

#endif /* VFS_I2CDEV_H */
