#!/usr/bin/env python3
"""helpgen.py OUT.c CARD.txt...: the commands' short helps as a table in flash (bin/help.c).
helpgen.py --cards OUT.txt CARD.txt...: the whole cards in one file for the board's
/user/help.txt (`help NAME` reads it): each card after a line "\fNAME".
helpgen.py --short OUT.txt CARD.txt...: the same file with only each card's short part (a board
with little room for files: `help`, `NAME -h` and `help NAME` then show the short part).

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
    short_only = sys.argv[1] == "--short"
    whole = sys.argv[1] == "--cards" or short_only
    args = sys.argv[2:] if whole else sys.argv[1:]
    cards, paths = {}, {}
    for p in args[1:]:
        name, short = short_part(p)
        cards[name] = short
        paths[name] = p
    if whole:
        text = ""
        for name in sorted(paths):
            with open(paths[name], encoding="ascii") as f:
                card = cards[name] if short_only else f.read()
            if "\f" in card:
                sys.exit("helpgen: %s: a form feed in the card" % paths[name])
            text += "\f%s\n%s%s" % (name, card, "" if card.endswith("\n") else "\n")
        with open(args[0], "w", encoding="ascii") as f:
            f.write(text)
        print("help: %d cards, %d bytes in %s" % (len(paths), len(text), os.path.basename(args[0])))
        return
    out = ["/* made by lets/tools/helpgen.py from the help cards: do not edit */",
           '#include "vfs/vfs.h"', "", "static const vfs_help_t vfs_help[] = {"]
    for name in sorted(cards):
        out.append('\t{"%s",\n\t %s},' % (name, c_string(cards[name])))
    out += ["};", "", "const vfs_help_t *vfs_help_table(unsigned int *count)", "{",
            "\t*count = %d;" % len(cards), "\treturn vfs_help;", "}", ""]
    with open(args[0], "w") as f:
        f.write("\n".join(out))
    size = sum(len(n) + 1 + len(t) + 1 for n, t in cards.items())
    print("help: %d commands, %d bytes of text" % (len(cards), size))


if __name__ == "__main__":
    main()
