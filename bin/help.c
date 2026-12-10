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
 * The short parts are a table in flash (no RAM): vfs_help[], made from the cards by
 * tools/helpgen.py in the board's build. A board without one has the empty table below (weak).
 */

#include "../vfs/vfs.h"

#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifndef VFS_HELP_FILE
#define VFS_HELP_FILE "/user/help.txt" /* the whole cards, one file: each after a line "\fNAME" */
#endif

const vfs_help_t vfs_help[] __attribute__((weak)) = {{"", ""}};
const unsigned int vfs_help_count __attribute__((weak)) = 0;

static const vfs_help_t *help_find(const char *name)
{
	const char *slash = strrchr(name, '/');

	if (slash != NULL) {
		name = slash + 1; /* /opt/nn: nn */
	}

	for (unsigned int i = 0; i < vfs_help_count; i++) {
		if (strcmp(vfs_help[i].name, name) == 0) {
			return &vfs_help[i];
		}
	}

	return NULL;
}

/* NAME -h (vfs/posix.c): 1 printed, 0 no help for NAME (the command runs as it did) */
int vfs_help_short(const char *name)
{
	const vfs_help_t *h = help_find(name);

	if (h == NULL) {
		return 0;
	}

	printf("%s", h->text);

	return 1;
}

/*
 * The whole card from VFS_HELP_FILE (tools/helpgen.py --cards; a flat file system as the DiRo6's
 * /user takes one file, not a directory): the lines after "\fNAME" up to the next "\f" line.
 * 0, or -1 when the board has no such file or no card NAME in it.
 */
static int help_card(const char *name)
{
	char in[32];
	char out[32];
	char head[VFS_NODE_NAME_MAX + 2];
	unsigned int hn = 0, on = 0;
	int fd, n;
	int state = 0; /* 0 a line's start, 1 in a line, 2 in a "\f" line */
	int found = 0;

	fd = open(VFS_HELP_FILE, O_RDONLY, 0);

	if (fd < 0) {
		return -1;
	}

	while (found < 2 && (n = read(fd, in, sizeof(in))) > 0) {
		for (int i = 0; i < n && found < 2; i++) {
			char c = in[i];

			if (state == 0 && c == '\f') {
				if (found) {
					found = 2; /* the next card: done */
					break;
				}

				state = 2;
				hn = 0;
				continue;
			}

			if (state == 2) {
				if (c == '\n') {
					head[hn < sizeof(head) ? hn : sizeof(head) - 1] = '\0';
					found = (hn < sizeof(head) && strcmp(head, name) == 0);
					state = 0;
				} else if (hn < sizeof(head)) {
					head[hn++] = c;
				}

				continue;
			}

			state = (c == '\n') ? 0 : 1;

			if (found) {
				out[on++] = c;

				if (on == sizeof(out)) {
					printf("%.*s", (int)on, out);
					on = 0;
				}
			}
		}
	}

	if (on > 0) {
		printf("%.*s", (int)on, out);
	}

	close(fd);

	return found ? 0 : -1;
}

int bin_help(void *args, int argc, char *argv[])
{
	(void)args;

	if (argc == 1) {
		for (unsigned int i = 0; i < vfs_help_count; i++) {
			const char *t = vfs_help[i].text;
			const char *end = strchr(t, '\n');

			printf("%.*s\n", (int)(end ? end - t : (int)strlen(t)), t);
		}

		printf("help NAME: NAME's whole card; NAME -h: its usage. A name in /dev (a pin, a val) "
		       "is a command too: help pin-node, help val-node\n");

		return 0;
	}

	const char *name = argv[1];
	const char *slash = strrchr(name, '/');

	if (slash != NULL) {
		name = slash + 1;
	}

	if (help_card(name) == 0 || vfs_help_short(name)) {
		return 0;
	}

	printf("help: no help for %s (help: the list)\n", argv[1]);

	return -1;
}
