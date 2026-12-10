# Help cards

Every shell command has one help card: a plain text file `help/NAME.txt` next to its code
(LETS: `lets/help/`; a board's or a program's: its own `help/`). Owner 2026-12-10: the help must be
clear to an agent (a program or a language model that reads it and then uses the command), as
well as to a person.

- The **short part** (from the top to the first empty line) is compiled into the firmware:
  `NAME -h` prints it, `help` lists the first line of every command. At most 6 lines and 320
  bytes (`tools/helpgen.py` refuses more). The table costs ~15 KB of flash (45 commands): the
  GA606 boards have it; the DiRo6 does not (`HELP_TABLE = 0`, its flash would be 98 % full):
  there `help` and `NAME -h` read the cards' file below.
- The **whole cards** are one file: `help NAME` prints NAME's card from `/user/help.txt` when the
  board has it, else the short part. The file holds every card, each after a line `\fNAME` (form
  feed, name): `make help-file` of the board (`tools/helpgen.py --cards`) writes
  `build/help.txt`, `dcp build/help.txt PATH:/user/help.txt` copies it. One file, as the DiRo6's
  /user is a flat file system (no directories, 64 files). The DiRo6 takes it (~115 KB); the GA606
  boards keep only the short part (their /user is 64 KB, nn.bin in it). The repo's cards are also
  what a Mac/Onion-side agent reads.

## The short part

```
NAME - what it does, in one line (at most 72 characters)
usage: NAME [-x] ARG...
       NAME -y FILE              (another form; at most 3 forms)
  -x  what -x does   ARG  what ARG is      (the options that matter, short)
result: what it prints; 0 ok, -1 when ...
```

Lines 1, 2 and the `result:` line are required. Words in CAPITALS are what the caller puts there;
`[...]` optional, `...` repeatable, `A|B` one of. Same words as the code (the real option
letters, the real messages).

## The rest (after the empty line)

Sections in this order, each a word in capitals alone on its line; leave out a section with
nothing to say:

```
DESCRIPTION   what it does and what it changes (files, nodes, tasks, ports); whether it waits
              (a usual command) or starts a task (shown by top, stopped by kill)
OPTIONS       every option and argument, one per line
OUTPUT        the exact output format, line by line, with the meaning of each field
EXAMPLES      "$ " then the command line, then its output exactly as the board prints it
ERRORS        each message it can print, and what it means / what to do
NOTES         limits (sizes, counts), the board families it differs on, safety (switches power)
SEE ALSO      other commands
```

Rules for an agent reader:

- Literal and exact: an agent copies what it reads. Every example must be real (taken from the
  code, a test or the bench), with real values.
- Say what changes state (writes a file, switches a pin, reboots) and what only reads.
- Say the units (V, A, ms, s, bytes) and the ranges.
- No history, no "since 2026-...", no internal names the user cannot type.
- Plain ASCII, lines at most 100 characters.
