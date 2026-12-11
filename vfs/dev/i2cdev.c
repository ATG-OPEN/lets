/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* An I2C bus as a node (i2cdev.h): a write `ADDR NREAD DATA...` is one transaction, a read its bytes. */

#include "i2cdev.h"

#include "../vfs.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the clock at the first use, when no -s came */
static int i2cdev_ready(i2cdev_t *d)
{
	if (d->hz != 0)
		return 0;
	if (d->setup != NULL && d->setup(I2CDEV_HZ) < 0)
		return -1;
	d->hz = I2CDEV_HZ;
	return 0;
}

static int i2cdev_write(void *args, void *buffer, unsigned int length)
{
	i2cdev_t *d = args;
	const unsigned char *b = buffer;
	unsigned int nr;

	if (d == NULL || buffer == NULL || d->transfer == NULL || i2cdev_ready(d) < 0)
		return -1;

	d->n = 0;
	nr = (length >= 2) ? b[1] : 0;
	if (length < 2 || b[0] > 0x7F || nr > I2CDEV_MAX) {
		errno = EINVAL;
		return -1;
	}

	d->last = d->transfer(b[0], b + 2, length - 2u, d->rx, nr);
	if (d->last < 0) {
		errno = EIO;
		return -1;
	}

	d->n = (unsigned char)nr;
	return (int)length;
}

/* the bytes read in the last transaction, once */
static int i2cdev_read(void *args, void *buffer, unsigned int length)
{
	i2cdev_t *d = args;
	unsigned int n;

	if (d == NULL || buffer == NULL)
		return -1;

	n = (d->n < length) ? d->n : length;
	memcpy(buffer, d->rx, n);
	d->n = 0;

	return (int)n;
}

/* NAME [-s HZ] [-d] */
static int i2cdev_execute(void *args, int argc, char *argv[])
{
	i2cdev_t *d = args;

	if (d == NULL)
		return -1;

	if (argc == 1) {
		printf("%s: %lu Hz, last %s\n", argv[0], (d->hz != 0) ? d->hz : I2CDEV_HZ,
		       (d->last < 0) ? "no acknowledge" : "ok");
		return 0;
	}

	if (argc == 3 && strcmp(argv[1], "-s") == 0) {
		unsigned long hz = strtoul(argv[2], NULL, 0);

		if (hz < 10000ul || hz > 1000000ul || (d->setup != NULL && d->setup(hz) < 0)) {
			printf("%s: -s %lu refused (10000..1000000)\n", argv[0], hz);
			return -1;
		}
		d->hz = hz;
		return 0;
	}

	if (argc == 2 && strcmp(argv[1], "-d") == 0) {
		int found = 0;

		if (d->transfer == NULL || i2cdev_ready(d) < 0)
			return -1;
		for (uint8_t a = 0x08; a <= 0x77; a++) {
			if (d->transfer(a, NULL, 0, NULL, 0) == 0) {
				printf("%s0x%02x", found ? " " : "", a);
				found++;
			}
		}
		printf("%s", found ? "\n" : "no chip\n"); /* a literal format: smart-io */
		return found;
	}

	printf("usage: %s [-s HZ] [-d]\n", argv[0]);
	return -1;
}

static const vfs_handler_t i2cdev_node = {
	.read_handler = i2cdev_read,
	.write_handler = i2cdev_write,
	.execute_handler = i2cdev_execute,
};

int i2cdev_register(const char *name, i2cdev_t *d)
{
	if (name == NULL || d == NULL)
		return -1;

	return (vfs_node_create(name, false, d, &i2cdev_node) < 0) ? -1 : 0;
}
