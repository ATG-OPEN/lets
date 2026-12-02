# Porting

The kernel needs three things from a target: a microsecond clock, a heap and somewhere for
stdout to go, and four small watchdog hooks (below; a PC has empty ones). Everything else is
plain C.

## Clock

`task_initialize()` takes a function returning microseconds since boot, as `uint64_t`. It must
never go backwards. With a 32-bit hardware timer and a software overflow counter, read the
counter, then the timer, and repeat until the counter has not changed - otherwise the time jumps
back when the overflow interrupt lands between the two reads:

```c
volatile uint64_t system_time = 0;

void system_time_callback(void)             // timer overflow interrupt
{
    system_time += 0x0000000100000000;
}

uint64_t system_time_get(void)
{
    uint64_t high, low;
    do
    {
        high = system_time;
        low = (uint64_t)TMR2_Counter32BitGet() & 0x00000000FFFFFFFF;
    }
    while (high != system_time);
    return (high | low) >> 1;               // timer at 2 MHz -> microseconds
}
```

## Heap

The heap and the kernel's tables are the project's: `LETS_STORAGE()` once, at file scope in main.c
(see "Limits"); `ALLOC_INIT_HEAP(size)` is the same with LETS's table sizes. `malloc` / `free` come
from `kernel/alloc.c` (32 blocks by default; 2-byte alignment, 8 in a host build). `alloc_info()` (`top mem`) prints it; `top` shows each
task's share.

## stdout and the shell

Handles 0 / 1 / 2 are stdin / stdout / stderr. They go through the running task's streams, and
`std <node>` points the default at a node (a UART, a network port); the shell reads its commands from handle 0. `printf` ends up in `write(1, ...)`,
which is line buffered (128 bytes).

**The shell password.** Every shell asks for a password on its input before it runs anything:
once per stream (a tty once after power-up), and again when the stream's driver calls
`vfs_peer_new()` (a packet port whose packets come from another address). The built-in default
is `SHELL_PASSWORD_DEFAULT`, **"123456", which everyone knows**: put `passwd WORD` in the
board's startup script. `passwd -` restores the default: there is no run time way to switch the
password off (owner decision 2026-12-02), so a program that drives a shell logs in like a person
(its first line the password). The default cannot be empty (it does not build);
`-DSHELL_NO_PASSWORD` builds the shell without the password at all (ft then reaches only its free
directory: it is never open). It guards the shells only, and goes in clear:
the node `sys` (`vfs/sys.c`), or a network service that can write `/boot/rc` or `/home`, runs
commands without it, so keep those off a link a stranger can reach.

## XC16

The kernel's `open`, `read`, `write`, `close`, `lseek`, `system`, `malloc` and `free` are placed
in `.libc.*` sections, so XC16 links them instead of its own library versions. The other POSIX
calls of `lib/posix.h` are not in XC16's library at all; its headers do not declare most of them,
so `lib/posix.h` does. `reboot`
ends in `port_wdt_reset_now()`: the `reset` instruction.

## A PC (host build)

`port/host/prelude.h` is forced in front of every kernel source. It reads the system headers
first, then renames the kernel's C-library functions to `k_open`, `k_read`, ... so they do not
clash with the system's. `port/host/host_tty.c` (compiled without the prelude) is the terminal
as a node, with non-blocking reads. See `examples/host/main.c` and the `Makefile`.

## Another MCU

Nothing in `kernel/`, `vfs/`, `opt/` or `lib/` touches registers or includes a chip header: what
does is in `port/<chip>/`, behind hooks (the clock, the watchdog and stack hooks of `task.h`, the
memory drivers' `vfs_spi_t`, `flash24_hw_*()` of `vfs/dev/flash24.h`, the UART of `opt/tty.h`,
`get_unique_id()` of `port/pic24/uuid.h`). Provide the clock, make sure your
toolchain links the kernel's C-library functions (or rename them as the host build does), and
write the board's device nodes.

## Watchdog

Like the clock, the watchdog is the kernel's: which tasks are watched, their deadlines, late and
hung tasks, the reset reason and the fault kept across the reset, and `top`'s line all live in
`kernel/task.c`. Boards and tasks never touch the watchdog's registers. The port drives the
hardware through four hooks (`kernel/task.h`):

