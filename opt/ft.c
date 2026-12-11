/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * ft: the file transfer server (DRN port 224, the spec's docs/v2/ft.md) on one node.
 *
 *   ft [-f FREEDIR] NODE
 *
 *   ft -f /user /dev/ttyS2         a tty: byte8 with CRC16, one message per packet, the peer is
 *                                  the line
 *   ft -f /user /drnp/224          a DRN app port (N with its .N): one payload per message, the
 *                                  peer is the sender path read from .N, answers go AUTO to it
 *
 * NODE is a DRN app port when its companion .N exists, or when NODE is not a device (then .N is
 * made, as netsh does: N becomes an app port). A device (a tty) is read with byte8.
 *
 * The protocol is lib/ft (ft_request()); this file is only glue: the transports, the file
 * operations on the POSIX calls, the clock, the nonce's noise, and the password, which is the
 * shell's (shell_password_mac(): build the shell with -DSHELL_PASSWORD_HMAC=1 and add
 * lib/sha256.c, lib/ft.c, lib/byte8.c to the project).
 *
 * Writes: each WRITE opens the temporary file, writes at its end and closes it, so what was
 * answered is in the file system after a reset (tfs commits the size at close) and the transfer
 * resumes there. CLOSE renames the temporary file over the target (tfs_rename(): one step).
 * A device node (stat: a character or block device, e.g. the firmware update's /dev/fw) is
 * written in place instead: opened once at OPEN, each WRITE the next bytes, closed at CLOSE
 * (docs/fwup.md: from offset 0, no temporary file, no rename, no resume).
 *
 * The board registers it: LETS_COMMAND(ft_main) ... vfs_register_app("ft", LETS_COMMAND_OF(ft_main)).
 * RAM: about 560 B of heap on a DRN port, 830 B on a tty (byte8's buffer), while it runs.
 */
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <lets-app.h>

#include "../bin/shell.h"
#include "../kernel/task.h"
#include "../lib/byte8.h"
#include "../lib/ft.h"

#ifdef __XC16__
#include "../port/pic24/uuid.h"
#endif

#ifndef FT_BATCH
#define FT_BATCH 4 /* messages answered in one task call */
#endif

typedef struct {
	ft_t ft;
	int fd;				  /* the node: tty or N */
	int dot;			  /* .N, -1 on a tty */
	byte8_t *link;			  /* byte8 state, on a tty */
	int dev;			  /* the device being written in place, -1 none */
	char free_dir[FT_PATH_MAX];	  /* -f, normalized */
	char peer[FT_PEER_MAX];		  /* the sender of the message being answered */
	uint8_t req[FT_MSG_MAX];
	uint8_t ans[FT_MSG_MAX];
} ftd_t;

static uint32_t ftd_ms(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint32_t)t.tv_sec * 1000u + (uint32_t)(t.tv_nsec / 1000000L);
}

/* ---------------------------- file operations ---------------------------- */

static int ftd_stat(void *ctx, const char *path, uint8_t *kind, uint32_t *size)
{
	struct stat st;

	(void)ctx;

	if (stat(path, &st) < 0) {
		return -1;
	}

	*kind = S_ISDIR(st.st_mode) ? FT_KIND_DIR : S_ISREG(st.st_mode) ? FT_KIND_FILE : FT_KIND_NONE;
	*size = S_ISREG(st.st_mode) ? (uint32_t)st.st_size : 0u;

	return 0;
}

static int ftd_entry(void *ctx, const char *dir, uint16_t index, uint8_t *kind, uint32_t *size,
		     char *name, unsigned int max)
{
	DIR *d = opendir(dir);
	struct dirent *e = NULL;

	if (d == NULL) {
		return -1;
	}

	for (uint32_t i = 0; i <= index && (e = readdir(d)) != NULL; i++) {
	}

	int len = -1;

	if (e != NULL) {
		char full[FT_PATH_MAX + LETS_NAME_MAX];
		size_t n = strlen(e->d_name);

		len = (int)n;
		memcpy(name, e->d_name, (n < max) ? n : max);
		*kind = (e->d_type == DT_DIR) ? FT_KIND_DIR : (e->d_type == DT_REG) ? FT_KIND_FILE
										     : FT_KIND_NONE;
		*size = 0;

		/* a file's size: stat() it */
		snprintf(full, sizeof(full), "%s/%s", (strcmp(dir, "/") == 0) ? "" : dir, e->d_name);
		if (*kind == FT_KIND_FILE) {
			uint8_t k;

			ftd_stat(ctx, full, &k, size);
		}
	}

	closedir(d);

	return len;
}

static int ftd_read(void *ctx, const char *path, uint32_t offset, void *buf, unsigned int n)
{
	int fd;
	int got = 0;

	(void)ctx;

	/* CLOSE reads the whole temporary file back for its CRC in ONE call: 121 KB on a DiRo6's
	   SST25 took longer than its watchdog's 2 s ("hang: ft", 2026-12-11). Each piece says the
	   call is busy, not hung (LETS_WDT_BUSY_MS still bounds the whole call) */
	task_busy();
	fd = open(path, O_RDONLY, 0);

	if (fd < 0) {
		return -1;
	}

	if (lseek(fd, (off_t)offset, SEEK_SET) != (off_t)offset) {
		close(fd);
		return -1;
	}

	while ((unsigned int)got < n) {
		int r = read(fd, (uint8_t *)buf + got, n - (unsigned int)got);

		if (r <= 0) {
			break;
		}

		got += r;
	}

	close(fd);

	return got;
}

static int ftd_write(void *ctx, const char *path, uint32_t offset, const void *buf, unsigned int n)
{
	int fd = open(path, O_WRONLY | O_CREAT, 0);
	int r = 0;

	(void)ctx;

	if (fd < 0) {
		return -1;
	}

	if (lseek(fd, (off_t)offset, SEEK_SET) != (off_t)offset) {
		r = -1;
	} else if (n > 0) {
		r = write(fd, (void *)buf, n);
	}

	/* close() commits what was written (tfs: the size in the directory) */
	if (close(fd) < 0) {
		r = -1;
	}

	return r;
}

static int ftd_remove(void *ctx, const char *path)
{
	(void)ctx;
	return remove(path);
}

static int ftd_rename(void *ctx, const char *from, const char *to)
{
	(void)ctx;
	return rename(from, to);
}

/* a device node is written in place (docs/fwup.md "/dev/fw and a file transfer") */
static int ftd_dev_open(void *ctx, const char *path)
{
	ftd_t *s = ctx;
	struct stat st;

	if (stat(path, &st) < 0 || !(S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode))) {
		return 0;
	}

	if (s->dev >= 0) {
		close(s->dev);
	}

	s->dev = open(path, O_WRONLY, 0);

	return (s->dev >= 0) ? 1 : -1;
}

