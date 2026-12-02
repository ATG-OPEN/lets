# ArgScript

**ArgScript** is the script language of LETS: a small, line-based language for bring-up,
production tests, device drivers in the field and simple servers on the target itself, without
reflashing. It adds variables, arithmetic, conditions, loops, labels, delays, node I/O and binary
messages to the shell commands you already have.

```text
repeat 3
    put led 1
    wait 100
    put led 0
    wait 100
end
```

Key properties:

- **Every shell command line is a valid statement.** A line that does not start with an
  ArgScript keyword goes to `system()`, exactly as if it were typed in the shell. A plain list of
  commands (a startup script, say) is already a valid script.
- **A script is a task.** It runs side by side with the other tasks and never blocks the system:
  `wait` and `recv` sleep through the scheduler, and a long loop gives up the CPU after about
  4 ms.
- **Small and predictable.** No compiler, no parse tree, no garbage collector: the interpreter
  works directly on the source text. A running script holds about 100 bytes of heap on a PIC24,
  32 bytes more per variable once it exists, and a 160-byte message buffer while it serves a
  message port.

Every example on this page runs in the host test (`argscript/test/as_test.c`, the cases named
`doc: ...`), with the test's nodes `led`, `pot`, `lcd` and `status` and the port `/drn/193`. On a
board use the nodes it registers (`ls /dev`).

## Contents

