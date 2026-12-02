# Firmware update

A firmware is a plain file. `update FILE` checks it and makes it the running firmware, on trial
until it confirms itself. The file gets to the board like any other file (a file transfer to
`/dev/fw`, a copy to an SD card); nothing else in LETS knows about it.

`opt/fwup.c` (`fwup.h`) is the port-independent part: the image format, `/dev/fw`, the `update`
command, the trial and its confirmation. The chip's part is five functions, `fwup_hw_*()`:
`port/pic24/fwup.c` for the PIC24FJ1024GA610/GB610 family in dual partition mode. A port without
them (a PC, a single partition chip) has weak ones that say "no dual partition": `update` answers
so and there is no `/dev/fw`.

## Commands

| | |
|---|---|
| `update FILE` | FILE (any mounted file system) checked: header, chip, partition, SHA-256 over all of it. Then written to the inactive partition (each double word read back), the whole partition read again and hashed, `/boot` and `/cfg` copied over, and the new firmware started on trial. |
| `update /dev/fw` | the same for an image already written to `/dev/fw`: hashed again from the flash, carried, started. A reset in between does not matter. |
| `update -c` | confirm the running firmware now: it stays after a reset. |
| `update -a S` | confirm by itself after S s of running (0: only `update -c`). The board sets the default (`fwup_layout_t.confirm_s`, `FWUP_CONFIRM_S` 60). |
| `update -s` | the active partition (1 or 2, started by a reset or by the swap), confirmed or on trial, both boot sequence numbers, versions and SHA-256s. |
| `update -v FILE` | check FILE only. |

`update` runs as a task, a step a call (a row hashed, a page copied), so the links and the other
tasks keep running; the shell waits for it. It refuses while the running firmware is on trial
(confirm it first: else a reset would have nothing confirmed to fall back to).

## The flow, and why a power loss never bricks the board

On a dual partition chip the running firmware is in the active partition, mapped at 0; the other
one is the inactive partition at 0x400000. At a reset the partition with the lower valid boot
sequence number (FBTSEQ) runs; BOOTSWP swaps them without a reset, for this run only
(DS70005156B 3.2.4).