| hook                            | contract                                                       |
|---------------------------------|----------------------------------------------------------------|
| `port_wdt_start(ms)`            | turn the hardware watchdog on, period about `ms` (`LETS_WDT_MS`); once, in `tasks_start()`, LETS_WDT only |
| `port_wdt_kick()`               | clear it; once a scheduler loop (with LETS_WDT 0 too); a no-op before the start; fast (no waiting for a sync) |
| `port_wdt_reset_now()`          | reset the chip now; does not return (`task_trap()`)             |
| `port_wdt_reset_cause(&raw)`    | why the chip reset, as a `task_reset_t`, and the raw register in `raw`; once, in `task_initialize()` |

| port                              | start                        | kick             | reset now          | cause            |
|-----------------------------------|------------------------------|------------------|--------------------|------------------|
| PIC24 / dsPIC33 `port/pic24/wdt.c` | `RCONbits.SWDTEN = 1` (period: config bits) | `clrwdt` | `reset`     | RCON (then clears its flags) |
| EFR32 `port/efr32/efr32.c`        | WDOG0 on the 1 kHz ULFRCO    | `WDOG0->CMD = CLEAR` unless syncing | `NVIC_SystemReset()` | EMU RSTCAUSE |
| a PC (none)                       | the kernel's weak empty hooks: no watchdog, reason `-`; `port_wdt_reset_now()` calls `exit(0)` |||

