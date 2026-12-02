/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* tests/test_ft.c's pipes: the PC's own read / write (built without the LETS prelude). */
#include <fcntl.h>
#include <unistd.h>

int hp_pipe(int fd[2])
{
	if (pipe(fd) < 0) {
		return -1;
	}

	fcntl(fd[0], F_SETFL, O_NONBLOCK);
	fcntl(fd[1], F_SETFL, O_NONBLOCK);

	return 0;
}

int hp_read(int fd, void *buf, unsigned int n)
{
	int r = (int)read(fd, buf, n);

	return r < 0 ? 0 : r;
}

int hp_write(int fd, const void *buf, unsigned int n)
{
	return (int)write(fd, buf, n);
}
