/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * help: every command's help, for a person and for an agent (docs/help-cards.md).
 *
 *   help            one line per command (each card's first line), then how to read more
 *   help NAME       the whole card, from /user/help.txt (VFS_HELP_FILE) when the board has it,
 *                   else the short part compiled in
 *   NAME -h         the short part (system(), vfs/posix.c: any command, one argument "-h")
 *
 * The short parts are a table in flash (no RAM), vfs_help_table(), made from the cards by
 * tools/helpgen.py in the board's build. A board without one (the weak one below: none) takes
 * everything from /user/help.txt: `help` lists its cards' first lines, `NAME -h` prints a card's
 * short part from it (the DiRo6: its flash is nearly full, its /user large).
 */

#include "../vfs/vfs.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef VFS_HELP_FILE
#define VFS_HELP_FILE "/user/help.txt" /* the whole cards, one file: each after a line "\fNAME" */
#endif

/* the board's table (tools/helpgen.py writes a strong one); a function, not weak data: XC16 folds a
   weak const's own initializer (a count of 0) into this file and never reads the board's table */
__attribute__((weak)) const vfs_help_t *vfs_help_table(unsigned int *count)
{
	*count = 0;
	return NULL;
}

static const char *help_base(const char *name)
{
	const char *slash = strrchr(name, '/');

	return (slash != NULL) ? slash + 1 : name; /* /opt/nn: nn */
}

static const vfs_help_t *help_find(const char *name)
{
	unsigned int count;
	const vfs_help_t *help = vfs_help_table(&count);

	name = help_base(name);

	for (unsigned int i = 0; i < count; i++) {
		if (strcmp(help[i].name, name) == 0) {
			return &help[i];
		}
	}

	return NULL;
}

/*
 * The cards from VFS_HELP_FILE (tools/helpgen.py --cards; one file, as a flat file system like the
 * DiRo6's /user has no directories): each card is the lines after a line "\fNAME".
 *   HELP_WHOLE  NAME's card            HELP_SHORT  NAME's card up to its first empty line
 *   HELP_LIST   every card's first line (name NULL): `help` on a board without a table in flash
 * 0, or -1 when the board has no such file or no card NAME in it.
 */
enum { HELP_WHOLE, HELP_SHORT, HELP_LIST };

static int help_scan(const char *name, int mode)
{
	char in[32];
	char out[32];
	char head[VFS_NODE_NAME_MAX + 2];
	unsigned int hn = 0, on = 0;
	int fd, n;
	int state = 0; /* 0 a line's start, 1 in a line, 2 in a "\f" line */
	int printing = 0, done = 0, any = 0;

	fd = open(VFS_HELP_FILE, O_RDONLY, 0);

	if (fd < 0) {
		return -1;
	}

	while (!done && (n = read(fd, in, sizeof(in))) > 0) {
		for (int i = 0; i < n && !done; i++) {
			char c = in[i];

			if (state == 0 && c == '\f') {
				if (printing && mode != HELP_LIST) {
					done = 1; /* the next card */
					break;
				}

				printing = 0;
				state = 2;
				hn = 0;
				continue;
			}

			if (state == 2) {
				if (c == '\n') {
					head[hn < sizeof(head) ? hn : sizeof(head) - 1] = '\0';
					printing = (mode == HELP_LIST) ||
						   (hn < sizeof(head) && strcmp(head, name) == 0);
					any |= printing;
					state = 0;
				} else if (hn < sizeof(head)) {
					head[hn++] = c;
				}

				continue;
			}

			if (printing && mode == HELP_SHORT && state == 0 && c == '\n') {
				done = 1; /* the empty line after the short part */
				break;
			}

			state = (c == '\n') ? 0 : 1;

			if (printing) {
				out[on++] = c;

				if (on == sizeof(out)) {
					printf("%.*s", (int)on, out);
					on = 0;
				}

				if (mode == HELP_LIST && c == '\n') {
					printing = 0; /* the first line only */
				}
			}
		}
	}

	if (on > 0) {
		printf("%.*s", (int)on, out);
	}

	close(fd);

	return any ? 0 : -1;
}

/* NAME -h (vfs/posix.c): 1 printed (the table's short part, else the file's), 0 no help for NAME
   (the command runs as it did) */
int vfs_help_short(const char *name)
{
	const vfs_help_t *h = help_find(name);

	if (h != NULL) {
		printf("%s", h->text);
		return 1;
	}

	return help_scan(help_base(name), HELP_SHORT) == 0;
}

int bin_help(void *args, int argc, char *argv[])
{
	(void)args;

	if (argc == 1) {
		unsigned int count;
		const vfs_help_t *help = vfs_help_table(&count);

		for (unsigned int i = 0; i < count; i++) {
			const char *t = help[i].text;
			const char *end = strchr(t, '\n');

			printf("%.*s\n", (int)(end ? end - t : (int)strlen(t)), t);
		}

		if (count == 0 && help_scan(NULL, HELP_LIST) < 0) {
			printf("help: no " VFS_HELP_FILE " on this board (dcp it: make help-file)\n");
		}

		printf("help NAME: NAME's whole card; NAME -h: its usage. A name in /dev (a pin, a val) "
		       "is a command too: help pin-node, help val-node\n");

		return 0;
	}

	if (help_scan(help_base(argv[1]), HELP_WHOLE) == 0 || vfs_help_short(argv[1])) {
		return 0;
	}

	printf("help: no help for %s (help: the list)\n", argv[1]);

	return -1;
}
