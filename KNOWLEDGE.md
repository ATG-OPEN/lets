---
id: lets
kind: library
title: LETS
summary: LETS (Linux-like Embedded Task Scheduler) - a small cooperative kernel for 16-bit MCUs where devices, files and commands are nodes reached with open/read/write/close/system, with a shell and a script language.
repo: github.com/ATG-OPEN/lets
path: ~/Firmware/lets
ports: []
runs_on: []
languages: [c]
tags: [kernel, mcu, shell, scheduler, script]
status: active
updated: 2026-12-02
---

# LETS

A small, Linux-like kernel in C for PIC24 / dsPIC33 (XC16), also ported to Cortex-M (EFR32,
nRF52) and to a PC host build. Hardware and programs alike are nodes in one virtual file system
(`/dev`, `/bin`, `/opt`, `/tmp`, `/mnt`) reached with `open` / `read` / `write` / `close` /
`system`. Tasks are cooperative and run to completion (no per-task stacks, no locks); a built-in
shell and the *argscript* language let a board be configured, tested and driven over a serial
line without reflashing. The floor: it must fit in 64 KB of program memory and 8 KB of RAM
(PIC24FJ64GP202 reference build). Public, Apache 2.0.

## Depends on

Nothing but a C toolchain: XC16 on PIC24/dsPIC33, arm-none-eabi gcc on Cortex-M, a host cc for
the PC build and tests (Doxygen for `make docs`, clang-format for `make format`).

## Used by

## Interfaces