1. The image header is checked, then the info page (the image header's place in the partition)
   and the configuration page (with FBTSEQ) of the inactive partition are erased: from here on
   it holds no image and no boot sequence number.
2. The payload is programmed double word by double word (every page erased once first), each
   one read back. FBTSEQ stays erased: an image that sets it is refused.
3. When the payload is complete and its SHA-256 right, the header goes into the info page.
4. The whole image is hashed again from the flash (`update /dev/fw` starts here).
5. `/boot` and `/cfg` (the board's carried range) are copied page by page, unless the same;
   just before the swap, in one call, every carried page is compared again and copied once more
   if a task wrote it meanwhile.
6. BOOTSWP: the new firmware starts from its reset vector, on trial (its FBTSEQ erased).
7. After `confirm_s` s of running (or `update -c`) it programs its own FBTSEQ: one less than the
   other partition's (0xFFE when the other has none). From now on a reset runs it.

Only step 7 writes the active partition, one double word. A power loss (or a crash, the
watchdog) anywhere before it: the old partition has the lower valid number, the new one none, so
the old firmware boots with its `/boot` and `/cfg` as they were. During step 7: a half programmed
FBTSEQ is not a valid number (its bits can only go from 1 to 0, and BSEQ and IBSEQ must be
complements), so the old one boots. After it: the new one. The host test
`tests/test_fwup.c` cuts the power in each of the 3,556 flash operations of an update and its
confirmation on a model of the chip, and checks after each that the booted partition holds a
whole image with its files, and that the update then works. `tests/test_fwup_attack.c`
(an independent tester's) adds a segment past the partition, 2,000 fuzzed headers streamed into
`/dev/fw`, a power loss in a second update with a monotone erase, a stale `/dev/fw` and two
writers.

What a trial changes in `/cfg` (it writes its own copy) is lost when it rolls back.

## The image

Made on the host from the build's hex (drn-boards `tools/fwimg.py`). Little endian:

| offset | size | |
|---|---|---|
| 0 | 4 | magic `LFW1` |
| 4 | 2 | format, 1 |
| 6 | 2 | header size, 256 |
| 8 | 4 | chip: DEVID (PIC24FJ1024GA606 0x6018) |
| 12 | 4 | flags: bit 0, built for dual partition mode |
| 16 | 4 | partition span, program addresses (0x56000) |
| 20 | 4 | payload bytes |
| 24 | 2 | segments, 1..16 |
| 26 | 6 | 0 |
| 32 | 32 | SHA-256 over the header (this field 0) and the payload |
| 64 | 64 | version text, 0-terminated |
| 128 | 128 | 16 x (program address u32, a multiple of 4; instructions u32, even) |

The payload is each segment's instructions, 3 bytes each (bits 0-7, 8-15, 16-23). Whatever no
segment covers is erased flash. Segments ascend, stay in the partition and out of the info page
and the carried range. The header is checked before any flash operation, also on `/dev/fw` where
its SHA-256 is known only at the end of the stream: so a damaged header must never reach flash
outside the inactive partition. Each segment address is checked below the partition span first
(else `span - address` wraps), and the page erase refuses anything outside the partition too. The info page keeps the header 3 bytes an instruction (86 instructions).
`/dev/fw` reads back as the image file.

No signature: integrity is the SHA-256; who may write `/dev/fw` or a file is the file transfer's
login (the LETS shell password).

## `/dev/fw` and a file transfer

`/dev/fw` is the inactive partition as a file. Opened for writing it starts a new image: write
the image file from its first byte to its last, in pieces of any size; the header is checked when
its 256 bytes are in, each piece is hashed and programmed as it comes. A bad header, a wrong
chip, a write past the end or a flash error make that write and every later one fail (-1, errno
EINVAL, ENODEV, EFBIG, EIO, EBUSY while on trial or while `update` runs). Closing it before the end
leaves no image (no header in the info page): `update /dev/fw` refuses. Read, it gives the image
in the inactive partition, or nothing.

So a file transfer (ft, port 224) must treat a device node as a device, not as a file:
write in place, from offset 0, in order; no temporary file and no rename; no resume at an offset
(start again from 0); the CRC or SHA of the transfer as it does, and `update /dev/fw` checks the
image's own SHA-256 again from the flash. LETS's ft does so (docs/ft.md "Writing a device node",
tests/test_ft_fw.c). `dcp fw.img NODE:/dev/fw`, then `update /dev/fw` on the
node's shell.

## The board's part

```c
#include "opt/fwup.h"

static const fwup_layout_t fw = {
    0x4C000,          /* info page: the image header (page aligned, no code there) */
    0x4C800, 0x9000,  /* carried: /cfg and /boot, whole pages */
    FWUP_CONFIRM_S,   /* confirm by itself after 60 s of running */
};

int main(void)
{
    ...
    vfs_initialize();
    board_initialize();
    vfs_boot("tfs", "flash0");
    fwup_initialize(&fw);       /* `update`, /dev/fw (two nodes); the trial's countdown */
    ...
}
```

The linker must keep the info page and the carried range free (`noload` arrays at their
addresses, as for `/boot`), and the files of `/boot` and `/cfg` must live inside the partition.
Link `opt/fwup.c`, `lib/sha256.c` and the port's `fwup.c`.

## PIC24FJ1024GA610/GB610: dual partition mode

From DS30010074H (data sheet) and DS70005156B (FRM "Dual Partition Flash Program Memory"):

- `#pragma config BTMODE = DUAL` (FBOOT, 0x801800: only a programmer writes it, so the first load
  is by PICkit), and XC16 `-mpartition=2` for the compiler and the linker (the configuration words
  move to 0x55F00.., the program to 0x000000-0x055FFE; XC16 defines `__DUAL_PARTITION`).
- `BTSWP = ON` (FICD bit 15 = 0): BOOTSWP works only then; a firmware without it could never be
  updated again (fwimg.py refuses it).
- `IOL1WAY = OFF`: the swapped-in firmware maps its PPS pins again without a reset.
- Each partition 0x56000 program addresses (Table 4-1), erase page 1024 instructions (0x800),
  row 128, double word 2; FBTSEQ at 0x55FFC (Table 4-2): BSEQ 11:0, IBSEQ 23:12 its complement.
- Erasing and programming the inactive partition do not stall the CPU: interrupts stay on during
  an erase (20-40 ms). Programming the active partition (the confirmation) stalls it ~20 us.
- Before BOOTSWP `fwup_hw_swap()` makes the state a reset would: interrupts off and cleared
  (IEC0-7, IFS0-7), the watchdog off (SWDTEN, as `FWDTEN = ON_SWDTEN` starts), every peripheral
  module reset (PMD1-8 set, then cleared), GIE on. Then the NVMKEY unlock, BOOTSWP and `CALL W1`
  to 0, the new partition's reset vector; this code sits at 0x200 (`FWUP_SWAP_ADDRESS`).
- After it NVMCON SFTSWP = 1; P2ACTIV says which physical partition runs.

Cost on the pic24m-universal image (XC16 -O1, its "program bytes", 3 an instruction): about
12.3 KB (opt/fwup.c 9.9 KB with its messages, SHA-256 2.4 KB, the port 0.4 KB), 40 B of RAM, and
~520 B of heap while an image is written or `update` runs. SHA-256 takes about 606
cycles a byte (MPLAB simulator): 77 ms a KB at 8 MIPS, so a 200 KB image is hashed in ~16 s;
`update FILE` hashes it three times, `update /dev/fw` once more after the transfer. The boot
sequence number goes down by one an update: 4,094 updates from 0xFFE.

The MPLAB simulator (mdb, MPLAB X 6.30) runs dual partition mode only from an ELF. It shows the
chip's NVMCON bits, the active FBTSEQ, an erase and a double word of the inactive partition (in
the debugger's view), and SHA-256's cycles (drn-boards `pic24m-universal/test/fwsim.sh`). It does
not model a table read of the inactive partition (a trap) nor BOOTSWP (an invalid opcode), nor
the device ID: the read-back, the swap and a boot by FBTSEQ are tested on the host model and on
hardware.
