# lib

| Library | Files | |
|---------|-------|-|
| `args` | `args.h`, `args.c` | splits a command line into `argc` / `argv` (quotes keep spaces); parses dotted paths such as `1.1.2.250`; used by the kernel |
| `byte8` | `byte8.h`, `byte8.c` | packet framing over a byte stream with CRC16 (up to 250 data bytes per packet) |
| `sha256` | `sha256.h`, `sha256.c` | SHA-256 and HMAC-SHA256 (a key can be kept prepared, without the key itself), constant-time compare; no malloc |
| `ft` | `ft.h`, `ft.c` | ft, file transfer (DRN port 224): the protocol server, one request in, one answer out, through file operations the program gives ([docs/ft.md](../docs/ft.md)) |
| `ddata` | `ddata.h`, `ddata.c` | sends / receives a buffer in 128-byte fragments through a file descriptor |
| `pidlib` | `pidlib.h`, `pidlib.c` | PID controller (float) with output limits |
| `queue` | `queue.h` | type-generic ring queue, declared by macro |
| `ema_filter` | `ema_filter.h` | exponential moving average in integer arithmetic |
| `medianfilter` | `medianfilter.h` | type-generic running median, declared by macro |

They all build on a PC as well (the PIC24 device ID is `port/pic24/uuid.c`). Host tests: `make -C lib/test`.