`reboot()` (`task.h`, as Linux's reboot(2)) resets through `port_wdt_reset_now()`; it syncs
nothing, the `reboot` command syncs first. The stack has three hooks of its own:
`port_stack_init()` (marks it, at `task_initialize()`), `port_stack(&peak, &size)` (`top`) and
`port_stack_left()` (`system()` refuses a command with less than `VFS_SYSTEM_STACK` left);
PIC24 in `port/pic24/wdt.c` (`_SP_init` .. `SPLIM`), elsewhere weak ones that know nothing.

**Every PIC24 / dsPIC33 project links `port/pic24/wdt.c`** (with LETS_WDT 0 too: the kick and
the reset cause are there). The kernel has no weak PIC24 hooks, so a project without the file does
not link rather than run without a watchdog. The host tests (`tests/test_wdt.c`) define the four
hooks as a simulated watchdog on a fake clock.

The kernel keeps the fault, the slot running now and the task table in RAM that start-up does
not clear: a `persistent` variable on XC16, `.noinit` on Cortex-M (the EFR32 linker script has
it; another Cortex-M linker script needs a `.noinit (NOLOAD)` section in RAM). That is how a task
that never returns is named after the reset (`watchdog (hang: TASK)`).

A PIC24F (e.g. PIC24FJ1024GA606) sets the period in its config bits and lets software turn the
watchdog on; `FWDTEN = OFF` also locks `SWDTEN` out:

```c
#pragma config FWDTEN = ON_SWDTEN   // on when the kernel says (SWDTEN), off until then
#pragma config WINDIS = OFF         // not windowed: the kernel kicks whenever a loop ends
#pragma config WDTCMX = LPRC        // always the 31 kHz LPRC, whatever the system clock
#pragma config FWPSA = PR128        // 4.1 ms a count ...
#pragma config WDTPS = PS512        // ... x 512: about 2.1 s (PS1024: 4.2 s)
```

The period must be longer than the slowest step of any task (one flash erase, say: a driver that
erases page after page in one call calls `task_busy()` before each, which kicks), and longer than
`LETS_WDT_DEFAULT_MS` (1000), so a task kept waiting is named before the hardware resets. Other
families name the bits differently: see the device's config-bit list in the XC16 docs.

Traps: MCC's `traps.c` ends every trap in `TRAPS_halt_on_error(code)`, a weak function. With
`LETS_WDT`, `port/pic24/wdt.c` defines it: it records the trap and the running task and resets,
so the board comes back and `top` shows `reset trap 2 (in: shell)` (MCC's codes: 0 oscillator,
1 stack, 2 address, 3 math). A project with its own trap handlers calls `task_trap(code)` from
them, and sets `-DLETS_WDT_NO_TRAPS` if it defines `TRAPS_halt_on_error()` itself.

## Clock guard

`port/pic24/clkguard.c` (`clkguard.h`) checks the system clock against the 31 kHz LPRC and resets
the chip when it is far off. On the bench a PIC24FJ1024GA606 board (SCU-IO) ran 3.3 x fast after a
24 V switch-on transient, with every clock register as it should be (OSCCON, CLKDIV, OSCTUN; PLL
locked): nothing in the chip noticed. The guard is a PIC24 port file, on in a project that links it
and makes the two calls; it knows no board.

```c
#include "port/pic24/clkguard.h"

LETS_STORAGE(20, 64, 32, 0, 160, 12288);
LETS_CLKGUARD(16000000, 0, 0, 0);  // nominal Fcy Hz, percent, resets in a row, delay ms (0: LETS's)

int main(void)
{
    clkguard_early();               // first: Timer1 on the LPRC, ~1 s wait, the boot record
    SYSTEM_Initialize();            // MCC: the clock switch, pins, timers
    ...
    task_initialize(system_time_get);
    vfs_initialize();
    clkguard_start();               // the first check, then about every second; `clk`
    ...                             // boards, file systems, the rc
    tasks_start();
}
```

| | |
|---|---|
| `clkguard_early()` | the first call in `main()`. Timer1 on the LPRC (TECS LPRC, 1:64, ~2 ms a tick), then `DELAY_MS` (1000) of busy waiting timed by the LPRC, whatever the reset clock is (bounded at `DELAY_MS` x 16,000 cycles if the LPRC never counts), so the supply settles before the clock switch and before any pin is set; at every reset, not only power-on. The boot is recorded with RCON, read before LETS clears it, and the clock before the switch (`pre`, kHz). |
| `clkguard_start()` | after `task_initialize()` and `vfs_initialize()`, before the rc (best right after them, before file systems and board set-up). Records OSCCON, CLKDIV, OSCTUN after the switch, measures the clock over 32 LPRC ticks (~66 ms) and registers `clk`. |
| the periodic check | about every second from `port_wdt_kick()` (`port/pic24/wdt.c`, through `port_wdt_kick_hook`): no task slot. It measures only outside a task, so a long call kicking through `task_busy()` (a flash rewrite) is never reset in the middle; the next loop does it. |
| a fault | the clock off by more than `PERCENT` (40) from nominal: a record (ratio, uptime, boot, RCON, OSCCON, CLKDIV, OSCTUN), then `port_wdt_reset_now()`. After `RESETS` (5) such resets in a row with no good measurement between them the board stays up and records one fault a boot. |
| `clk` | the clock now and at the last check, in Hz (or % of nominal with `FCY_HZ` 0), the counters, the last 4 boots (`pre`, the registers, `oswen` = a switch still pending, `lock` = PLL locked) and the last 4 faults; `clk clear` starts the record again. |

What is measured is the scheduler's own clock (`task_get_system_time()`, a timer on Fcy) against
the LPRC, as a ratio: 1000 per mille is the clock the project believes it has. `FCY_HZ` only turns
it into Hz for `clk`. The LPRC is +-20 % (DS30010074H, F21), so 40 % trips on a clock really off by
about 17 % or more, never on the LPRC alone.

The record (a boot counter, 4 boots, 4 faults: 134 B) is `LETS_NOINIT` RAM: MCLR, brown-out,
watchdog, software and trap resets keep it, a power-on reset (RCON POR) or a broken magic word
starts it again. RCON is only read: LETS clears it in `task_initialize()`, and the guard resets only
after that, so `top` shows `reset software` and no POR flag is left for the next boot to take
for a power-on.

`LETS_CLKGUARD_OFF()` instead: the calls do nothing (no Timer1, no wait, no record, no `clk`).
Out of range settings stop the build (percent 5..90, resets up to 100, delay up to 4000 ms).

The guard owns Timer1 (MCC must not generate `tmr1.c`; `clkguard_start()` takes it back if the
project's start-up changed it), and `clk` takes a node slot (`LETS_STORAGE()` NODES). Cost on
a PIC24FJ1024GA606 board (XC16 -O1): 2.2 KB of program memory, 150 B of RAM; `wdt.c`'s hook costs
every PIC24 project 12 B and 2 B of RAM.

**Chips.** Timer1's LPRC source is a chip detail: on the PIC24FJ1024GA610/GB610 family (PIC24FJ128
to 1024 GA606, GA610, GB606, GB610) T1CON TECS = 10 is the LPRC (DS30010074H, Register 12-1: 11
TxCK, 10 LPRC, 01 T1CK, 00 SOSC). Any other chip stops the build at `clkguard.c` until its data sheet
is checked and the chip added there: other PIC24FJ with TECS (GB412, GL306, GP202 families) may
have the same meaning but are not checked; dsPIC33CK/CH have TECS with other meanings (no LPRC);
PIC24FJ GA0xx, PIC24E/H and dsPIC33E/F have no TECS (Timer1 runs only from Fcy, SOSC or T1CK: the
guard would need another LPRC-clocked counter, or an external reference).

## Pins

`opt/pin.h`: an I/O point as a node (`opt/pin.c`, was `opt/gpa.c`; `opt/gpa.h` keeps `gpa_t` and
`gpa_register_node()` for boards that declare their points in C), and the `pin` command
(`opt/pinio.c`) that makes such points from lines of the rc, so one image serves several carrier
boards:

```c
#include "opt/pin.h"
#include "port/pic24/pin.h"

extern const pin_caps_t board_caps;             // the board's free pins (a board file)

pin_initialize(&board_caps, pin_pic24_port(FCY));   // registers `pin`, PIN_MAX points (16)
system("/boot/rc");                                 // pin led1 RE0 out 1, pin vin RB5 adc 11, ...
pin_pic24_lock_pps();                               // the pwm points' PPS mapped: lock it
```

| Part | What it is |
|---|---|
| `pin_caps_t` | the board's: the pins a script may use, a bit per pin of ports A..G (`usable`), which of them are analog (`analog`, `an()` = the ADC channel), the PPS RPn of each (`rp()`), output compare units for PWM, the ADC's full scale. A board file (drn-boards `diro-pic24m/caps.c`). |
| `pin_port_t` | the chip's: `setup`, `read` (raw), `write` (raw), `release` of one point. `port/pic24/pin.c` is the PIC24FJ GA606/GB606 64-pin one: TRIS/LAT/PORT/ANS/CNPU/CNPD/ODC, the 12-bit ADC sampled in the background by Timer4 (IPL 1, every 250 us, adc points the mean over 64 ms, rms points the RMS about the mean over their window), PWM on OC1/OC2 through PPS. It owns Timer4, the ADC, OC1 and OC2. Another chip stops the build there. |
| the library | `pin_add()` and the others: plain C, no MCU (host-tested): a pin is taken once, analog only where `analog` says, PWM only on an RPn pin with an OC unit left. |
| `pin_claim("RF5")` | a pin a driver owns (SPI1's SCK, SDO, SDI): no `pin` line can take it. |

A point's node: read/write one float (`get` / `put` in ArgScript), `NAME -i -s`, `NAME -o ...`,
`NAME -c -i|-o OFFSET K` (opt/pin.h). `pin` alone lists the points and their values. A pin is one
point: a second `pin` line for the same NAME or PIN is refused. A new adc or rms point reads 0
until its first window is over (64 ms, or its MS). No carrier guard (owner 2026-12-02: removed,
also as a script). Cost (XC16 -O1, objects): `opt/pinio.c` 6.0 KB and 856 B of RAM
with `PIN_MAX` 16 (~50 B a point), `port/pic24/pin.c` 2.7 KB and 618 B, `opt/pin.c` 1.9 KB.

## SPI

`vfs/dev/spidev.h`: an SPI bus as a node. A write is one transaction (chip select low, every
byte exchanged, chip select high), a read gives the bytes received during it (once; the first
`SPIDEV_MAX`, 32, are kept). It takes the bus as the memory drivers do (`vfs_spi_t` of
`vfs/dev/spi.h`), so a chip behind the node and an EEPROM or flash on the same bus share it: tasks
are cooperative, a transaction never interleaves with another.

```c
#include "port/pic24/spi1.h"
#include "vfs/dev/spidev.h"

static spidev_t spi1 = {.spi = {NULL, spi1_exchange}, .setup = spi1_setup};

spi1_initialize(FCY, 17, 29, 10);   // SCK RP17 (RF5), SDO RP29 (RB15), SDI RP10 (RF4); 1 MHz mode 0
pin_claim("RF5"); pin_claim("RB15"); pin_claim("RF4");   // not a `pin` line's
spidev_register("spi1", &spi1);     // /dev/spi1
```

The node's command: `spi1 -c NODE` the chip select is the node NODE, a pin node (`pin cs3 RB14
out 1`: 0.0 selects, 1.0 releases; its write handler is called directly, no handle is kept),
`-c -` the bus's own `select` again (NULL: none); `-s HZ` and `-m 0..3` through `setup` (the
whole bus: the memory chips on it run at that clock too); `spi1` alone prints them. ArgScript:
`send /dev/spi1 ...`, `recv /dev/spi1 0`, `take` (docs/argscript.md, "Any node").

`port/pic24/spi1.c`: SPI1 master of the PIC24FJ GA6xx/GB6xx enhanced SPI (standard buffer, 8 bit,
Fsck = Fcy / (2 (BRG + 1)), the nearest clock not above the one asked), PPS SDO1 = 7, SCK1OUT = 8,
SDI1R / SCK1R in RPINR20 (DS30010074). PPS must be unlocked when `spi1_initialize()` runs.
The exchange waits for each byte (a 1 MHz byte is 8 us). Cost: 360 B (spi1.c) + 1.1 KB (spidev.c).

## I2C

`vfs/dev/i2cdev.h`: an I2C master bus as a node, made as the SPI node. A write `ADDR NREAD
DATA...` is one transaction: START, ADDR+W, DATA, a repeated START, ADDR+R, NREAD bytes (the last
not acknowledged), STOP (no DATA: the read alone; neither: the address alone). It returns its
length, or -1 when the chip did not acknowledge (errno EIO) or the bytes are no transaction
(EINVAL). A read gives the NREAD bytes once (`I2CDEV_MAX` 32 at most).

```c
#include "port/pic24/i2c1.h"
#include "vfs/dev/i2cdev.h"

static i2cdev_t i2c1 = {.transfer = i2c1_transfer, .setup = i2c1_setup};

i2c1_initialize(FCY);               // SCL1 RG2, SDA1 RG3 (fixed pins); nothing touched yet
pin_claim("RG2"); pin_claim("RG3"); // not a `pin` line's
i2cdev_register("i2c1", &i2c1);     // /dev/i2c1
```

The node's command: `i2c1` the clock and the last result, `i2c1 -s HZ` the clock (10 kHz..1 MHz,
100 kHz until the first `-s` or transaction), `i2c1 -d` the addresses 0x08..0x77 that acknowledge.
ArgScript: `send /dev/i2c1 0x48 2 0x00` (register 0 of chip 0x48, read 2), `recv /dev/i2c1 0`,
`take t i16`; `$?` -1 when no chip answered.

`port/pic24/i2c1.c`: I2C1 master of the PIC24FJ GA6xx/GB6xx, polled, every step bounded (~20 ms
at 16 MIPS; a stuck bus resets the module and answers -1). I2C1BRG = Fcy / Fscl - Fcy x 120 ns - 2
(DS30010074, as MCC: 157 for 100 kHz, 37 for 400 kHz at Fcy 16 MHz). The module is enabled by the
first `i2c1_setup()`: until then RG2 / RG3 stay inputs. Host test: `tests/test_i2c.c`.
## Firmware update

`opt/fwup.c` (`update FILE`, `/dev/fw`, the trial and its confirmation) needs a chip with two
program flash partitions and five functions, `fwup_hw_*()` (`opt/fwup.h`): `port/pic24/fwup.c`
for the PIC24FJ1024GA610/GB610 family in dual partition mode. Its configuration bits:

```c
#pragma config BTMODE = DUAL        // FBOOT: two partitions (the programmer writes it: first load by PICkit)
#pragma config BTSWP = ON           // FICD: BOOTSWP enabled, the update's swap
#pragma config IOL1WAY = OFF        // FOSC: the swapped-in firmware maps its PPS pins again
```

and XC16 `-mpartition=2` for the compiler and the linker. Another chip stops the build at
`port/pic24/fwup.c` until its partition sizes are checked. The flow, the image, the commands and
the power-loss argument: [fwup.md](fwup.md).

## Limits

LETS must run on 64 KB of program memory and 8 KB of RAM, and a PIC24FJ64GP202 build is the one
to check against. LETS has no table size built in: a board sets what it needs in its main.c, once,
at file scope (`kernel/storage.h`, included by `kernel/alloc.h`):

```c
// tasks, nodes, handles, dirs, heap blocks (0: LETS's size), heap bytes (0: 2048)
LETS_STORAGE(20, 60, 28, 0, 256, 11776);
```

A 0 is LETS's default: 16 tasks (`TASKS_MAX_COUNT`), 24 nodes (`VFS_NODES_MAX`), 8 handles
(`VFS_FDS_MAX`), 8 directories (`VFS_DIRS_MAX`; 6 with `VFS_NO_TFS`, +1 with /proc), 32 heap blocks
(`MAX_BLOCK_COUNT`), 2048 B of heap (`ALLOC_HEAP_DEFAULT`). `ALLOC_INIT_HEAP(bytes)` is
`LETS_STORAGE(0, 0, 0, 0, 0, bytes)`, so a project from before keeps building: its old `-D` size
flags still set these defaults until it moves them into `LETS_STORAGE()` and drops them. Out of range
sizes (more than 127 tasks, 120 handles or 120 directories) stop the build at the macro.

The macro defines the tables (`task_table[]` with its attribute: `persistent` / `.noinit` with
`LETS_WDT`, so a hung task is still named after the reset), and the library reaches them as extern
arrays with their sizes as constants (`task_table_max`, `vfs_nodes_max`, `vfs_fds_max`,
`vfs_dirs_max`, `alloc_blocks_max`, `alloc_heap_length`): one library build for every size, no
default storage left in the image on any toolchain (no weak symbols, no `--gc-sections` needed).
Board code that loops over the task table uses `task_table_max`, not `TASKS_MAX_COUNT` (now only
the default). It costs some code over constant sizes: on XC16 -O1 +450 B on the PIC24FJ64GP202
reference (62,073 -> 62,526 B, RAM the same), +600 B on a PIC24FJ1024GA606 board. `top mem` shows
what a board really uses.

ArgScript (`argscript/`) is not part of the floor: on XC16 -O1 it adds about 14 KB of program
memory (its own object ~12.6 KB since `recv` on any node, 2026-12-02, the rest C library parts)
and 318 B of RAM to a PIC24FJ1024GA606 board, more than the ~5 KB the PIC24FJ64GP202 reference
leaves (docs/argscript.md, Footprint).

## UART

`port/pic24/tty.c` is the UART of a PIC24F or dsPIC33E as a node, up to 6 ports (`-DTTY_PORTS=n`), sent and
received by interrupts, with the direction pin of RS485 driven from the interrupt: see `opt/tty.h`.
It owns its UARTs, so when MCC runs again it must leave them out, or `uartN.c` comes back and defines
the same interrupts. The interrupt priorities stay in MCC's `interrupt_manager.c`; keep the UARTs'
transmit interrupts at one priority when their direction pins share a LATx (see `opt/tty.h`). dsPIC33CK has
another UART: projects on it keep MCC's driver.

Full-duplex RS485 on a straight cable (`-m DPX1` / `DPX2`): the pin picks the pair a port sends on,
so the two ends must be in opposite modes. The driver finds the right one itself, like auto-MDIX:
a DPX port that has received nothing for 2 to 4 s (pseudo-random per port, `opt/tty_dpx.h`, seeded
by the port, its address and the clock) swaps DPX1 <-> DPX2. A port that hears bytes (a DRN link
pings every second) never swaps; `ttyS1 -a 0` keeps the direction; STD and SPX never swap. It
costs ~600 B of code and 10 B of RAM a port (PIC24); a full board builds it out with
`-DTTY_DPX_AUTO=0` (DPX then keeps the mode it is given). Host
tests: `tests/test_tty_dpx.c` (a cable model: 2,000 starts link after ~5 s on average, ~25 s at
worst) and `tests/test_tty.c`.
