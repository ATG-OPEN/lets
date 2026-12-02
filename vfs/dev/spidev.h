/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file spidev.h
 * @brief An SPI bus as a node for programs and scripts: one write is one transaction, a read
 * gives the bytes the chip sent back during it.
 *
 * The bus is a vfs_spi_t (vfs/dev/spi.h), the one the memory drivers take, so a chip behind the
 * node and a memory chip share it (tasks are cooperative: a write runs its whole transaction
 * before another task runs). From ArgScript:
 * @code{.unparsed}
 *   pin cs3 RB14 out 1                  # the chip select: an output pin node, 1 = idle
 *   spi1 -c cs3 -s 1000000 -m 0         # chip select node, clock Hz, SPI mode 0..3
 *   send /dev/spi1 0x9F 0 0 0           # one transaction: CS low, 4 bytes out, CS high
 *   recv /dev/spi1 0                    # the 4 bytes received; $? 4
 *   take id u16 @1
 * @endcode
 * The node's commands: `NAME -c NODE` the chip select is the node NODE (a pin node: 0.0 written
 * selects, 1.0 releases), `-c -` the bus's own select again; `-s HZ` and `-m MODE` through the
 * port's setup (the whole bus: the memory chips on it too). Without -c the vfs_spi_t's select
 * is used (NULL: none).
 *
 * @code
 * static spidev_t spi1 = {{NULL, spi1_exchange}, spi1_setup};     // port/pic24/spi1.h
 * spidev_register("spi1", &spi1);
 * @endcode
 */

#ifndef VFS_SPIDEV_H
#define VFS_SPIDEV_H

#include "spi.h"

#ifndef SPIDEV_MAX
#define SPIDEV_MAX 32 /**< Bytes of a transaction kept for the read (more are sent, not kept). */
#endif

/** An SPI node. Fill spi and setup; the rest is the driver's (zero). */
typedef struct {
	vfs_spi_t spi;				  /**< The bus; its select may be NULL (-c). */
	int (*setup)(unsigned long hz, int mode); /**< -s / -m; NULL: fixed. 0, -1 refused. */
	void *cs;				  /**< -c: the select node (vfs_node_t), NULL: spi.select. */
	unsigned long hz;			  /**< The last -s (0: the port's default). */
	unsigned char mode;			  /**< The last -m. */
	unsigned char n;			  /**< Bytes kept of the last transaction. */
	unsigned char rx[SPIDEV_MAX];		  /**< Those bytes. */
} spidev_t;

/**
 * @brief Creates the node @p name for the bus @p d (kept: static memory).
 * @return 0, -1 on a NULL argument or when the node can't be created.
 */
int spidev_register(const char *name, spidev_t *d);

#endif /* VFS_SPIDEV_H */
