# ft: file transfer to and from a node

`ft` copies files to and from a board, like `scp`: scripts and configuration go on the board
(deploy) and can be read back. The protocol is the DRN v2 spec `docs/v2/ft.md` (port 224); this
page is how LETS runs it.

| Piece | File | What |
|---|---|---|
| protocol | `lib/ft.h`, `lib/ft.c` | a request in, its answer out; no I/O, no clock, no malloc, plain C99. Also used by the Linux server and the clients (drn-programs, phones) |
| hash | `lib/sha256.h`, `lib/sha256.c` | SHA-256 and HMAC-SHA256, for LOGIN and the nonce; any program can use it |
| program | `opt/ft.c` | `ft [-f FREEDIR] NODE`: the server on a tty or on a DRN app port |
| password | `bin/shell.c` | `shell_password_mac()`: the shell's own password (`passwd`), checked without being seen |

## Running it

```
ft -f /user /dev/ttyS2     # a tty: byte8 with CRC16 (lib/byte8), one message per packet
ft -f /user /drnp/224      # a DRN app port: one payload per message, answers AUTO to the sender
```

The spec's line is `ft -f /cfg/user /drnp/224`; on a LETS board the free directory must be a mount
of its own (see "The free directory on a board"), here `/user`.

- **NODE** is a DRN app port when its companion `.N` exists (`/drnp/.224`), or when NODE is not a
  device (then `ft` makes `.N`, as netsh does, and N becomes an app port). A device is a tty.
- On a tty the peer is the line. On a DRN port the peer is the sender path read from `.N` after
  each payload; the answer is written to N, which goes to that sender (`.N` stays `AUTO`). A write
  that returns 0 (the way is full) drops the answer; the client asks again. `ft` never loops on it.
- **-f FREEDIR**: files under it are read, written and deleted without a password. Everything
  else, also LIST, READ and STAT (owner decision F2), needs LOGIN. Without -f everything needs it.
  The free directory itself can be listed but not deleted. When FREEDIR is not a directory, `ft`
  says so when it starts (`ft: free directory /cfg/user is not a directory: every file needs
  LOGIN`) and runs with LOGIN only.
- One task, named `ft`, answers up to `FT_BATCH` (4) messages per call and sleeps in `poll()`.

## Password

There is one password on a node: the shell's (`passwd WORD` in `/boot/rc`, default `123456`).
LOGIN is a challenge: CHALLENGE gives a 16-byte nonce, LOGIN sends
HMAC-SHA256(key = the password, message = the nonce), and the shell's
`shell_password_mac()` computes the same. The password never crosses the wire.

The shell keeps only a 32-bit hash of the word for itself, which cannot make an HMAC. Build the
shell with **`-DSHELL_PASSWORD_HMAC=1`** (and add `lib/sha256.c`): it then also keeps the word as a
prepared HMAC key (`hmac_sha256_key_t`: the two SHA-256 states after the pads, 64 B; the word itself
is not kept). Without it, LOGIN answers 7 (I/O error) and only the free directory is reachable.
A node is never open (owner decision 2026-12-02): `passwd -` restores the shell's default, it
does not switch the password off. When there is no password to check (a shell built with
`-DSHELL_NO_PASSWORD`, or `ft_ops_t.mac` answering 1) LOGIN answers 7 like without
`SHELL_PASSWORD_HMAC`, and outside the free directory everything stays refused.