static int ftd_dev_write(void *ctx, const void *buf, unsigned int n)
{
	ftd_t *s = ctx;

	return (s->dev >= 0) ? write(s->dev, (void *)buf, n) : -1;
}

static int ftd_dev_close(void *ctx)
{
	ftd_t *s = ctx;
	int r = (s->dev >= 0) ? close(s->dev) : -1;

	s->dev = -1;

	return r;
}

static int ftd_mac(void *ctx, const uint8_t *msg, unsigned int n, uint8_t *mac)
{
	(void)ctx;
	return shell_password_mac(msg, n, mac);
}

/* the chip's id, both clocks to the ns (timer bits), where the stack is */
static void ftd_noise(void *ctx, uint8_t *buf, unsigned int n)
{
	struct timespec m, r;
	uint32_t v[4];

	clock_gettime(CLOCK_MONOTONIC, &m);
	clock_gettime(CLOCK_REALTIME, &r);
	v[0] = (uint32_t)m.tv_nsec ^ ((uint32_t)m.tv_sec << 20);
	v[1] = (uint32_t)r.tv_nsec ^ (uint32_t)r.tv_sec;
	v[2] = (uint32_t)(uintptr_t)&m ^ (uint32_t)(uintptr_t)ctx;
#ifdef __XC16__
	v[3] = get_unique_id();
#else
	v[3] = 0;
#endif
	memset(buf, 0, n);
	memcpy(buf, v, (n < sizeof(v)) ? n : sizeof(v));
}

static const ft_ops_t ftd_ops = {
	.stat = ftd_stat,
	.entry = ftd_entry,
	.read = ftd_read,
	.write = ftd_write,
	.remove = ftd_remove,
	.rename = ftd_rename,
	.mac = ftd_mac,
	.noise = ftd_noise,
	.name_max = LETS_NAME_MAX - 1u,
	.dev_open = ftd_dev_open,
	.dev_write = ftd_dev_write,
	.dev_close = ftd_dev_close,
};

/* ------------------------------- the task ------------------------------- */

