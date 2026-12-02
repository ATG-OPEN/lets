/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* An SPI bus as a node (spidev.h): a write is one chip-select transaction, a read its bytes. */

#include "spidev.h"

#include "../vfs.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void spidev_select(spidev_t *d, bool on)
{
	if (d->cs != NULL) {
		vfs_node_t *n = d->cs;
		float v = on ? 0.0f : 1.0f; /* the select pin is active low */

		/* the node's own write, not a handle: nothing held that a task's end could close */
		if (n->handlers != NULL && n->handlers->write_handler != NULL)
			n->handlers->write_handler(n->args, &v, sizeof(v));
	} else if (d->spi.select != NULL) {
		d->spi.select(on);
	}
}

static int spidev_write(void *args, void *buffer, unsigned int length)
{
	spidev_t *d = args;
	const unsigned char *b = buffer;

	if (d == NULL || buffer == NULL || d->spi.exchange == NULL)
		return -1;

	spidev_select(d, true);

	for (unsigned int i = 0; i < length; i++) {
		unsigned char r = d->spi.exchange(b[i]);

		if (i < SPIDEV_MAX)
			d->rx[i] = r;
	}

	spidev_select(d, false);
	d->n = (unsigned char)((length < SPIDEV_MAX) ? length : SPIDEV_MAX);

	return (int)length;
}

/* the bytes of the last transaction, once */
static int spidev_read(void *args, void *buffer, unsigned int length)
{
	spidev_t *d = args;
	unsigned int n;

	if (d == NULL || buffer == NULL)
		return -1;

	n = (d->n < length) ? d->n : length;
	memcpy(buffer, d->rx, n);
	d->n = 0;

	return (int)n;
}

/* NAME -c NODE|- -s HZ -m MODE */
static int spidev_execute(void *args, int argc, char *argv[])
{
	spidev_t *d = args;
	unsigned long hz;
	int mode;

	if (d == NULL)
		return -1;

	hz = d->hz;
	mode = d->mode;

	for (int i = 1; i < argc; i += 2) {
		const char *v = (i + 1 < argc) ? argv[i + 1] : NULL;

		if (v == NULL || argv[i][0] != '-' || argv[i][2] != '\0')
			goto usage;

		switch (argv[i][1]) {
		case 'c':
			d->cs = NULL;
			if (strcmp(v, "-") != 0) {
				int fd = open(v, O_WRONLY, 0);

				d->cs = (fd >= 0) ? vfs_fd_node(fd) : NULL;
				if (fd >= 0)
					close(fd);
				if (d->cs == NULL) {
					printf("%s: %s is not a node\n", argv[0], v);
					return -1;
				}
				spidev_select(d, false);
			}
			break;
		case 's':
			hz = strtoul(v, NULL, 0);
			break;
		case 'm':
			mode = atoi(v);
			break;
		default:
			goto usage;
		}
	}

	if (argc == 1) {
		printf("%s: %lu Hz, mode %d, %s select\n", argv[0], d->hz, d->mode, (d->cs != NULL) ? "node" : "bus");
		return 0;
	}

	if (hz != d->hz || mode != d->mode) {
		if (d->setup == NULL || mode < 0 || mode > 3 || d->setup(hz, mode) < 0) {
			printf("%s: -s %lu -m %d refused\n", argv[0], hz, mode);
			return -1;
		}
		d->hz = hz;
		d->mode = (unsigned char)mode;
	}

	return 0;

usage:
	printf("usage: %s [-c NODE|-] [-s HZ] [-m 0..3]\n", argv[0]);
	return -1;
}

static const vfs_handler_t spidev_node = {
	.read_handler = spidev_read,
	.write_handler = spidev_write,
	.execute_handler = spidev_execute,
};

int spidev_register(const char *name, spidev_t *d)
{
	if (name == NULL || d == NULL)
		return -1;

	return (vfs_node_create(name, false, d, &spidev_node) < 0) ? -1 : 0;
}
