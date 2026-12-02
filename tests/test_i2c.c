/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The I2C node (vfs/dev/i2cdev.h) on a PC, as the SPI node's test: a fake bus with two chips
 * (0x48: a register pointer, then registers; 0x50 the same), every other address not
 * acknowledging. From C (write `ADDR NREAD DATA...`, read the bytes back once), the command
 * (`i2c1`, `-s`, `-d`), and from ArgScript (send / recv / take on /dev/i2c1, $? of a missing chip).
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/i2cdev.h"
#include "../argscript/argscript.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

LETS_STORAGE(0, 24, 0, 0, 0, 8192);

static int fails, checks;

#define CHECK(c)                                                                     \
	do {                                                                         \
		checks++;                                                            \
		if (!(c)) {                                                          \
			fails++;                                                     \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
		}                                                                    \
	} while (0)

static uint64_t fake_us = 1000000u;

static uint64_t fake_clock(void)
{
	return fake_us += 50u;
}

/* ---- the bus: chips 0x48 and 0x50, each a pointer and 256 registers ---- */

static uint8_t regs[2][256], ptr[2];
static unsigned long set_hz;
static int setups, transfers;
static unsigned last_nw, last_nr;

static int chip(uint8_t addr)
{
	return (addr == 0x48) ? 0 : (addr == 0x50) ? 1 : -1;
}

static int fake_transfer(uint8_t addr, const uint8_t *wr, unsigned int nw, uint8_t *rd, unsigned int nr)
{
	int c = chip(addr);

	transfers++;
	last_nw = nw;
	last_nr = nr;
	if (c < 0)
		return -1; /* no acknowledge */
	if (nw > 0) {
		ptr[c] = wr[0];
		for (unsigned i = 1; i < nw; i++)
			regs[c][ptr[c]++] = wr[i];
	}
	for (unsigned i = 0; i < nr; i++)
		rd[i] = regs[c][ptr[c]++];
	return 0;
}

static int fake_setup(unsigned long hz)
{
	if (hz > 400000ul)
		return -1; /* this bus: up to fast mode */
	setups++;
	set_hz = hz;
	return 0;
}

static i2cdev_t i2c1 = {.transfer = fake_transfer, .setup = fake_setup};

static void from_c(void)
{
	uint8_t rx[40], tx[40];
	int fd;

	CHECK(i2cdev_register("i2c1", &i2c1) == 0 && i2cdev_register(NULL, &i2c1) == -1);
	fd = open("/dev/i2c1", O_RDWR, 0);
	CHECK(fd >= 0);
	CHECK(setups == 0 && transfers == 0); /* nothing touched before the first use */

	/* write registers 0x10.. of 0x48, then read them back: pointer, repeated start, 3 bytes */
	CHECK(write(fd, "\x48\x00\x10\xAA\xBB\xCC", 6) == 6 && setups == 1 && set_hz == 100000ul);
	CHECK(regs[0][0x10] == 0xAA && regs[0][0x12] == 0xCC && read(fd, rx, sizeof(rx)) == 0);
	CHECK(write(fd, "\x48\x03\x10", 3) == 3 && last_nw == 1 && last_nr == 3);
	CHECK(read(fd, rx, sizeof(rx)) == 3 && rx[0] == 0xAA && rx[1] == 0xBB && rx[2] == 0xCC);
	CHECK(read(fd, rx, sizeof(rx)) == 0); /* once */
	/* a read alone (no data: from the chip's pointer), the address alone */
	CHECK(write(fd, "\x48\x02", 2) == 2 && last_nw == 0 && last_nr == 2 && read(fd, rx, 1) == 1);
	CHECK(write(fd, "\x50\x00", 2) == 2 && last_nw == 0 && last_nr == 0);
	/* no acknowledge: -1, EIO, nothing to read; the bytes kept before are gone */
	CHECK(write(fd, "\x48\x01\x10", 3) == 3);
	CHECK(write(fd, "\x21\x01\x00", 3) == -1 && errno == EIO && read(fd, rx, sizeof(rx)) == 0);
	CHECK(i2c1.last == -1);
	/* not a transaction: too short, a 10-bit address, more than I2CDEV_MAX to read */
	CHECK(write(fd, "\x48", 1) == -1 && errno == EINVAL);
	CHECK(write(fd, "\x80\x00", 2) == -1 && errno == EINVAL);
	tx[0] = 0x48;
	tx[1] = I2CDEV_MAX + 1;
	CHECK(write(fd, tx, 2) == -1);
	tx[1] = I2CDEV_MAX;
	tx[2] = 0;
	CHECK(write(fd, tx, 3) == 3 && read(fd, rx, sizeof(rx)) == I2CDEV_MAX && rx[0x10] == 0xAA);
	close(fd);

	/* the command */
	CHECK(system("i2c1") == 0);
	CHECK(system("i2c1 -s 400000") == 0 && set_hz == 400000ul && i2c1.hz == 400000ul);
	CHECK(system("i2c1 -s 1000000") == -1 && i2c1.hz == 400000ul); /* the port refuses */
	CHECK(system("i2c1 -s 5000") == -1 && system("i2c1 -x") == -1 && system("i2c1 -s") == -1);
	transfers = 0;
	CHECK(system("i2c1 -d") == 2 && transfers == 0x70); /* 0x48 and 0x50 of 0x08..0x77 */
}

/* ---- ArgScript ---- */

static char res[256];

static int res_write(void *args, void *buffer, unsigned int length)
{
	size_t n = strlen(res);

	if (n + length >= sizeof(res))
		return -1;
	memcpy(res + n, buffer, length);
	res[n + length] = '\0';
	return (int)length;
}

static const vfs_handler_t res_node = {.write_handler = res_write};

static int stage;

static int checks_task(void *arg, uint64_t now)
{
	(void)arg, (void)now;
	if (stage == 0) {
		from_c();
		CHECK(vfs_node_create("res", false, NULL, &res_node) >= 0);
		regs[1][0x00] = 0x01;
		regs[1][0x01] = 0x90; /* a temperature sensor's 0x0190 */
		CHECK(argscript_start("i2", "i2c1 -s 100000\n"
					    "send /dev/i2c1 0x50 0 0x20 0x12 0x34\nwrite /dev/res $?\n"
					    "send /dev/i2c1 0x50 2 0x00\nrecv /dev/i2c1 0\nwrite /dev/res ,$?\n"
					    "take t i16\nwrite /dev/res ,$t\n"
					    "send /dev/i2c1 0x33 1 0\nwrite /dev/res ,$?.\n") == 0);
		stage = 1;
		return 1;
	}
	if (strchr(res, '.') == NULL && fake_us < 30000000u)
		return 1;
	CHECK(strcmp(res, "5,2,400,-1.") == 0);
	CHECK(regs[1][0x20] == 0x12 && regs[1][0x21] == 0x34 && set_hz == 100000ul);
	fprintf(stderr, "i2c: %d checks, %d failed (%s)\n", checks, fails, res);
	exit(fails ? 1 : 0);
}

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();
	vfs_interpreter_set(argscript_execute);
	task_create("checks", checks_task, NULL);
	tasks_start();
	return 1;
}
