/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * as_test's prelude (-include): the PC's headers first, then the calls argscript.c makes renamed
 * to the test's fakes (t_open, t_poll, ...), as port/host/prelude.h does for the kernel. lets/include's
 * wrappers then add nothing (PORT_HOST_PRELUDE_H): struct pollfd is the PC's.
 */
#ifndef AS_TEST_PRELUDE_H
#define AS_TEST_PRELUDE_H

#define PORT_HOST_PRELUDE_H 1

#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define open   t_open
#define read   t_read
#define write  t_write
#define close  t_close
#define system t_system
#define lseek  t_lseek
#define malloc t_malloc
#define free   t_free
#define printf t_printf
#define getcwd t_getcwd
#define poll   t_poll
#define ioctl  t_ioctl

int t_open(const char *path, int flags, ...);
ssize_t t_read(int fd, void *buf, size_t len);
ssize_t t_write(int fd, const void *buf, size_t len);
int t_close(int fd);
off_t t_lseek(int fd, off_t offset, int whence);
int t_system(const char *cmd);
void *t_malloc(size_t size);
void t_free(void *p);
int t_printf(const char *format, ...);
char *t_getcwd(char *buf, size_t size);
int t_poll(struct pollfd *fds, nfds_t n, int timeout);
int t_ioctl(int fd, unsigned long request, ...);
#define LETS_IOC_TASK 0x4C02u

#endif
