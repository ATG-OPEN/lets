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
ft -f /cfg/user /dev/ttyS2     # a tty: byte8 with CRC16 (lib/byte8), one message per packet
ft -f /cfg/user /drnp/224      # a DRN app port: one payload per message, answers AUTO to the sender
```

- **NODE** is a DRN app port when its companion `.N` exists (`/drnp/.224`), or when NODE is not a
  device (then `ft` makes `.N`, as netsh does, and N becomes an app port). A device is a tty.
- On a tty the peer is the line. On a DRN port the peer is the sender path read from `.N` after
  each payload; the answer is written to N, which goes to that sender (`.N` stays `AUTO`). A write
  that returns 0 (the way is full) drops the answer; the client asks again. `ft` never loops on it.
- **-f FREEDIR**: files under it are read, written and deleted without a password. Everything
  else, also LIST, READ and STAT (owner decision F2), needs LOGIN. Without -f everything needs it.
  The free directory itself can be listed but not deleted.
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
With no password at all (`passwd -`) the node is open, as its shell is: everything is allowed.

The nonce: SHA-256 of a counter, the clock, the peer, the previous nonce and noise from the program
(both clocks to the nanosecond, a stack address, the chip's id `get_unique_id()` on a PIC24). A
nonce is good for one LOGIN (right or wrong) and for 30 s; a new CHALLENGE replaces it.

A login and an open write end with LOGOUT, a request from another peer, or 10 minutes without a
request. A wrong LOGIN also logs out.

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
so on tfs (15-character names) every name works.

## The free directory on a board

tfs is flat and a mount point cannot be inside another mount, so `/cfg/user` cannot be a directory
of the `/cfg` tfs. It must be a file system of its own: a partition (`vfs/dev/part.c`) or another
device mounted at `/cfg/user`, or the free directory is a mount elsewhere (`-f /user`).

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
| `lib/ft.c` | 2884 PC units = 4.3 KB (+ 44 B const) | none static |
| `lib/sha256.c` | 1236 PC units = 1.9 KB (+ 288 B const table) | none static |
| `opt/ft.c` | 1228 PC units = 1.8 KB (+ 118 B const) | heap while it runs: about 640 B on a DRN port, + 270 B byte8 state on a tty |
| shell, `SHELL_PASSWORD_HMAC=1` | + 54 PC units (81 B) | + 64 B static |
| `lib/byte8.c` (most boards have it already) | 624 PC units = 0.9 KB | |

About 8.9 KB of flash in all: fine on a GA606 (1 MB); it does **not** fit the PIC24FJ64GP202 floor
build (about 5 KB left). Stack: about 400 B at the deepest (LOGIN: HMAC; OPEN: two paths).

## Tests

- `lib/test/test_sha256.c`: FIPS 180-4 examples (also one million `a`), RFC 4231 cases 1-7, in
  pieces of every size.
- `lib/test/test_ft.c`: the protocol on a file system in memory: paths ('..', `//`, `/./`, length),
  IDENTIFY, `FF` errors, LOGIN good / wrong / replayed / expired / another peer's nonce, LOGOUT,
  another peer, 10 min idle, clock wrap, no password, the free directory and F2, STAT, LIST paging
  and long names, READ, OPEN / WRITE / repeated WRITE / bad offset / CLOSE good and bad CRC, resume
  after a reset, a left temporary file too big, rename failing, no space, busy second OPEN, DELETE,
  handles, 160-byte answers under random requests.
- `tests/test_ft.c`: the program on the kernel with tfs RAM disks, over a tty made of two PC pipes
  (byte8 CRC16; a damaged packet is not answered) and over a fake DRN port (answers go to the
  sender; another sender ends the login; a full way drops the answer once, no loop): LOGIN with the
  shell's `passwd`, `/boot/rc` replaced, READ, LIST, a resume after the program and the file system
  are started again, a bad CRC, DELETE, LOGOUT. `build/test_ft_nohmac`: the shell without
  `SHELL_PASSWORD_HMAC`.
