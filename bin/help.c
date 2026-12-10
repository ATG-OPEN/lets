/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * help: every command's help, for a person and for an agent (docs/help-cards.md).
 *
 *   help            one line per command (each card's first line), then how to read more
 *   help NAME       the whole card, /user/help/NAME.txt (VFS_HELP_DIR) when the board has it,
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

#ifndef VFS_HELP_DIR
#define VFS_HELP_DIR "/user/help" /* the whole cards, NAME.txt */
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

/* the whole card from VFS_HELP_DIR: 0, or -1 when the board has no such file */
static int help_card(const char *name)
{
	char path[sizeof(VFS_HELP_DIR) + VFS_NODE_NAME_MAX + 5];
	char buffer[32];
	int fd;
	int n;

	if (strlen(name) > VFS_NODE_NAME_MAX || strchr(name, '/') != NULL) {
		return -1;
	}

	strcpy(path, VFS_HELP_DIR "/");
	strcat(path, name);
	strcat(path, ".txt");
	fd = open(path, O_RDONLY, 0);

	if (fd < 0) {
		return -1;
	}

	while ((n = read(fd, buffer, sizeof(buffer))) > 0) {
		printf("%.*s", n, buffer);
	}

	close(fd);

	return 0;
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
