#!/usr/bin/env python3
"""helpgen.py OUT.c CARD.txt...: the commands' short helps as a table in flash (bin/help.c).

Each CARD is help/NAME.txt (docs/help-cards.md): its short part, from the top to the first empty
line, goes into vfs_help[] for `NAME -h` and `help`. Refuses a card that breaks the format: the
first line "NAME - ...", a "usage:" line, a "result:" line, at most 6 lines and 320 bytes.
Prints the table's size. A later card of the same NAME replaces an earlier one (a board's own
`update` over LETS's).
"""
import os
import sys

MAX_LINES, MAX_BYTES = 6, 320


def short_part(path):
    name = os.path.basename(path)[:-4]
    with open(path, encoding="ascii") as f:
        text = f.read()
    short = text.split("\n\n", 1)[0].rstrip("\n") + "\n"
    lines = short.splitlines()
    err = []
    if not lines[0].startswith(name + " - "):
        err.append('first line must be "%s - ..."' % name)
    if not any(l.startswith("usage:") for l in lines):
        err.append('no "usage:" line')
    if not any(l.startswith("result:") for l in lines):
        err.append('no "result:" line')
    if len(lines) > MAX_LINES or len(short) > MAX_BYTES:
        err.append("%d lines, %d bytes (at most %d, %d)" % (len(lines), len(short), MAX_LINES, MAX_BYTES))
    if err:
        sys.exit("helpgen: %s: %s" % (path, "; ".join(err)))
    return name, short


def c_string(s):
    out = '"'
    for ch in s:
        if ch == "\n":
            out += '\\n"\n\t "'
        elif ch in '"\\':
            out += "\\" + ch
        else:
            out += ch
    return out.rstrip('\n\t "') + '"' if out.endswith('"\n\t "') else out + '"'


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    cards = {}
    for p in sys.argv[2:]:
        name, short = short_part(p)
        cards[name] = short
    out = ["/* made by lets/tools/helpgen.py from the help cards: do not edit */",
           '#include "vfs/vfs.h"', "", "const vfs_help_t vfs_help[] = {"]
    for name in sorted(cards):
        out.append('\t{"%s",\n\t %s},' % (name, c_string(cards[name])))
    out += ["};", "const unsigned int vfs_help_count = %d;" % len(cards), ""]
    with open(sys.argv[1], "w") as f:
        f.write("\n".join(out))
    size = sum(len(n) + 1 + len(t) + 1 for n, t in cards.items())
    print("help: %d commands, %d bytes of text" % (len(cards), size))


if __name__ == "__main__":
    main()