The nonce: SHA-256 of a counter, the clock, the peer, the previous nonce and noise from the program
(both clocks to the nanosecond, a stack address, the chip's id `get_unique_id()` on a PIC24). A
nonce is good for one LOGIN (right or wrong) and for 30 s; a new CHALLENGE replaces it.

A login and an open write end with LOGOUT, a request from another peer, or 10 minutes without a
request. A wrong LOGIN also logs out.

**Brute pacing.** After a wrong LOGIN (a MAC checked against a fresh nonce and found wrong), every
CHALLENGE answers 1 (refused, no nonce) for `FT_LOGIN_DELAY_MS` (2 s), whoever asks: one password
guess per 2 s, as the shell's `SHELL_PASSWORD_DELAY` on the same password. It is for all peers
together, because a guesser can send from many DRN paths. A LOGIN without a fresh nonce is not a
guess and is not paced. The price: a guesser can keep the right user waiting, as any other peer
can already end a login (spec 2). A client that gets 1 to CHALLENGE waits about 2 s and asks again
(dcp does).

## Writing a file

OPEN gives the path, size and CRC-32. The file is written to `DIR/~XXXXXXXX.ft` next to the target
(8 hex digits of the CRC-32 of the target path, its size and its CRC). Each WRITE opens it, writes
at its end and closes it, so what was answered is committed (tfs writes the size at close) and a
transfer cut by a reset resumes: OPEN of the same path, size and CRC finds the file by its name and
answers how much of it is there. CLOSE reads the whole temporary file back; a right CRC renames it
over the target with `rename()`, a wrong one deletes it (status 5).

`tfs_rename()` over an existing file is one step since 2026-12-02: the renamed entry is written one
generation newer first, then the old entry is dropped. A power loss between leaves two entries with
the name and the mount keeps the newer, as after an `O_TRUNC` write. So `/boot/rc` is the old file
or the new one, never half and never gone.

A temporary file and its target must be in one file system: the temporary name is 12 characters,
so on tfs (15-character names) every name works. A target name longer than the file system keeps
(`ft_ops_t.name_max`; `opt/ft.c`: `LETS_NAME_MAX - 1` = 15) is refused at OPEN with 4 (bad path or
too long), before any data is sent, so no temporary file is left behind.

## Writing a device node (/dev/fw)

A path that is a device node (stat: a character or block device, such as the firmware update's
`/dev/fw`) is not a file: ft writes it **in place** (the rule of docs/fwup.md "/dev/fw and a file
transfer"). OPEN opens the device for writing at once (`/dev/fw` starts a new image there) and
answers 0 bytes done: there is no resume, a client that was cut off streams again from 0. Each
WRITE is the next bytes, in order (an offset already written is only answered again, another one
is 4). CLOSE closes the device and compares the CRC-32 of the bytes written with OPEN's: 5 when it
differs or the size is short (what was written stays written: a device has no temporary file to
delete; `update /dev/fw` checks the image's own SHA-256 anyway). No temporary file and no rename,
ever. A LOGOUT, another peer or 10 minutes idle close the device early: `/dev/fw` then holds no
image and `update /dev/fw` refuses. A device needs LOGIN as any path outside the free directory.

```
dcp build/drn-v2-pic24m.img NODE:/dev/fw     # then on NODE's shell: update /dev/fw
```

The glue gives three optional operations for it (`ft_ops_t.dev_open`, `dev_write`, `dev_close`;
NULL: every path is a file); `opt/ft.c` keeps the device's descriptor between OPEN and CLOSE.
Tested by `tests/test_ft_fw.c`: an image through ft into `/dev/fw` on the chip model of
`tests/test_fwup.c`, a wrong CRC, a stream cut short, busy, no resume, then `update /dev/fw`.

## The free directory on a board

tfs is flat and LETS cannot mount inside another mount, so `/cfg/user` cannot exist when `/cfg`
is a tfs: with the spec's `-f /cfg/user` every free-directory request answers 2 (not found) and only
LOGIN reaches files. A board gives the free directory a file system of its own, mounted at the top
(a partition of a flash, `vfs/dev/part.c`, or another device), and names it with -f:

```c
vfs_mount("flash2", "/user", true);    /* board main.c, a third flash area */
```
```
ft -f /user /drnp/224                  # rc
```

## In a project

```c
#include <lets-app.h>
LETS_COMMAND(ft_main)
...
vfs_register_app("ft", LETS_COMMAND_OF(ft_main));
```

Sources: `opt/ft.c`, `lib/ft.c`, `lib/sha256.c`, `lib/byte8.c`, `lib/app.c`; the shell built with
`-DSHELL_PASSWORD_HMAC=1`.

Sizes, XC16 v2.10 -O1, PIC24FJ1024GA606 and PIC24FJ64GP202 (the same code):

| | program memory | RAM |
|---|---|---|
| `lib/ft.c` | 2964 PC units = 4.3 KB (+ 44 B const) | none static |
| `lib/sha256.c` | 1236 PC units = 1.9 KB (+ 288 B const table) | none static |
| `opt/ft.c` | 1272 PC units = 1.9 KB (+ 186 B const) | heap while it runs: about 650 B on a DRN port, + 270 B byte8 state on a tty |
| shell, `SHELL_PASSWORD_HMAC=1` | + 54 PC units (81 B) | + 64 B static |
| `lib/byte8.c` (most boards have it already) | 624 PC units = 0.9 KB | |

About 9.5 KB of flash in all: fine on a GA606 (1 MB); it does **not** fit the PIC24FJ64GP202 floor
build (about 5 KB left). Stack: about 400 B at the deepest (LOGIN: HMAC; OPEN: two paths).

## Tests

- `lib/test/test_sha256.c`: FIPS 180-4 examples (also one million `a`), RFC 4231 cases 1-7, in
  pieces of every size.
- `lib/test/test_ft.c`: the protocol on a file system in memory: paths ('..', `//`, `/./`, length),
  IDENTIFY, `FF` errors, LOGIN good / wrong / replayed / expired / another peer's nonce, LOGOUT,
  another peer, 10 min idle, clock wrap, no password (never open: LOGIN 7, refused outside the free
  directory), the free directory and F2, STAT, LIST paging
  and long names, READ, OPEN / WRITE / repeated WRITE / bad offset / CLOSE good and bad CRC, resume
  after a reset, a left temporary file too big, rename failing, no space, busy second OPEN, DELETE,
  handles, a name longer than `name_max` refused at OPEN, 160-byte answers under random requests.
- `lib/test/test_ft_attack.c` (the independent tester): traversal, the free directory's edges, F2,
  LOGIN replay / expired / other peer, brute pacing (1000 wrong LOGINs in one ms: 1 checked; then
  one guess per 2 s for every peer), reordered and oversized WRITEs, handles, CRC, no space, two
  peers, LIST paging, 300k random requests.
- `tests/test_ft.c`: the program on the kernel with tfs RAM disks, over a tty made of two PC pipes
  (byte8 CRC16; a damaged packet is not answered) and over a fake DRN port (answers go to the
  sender; another sender ends the login; a full way drops the answer once, no loop): LOGIN with the
  shell's `passwd`, `/boot/rc` replaced, READ, LIST, a resume after the program and the file system
  are started again, a bad CRC, DELETE, LOGOUT, no CHALLENGE for 2 s after a wrong LOGIN, a
  missing free directory said at start, `passwd -` after `passwd pw123`: the default again (the old
  word refused, still nothing outside the free directory without LOGIN). `build/test_ft_nohmac`: the shell without
  `SHELL_PASSWORD_HMAC`.
- `tests/test_ft_attack.c` (the independent tester): the program on tfs: a 70 KB put with byte8
  garbage, empty files, overwrite, a 27-character name refused at OPEN (0x204, no temporary file),
  /boot without LOGIN, the power cut at every block write of a put to `/boot/rc`, a full DRN way,
  `kill ft`.