1. [Quick start](#quick-start)
2. [Lines, words and comments](#lines-words-and-comments)
3. [Values: variables, arguments, numbers](#values-variables-arguments-numbers)
4. [`set`](#set)
5. [Conditions](#conditions)
6. [`if`, `else if`, `else`](#if-else-if-else)
7. [`case`, `of`](#case-of)
8. [Loops: `while`, `repeat`, `break`, `goto`](#loops-while-repeat-break-goto)
9. [`wait`](#wait)
10. [Node I/O: `read`, `write`, `get`, `put`](#node-io-read-write-get-put)
11. [Message ports: `recv`, `take`, `pack`, `send`](#message-ports-recv-take-pack-send) (and [any node: a tty, SPI](#any-node-a-tty-spi))
12. [Shell commands and `$?`](#shell-commands-and-)
13. [Tasks: `run`, `exit`, `kill`](#tasks-run-exit-kill)
14. [How a script runs](#how-a-script-runs)
15. [Errors](#errors)
16. [Using ArgScript in a project](#using-argscript-in-a-project)
17. [More examples](#more-examples)
18. [Limits and pitfalls](#limits-and-pitfalls)
19. [Testing](#testing)
20. [Quick reference](#quick-reference)

---

## Quick start

The firmware adds `argscript/argscript.c` to its build and registers the `as` command, and makes
scripts commands of their own:

```c
#include "argscript/argscript.h"

vfs_register_app("as", argscript_execute);
vfs_interpreter_set(argscript_execute);   /* a script file runs by its name */
```

Then a script starts in one of three ways:

```text
> as /tmp/test.as a b        run the file as the task "test.as", with $1 = a, $2 = b
> blink                      a file in /home runs by its name, as the task "blink"
> top                        the scripts are tasks
> kill blink                 stop one at any time
```

and from C, with a script kept in flash:

```c
static const char selftest[] =
    "repeat 3\n"
    "    put led 1\n"
    "    wait 200\n"
    "    put led 0\n"
    "    wait 200\n"
    "end\n";

argscript_start("selftest", selftest);    /* a new task named "selftest" */
```

A board's startup script, `/boot/rc`, is an ArgScript: `main` calls `system("/boot/rc")` with
`vfs_interpreter_set(argscript_execute)` in place.

---

## Lines, words and comments

A script is a sequence of lines (`\n`, or `\r\n`). Each line holds one statement. Indentation is
free, and leading and trailing blanks are ignored.

| Line | Meaning |
|---|---|
| *(empty)* | skipped |
| `# text` | a comment |
| `:name` | a label, the target of `goto` and `run`; skipped when it is reached |
| a keyword line | `set`, `if`, `else`, `end`, `case`, `of`, `while`, `repeat`, `break`, `goto`, `wait`, `read`, `write`, `get`, `put`, `recv`, `take`, `pack`, `send`, `run`, `exit` |
| anything else | a shell command |

A keyword is recognized only as the whole first word, as it is written: `settings` is a command,
and so is a line that starts with `$cmd`.

**Comments.** A `#` starts a comment at the start of a line, or after a blank when a blank or the
line's end follows it. So `set pc $v * 30.3   # volts` has a comment, while `frame ... #$c2` (a
`#` before a character) and `$#` are no comments. A `#` inside `"double quotes"` is text.

**Words.** A keyword line is split into words at blanks **first**; then each reference (`$x`,
see below) is replaced inside its word. A reference is always exactly one word, even when its
value is empty or holds blanks, so `if $x == zoom` works with an empty `x`. Double quotes are
needed only for a literal empty word or a literal word with blanks: `""`, `"not ready"`.
Operators and keywords inside a line (`==`, `in`, `and`, `+`, `if` after `else`) count only when
they are written in the script, not when they come out of a variable.

**Command lines** keep plain text substitution: each reference is replaced in the line's text,
and the result goes to `system()` as it is.

---

## Values: variables, arguments, numbers

Variables hold **text**; numbers are text too, so every value can be printed, compared or passed
to a command as it is.

| Reference | Value |
|---|---|
| `$name` | the variable `name`: 1 to 7 letters, digits or `_`, starting with a letter or `_`; case matters. Unknown (also a longer name): empty |
| `$0` | the script's name (its task; in a `run` task, that task's name) |
| `$1` .. `$9` | the script's arguments (`as FILE ARGS`, `argscript_run()`); missing ones are empty |
| `$#` | how many arguments |
| `$?` | the result of the last command, I/O statement or `recv` / `take` |

A variable is made by the first `set`, `read`, `get` or `take` that names it. A script has up to
8 variables of up to 23 characters each; longer text is cut. A digit after `$` is always one
argument: `$12` is `$1` followed by `2`.

```text
set port ttyS1
set baud 115200
$port -b $baud           # runs: ttyS1 -b 115200
echo result was $?
```

**Numbers** are written in decimal (`42`, `-7`), hex (`0x1F`) or with a point or exponent
(`2.5`, `1e3`). A number without a point is **whole**: math on two whole numbers is int32 math,
exact to the last digit and printed without an exponent. Any other number is a float (32 bits). A float
result is kept as the fewest digits (7, 8 or 9) that read back as the same float, so it is
printed as C's `%.7g` when that is exact (`0.3`) and longer when it is not (`1 / 3.0` is
`0.33333334`, `1.1 * 30.3` is `33.329998`). A whole number above 2147483647 (a `u32` field, up to 4294967295) is kept
exactly as text, in `pack` and in comparisons (`if`, `case`, `in`), but counts as a float in math.

---

## `set`

```text
set NAME A OP B        math: exactly three words after the name, a written operator in the middle
set NAME TEXT          anything else: the words, a blank between them
```

| Operator | Result |
|---|---|
| `+` `-` `*` | sum, difference, product (whole numbers wrap around in 32 bits) |
| `/` | quotient: whole numbers give a whole one (`7 / 2` is `3`), else a float (`7 / 2.0` is `3.5`) |
| `%` | remainder of the whole parts (`-7 % 3` is `-1`) |
| `&` `\|` | bitwise and, or of the whole parts (flag bytes) |

```text
set i 0                  # i = 0
set i $i + 1             # i = 1
set half 7 / 2           # 3: whole numbers
set avg 7 / 2.0          # 3.5
set flags 0x80 | 3       # 131
set msg pump on          # text: pump on
set e 5*2                # text: 5*2
echo $i $half $avg $flags $msg $e
```

In a math `set`, an operand that is not a number (an empty variable, a word) stops the script with
`not a number`; division by zero stops it with `divide by zero`. `set x 1 + 2 + 3` has five words,
so it is the text `1 + 2 + 3`: write one operation per `set`.

---

## Conditions

`if`, `else if` and `while` take a condition: one or more terms joined by `and` / `or`, worked
out left to right (no precedence, no parentheses).

| Term | True when |
|---|---|
| `A` | A is not empty and not a number equal to 0 (`0`, `0x0`, `0.0`) |
| `A == B`, `!=`, `<`, `>`, `<=`, `>=` | both numbers: compared as numbers (`0x10 == 16`); else as text, in byte order |
| `A in LO..HI` | A is a number and LO ≤ A ≤ HI (`$dir in 0..2`, `$c in 0x20..0x7E`) |

```text
set name ""
set mode 2
if $name == ""
    echo no name yet
end
if $mode in 1..3 and $name != admin
    echo user mode $mode
end
```

`a or b and c` is `(a or b) and c`.

---

## `if`, `else if`, `else`

```text
set mode 2
if $mode == 1
    echo one
else if $mode == 2
    echo two
else
    echo other
end
```

`else if COND` is one line and shares the `if`'s `end`. `else if` and `else` are optional; the
plain `else` is the last part (another `else` after it stops the script with `else without if`).
`if`, `else if` and `while` without a condition stop it with `bad argument`. Blocks (`if`, `case`,
`while`, `repeat`) nest up to 6 deep.

---

## `case`, `of`

```text
set key 0x0D
case $key
of 0x0D 0x0A
    echo enter
of 0x1B
    echo escape
else
    echo key $key
end
```

The first `of` that names the value runs, up to the next `of`, `else` or `end`. `of` compares as a
condition does: numbers as numbers (`of 0x01` matches `1`), anything else as text. `else` runs
when no `of` matched; without it nothing runs. The `else` is the last part: an `of` after it stops
the script with `of without case`, and an `else if` in a `case` with `else without if`.

---

## Loops: `while`, `repeat`, `break`, `goto`

```text
while COND ... end       checks COND before every round, with the variables as they are now
repeat N ... end         N rounds (at most 65535, more is bad argument); N is read once; 0 or less skips the body
break                    leaves the innermost while / repeat, from inside if and case too
goto NAME                goes on after the line :NAME
```

```text
set n 0
while $n < 10
    set n $n + 1
    if $n == 5
        break
    end
end
echo stopped at $n       # prints: stopped at 5
```

`goto` looks for `:NAME` from the top, so labels can be before or after it. It closes every open
block: jumping out of a loop is safe, jumping into a block is not (its `end` stops the script with
`end without block`).

```text
set tries 0
:retry
set tries $tries + 1
mount ee0 /mnt/ee
if $? < 0 and $tries < 3
    wait 10
    goto retry
end
echo tries $tries
```

---

## `wait`

`wait MS` sleeps MS milliseconds (a whole number; `wait $t` works) while every other task runs.
Any length works (it is split into steps of at most 30 s); `wait 0` does nothing. The time is
"at least": the sleep stretches when another task holds the CPU as it ends.

---

## Node I/O: `read`, `write`, `get`, `put`

These reach any node by name or path (a device, a RAM file, a GPA point, ...): each opens the
node, moves its data and closes it. A node that does not open gives `$?` = -1, and the script goes
on.

| Statement | Does | `$?` |
|---|---|---|
| `read VAR NODE` | text (up to 23 bytes) into VAR, without its line end | bytes read |
| `write NODE TEXT` | the words of TEXT, a blank between them; `\n` writes a line end | bytes written |
| `get VAR NODE` | one binary `float` into VAR as text (VAR unchanged when the read fails) | bytes read (4) |
| `put NODE VALUE` | VALUE as one binary `float` (not a number: `not a number`) | bytes written |

Use `get` / `put` for nodes that exchange floats, such as [pin](../opt/pin.h) nodes, and
`read` / `write` for text: files, UARTs, displays.

---

## Message ports: `recv`, `take`, `pack`, `send`

A **message port** is a path whose companion `.N` exists: `/drn/193` is one once `/drn/.193`
exists (a board's `/boot/rc` makes it with `touch /drn/.193`; see router-fs). Each read of the
port is one message (a payload of 1 to 160 bytes) and each write is one message; the router keeps
who sent the message read last, and a write answers that sender (`AUTO`). Fields are binary,
big-endian.

| Statement | Does |
|---|---|
| `recv PORT [MS]` | The first time, claims the port: opens it (one owner at a time) and keeps it open while the script runs; it is closed when the script ends (its last line, `exit`, an error). Then waits for the next message: the task sleeps, and the router's `poll()` wakes it. The take cursor goes back to 0. `$?` = the message's length, or -1 after (at least) MS ms with none; MS up to 4294967295. |
| `take VAR TYPE [@N]` | The next field of the message, at the cursor; the cursor moves past it. `@N` puts the cursor at byte N first. Past the end: VAR is empty and `$?` = -1; else `$?` = the bytes taken. |
| `recv NODE [MS [N]]` | Any other node (a tty, `/dev/spi1`): see [Any node](#any-node-a-tty-spi). |
| `pack ITEM...` | Adds items to the answer (for long or looped answers). |
| `send NODE ITEM...` | Adds the items, writes the answer as one message and clears it. To the held port it answers the sender of the message received last. `$?` = bytes written (0: the router's way was full, -1: refused, such as an empty message). |
| `write NODE TEXT` | As above (text only); on the held port it answers the sender too. |

| TYPE / ITEM | Bytes |
|---|---|
| `u8` `i8` | 1, unsigned / signed |
| `u16` `i16` | 2 |
| `u32` `i32` | 4 (u32: up to 4294967295, exact) |
| `f32` | 4, IEEE float |
| `str8` | a length byte, then the text |
| `word` (take only) | the next word of a text message: blanks and the line end (`\r`, `\n`) part words |
| `text` (take only) | the rest of a text message, without leading blanks and line end; bytes below 0x20 show as `.` |
| `sum8` `sum8:N` (pack only) | 1: the sum of the bytes so far in the answer, from byte N on (0: all), modulo 256 |
| `xor8` `xor8:N` (pack only) | 1: the XOR of the bytes so far, from byte N on |
| `msg` `msg:N` (pack only) | the message received last, from its byte N on, while the answer has not grown over it |

An item of `pack` and `send` is a bare number, one byte (`0x80`, `$type`), or `TYPE:VALUE`
(`u16:256`, `i8:-1`, `f32:1.5`, `str8:Camera`, `u16:$speed`). A number is cut to its field's bits;
a value that is not a number stops the script with `not a number`.

**One buffer.** A script has one 160-byte buffer: the message received, then the answer built in
its place. So `take` after the first `pack` stops the script with `message gone` (take what you
need first), and an answer over 160 bytes stops it with `message too long`. The answer is cleared
by `send` and by `recv`. The buffer is on the heap only while the script holds a port (or packs,
or reads a node). The first `pack` moves the message to the buffer's end: the item `msg` copies it
into the answer (`send $port 0x89 0 $n msg`) as long as answer + message fit in 160 bytes; past
that the message is gone (`msg` then stops the script with `message gone`).

**A server.** The camera's protocol: a request is a type byte and its fields; an answer is the type
| 0x80 and a status byte; an error is `FF`, the type and a code.

```text
set port /drn/193
while 1
    recv $port
    take type u8
    case $type
    of 0x00
        send $port 0x80 str8:am.atg.pelco u16:0x0100 u8:1 str8:Camera
    of 0x02
        take dir u8
        if $dir in 0..2
            zoom $dir
            send $port 0x82 $?
        else
            send $port 0xFF $type 3
        end
    else
        send $port 0xFF $type 1
    end
end
```

Each `recv` is followed by its answer before the next `recv`, so every client gets its own answer,
however many there are. The answer to `00` is the 24 bytes `80 0c 'am.atg.pelco' 01 00 01 06
'Camera'`.

**Taking fields.**

```text
recv /drn/193
take a u8
take b u16
take c i8
take d i16
take e u32
take f i32
echo $a $b $c $d $e $f $?
```

The message `01 02 03 ff ff fe ff ff ff ff ff ff ff fb` prints `1 515 -1 -2 4294967295 -5 4`.

Good to know:

- **A script holds one port.** A `recv` of another port stops it with `one port only`; a port
  another task holds with `port busy`. A path without its `.N` is not a port: `recv` reads it as a
  stream (below).
- **Shell output goes to the script's stdout**, not to the sender: a command in a server prints
  where the shell prints. Answer with `send` / `write`.
- **`kill` of a server** stops the task at once: its port handle is closed by the kernel only with
  `VFS_FD_TASK=1`; otherwise the port stays open (claimed) until reboot. End a server by a message
  it answers with `exit`, or build with `VFS_FD_TASK=1`.
- **A client** writes the server's path to its own port's `.N` (`write /drn/.200 193`), sends with
  `send /drn/200 ...`, and receives the answer with `recv /drn/200`. A `send` to a port the script
  does not hold opens it for that one write.

### Any node: a tty, SPI

`send`, `recv` and `take` work on any node, not only on a message port: a serial device's tty, the
SPI node (`/dev/spi1`, vfs/dev/spidev.h), and so a binary protocol is a script (owner decision
2026-12-02: the `frame` command is gone).

| Statement | Does |
|---|---|
| `send NODE ITEM...` | The items written to NODE in one write (a tty: the bytes on the line; SPI: one transaction, chip select low for all of them). `$?` = bytes written. |
| `recv NODE [MS [N]]` | NODE (not a port) is opened while this `recv` waits, then closed. With N: waits until N bytes (1..160) came, or MS ms are over; without N: until the first bytes (one read). The script sleeps; a node with `poll()` (the ttys) wakes it when bytes come, one without (SPI) is read again every ms. `$?` = the bytes received (fewer than N: a short reply), -1 none in MS ms (or the node does not open). MS 0: what is there now, no wait. |
| `take VAR TYPE [@N]` | The fields of what came, as from a port. |

The bytes go into the script's one buffer (the request of a held port is overwritten: take its
fields first). A tty keeps what comes between two `recv`s in its own buffer: drain it with
`recv NODE 0 160` before a request whose answer you want.

**Check bytes.** `sum8` and `xor8` are one byte made of the bytes before them in the same
answer: `sum8:1` from byte 1 on (Pelco-D leaves out its FF), `xor8` from byte 0 (Pelco-P):

```text
set addr 1
set z 0x1234
send /dev/ttyS3 0xFF $addr 0x00 0x4F u16:$z sum8:1      # Pelco-D: FF 01 00 4F 12 34 96
send /dev/ttyS3 0xA0 0 0x00 0x20 0 0 0xAF xor8         # Pelco-P: A0 00 00 20 00 00 AF 2F
```

**A request and its reply,** relayed to a port's client (the reply's bytes after a header):

```text
recv /dev/ttyS3 0 160                  # drop what came before
send /dev/ttyS3 0xFF 1 0 0x51 0 0 sum8:1
recv /dev/ttyS3 300 7                  # up to 7 bytes in 300 ms
set n $?
send /drn/193 0x89 0 $n msg            # 89, status, count, the bytes
```

**SPI**: the chip select is a pin node (`pin cs3 RB14 out 1`), given to the bus node once:

```text
spi1 -c cs3 -s 1000000 -m 0            # select node, clock, mode
send /dev/spi1 0x9F 0 0 0              # one transaction
recv /dev/spi1 0                       # its 4 received bytes: $? 4
take id u16 @1
```

**I2C** (`/dev/i2c1`, vfs/dev/i2cdev.h): a send is `ADDR NREAD DATA...`, one transaction:

```text
send /dev/i2c1 0x48 2 0x00             # chip 0x48: write 00, read 2 bytes; $? -1: no answer
recv /dev/i2c1 0                       # the 2 bytes: $? 2
take t i16
```

**Value maps** (a device's units to its field) are `set` lines in float, step by step:
`set z $deg * -980.562` then `set z $z + 67744.78` then `send ... u16:$z`. A float to a whole
field is cut toward 0 (as a C cast) and then to the field's bits; clamp first (`if $z < 0`...).
Each result keeps its float exactly from line to line (for values from 0.001 to about 1e19; a
smaller or bigger one may differ from C in the last unit), so a chain of one-operation lines is
C's float math in that order: the camera's zoom and beam maps give exp.c's positions for every
float input. Write each constant so that it reads as C's float of it (up to 18 digits are read,
rounded once).

---

## Shell commands and `$?`

Any line that is not a keyword line is a shell command, run with `system()` after substitution;
its return value becomes `$?` (0 success, negative failure by convention). A failing command does
not stop the script: check `$?` when it matters. `$?` is set by commands, `read`, `write`, `get`,
`put`, `run`, `recv`, `take` and `send`; everything else leaves it as it is.

---

## Tasks: `run`, `exit`, `kill`

```text
run TASK LABEL           start a new script task TASK at :LABEL ($0 there is TASK)
exit                     end this script
```

`run` starts a second script from the same source, at the line after `:LABEL` (written without
its colon, as for `goto`), with a **copy** of the variables and arguments; after that the two are
independent. To share data between them, use a node. Every script is an ordinary task, listed by
`top` and stopped by `kill NAME` (from the shell or a script, itself too). When a script ends, its
memory goes back to the heap.

```text
run fast fast
run slow slow
exit

:fast
while 1
    put led 1
    wait 100
end

:slow
while 1
    put led 2
    wait 250
end
```

---

## How a script runs

Each script is a cooperative task. On each call the interpreter runs lines for about 4 ms (by the
kernel's clock), then returns so the other tasks get their turn; `wait` and `recv` return the
time to sleep instead. Consequences:

- **Nothing blocks.** A script cannot stall the UART, the shell or a control loop, even in an
  endless loop.
- **Every line runs to its end.** A shell command runs inside the script's task call: a long
  command delays the others as it does when typed.
- **Variables are private.** Any number of scripts run at once, limited by the task table and the
  heap.
- **No code is compiled.** The source is read as it runs. A script from `argscript_start()` uses
  its text in place (a string in flash takes no RAM). A file is not copied: only its path and the
  arguments are kept, and lines are read from the file when they run. The file is open only inside
  one task call (and closed before each command); one read of a line's room (95 bytes) serves the
  short lines it holds.
- **Jumps are found once.** Where a skipped block ends (`if` false, `else`, `of`, `case`, `while`,
  `break`) and where a label is, is found by reading the lines, then kept in the script's jump
  cache (8 entries), so a loop over a long script reads its lines once, not in every round.
  So **a running script must be restarted after its file is edited** (`kill` it and start it
  again): it keeps the places it found.

---

## Errors

Errors of commands go to `$?` and never stop a script. Errors of the script stop it and print the
line number:

```text
carrier line 12: missing end
```

| Message | Cause |
|---|---|
| `bad variable` | a bad or too long name, all 8 variables in use, or no heap for one more |
| `bad argument` | a bad condition (operator, `in` without `LO..HI`), `run` without TASK and LABEL, a bad TYPE or `@N` |
| `not a number` | a math `set`, `put`, `pack` / `send` item that is not a number |
| `divide by zero` | `/` or `%` by 0 |
| `too deep` | more than 6 nested blocks |
| `missing end` | a skipped block, or one left by `break`, has no `end` |
| `end without block` | `end` with no open block (often after a `goto` into a block) |
| `else without if` / `of without case` | `else` outside an `if` or `case`, `of` outside a `case`, `else if` in a `case`, an `else` or `of` after the plain `else` |
| `break without loop` | `break` outside `while` / `repeat` |
| `not found` | `goto` or `run` to a label that does not exist |
| `line too long` | over 95 characters as written (indentation included, a comment after it apart) or after substitution, or over 16 words |
| `out of memory` | `run`, `recv` or `pack` found no heap or task slot |
| `port busy`, `one port only` | `recv`: see [Message ports](#message-ports-recv-take-pack-send) |
| `message gone`, `message too long` | `take` after `pack`, `msg` after the answer grew over it; an answer over 160 bytes |

`as` prints `open failed`, `not a file`, `bad argument` (more than 9 arguments) or
`out of memory` when it cannot start a script, and `-as: cannot read` when a script's file cannot
be opened for 2 s while it runs.

---

## Using ArgScript in a project

| File | Purpose |
|---|---|
| `argscript/argscript.h` | the API and the sizes |
| `argscript/argscript.c` | the interpreter (C99; it needs the kernel's tasks and the POSIX calls of `lets/include`) |
| `argscript/test/as_test.c` | the host test |
| `argscript/test/as_rfs_test.c` | the port on router-fs's real files (`make as-rfs RFS=../router-fs`) |

```c
int argscript_start(const char *name, const char *source);
```

Starts `source` as the task `name` ($0). The source is **not copied**: it must stay valid while
the script runs (a `const` string in flash is ideal). Returns 0, or -1 when the heap or the task
table is full. It can be called before `tasks_start()`.

```c
int argscript_run(const char *name, const char *path, int argc, char *const argv[]);
```

Starts the script file `path` as the task `name` with `$1..$9` = `argv[0..argc-1]`: a command
made of a script (argcmd registers a name this way). Prints why and returns -1 when it cannot.

```c
int argscript_execute(void *args, int argc, char *argv[]);
```

The `as FILE [ARGS]` command (register it under any name with `vfs_register_app()`): the task is
named after the file. It is also the interpreter of vfs (`vfs_interpreter_set()`), which calls it
with `{"exec", path, name}`. Typed in a shell (also netsh) it runs in the foreground: the script's
output comes on the session and the prompt after the script's end; Ctrl-C (and the session's end)
stops it. `as FILE &` (the shell's `&`: any command ending in ` &`) runs it in the background, as a
server is started. From an rc file or a script nothing waits: `as /cfg/carrier` in /boot/rc2 is a
background task as before. `as` with no file prints its usage.

### Sizes

The sizes are LETS's defaults in `argscript.h`; a project that needs others defines them before
the header is included. `ARGSCRIPT_VARS=0` builds the variables out.

| Define | Default | Meaning |
|---|---|---|
| `ARGSCRIPT_VARS` | 8 | most variables per script |
| `ARGSCRIPT_NAME_SIZE` | 8 | variable name length, with the `'\0'` |
| `ARGSCRIPT_TEXT_SIZE` | 24 | variable text length, with the `'\0'` |
| `ARGSCRIPT_DEPTH` | 6 | deepest nesting of blocks |
| `ARGSCRIPT_LINE_SIZE` | 96 | longest line after substitution, with the `'\0'` (at most 256) |

The rest is fixed: 16 words a line, 9 arguments, 8 jump cache entries, 160-byte messages, about
4 ms of lines per task call.

### Footprint

PIC24 (XC16 v2.10, -O1):

| Item | Size |
|---|---|
| Code and constants | 12.6 KB (`argscript.o`: 11.8 KB before `recv` on any node and `sum8` / `xor8` / `msg`, 2026-12-02, +0.8 KB); about 1.5 KB more linked with its C library parts |
| Static RAM | 318 B (three line buffers and the words of a line, shared by all scripts) |
| Heap, per script | 102 B, + the file's path and the arguments ($0..$9); + 32 B per variable once it exists |
| Heap, per server | + 160 B and the port's path while it holds a port (or packs an answer, or reads a node) |

The PIC24FJ64GP202 reference build (LETS's 64 KB floor: kernel, vfs, shell, commands) leaves
about 5 KB of program memory; ArgScript does not fit in it (nor did its smaller first version at
6.3 KB). A board of that size runs its startup as shell commands.

---

## More examples

### Monitor a value

```text
while 1
    get v pot
    set pc $v * 30.3                # 0..3.3 V to 0..100 %
    if $pc > 80
        put led 1
    else
        put led 0
    end
    write lcd $pc\n
    wait 200
end
```

### Wait for a condition, with a timeout

```text
set t 0
while $t < 50                   # 50 x 100 ms = 5 s
    read s status
    if $s == ready
        break
    end
    wait 100
    set t $t + 1
end
if $t >= 50
    echo timeout
    exit
end
echo ready after $t
```

### A command with arguments

The file `args`:

```text
echo $0 $# [$1] [$2] [$3]
if $2 == "b c"
  echo one word
end
```

`as args a b c` prints `args 3 [a] [b] [c]`. Started from C with
`argscript_run("cmd", "args", 2, (char *[]){"a", "b c"})` it prints `cmd 2 [a] [b c] []` and
`one word`: an argument is one word, whatever it holds.

---

## Limits and pitfalls

- **One operation per `set`**, and math only with exactly three words: `set x $a+1` is text.
- **Whole numbers are int32**: `7 / 2` is `3`, and `2147483647 + 1` wraps to `-2147483648`.
  Write a point (`7 / 2.0`) for a float.
- **Operators are written, not expanded**: `if 1 $op 1` is `bad argument`.
- **Variable names** are at most 7 characters, start with a letter or `_`; at most 8 variables
  per script, each up to 23 characters.
- **Lines hold 95 characters** (indentation included): a longer line stops the script with
  `line too long` when it runs, unless only blanks or a comment are past the 95th; a line that grows
  longer through substitution is an error too.
- **`as` runs files** (anything `lseek()` can size) under 64 KB. Restart a script after editing
  its file.
- **Labels are found from the file's start** the first time: keep long comments at the end of a
  script, the labels used often near its top.
- **`goto` closes every open block.** Do not jump into a loop, an `if` or a `case`.
- **`wait` takes whole milliseconds.** `wait 1.5` waits 1 ms.
- **Scripts from `argscript_start()` use the source in place.** Do not pass a buffer on the stack.
- **Output goes to stdout.** `echo` and commands print where the shell prints (`std ...`); use
  `write NODE` or `send` to reach a device or a client.

---

## Testing

```sh
make test                          # every LETS host test, ArgScript included
make build/as_test && ./build/as_test
make as-rfs RFS=../router-fs       # the port on router-fs's LETS driver and a real drn router
```

The host test runs the interpreter on fake nodes, a fake message port (payloads arriving at given
times from given senders), a fake tty (loopback, or a device's scripted replies in pieces), a fake
SPI node, a fake clock and a fake scheduler; `tests/test_pin.c` runs `send` / `recv` / `take` on
the real kernel (the SPI node with a pin as its chip select, a stream node that `poll()` wakes); it covers every statement, the
fixed bugs, the time budget, the jump cache and every example of this page. `as-rfs` runs a
server script against the real router files (IDENTIFY byte-exact, two senders, a short request,
an answer over 160 bytes, the port let go at the script's end). When you change the interpreter,
add a case that shows the new behavior.

---

## Quick reference

```text
# comment, also after a blank       :label
set x 5        set x $a * 2         + - * / % & |   (three words; whole numbers: int32)
set s any text                      "quoted" only for "" or blanks; $x is always one word
if A OP B ... else if C ... else ... end           OP: == != < > <= >=
A in LO..HI    T1 and T2 or T3      left to right
case $v / of 1 0x02 / else / end
while COND ... end   repeat N ... end   break   goto label   wait MS
read VAR NODE   write NODE TEXT\n   get VAR NODE   put NODE VALUE
recv PORT [MS]  recv NODE [MS [N]]  take VAR u8|i8|u16|i16|u32|i32|f32|str8|word|text [@N]
pack ITEM...    send NODE ITEM...   ITEM: 0x80  u16:256  i8:-1  f32:1.5  str8:text
                                    sum8[:N]  xor8[:N]  msg[:N]
run TASK label  exit                kill NAME (shell)
$name $0..$9 $# $?                  any other line: a shell command, $? = its result
```