/* one message in, its answer out: 1 a message was there, 0 none */
static int ftd_one(ftd_t *s)
{
	int n;

	if (s->link != NULL) {
		n = byte8_read(s->fd, s->req, sizeof(s->req), s->link);
		s->peer[0] = '\0';
		if (n == BYTE8_ERROR_CRC16) {
			return 1; /* a damaged packet: the client asks again */
		}
	} else {
		n = read(s->fd, s->req, sizeof(s->req)); /* 0: nothing (LETS router-fs) */
		if (n > 0) {
			/* the sender (.N: path text); a path too long to keep is not answered */
			lseek(s->dot, 0, SEEK_SET); /* .N is read at 0 (router-fs: else its end; a node without seek: no matter) */
			int k = read(s->dot, s->peer, sizeof(s->peer) - 1u);

			if (k < 0) {
				return 1;
			}

			s->peer[k] = '\0';
		}
	}

	if (n <= 0) {
		return 0;
	}

	int a = ft_request(&s->ft, s->peer, ftd_ms(), s->req, (unsigned int)n, s->ans);

	if (a > 0) {
		/* a full way returns 0: the answer is dropped, the client asks again (never a loop) */
		if (s->link != NULL) {
			byte8_write(s->fd, s->ans, (unsigned int)a, s->link);
		} else {
			write(s->fd, s->ans, (unsigned int)a);
		}
	}

	return 1;
}

static int ftd_step(void *ctx)
{
	ftd_t *s = ctx;
	struct pollfd p = {s->fd, POLLIN, 0};

	for (int i = 0; i < FT_BATCH; i++) {
		if (!ftd_one(s)) {
			return poll(&p, 1, 1000) ? 0 : 1000;
		}
	}

	return 0;
}

static int ftd_usage(void)
{
	printf("usage: ft [-f FREEDIR] NODE\n");
	return -1;
}

int ft_main(int argc, char *argv[])
{
	const char *free_dir = "", *node;
	char dot[FT_PATH_MAX + 1];
	struct stat st;

	if (argc == 4 && strcmp(argv[1], "-f") == 0) {
		free_dir = argv[2];
	} else if (argc != 2) {
		return ftd_usage();
	}

	node = argv[argc - 1];

	/* the companion: DIR/.BASE */
	const char *base = strrchr(node, '/');
	size_t dir = (base != NULL) ? (size_t)(base - node) + 1u : 0u;

	if (strlen(node) + 2u > sizeof(dot)) {
		return ftd_usage();
	}

	memcpy(dot, node, dir);
	dot[dir] = '.';
	strcpy(dot + dir + 1, node + dir);

	ftd_t *s = malloc(sizeof(*s));

	if (s == NULL) {
		printf("out of memory\n");
		return -1;
	}

	memset(s, 0, sizeof(*s));
	s->dot = -1;
	s->fd = -1;
	s->dev = -1;

	if (free_dir[0] != '\0' && ft_path(free_dir, (unsigned int)strlen(free_dir), s->free_dir) < 0) {
		free(s);
		return ftd_usage();
	}

	/* a free directory that is not there (tfs is flat: no /cfg/user inside /cfg) is said at once,
	   not found out by a client's 2 (not found); ft still starts, with LOGIN only */
	if (s->free_dir[0] != '\0' && !(stat(s->free_dir, &st) == 0 && S_ISDIR(st.st_mode))) {
		printf("ft: free directory %s is not a directory: every file needs LOGIN\n", s->free_dir);
	}

	/* a DRN app port: .N there, or NODE not a device (then .N makes it one) */
	int made = 0;

	s->dot = open(dot, O_RDWR, 0);

	if (s->dot < 0 && !(stat(node, &st) == 0 && (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode)))) {
		s->dot = open(dot, O_RDWR | O_CREAT, 0);
		made = (s->dot >= 0);
		if (s->dot < 0) {
			printf("ft: cannot open %s\n", dot);
			free(s);
			return -1;
		}
	}

	if (s->dot < 0) {
		s->link = malloc(sizeof(*s->link));
		if (s->link != NULL) {
			memset(s->link, 0, sizeof(*s->link));
			s->link->mode = BYTE8_CRC16_MODE;
		}
	}

	s->fd = open(node, O_RDWR, 0);
	ft_init(&s->ft, &ftd_ops, s, s->free_dir);

	int pid = (s->fd < 0 || (s->dot < 0 && s->link == NULL)) ? -1 : lets_spawn("ft", ftd_step, s);

	if (pid < 0) {
		if (s->fd >= 0) {
			close(s->fd);
		}
		if (s->dot >= 0) {
			close(s->dot);
		}
		if (made) {
			remove(dot); /* the app slot back */
		}
		if (s->link != NULL) {
			free(s->link);
		}
		free(s);
		printf("ft: cannot start on %s\n", node);
		return -1;
	}

	/* the port (or tty) and the memory are the task's (s by lets_spawn()): `kill ft` closes and
	   frees them, a new ft gets the port */
	ioctl(s->fd, LETS_IOC_GIVE, pid);
	if (s->dot >= 0) {
		ioctl(s->dot, LETS_IOC_GIVE, pid);
	}
	lets_give(s->link, pid);

	return 0;
}