- **Boot:** `task_initialize(system_time_get)`, `vfs_initialize()`, board nodes,
  `shell_initialize()`, `vfs_bin_initialize()`, `vfs_interpreter_set(argscript_execute)`,
  `system("/boot/rc")`, `tasks_start()`; tables and heap `LETS_STORAGE(tasks, nodes, fds, dirs,
  blocks, heap)` once in main.c (0: LETS's size; `ALLOC_INIT_HEAP(size)` = all tables default).
- **Tasks** (`kernel/task.h`): `task_create(name, fn, args)`; `fn` returns ms to sleep (`> 0`,
  max 32767), `0` run again, `< 0` stop (owned memory freed); `task_alloc()`, `task_stopping()`,
  `shell_wait(task)`.
- **Watchdog** (`-DLETS_WDT=1`, off by default; branch `wdt-all` 2026-11-18): the scheduler kicks
  the hardware watchdog once per loop while no task is late. Every task is watched from
  `task_create()`: once ready (returned 0 / sleep over) it must be called within
  `LETS_WDT_DEFAULT_MS` (1000), sleeping never counts -> `late: T, by: LONGEST_CALL`; a call that
  never returns -> hardware reset, `hang: T` (running slot + task table in no-init RAM).
  `task_watch(t|NULL, ms)` = must also call `task_alive()` within ms (1..32767, sleeps count),
  `task_watch(t, 0)` = not watched at all. `task_busy()` = one long call making progress (flash
  drivers call it before every erase: flash24, sst25, EFR32, nRF52): kicks + checks in, the others
  wait from the call's end; more than `LETS_WDT_BUSY_MS` (30 s) of it = hang. `task_trap(code)`; after a reset `task_reset_reason()`
  and `task_fault()` (kind LATE/HANG/TRAP, task, by, code), shown by `top` and `top mem`.
  Port hooks (all logic in `task.c`): `port_wdt_start(ms)`, `port_wdt_kick()` (every loop, also
  LETS_WDT 0), `port_wdt_reset_now()`, `port_wdt_reset_cause(&raw)`: PIC24 `port/pic24/wdt.c`
  (every PIC24 project must link it; also MCC's `TRAPS_halt_on_error`), EFR32 `port/efr32`, PC weak stubs.
- **Clock guard** (PIC24, `port/pic24/clkguard.c/.h`, owner 2026-12-01 "LETS PIC24 port", from
  drn-boards diag-clock-20261201): `LETS_CLKGUARD(fcy_hz, percent, resets, delay_ms)` once in main.c
  (0 = 40 %, 5, 1000 ms; `LETS_CLKGUARD_OFF()`), `clkguard_early()` first in main() (Timer1 on the
  LPRC, ~1 s LPRC-timed wait at every reset, boot record), `clkguard_start()` after
  `task_initialize()` + `vfs_initialize()` (first check, `clk` / `clk clear`). The scheduler's
  clock against the LPRC every ~1 s from `port_wdt_kick()` (`port_wdt_kick_hook`, no task slot,
  never inside a task / `task_busy()`); off > percent: fault record + `port_wdt_reset_now()` (top:
  `reset software`), at most `resets` in a row, then stays up. Record in `LETS_NOINIT` RAM, POR
  clears it; RCON only read. Owns Timer1. Chips: PIC24FJ GA6xx/GB6xx only (TECS 10 = LPRC,
  DS30010074H), any other `#error` (docs/porting.md "Clock guard"). Host test
  `tests/test_clkguard.c` (fake registers `tests/pic24clk`, the real kernel). Not run on hardware.
- **Nodes** (`vfs/vfs.h`): `vfs_node_create(name, hidden, args, &handlers)`,
  `vfs_register_app("/opt/name", execute)` (owner rule 2026-12-02: /bin holds only LETS's own
  commands - a bare name -; every program from outside LETS is /opt/NAME, still run by its plain
  name; /dev/null is LETS's, made by vfs_initialize(); `rc FILE` is LETS's `opt/rc.c`; test
  tests/test_binopt.c),
  `top -d S [-n N]` full screen every S s (ESC[H/2J/K/J), also over netsh; the shell stops a waited
  task on Ctrl-C on a link too (a 0x03 byte in the input; other bytes kept as later lines), on a
  key the command names (`shell_wait_key()`: top's `q` / `Q`; then any whole line too), on a
  line `logout` and on a new party (vfs_peer_new(): netsh's next sender / idle end), with a clean
  line before the prompt; a shell line over 127 characters is refused whole (`line too long`);
  tests/test_top.c, tests/test_netsh.c (a netsh-like port that takes what fits), `vfs_blk_register()`; `vfs_peer_new()` - a driver
  signals a new peer on an input (the shell then asks its password again).
- **C library from vfs:** `open`, `read`, `write`, `close`, `lseek`, `system`, `malloc`, `free`;
  the POSIX line (`lib/posix.h`, programs include no kernel/vfs header for these): `chdir`,
  `getcwd`, `mkdir`, `remove`, `rename`, `mount` (`MS_FORMAT`), `umount`, `sync`, `fsync`
  (stdout's line), `isatty` (terminal mode), `reboot` (kernel/task.h). Old names stay as macros
  (`vfs_chdir`, `vfs_mkdir`, `vfs_remove`, `vfs_rename`, `vfs_mount_type`, `vfs_umount`,
  `vfs_terminal`). `kill(pid, sig)` (pid = top's ID = task slot; 0 is a task, not a group).
- **/proc** (`vfs/proc.c`, fs type "proc" mounted by `vfs_initialize()`, `VFS_PROC` 1): `stat`,
  `meminfo` (top's first lines), `mem` (top mem), `<ID>` (a task's row); `top` reads them line by
  line in a task of its own (`lines_spawn()`), `kill NAME` scans the rows. Takes one directory
  slot (VFS_DIRS_MAX default +1). `-DVFS_PROC=0` (PIC24M, flash full) leaves the mount out:
  `top` asks `vfs_proc_line()` / `vfs_proc_mem()` directly, `kill` uses `task_stop_byname()`.
- **Clocks** (`kernel/clock.c`): `clock_gettime` (CLOCK_MONOTONIC = the board's clock,
  CLOCK_REALTIME = UTC), `clock_settime`, `gettimeofday`, `settimeofday`, `adjtime`, `adjtimex`
  (ADJ_OFFSET_SINGLESHOT slew at most 500 us/s, ADJ_FREQUENCY ppm<<16, STA_UNSYNC until set).
  `bin/date.c`'s `date_*()` API (drn time app) is kept, on these calls.
- **stat / dirs**: `stat`, `fstat` (st_mode, st_size, st_ino = which dir/node, st_dev = which fs,
  0 for a node), `opendir`/`readdir`/`closedir`/`telldir`/`seekdir` (dirent: d_name, d_type,
  LETS d_hidden), `ioctl(fd, LETS_IOC_ABORT)` (give up a write, old file stays).
- **errno** set by the POSIX calls (the C library's errno). **poll()** (`VFS_POLL` 1): readiness now;
  with none ready and a timeout, the running task is woken (task_wake()) when one gets ready - it
  returns its sleep: `if (poll(&p, 1, 1000) == 0) return 1000;`. Nodes tell with
  `vfs_handler_t.poll_handler` (PIC24/EFR32/nRF52/host ttys have one; none = always ready).
  /proc/mounts + `statvfs()` (df).
- **Memory follows the task** (2026-12-03): `lets_spawn()` gives ctx to the task, `lets_give()`
  more blocks, `lets_spawn_end()`'s end function clears a program's state at its end or kill.
- **Handles belong to tasks** (owner 2026-12-03, "way A"; always, no switch): what a task opens is
  closed when it ends or is killed, as a process's files on Linux (`vfs_fd_t.task`, `vfs_task_end()`
  from `task_release()`). Opened with no task running (start-up, rc before `tasks_start()`):
  nobody's, open until `close()`. A handle meant for another task is given explicitly:
  `ioctl(fd, LETS_IOC_GIVE, pid)` (`vfs_fd_give()`; pid from `lets_spawn()`, which returns it, or
  `task_pid(task_create(...))`; -1 = nobody). Only the owner gives (or anyone while nobody owns it),
  only to a running task; give right after starting the task (no task runs in between). Streams:
  a task holds what it inherits (`holders`) and `vfs_streams_close()` lets the hold go
  (`vfs_fd_drop()`, never the ownership); `close()` by the owner while others hold the handle gives
  up the ownership with its reference, so the owner's end closes nothing a child holds.
  Given today: every program's port/tty (`lets_spawn` + GIVE: tty-link, netsh, io, events,
  time-sync, vpl, ft), `update FILE`'s file; nobody's: `std`'s console, /sys's output (its stream
  holds it), ArgScript's script-file cache. `0x4C02` (LETS_IOC_TASK) is retired.
- **Shell:** `std [-t] NODE` moves the shell (terminal or link mode), `;` separates commands, a
  command ending in ` &` runs without the shell waiting for its task (2026-12-02; `as FILE` typed
  waits for the script, `as FILE &` does not),
  redirection `<` `>`; commands `ls cd cat echo top kill mv touch rm cp mount df date uptime passwd
  reboot ...`; password asked once per input stream, again after `vfs_peer_new()`; default
  `123456` (`SHELL_PASSWORD_DEFAULT`, never empty: does not build), `passwd WORD` in `/boot/rc`,
  `passwd -` restores the default (owner 2026-12-02: never off, no run time way to an open
  shell / netsh / ft; only the build switch `-DSHELL_NO_PASSWORD`); `logout` locks the
  shell it is typed into again (2026-11-26). A shell straight on a shared stream stays logged in
  for the next party unless its driver calls `vfs_peer_new()`: the setup's choice.
  **Link mode prints the prompt (`<cwd>$ `) after every command** (since 8131f4a): programs on the
  other end use it as "command done".
- **Pins** (`opt/pin.h`, owner decision 6, 2026-12-02: gpa + drn-boards pinio merged): `opt/pin.c`
  the node (was `opt/gpa.c`; `pin_t`, `pin_register_node()`, one float per read/write, `NAME -i/-o/-c`;
  `opt/gpa.h` + `opt/gpa.c` keep the old names: `gpa_t`, `gpa_register_node()`; link gpa.c OR pin.c);
  `opt/pinio.c` the `pin` command (`pin NAME PIN in|out|adc|rms|pwm|bus ...`, each point a pin node;
  `bus N in [pu|pd]` (2026-12-11) N pins read as one value from PORT, no write, PIN_F_IN; only on a
  port with `pin_port_t.bus_in` 1 (port/pic24/pin.c; DiRo6's own port in drn-boards has not: refused),
  `PIN_MAX` 16 static; `pin_initialize(caps, port)`, `pin_claim("RF5")` for a driver's pins,
  `pin_points()`; the library `pin_add()`... is plain C, host-tested; the list `pin` goes through
  lines.h since 2026-12-02: netsh gets every line, the prompt after them); the board's free pins are a
  `pin_caps_t` board file; the chip part `pin_port_t` = `port/pic24/pin.c` (`pin_pic24_port(fcy)`,
  `pin_pic24_lock_pps()`; GA606/GB606 64-pin only; owns Timer4 IPL 1, the ADC, OC1/OC2). No carrier
  guard at all (owner 2026-12-02: not `pin -g`, not a script; the "make a point again on the same
  pin" feature added for the script guards was taken out again): a pin is one point.
- **SPI node** (`vfs/dev/spidev.h`, decision 8): `spidev_register(name, &spidev_t{vfs_spi_t, setup})`;
  a write = one chip-select transaction, a read = its received bytes (first `SPIDEV_MAX` 32, once);
  `NAME -c PINNODE|- -s HZ -m 0..3` (CS = a pin node, 0.0 selects; its write handler called
  directly, no handle kept). `port/pic24/spi1.c`: `spi1_initialize(fcy, rp_sck, rp_sdo, rp_sdi)`,
  `spi1_setup(hz, mode)`, `spi1_exchange()` (enhanced SPI, 8 bit; the memory drivers can share it).
- **I2C node** (`vfs/dev/i2cdev.h`, 2026-12-02, mirrors the SPI node): `i2cdev_register(name,
  &i2cdev_t{transfer, setup})`; a write `ADDR NREAD DATA...` = one transaction (repeated START
  before the read), -1 EIO on no acknowledge; a read = the NREAD bytes once; `NAME -s HZ`, `-d`
  (scan). `port/pic24/i2c1.c`: I2C1 polled, SCL1 RG2 / SDA1 RG3, BRG as MCC, enabled at first use.
  Tests: `tests/test_i2c.c` (fake bus, C, command, ArgScript); i2c1.c syntax-checked on the PC.
- **Optional nodes** (`opt/`): `pin` (above), `tty` (non-blocking PIC24F UART, RS485 direction pin; DPX1/DPX2 swap by
  themselves after 2-4 s (pseudo-random per port, `opt/tty_dpx.h`) of receiving nothing, `-a 0` off,
  `-stat` shows the swaps; `-DTTY_DPX_AUTO=0` builds it out: ~600 B code, 10 B RAM a port).
- **ArgScript** (`argscript/`, docs/argscript.md; language v2, owner-approved 2026-11-30, breaking):
  keyword lines split into words first, `$x` is one word; `#` comments also after a blank;
  `$0..$9 $#` built-in arguments (`as FILE ARGS`, `argscript_run(name, path, argc, argv)` for
  argcmd; the task is named after the file); int32 math on whole numbers, `0x` hex, `& |`, `set`
  math only with three words (`not a number` otherwise); `case/of/else/end`, `else if`,
  `A in LO..HI`, `and`/`or` left to right; `run TASK label` (no colon, as goto); message ports
  (`recv PORT [MS]`, `take VAR TYPE [@N]`, `pack`, `send`; a path whose `.N` exists; one 160 B
  buffer, big-endian, AUTO answers) on router-fs; any other node (decision 5, 2026-12-02, replaces
  drn-boards `frame`): `send NODE ITEMS` = one write (tty bytes, one SPI transaction), `recv NODE
  [MS [N]]` = N bytes or what came in MS (no N: the first read with bytes; $? count, -1 none; the
  node open only while it waits), pack items `sum8[:FROM]` / `xor8[:FROM]` (check byte of the bytes
  so far, Pelco-D `sum8:1`, Pelco-P `xor8`) and `msg[:FROM]` (the message received, kept at the
  buffer's end once an answer starts, until the answer grows over it); per-script jump cache (8 x 4 B: a running script
  must be restarted after its file is edited); ~4 ms of lines per task call (`task_get_system_time()`,
  now in `lets/task.h`), not 16 lines (`ARGSCRIPT_STEPS` is gone). PIC24 -O1: 12.6 KB (+0.8 KB for
  any-node / sum8 / xor8 / msg), 318 B static, 102 B heap a script (+ path, args, 32 B a variable,
  160 B + path while it holds a port).
- **Libraries** (`lib/`): `args` (argv, dotted paths such as `1.2.5`), `byte8` (framing + CRC16, up to
  250 data bytes), `ddata`, `pidlib`, `queue`, `ema_filter`, `medianfilter`, `sha256` (SHA-256,
  HMAC-SHA256 with a prepared key `hmac_sha256_key_t`, `sha256_equal()` constant time), `ft` (file
  transfer protocol, port 224) (the PIC24 device ID `uuid` is in `port/pic24`).
- **ft** (docs/ft.md, branch `ft-20261202`, spec drn-v2spec ce6ef84 `docs/v2/ft.md`): `ft [-f FREEDIR]
  NODE` (`opt/ft.c`, `int ft_main(argc, argv)`, register with `LETS_COMMAND(ft_main)` +
  `vfs_register_app("ft", LETS_COMMAND_OF(ft_main))`); a tty = byte8 CRC16, a path with `.N` (or not
  a device: `.N` made) = DRN app port, peer = `.N` text, answers AUTO. Protocol `lib/ft`:
  `ft_init(&ft, &ops, ctx, free_dir)`, `ft_request(&ft, peer, now_ms, req, n, answer)`, `ft_ops_t`
  (stat, entry, read, write-at-end, remove, rename, mac, noise). LOGIN = CHALLENGE + HMAC-SHA256(the
  shell's password, nonce) through `shell_password_mac()` (shell built with
  `-DSHELL_PASSWORD_HMAC=1`, +64 B RAM; without it LOGIN answers 7). F2: LIST/READ/STAT outside
  the free dir need LOGIN, always: no password to check (mac 1) = LOGIN 7, never open. Temp `DIR/~XXXXXXXX.ft`, one write per WRITE (open/close: resumable),
  CLOSE CRC-32 then `rename()`. ~8.9 KB flash (not GP202), ~640 B heap (+270 B on a tty).
- **Table sizes are not build flags** (owner 2026-11-27, "LETS must be universal"): the project's
  main.c defines the tables and heap once, `LETS_STORAGE(tasks, nodes, fds, dirs, blocks, heap)`
  (`kernel/storage.h`; 0 = LETS's default: 16, 24, 8, 8 (6 no tfs, +1 /proc), 32, 2048 B).
  `ALLOC_INIT_HEAP(n)` = `LETS_STORAGE(0,0,0,0,0,n)`; `TASKS_MAX_COUNT`, `VFS_NODES_MAX`,
  `VFS_FDS_MAX`, `VFS_DIRS_MAX`, `MAX_BLOCK_COUNT` are only those defaults now (old `-D` still
  works until a project migrates). Library code uses `task_table_max`, `vfs_nodes_max`,
  `vfs_fds_max`, `vfs_dirs_max`, `alloc_blocks_max` (extern consts) - so must board code. No weak
  symbols: XC16 (no `--gc-sections`) keeps an overridden weak array's RAM. Cost: +450 B code on the
  GP202 reference (XC16 -O1), RAM the same. `TTY_PORTS` and `ARGSCRIPT_VARS` stay build flags (they
  pick code: UART interrupts, variables).
- **Build flags:** `VFS_NO_TFS`, `VFS_SYSTEM_STACK` (384 B, XC16), `SHELL_PASSWORD_DEFAULT`, `SHELL_PASSWORD_HMAC` (0; 1: `shell_password_mac()` for ft), `LETS_WDT` (0),
  `LETS_WDT_MS` (2000; PIC24 uses config bits), `LETS_WDT_DEFAULT_MS` (1000), `LETS_WDT_NO_TRAPS`.

- **Firmware update** (`opt/fwup.c/.h`, `port/pic24/fwup.c`, owner 2026-12-02 "firmware update is a
  LETS function"): `update FILE|/dev/fw|-s|-c|-a S|-v FILE`, `/dev/fw` = the inactive partition as a
  file (write an image from byte 0; read gives it back). Image "LFW1": 256 B header (chip, span,
  segments, SHA-256 over header + payload, version), payload 3 B an instruction. Flow: check ->
  program the inactive partition (FBTSEQ erased) -> hash again from flash -> copy the carried
  range (/cfg, /boot) -> BOOTSWP -> on trial -> after `confirm_s` (60) s or `update -c` the new
  firmware programs its FBTSEQ = other - 1 (0xFFE first). A reset on trial boots the old one.
  `fwup_initialize(&layout)` (info page, carried range, confirm_s). Needs `lib/sha256.c`. Docs:
  docs/fwup.md (also: how ft must write a device node: in place, from 0, no temp/rename; ft does
  since 2026-12-02: `ft_ops_t.dev_open/dev_write/dev_close`, `tests/test_ft_fw.c` streams an image
  through ft into /dev/fw on the chip model and updates from it).
  Host test `tests/test_fwup.c` (a model of both partitions, power loss in each of 3,556 flash
  operations) and `tests/test_fwup_attack.c` (segments past the partition, header fuzz into
  /dev/fw). The header is acted on before its SHA-256 on /dev/fw: every bound in fw_check must
  hold without the SHA. Not run on hardware yet.

## Where things are

- `kernel/` - scheduler (`task.c`), heap (`alloc.c`).
- `opt/` - optional nodes (`gpa`, `tty.h`) and the `ft` program.
- `bin/` - the programs: shell and commands (`shell.c`, `bin.c` - the command table and the file
  commands, `top.c`, `kill.c`, `date.c`, `reboot.c`, `ed.c`, `lines.c`).
- `vfs/` - node table (`node.c`), tree (`vfs.c`), POSIX calls (`posix.c`), RAM files of /tmp (`tmp.c`),
  tiny power-loss-safe file system (`tfs.c`, `tfsvfs.c`), `onefs.c`, memory drivers
  `dev/` (25xx EEPROM, 23xx SRAM, SST25 flash, PIC24FJ flash, RAM disk, partitions; `spidev`: an SPI
  bus as a node).
- `opt/` - optional nodes: `pin.c` (+ `pinio.c`, the `pin` command; `gpa.c`/`gpa.h` the old names), `tty.h`.
- `argscript/` - the script language. `lib/` - portable libraries.
- `port/` - `host`, `cortex-m`, `efr32` (ZG23 linker script, flash, syscalls, watchdog), `nrf52`,
  `pic24` (`wdt.c`: watchdog / reset-cause hooks, `clkguard.c`: the clock against the LPRC, `pin.c`:
  the `pin` command's chip part, `spi1.c`: SPI1 master).
- `docs/` - `kernel.md`, `vfs.md`, `argscript.md`, `porting.md`, `linux.md`.
  `pic24` (`wdt.c`: watchdog / reset-cause hooks, `clkguard.c`: the clock against the LPRC).
- `docs/` - `kernel.md`, `vfs.md`, `argscript.md`, `porting.md`, `linux.md`, `ft.md`.
  `pic24` (`wdt.c`: watchdog / reset-cause hooks, `clkguard.c`: the clock against the LPRC).
- `opt/fwup.c` - firmware update (port-independent); `port/pic24/fwup.c` - its dual partition back end.
- `opt/nn/` - nn: plain words to a command (int8 network, model `train/nn.bin` 44 KB, read from a file
  piece by piece; `/opt/nn`, `/dev/nn`, `nn -x` acts on nodes by `/cfg/nn.words`); trainer in
  `train/` (PyTorch, sentences from `gen.py` only). Moved from drn-boards common/nn 2026-12-11 (owner:
  part of LETS, the model open source). Test `tests/test_nn.c`; boards build `opt/nn/{nn,lets,act}.c`.
- `docs/` - `kernel.md`, `vfs.md`, `argscript.md`, `porting.md`, `linux.md`, `fwup.md`.
- `examples/host/`, `tests/` - PC demos and host tests.

## Build and test

```
make              # build/lets-demo (VFS_NO_TFS) and build/lets-vfs-demo
make test         # kernel, sleep, wdt, vfs, argscript, nrf52, libraries; AddressSanitizer
make as-rfs RFS=../router-fs   # optional: ArgScript's port on router-fs and a drn router
make docs         # Doxygen into build/docs/html
make format       # Linux kernel style, 100 columns
```

On an MCU: add `kernel/`, `bin/`, `vfs/node.c`, `vfs/vfs.c`, `vfs/posix.c`, `vfs/tmp.c`, `vfs/proc.c`,
`lib/args.c` (+ `opt/` nodes, `vfs/tfs.c` and `vfs/dev/` drivers when file systems are wanted)
to the project.

## Keep in sync

- [ ] A public function changed: its header documentation and the matching `docs/*.md`.
- [ ] A new source file that another kernel file needs (e.g. `vfs/posix.c` calls `vfs/tmp.c`):
  say so in README "On the MCU" - projects list kernel sources by hand and stop linking.
- [ ] Shell output format (prompt, password prompt, error lines): programs that drive a shell
  over a link parse it; note the change in the commit and README.
- [ ] A new table in the kernel: in `LETS_STORAGE()` (kernel/storage.h), not a `-D` size.
- [ ] Every size or default change (`TASKS_MAX_COUNT`, `VFS_NODES_MAX`, heap, stack use): check the
  64 KB / 8 KB reference build still fits.
- [ ] `byte8`, `args`, `vfs.h`, `task.h` are used by code outside the kernel: keep them
  backward compatible or bump and announce.
- [ ] A new port (`port/X`): `docs/porting.md`, tests where possible; `port_wdt_*` hooks.
- [ ] The fwup image format (`opt/fwup.h`, docs/fwup.md) and drn-boards `tools/fwimg.py` together;
  `lib/sha256.c` came from the ft branch (24cc801, cherry-picked): merge ft first, the same commit.

## Known issues and TODO

- A close handler runs at a kill as the killed task (`task_killed()` true): `/dev/fw` says "no
  image"; /sys drops a line without its end.
- netsh's /dev/sh250 stays registered after netsh ends (no node removal in LETS; names are
  unique): the next netsh uses it again, the old session hangs up (EIO).
The POSIX line (branch `posix-line`, 2026-11-19), still open:
- Left above the line on purpose: the task calls (`task_create`, `task_alloc`, `task_stopping`,
  `shell_wait`: LETS's process API, used by lines, reboot, argscript), the node `date`
  (`vfs_node_create`, a program offering a device), `bin.c` including `vfs.h` for the command
  table (`vfs_command_t`), and `cat` with no file asking `task_streams()->in` (no POSIX way to
  tell the shell's own input from a redirected one).
- The shell keeps its kernel calls: `task_streams()` (redirect / terminal of `shell -t`),
  `vfs_stream(0)` (did `std` move the input), `vfs_peer_changed()` (password), `vfs_console()`,
  `task_stop_byname()` for Ctrl-C, the node table for Tab. It is the login and init of LETS.
- PIC24M has 9 B of flash left (with `VFS_PROC=0`); DEMO top: 4.8 ms a call (2.2 ms before).

From the 2026-11 code review, open:
- Nested `system()` (a command run from inside a command): the outer command's `argv` is not
  safe across the inner call.
- Task ids are reused without a generation number: a stale id can address a newer task.

Other:
- Link-mode prompt after every command (8131f4a, 2026-11-16): a program written for the old
  link mode (no prompt after a command) must accept or use it.
- Branch `fixes-2026-11-16` (9905b7a, EFR32 tty receive through LDMA while the flash is busy) is
  not tested on hardware and not merged.
- ft: `/cfg/user` cannot be a directory of the flat `/cfg` tfs (no mount inside a mount): a board
  needs a partition or device of its own mounted at the top (e.g. `/user`) and `ft -f /user`;
  `ft` says at start when FREEDIR is not a directory. After a wrong LOGIN no CHALLENGE is answered
  for 2 s, for any peer (as the shell's SHELL_PASSWORD_DELAY). A name over 15 characters is
  refused at OPEN (4), so no temporary file is left (tester 2026-12-02).
- `tfs` directly (not through the vfs): `tfs_remove`/`tfs_rename` of an open file still frees its blocks;
  a TFS_TRUNC writer's close drops the old file even if another handle reads it. Through the vfs
  (tfsvfs) since 2026-12-11 that close is refused (-1, the old file kept) while the old file is open.
- Watchdog: `wdt-all` (every task watched, hooks only in ports) tested on the EFR32 kits
  2026-11-18, PIC24 compiled only. A PIC24 board needs `port/pic24/wdt.c` in its project and
  `FWDTEN = ON_SWDTEN`, `WINDIS = OFF`, `WDTCMX = LPRC`, `FWPSA`/`WDTPS` for the period
  (docs/porting.md). A `task_watch()` deadline includes its sleeps. A stuck state machine that
  still returns is caught only with `task_watch()` + `task_alive()`. The `late` record keeps
  slot numbers until the reset (names read from the kept task table at boot): a slot reused in the
  2 s before the reset shows the new name.
- `make test`: `test_kernel` period checks (lines 333, 725) fail on a heavily loaded Mac (real clock), on main too.
- One shared stack: on a full PIC24 board about 720 B; `printf()` takes up to 350 B.
- The default shell password `123456` is public: every product must set its own.
- ArgScript: `kill` of a server script closes its port and stream node (the script task opened
  them: closed by the kernel at the task's end or kill). The app slot of a `.N` the script's `touch` made stays: `rm /drnp/.N` gives it back.
- ArgScript: a script run by its name (vfs interpreter) gets no `$1..$9`: `posix_run_script()`
  passes only {"exec", path, name} (owner decision open: forward argv, or argcmd only).
- `port/pic24/pin.c` and `spi1.c` are compiled (XC16) and linked into a trial pic24m-universal image
  (2026-12-02), not run on hardware. The DiRo caps (drn-boards `diro-pic24m/caps.c`) list RB14,
  RB15, RF4, RF5 as free: a board with /dev/spi1 calls `pin_claim()` for SCK/SDO/SDI.
- A float from `set` math is kept as the fewest digits (7-9) that
  `args_float()` reads back as the same float (2026-12-02; it was 7-digit text, and a value map was
  one count off C at ~0.05 % of inputs). XC16's `%g` below 1 counts the zeros after the point as
  digits, so the last try is `%.8e`. `args_float()` rounds once (as strtof) for up to 18 digits when
  the scale is 10^-11..10^19 (a 64-bit division; XC16 links `__udivdi3`, already in the universal
  firmware via pinio).
- ArgScript (~14 KB linked) does not fit the PIC24FJ64GP202 floor build (about 5 KB left; its first
  version, 6.3 KB, did not fit either): owner decision open.

## History

- 2026-12-11 (review pass, all repos unfrozen): bugs: help header over 17 characters wrote past
  head[]; as from a 63-character cwd overflowed cwd[]; an O_TRUNC tfs close while the old file is
  open elsewhere (now -1, old kept); vfs_file_abort with other holders freed the slot (now drops
  one reference, -1); /bin and /dev names checked together on create and rename; nn -x scratch
  clobbered model/work/act (ended() freed garbage); nn and `pin -o` sleeps over 32.767 s ended the
  task (16-bit int: slept 30 s at a time now); fw_get() read a killed job's freed block; ft refuses
  peers of 64+ characters (was: every request ended the login); a reused ADC slot took the old
  channel's sample. Size/RAM: vfs_fds .fs -> dir id, fs types const in a table (VFS_FS_TYPES 4),
  rc line from the heap, shell Tab state on the stack, struct padding (shell_t, slot_t, tty_args_t,
  ft_t, byte8), literal printf formats (smart-io), strstr/strtod/atof gone from LETS (args_float),
  shared helpers (proc_num, tfs_io, vfs_plain_find, vfs_builtin, top_proc_path, as_next_part,
  fw_same, le24); `ARGSCRIPT_NO_TEXT` drops argscript_start() for a board that does not call it.
  GA606 -1.8 KB flash / -324 B RAM, DiRo6 -3.9 KB / -320 B. New: `pin NAME PIN bus N in [pu|pd]`.

- 2026-12-03 (second part, board: `kill ft` + restart lost 646 B of heap each time): memory follows
  the task too. `lets_spawn()` gives ctx to the task (freed at its end or kill; the step must not
  free it), `lets_give(block, pid)` more blocks; `lets_spawn_end()` with an end function the kernel
  calls once at the task's end or kill (task_end_hook, set by lib/app.c), as that task, before its
  memory and files go. task_release(): end function, files (vfs_task_end), then the slot, heap,
  streams; `task_killed()` for close handlers (/sys drops a half line at a kill). The shell ends on
  a read EIO (hang-up); `vfs_fd_now()` in lets/node.h (netsh tells its session's handles). ft gives
  its link block. Tests: test_ft_attack (63 restarts, heap the same), test_netsh (20 kill+restarts
  with an end function and lets_give, a hang-up ends the session), test_proc (/sys at a kill).

- 2026-12-03 (universal-20261202, owner decision "way A"): every handle belongs to the task that
  opened it and is closed when that task ends or is killed (`VFS_FD_TASK` removed, always on);
  explicit hand-over `ioctl(fd, LETS_IOC_GIVE, pid)` / -1 nobody (`vfs_fd_give()`, `task_pid()`,
  `lets_spawn()` returns the pid); streams let go with `vfs_fd_drop()` (no ownership change);
  `close()` by the owner of a handle others hold gives up the ownership. Given: ft, `update FILE`,
  and in drn-programs tty-link, netsh, io, events, time-sync, vpl; nobody's: `std`, /sys's output,
  ArgScript's file cache. /sys's task let go of the stdout it inherited (a hold leaked per line).
  Tests: test_proc (give, end, kill, two holders, `std` in a killed session), test_netsh (a C
  program's port across the session's kill, logout/login, restart after kill), test_ft_attack
  (kill closes ft's handles). XC16: re-run `tools/xc16-install.sh` (posix.h, lets/task.h, lets-app.h).

- 2026-12-02 (universal-20261202, board findings on a PIC24 SCU-IO over netsh): `passwd -h` refused;
  shell lines over 127 characters refused whole (also `rc`); top -d / waited tasks stop on q/Q, a
  line, `logout` and a new party (no flood of the next login), a clean line before the prompt; the
  shell keeps a prompt a full way did not take, `pin` lists through lines.h, RAM files fill then
  refuse; `kill` of a script closes its port (`LETS_IOC_TASK`); `as FILE` typed runs in the
  foreground, ` &` backgrounds any command; `shell` on its own shell's input refused; one plain node
  a name; script errors name the script. tests/test_netsh.c (a netsh model). XC16: re-run
  `tools/xc16-install.sh` (include/lets/posix.h had LETS_IOC_TASK, now LETS_IOC_GIVE); pic24m-universal +2.4 KB flash,
  +70 B RAM. ft with only the default password: refused without / with a wrong LOGIN (test_ft);
  `passwd -` still switches the password OFF (ft and netsh open): owner decision open.
  Decided the same day: `passwd -` restores the default (`123456`), never off; ft outside the free
  dir always needs LOGIN (`ft_ops_t.mac` 1 = LOGIN 7, not open); an empty
  `SHELL_PASSWORD_DEFAULT` does not build. Tests log in with `123456` instead of `passwd -`.
  Weak spot seen while at it: `shell->granted` is the input's handle number, so a shell moved
  twice by `system("std ...")` with no poll between can land on a new stream with the old
  handle number and keep the grant (typed `std` and a new peer clear it). Not changed.

- 2026-12-02 (core-20261202, tester finding): ArgScript floats exact between lines (`as_ftoa()`:
  7, 8 or 9 digits, then `%.8e`) and `args_float()` rounded once (u64 mantissa, 64-bit division);
  the camera's zoom / beam scripts now give exp.c's positions for every float input (host check of
  all floats 0.5..90; XC16 round trip checked in the MPLAB simulator). Tests: as_test float lines,
  test_vfs args_float; the tester's test_core_attack in `make test`.
- 2026-12-02 (branch core-20261202, owner decisions 5, 6, 8 for the universal firmware): ArgScript
  `send` / `recv` / `take` on any node + `sum8` / `xor8` / `msg` (drn-boards `frame` goes);
  `opt/pin` = gpa + drn-boards pinio (without the carrier guard), `port/pic24/pin.c`; SPI node
  `vfs/dev/spidev.c` + `port/pic24/spi1.c`. Host tests: as_test (fake tty: loopback, replies in
  pieces, timeout, short reply, drain; fake SPI; a port server relaying a device's reply),
  tests/test_pin.c (pinio's tests ported, the command on the kernel with a fake port, gpa names,
  the SPI node with a pin CS, ArgScript on the real kernel with poll() wake).
- 2026-12-02 (branch `ft-20261202`): ft, file transfer (port 224): `lib/sha256`, `lib/ft`, `opt/ft.c`,
  `shell_password_mac()` (`SHELL_PASSWORD_HMAC`), `tfs_rename()` over an existing file in one step
  (newer generation first; it dropped the target first before: a power loss lost it). Host tests
  `lib/test/test_sha256.c`, `lib/test/test_ft.c`, `tests/test_ft.c`. Not run on hardware.

- 2026-12-02: firmware update (`opt/fwup.c`, `port/pic24/fwup.c`, `update`, `/dev/fw`), dual
  partition mode on the PIC24FJ1024GA610/GB610 family; lib/sha256 cherry-picked from the ft branch.
  MPLAB simulator: no TBLRD of the inactive partition, no BOOTSWP, no DEVID (docs/fwup.md).
- 2026-12-01: PIC24 clock guard (`port/pic24/clkguard.c`), from the bench diagnostic of drn-boards
  diag-clock-20261201 (SCU-IO 3.3 x fast after a 24 V switch-on, recovered by its reset); in the
  port, chip-level, settings by `LETS_CLKGUARD()`; the periodic check moved from a task to the
  kick hook; the Fcy counter is now the scheduler's clock (no MCC TMR2 dependency); the guard
  never writes RCON. Host test + XC16 GA606 build (pic24m-universal links: +2.2 KB, +150 B RAM).

- 2026-11-30: ArgScript v2 (owner-approved review: words first, built-in arguments, int32 and hex,
  case / else if / in / and / or, message ports, jump cache, time budget); host test with a fake
  port, `make as-rfs RFS=../router-fs` on the real router files.
- 2026-11-30: fixes from the independent tester (`argscript/test/as_attack.c`): a `""` at a full
  line wrote one byte past `as_line`; a line over 95 characters stops with `line too long` instead
  of running cut; `take word` stops at `\r` `\n`; u32 values compare exactly; `repeat` up to 65535
  (more: `bad argument`); `recv MS` counts ms (no wrap after 71.6 min); an else / of after the
  plain else, `else if` in a case and `if` / `while` without a condition are errors; a quote opens
  only at a word's start for comments; `$abcdefgh` is unknown; `$0` of a `run` task is its name.
  Kernel: `vfs_poll_wake()` clears only the waiter (it called `vfs_task_end()`, which with
  handle ownership on closed every handle of the woken task).

- 2026-11-19 (branch `posix-line`): programs above a POSIX line. Chip code only in `port/*`
  (stack hooks, `reboot()`, PIC24 tty/uuid/flash24 moved); /tmp under vfs; the file commands and
  ed in `bin/`; `lib/posix.h` (chdir, getcwd, mkdir, remove, rename, mount, umount, sync, fsync,
  isatty, kill); /proc (`VFS_PROC`) for top and kill; argscript without kernel internals;
  handle ownership (then `VFS_FD_TASK`, a switch; always on since 2026-12-03). Board projects change paths (README "On the MCU").

- 2026-11: published (Apache 2.0); shell password and new-peer signal; `;` in the shell (4926db7);
  review fixes (43f8561); link-mode prompt (8131f4a).
- 2026-11-17 (branch `sweep-2026-11-17`): `opt/tty.c` sets a direction pin from a task with IPL 7 (no lost
  update of a shared LATx; host test `tests/test_tty.c`), `rm`/`mv` refuse an open tfs file, `shell` stops
  only the console shell (`task_stop_arg`).
- 2026-11-17: watchdog in the scheduler (`LETS_WDT`): watched tasks, reset reason and fault
  record across the reset, traps restart the board.
- 2026-11-18 (branch `wdt-all`): every task watched by the scheduler (ready-wait default, hang named
  after the reset, `by:` the long call); watchdog hardware only behind four port hooks, PIC24 ones
  moved to `port/pic24/wdt.c`.
- 2026-11-18: merged to main with `task_busy()` (flash drivers kick between page copies: an `ed`
  rewrite of `/boot/rc` on a PIC24 no longer outlasts the ~2.1 s watchdog), tty transmit IRQ bits as
  single bset/bclr (UART3/4 share IFS5/IEC5), and DPX auto direction in the tty (was a router
  feature on a drn-router-mcu branch, now the port's).
