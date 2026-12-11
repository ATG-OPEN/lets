/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* `rc FILE` (rc.h): a file's lines through system(). Was drn-boards pic24m-universal main.c's. */
#include "rc.h"

#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int rc_command(void *args, int argc, char *argv[])
{
	char *line; /* from the heap while rc runs, not static RAM for good; not on the stack:
		       system() runs with this frame on it */
	char path[32];
	int fd, k = 0, r, n = 0, at = 1;
	bool cut = false; /* the line is longer than line[]: refused, not run cut */
	char c;

	(void)args;
	if (argc != 2) {
		printf("usage: rc FILE\n");
		return -1;
	}
	strncpy(path, argv[1], sizeof(path) - 1); /* argv lives in system()'s buffer */
	path[sizeof(path) - 1] = 0;
	fd = open(path, O_RDONLY, 0);
	if (fd < 0) {
		printf("rc: no %s\n", path);
		return -1;
	}
	line = malloc(RC_LINE_MAX);
	if (line == NULL) {
		close(fd);
		printf("rc: no memory\n");
		return -1;
	}
	while ((r = read(fd, &c, 1)) >= 0) {
		if (r == 1 && c != '\n' && c != '\r') {
			if (k < RC_LINE_MAX - 1)
				line[k++] = c;
			else
				cut = true;
			continue;
		}
		line[k] = 0;
		if (cut && line[0] != '#') {
			printf("rc: %s line %d too long\n", path, at);
		} else if (k > 0 && line[0] != '#') {
			system(line);
			n++;
		}
		at += (c == '\n' && r == 1) ? 1 : 0;
		k = 0;
		cut = false;
		if (r == 0)
			break;
	}
	close(fd);
	free(line);
	return n;
}
