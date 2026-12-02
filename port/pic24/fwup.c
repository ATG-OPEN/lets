/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * PIC24FJ1024GA610/GB610 family in dual partition mode: the chip's part of opt/fwup.c
 * (fwup_hw_*, docs/fwup.md). Every fact from DS30010074H (data sheet) and DS70005156B (FRM
 * "Dual Partition Flash Program Memory"):
 *
 *  - FBOOT (0x801800) BTMODE 10: dual partition mode, set by the programmer only (FRM 3.0),
 *    from the hex of a build for it (XC16 -mpartition=2, which defines __DUAL_PARTITION: the
 *    test here; FBOOT is not read at run time). 01 (protected: partition 1 not writable while
 *    inactive) does not suit the update.
 *  - The active partition is at 0, the inactive one at 0x400000; on a 1024 KB part each
 *    spans 0x56000 program addresses (Table 4-1), its configuration words at 0x55F00..
 *    (FICD 0x55F28) and FBTSEQ at 0x55FFC (Table 4-2). Erase page 1024 instructions
 *    (0x800), row 128, double word 2 (aligned).
 *  - Erasing or programming the inactive partition does not stall the CPU (DS30010074H 6.6,
 *    FRM 4.4.3): interrupts stay on while an erase runs here. The double word goes through
 *    port/pic24/flash24.c (20 us with interrupts off), the same for the confirmation, which
 *    programs the active partition's FBTSEQ (that one stalls the CPU for those 20 us).
 *  - FBTSEQ: BSEQ 11:0, IBSEQ 23:12 its complement, else invalid (= 0xFFF); at a reset the
 *    lower valid one boots, equal or none: partition 1 (FRM 3.2.4.1).
 *  - BOOTSWP (FRM 3.2.4.2): enabled by FICD BTSWP 0; after the NVMKEY unlock; followed by a
 *    single-word instruction that writes the PC (CALL Wn: a CALL, as a stack frame may be
 *    open); the partitions trade places, the code goes on in the new active one, peripherals,
 *    interrupts and RAM as they were. NVMCON SFTSWP 1 after it, P2ACTIV: partition 2 active.
 */
#include "../../opt/fwup.h"
#include "../../vfs/dev/flash24.h"

#include <xc.h>
#include <stdint.h>

#if defined(__PIC24FJ1024GA606__) || defined(__PIC24FJ1024GA610__) || \
	defined(__PIC24FJ1024GB606__) || defined(__PIC24FJ1024GB610__)
#define FW_SPAN 0x56000ul /* Table 4-1, dual: 0x000000-0x055FFE */
#define FW_SEQ	0x55FFCul /* Table 4-2: FBTSEQ */
#define FW_FICD 0x55F28ul /* Table 4-2: FICD, BTSWP its bit 15 (Register 30-10) */
#else
#error "fwup: this chip's partitions are not checked (DS30010074H Table 4-1, 4-2): add them here"
#endif

#define FW_OTHER 0x400000ul
#define FW_PAGE	 0x800ul
#define FW_DEVID 0xFF0000ul /* FAMID:DEV (Table 30-2), GA606: 0x6018 */

/* the swap's instructions, low in the flash (the FRM wants the PC's target within 32 KB) */
#ifndef FWUP_SWAP_ADDRESS
#define FWUP_SWAP_ADDRESS 0x200
#endif

int fwup_hw_chip(fwup_chip_t *c)
{
#ifndef __DUAL_PARTITION
	(void)c;

	return -1; /* a single partition build: no inactive partition to read */
#else

	c->chip = flash24_hw_read(FW_DEVID) & 0xFFFFu;
	c->span = FW_SPAN;
	c->other = FW_OTHER;
	c->page = FW_PAGE;
	c->seq = FW_SEQ;
	c->active = NVMCONbits.P2ACTIV ? 2u : 1u;
	c->swapped = NVMCONbits.SFTSWP != 0u;
	c->can_swap = !(flash24_hw_read(FW_FICD) & 0x8000ul);

	return 0;
#endif
}

uint32_t fwup_hw_read(uint32_t addr)
{
	return flash24_hw_read(addr);
}

/* a page of the inactive partition: the CPU runs on meanwhile (20-40 ms), interrupts too */
int fwup_hw_erase(uint32_t addr)
{
	if (addr < FW_OTHER || addr >= FW_OTHER + FW_SPAN || (addr & (FW_PAGE - 1u))) {
		return -1;
	}

	NVMADRU = (uint16_t)(addr >> 16);
	NVMADR = (uint16_t)addr;
	NVMCON = 0x4003u; /* WREN, page erase */

	INTCON2bits.GIE = 0; /* no interrupt in the unlock sequence */
	__builtin_write_NVM();
	INTCON2bits.GIE = 1;

	while (NVMCONbits.WR) {
	}

	NVMCONbits.WREN = 0;

	return NVMCONbits.WRERR ? -1 : 0;
}

int fwup_hw_program(uint32_t addr, uint32_t w0, uint32_t w1)
{
	return flash24_hw_program(addr, w0, w1);
}

/* unlock, BOOTSWP, then the reset vector of the partition that is active now */
static void __attribute__((noinline, address(FWUP_SWAP_ADDRESS))) fw_swap_now(void)
{
	__asm__ volatile("mov #0, w1\n\t"
			 "disi #8\n\t"
			 "mov #0x55, w0\n\t"
			 "mov w0, NVMKEY\n\t"
			 "mov #0xAA, w0\n\t"
			 "mov w0, NVMKEY\n\t"
			 "bootswp\n\t"
			 "call w1"
			 :
			 :
			 : "w0", "w1", "memory");
}

/*
 * The new firmware starts from its reset vector, but nothing is reset: so first what its
 * start-up expects of a reset - no interrupt enabled or pending, the watchdog off (FWDTEN
 * ON_SWDTEN: the kernel turns it on), every peripheral module reset (its PMD bit set and
 * cleared: DS30010074H 10.0), GIE on as after a reset.
 */
void fwup_hw_swap(void)
{
	volatile uint16_t *r;

	INTCON2bits.GIE = 0;

	for (r = &IEC0; r <= &IEC7; r++) {
		*r = 0;
	}

	for (r = &IFS0; r <= &IFS7; r++) {
		*r = 0;
	}

	RCONbits.SWDTEN = 0;

	for (r = &PMD1; r <= &PMD8; r++) {
		*r = 0xFFFFu;
	}

	for (r = &PMD1; r <= &PMD8; r++) {
		*r = 0;
	}

	INTCON2bits.GIE = 1;

	fw_swap_now(); /* BTSWP set: BOOTSWP is a NOP and this firmware starts again (fwup checks first) */
}
