/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file fwup.h
 * @brief Firmware update: a firmware image is a plain file; `update FILE` makes it the running
 *        firmware, on trial until it confirms itself.
 *
 * For an MCU whose program flash has two partitions (PIC24FJ1024GA610/GB610 family in dual
 * partition mode, port/pic24/fwup.c): the running firmware is in the active partition, the
 * other one (inactive) takes the new image. docs/fwup.md has the whole story; in short:
 *
 *   update FILE      FILE (from any mounted file system) checked: header, chip, SHA-256; then
 *                    written to the inactive partition, read back, /boot and /cfg copied over,
 *                    and the new firmware started (BOOTSWP) on trial
 *   update /dev/fw   the same for an image already written to /dev/fw (the inactive partition
 *                    as a file: `dcp fw.img NODE:/dev/fw` streams straight into the flash)
 *   update -c        confirm the running firmware now: it stays after a reset
 *   update -a S      confirm by itself after S s of running (0: only `update -c`)
 *   update -s        status: active partition, boot sequence numbers, both versions
 *   update -v FILE   check FILE only
 *
 * A firmware on trial that resets before it is confirmed (a crash, the watchdog, power) is
 * gone: the chip boots the old one again. Nothing in the flow touches the active partition
 * except the confirmation (one double word), so a power loss at any moment leaves a firmware
 * that boots.
 *
 * The image (made by a host tool, e.g. drn-boards tools/fwimg.py), all numbers little endian:
 *
 * | offset | size | field |
 * |---|---|---|
 * | 0 | 4 | magic "LFW1" |
 * | 4 | 2 | format, 1 |
 * | 6 | 2 | header size, 256 |
 * | 8 | 4 | chip: DEVID (PIC24FJ1024GA606: 0x6018) |
 * | 12 | 4 | flags: bit 0 built for dual partition mode |
 * | 16 | 4 | partition span the image is for, program addresses (0x56000) |
 * | 20 | 4 | payload bytes |
 * | 24 | 2 | segments (1..16) |
 * | 26 | 2 | flag bit 1: the image's info page, in erase pages (its layout), else 0 |
 * | 28 | 2 | flag bit 1: the first carried page, in erase pages, else 0 |
 * | 30 | 2 | flag bit 1: the carried pages, else 0 |
 * | 32 | 32 | SHA-256 of the header (this field 0) and the payload |
 * | 64 | 64 | version text, 0-terminated |
 * | 128 | 128 | 16 segments: program address (u32, a multiple of 4), instructions (u32, even) |
 *
 * and the payload: each segment's instructions in address order, 3 bytes each (bits 0-7, 8-15,
 * 16-23). What no segment covers is erased flash (0xFFFFFF). Segments are ascending, inside the
 * partition, and stay out of the board's info page, its carried range and the boot sequence
 * word (FBTSEQ, which must be erased in the image).
 *
 * The layout (flags bit 1, since 2026-12-11): an image may say where ITS info page and carried
 * range are, so the next firmware can move them (the code / files boundary) with `update` alone:
 * the running firmware writes the header at the image's info page, keeps the image's segments
 * out of the image's info page and carried range, and fills the image's carried range: a page
 * also carried by the running firmware is copied, any other page is erased. Carried pages the
 * image drops are left (their files are gone for the new firmware). Without bit 1 the board's
 * own layout (fwup_layout_t) is used, as before. tools: drn-boards/tools/fwimg.py always sets it.
 */

#ifndef LETS_FWUP_H
#define LETS_FWUP_H

#include <stdbool.h>
#include <stdint.h>

#define FWUP_MAGIC	  0x3157464Cul /**< "LFW1", little endian. */
#define FWUP_FORMAT	  1u	       /**< Header format. */
#define FWUP_HEADER	  256u	       /**< Header bytes. */
#define FWUP_SEGMENTS	  16u	       /**< Segments in a header at most. */
#define FWUP_VERSION	  64u	       /**< Version text bytes, the 0 included. */
#define FWUP_FLAG_DUAL	  1ul	       /**< flags: built for dual partition mode. */
#define FWUP_FLAG_LAYOUT  2ul	       /**< flags: the header gives its info page and carried range. */
#define FWUP_SEQ_FIRST	  0xFFEu       /**< Boot sequence number of a first confirmation. */
#define FWUP_INFO_WORDS	  86u	       /**< Instructions the header takes in the info page (3 B each). */

#ifndef FWUP_CONFIRM_S
#define FWUP_CONFIRM_S 60u /**< Default: confirm by itself after this many s of running. */
#endif

/** The board's part: where its things are in each partition. */
typedef struct {
	uint32_t info;	     /**< Page that keeps the image header (page aligned, in no segment). */
	uint32_t carry;	     /**< First page carried over to the new firmware: /boot, /cfg. */
	uint32_t carry_size; /**< Program addresses carried (whole pages); 0: none. */
	uint16_t confirm_s;  /**< Confirm by itself after so many s (0: only `update -c`). */
} fwup_layout_t;

/**
 * @brief Makes /dev/fw and `update`, and starts the trial's confirmation when the running
 * firmware is not confirmed yet. Call once, after vfs_initialize() (it takes two nodes).
 * @return 0, or -1 when the chip has no dual partition mode (or no back end): no node then.
 */
int fwup_initialize(const fwup_layout_t *layout);

/**
 * @brief Confirms the running firmware: its boot sequence number below the other partition's.
 * @return 0 (also when it was confirmed already), -1.
 */
int fwup_confirm(void);

/** @brief The `update` command. */
int fwup_execute(void *args, int argc, char *argv[]);

/*
 * The chip's part (port/pic24/fwup.c; a host test has its own). Addresses are program
 * addresses: the active partition from 0, the inactive one from fwup_chip_t.other.
 */

/** What the chip says about its partitions. */
typedef struct {
	uint32_t chip;	/**< Device id. */
	uint32_t span;	/**< Program addresses in a partition (both the same). */
	uint32_t other; /**< Where the inactive partition is (0x400000). */
	uint32_t page;	/**< Erase page, program addresses. */
	uint32_t seq;	/**< The boot sequence word in a partition (FBTSEQ). */
	uint8_t active; /**< The physical partition running: 1 or 2. */
	bool swapped;	/**< It was started by a swap (BOOTSWP), not by a reset. */
	bool can_swap;	/**< The swap is enabled (configuration bits). */
} fwup_chip_t;

/** @brief Fills @p c. @return 0, or -1 when the chip does not run in dual partition mode. */
int fwup_hw_chip(fwup_chip_t *c);
/** @brief The instruction (24 bits) at @p addr. */
uint32_t fwup_hw_read(uint32_t addr);
/** @brief Erases the page at @p addr of the inactive partition. @return 0, -1. */
int fwup_hw_erase(uint32_t addr);
/** @brief Programs the double word at @p addr (erased before). @return 0, -1. */
int fwup_hw_program(uint32_t addr, uint32_t w0, uint32_t w1);
/** @brief Swaps the partitions and starts the new active one from its reset vector. Check
 *  fwup_chip_t.can_swap first: with the swap disabled the chip starts the running firmware
 *  again (PIC24); a host model may return. */
void fwup_hw_swap(void);

#endif /* LETS_FWUP_H */
