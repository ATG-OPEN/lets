/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * ft into /dev/fw: a firmware image streamed by the file transfer (opt/ft.c, port 224) into the
 * firmware update's device node (opt/fwup.c), on the chip model of tests/test_fwup.c. A device
 * node is written in place (docs/fwup.md): from byte 0, in order, no temporary file, no rename,
 * no resume. Then `update /dev/fw` swaps to it.
 *
 * Cases: OPEN of /dev/fw without LOGIN refused; a stream with a wrong CRC answered 5 at CLOSE;
 * a stream cut short (LOGOUT) leaves no image (`update /dev/fw` refuses); a re-OPEN answers 0
 * done (no resume); a repeated WRITE is only answered again; the whole image: CLOSE 0, the image
 * in the inactive partition, no temporary file anywhere, `update /dev/fw` swaps with /boot and
 * /cfg carried.
 */
#define main fwup_main
#include "test_fwup.c"
#undef main

#include "../lib/ft.h"
#include "../lib/sha256.h"

#include <dirent.h>
#include <lets-app.h>
#include <poll.h>

LETS_COMMAND(ft_main)

/* ---- a fake DRN app port /drn/224 with /drn/.224: one sender, answers kept ---- */

static uint8_t in_b[FT_MSG_MAX], out_b[FT_MSG_MAX];
static unsigned in_len, out_len;
static const char *peer = "1.2.3";

static int port_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (in_len == 0 || n < in_len) {
		return 0;
	}
	memcpy(buf, in_b, in_len);
	n = in_len;
	in_len = 0;
	return (int)n;
}

static int port_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (n == 0 || n > FT_MSG_MAX) {
		return -1;
	}
	memcpy(out_b, buf, n);
	out_len = n;
	return (int)n;
}

static int port_poll(void *args, int events)
{
	(void)args;
	return in_len ? (events & POLLIN) : 0;
}

static int dot_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (n < strlen(peer)) {
		return -1;
	}
	memcpy(buf, peer, strlen(peer));
	return (int)strlen(peer);
}

static int dot_write(void *args, void *buf, unsigned int n)
{
	(void)args, (void)buf;
	return (int)n;
}

static const vfs_handler_t port_h = {.read_handler = port_read, .write_handler = port_write,
				     .poll_handler = port_poll};
static const vfs_handler_t dot_h = {.read_handler = dot_read, .write_handler = dot_write};

/* ---- the client ---- */

static int ft_slot = -1;
static uint8_t req[FT_MSG_MAX];
static unsigned rn;

static void begin(uint8_t type)
{
	rn = 0;
	req[rn++] = type;
}

static void u8(uint8_t v)
{
	req[rn++] = v;
}

static void u32(uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		u8((uint8_t)(v >> (8 * i)));
	}
}

static void str8(const char *s)
{
	u8((uint8_t)strlen(s));
	memcpy(req + rn, s, strlen(s));
	rn += (unsigned)strlen(s);
}

/* one request, its answer's status (-1 none) */
static int rq(void)
{
	task_t *t = &task_table[ft_slot];

	memcpy(in_b, req, rn);
	in_len = rn;
	out_len = 0;
	t->entry(t->arg, 0);
	return (out_len >= 2 && out_b[0] == (req[0] | 0x80u)) ? out_b[1] : -1;
}

static uint32_t at32(unsigned i)
{
	return ((uint32_t)out_b[i] << 24) | ((uint32_t)out_b[i + 1] << 16) | ((uint32_t)out_b[i + 2] << 8) |
	       out_b[i + 3];
}

static int login(const char *word)
{
	uint8_t mac[32];

	begin(FT_CHALLENGE);
	if (rq() != FT_OK || out_len != 18) {
		return -1;
	}
	hmac_sha256(word, strlen(word), out_b + 2, 16, mac);
	begin(FT_LOGIN);
	memcpy(req + 1, mac, 32);
	rn = 33;
	return rq();
}

/* OPEN PATH SIZE CRC: the status; *handle, *done from the answer */
static int ft_open_(const char *path, uint32_t size, uint32_t crc, uint8_t *handle, uint32_t *done)
{
	begin(FT_OPEN);
	str8(path);
	u32(size);
	u32(crc);
	int s = rq();

	*handle = (s == FT_OK && out_len >= 7) ? out_b[2] : 0;
	*done = (s == FT_OK && out_len >= 7) ? at32(3) : 0xFFFFFFFFu;
	return s;
}

static int ft_write_(uint8_t h, uint32_t off, const uint8_t *d, unsigned k)
{
	begin(FT_WRITE);
	u8(h);
	u32(off);
	memcpy(req + rn, d, k);
	rn += k;
	return rq();
}

static int ft_close_(uint8_t h)
{
	begin(FT_CLOSE);
	u8(h);
	return rq();
}

/* streams @n bytes of @b (of the image of @len) in FT_DATA_MAX pieces: the status of the last */
static int stream(uint8_t h, const uint8_t *b, uint32_t n)
{
	int s = FT_OK;

	for (uint32_t at = 0; at < n && s == FT_OK; at += FT_DATA_MAX) {
		unsigned k = (n - at < FT_DATA_MAX) ? (unsigned)(n - at) : FT_DATA_MAX;

		s = ft_write_(h, at, b + at, k);
		if (s == FT_OK && at == 2u * FT_DATA_MAX) {
			s = ft_write_(h, at, b + at, k); /* a repeat (lost answer): only answered again */
			CHECK(s == FT_OK && at32(2) == at + k);
		}
	}
	return s;
}

/* no temporary file of ft (~XXXXXXXX.ft) in @dir */
static bool no_temp(const char *dir)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	bool ok = true;

	while (d != NULL && (e = readdir(d)) != NULL) {
		if (e->d_name[0] == '~') {
			ok = false;
		}
	}
	if (d != NULL) {
		closedir(d);
	}
	return ok;
}

int main(void)
{
	uint8_t h;
	uint32_t done, crc;

	CHECK(ramdisk_init(&disk, disk_mem, sizeof(disk_mem)) == 0);
	img_make(&A, "test A", 1);
	img_make(&B, "test B", 2);
	len_a = img_file(&A, buf_a);
	len_b = img_file(&B, buf_b);
	crc = ft_crc32(0, buf_b, len_b);

	factory(&A);
	boot();
	shell_initialize();
	vfs_bin_initialize();
	CHECK(mkdir("/drn", 0) == 0);
	CHECK(vfs_node_create("/drn/224", false, NULL, &port_h) >= 0);
	CHECK(vfs_node_create("/drn/.224", false, NULL, &dot_h) >= 0);
	CHECK(vfs_register_app("ft", LETS_COMMAND_OF(ft_main)) == 0);
	CHECK(system("passwd pw123") == 0);
	CHECK(system("ft -f /mnt /drn/224") == 0);
	for (int i = 0; i < (int)task_table_max; i++) {
		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, "ft") == 0) {
			ft_slot = i;
		}
	}
	CHECK(ft_slot >= 0);
	if (ft_slot < 0) {
		return 1;
	}

	/* /dev/fw is not in the free directory: LOGIN first */
	CHECK(ft_open_("/dev/fw", len_b, crc, &h, &done) == FT_REFUSED);
	CHECK(login("pw123") == FT_OK);

	/* a wrong CRC: the bytes stay written (a device), CLOSE says 5 and the client streams
	   again; `update /dev/fw` checks the image's own SHA-256 anyway */
	CHECK(ft_open_("/dev/fw", len_b, crc ^ 1u, &h, &done) == FT_OK && h != 0 && done == 0);
	CHECK(stream(h, buf_b, len_b) == FT_OK);
	CHECK(ft_close_(h) == FT_CRC);
	CHECK(no_temp("/dev") && no_temp("/mnt"));

	/* cut short: LOGOUT ends the open write, the device is closed before its end: no image */
	CHECK(ft_open_("/dev/fw", len_b, crc, &h, &done) == FT_OK && done == 0);
	CHECK(stream(h, buf_b, 5000) == FT_OK);
	begin(FT_LOGOUT);
	CHECK(rq() == FT_OK);
	CHECK(update("update /dev/fw") == 0 && act == 0);

	/* busy while open; a new OPEN after a CLOSE starts at 0 again (no resume on a device) */
	CHECK(login("pw123") == FT_OK);
	CHECK(ft_open_("/dev/fw", len_b, crc, &h, &done) == FT_OK && done == 0);
	CHECK(stream(h, buf_b, 3000) == FT_OK);
	uint8_t h2;
	CHECK(ft_open_("/dev/fw", len_b, crc, &h2, &done) == FT_BUSY);
	CHECK(ft_close_(h) == FT_CRC);   /* 3000 of len_b bytes */
	CHECK(ft_open_("/dev/fw", len_b, crc, &h, &done) == FT_OK && done == 0);

	/* the whole image, out of order refused, then in order */
	CHECK(ft_write_(h, 154, buf_b + 154, 154) == FT_BAD_PATH);
	CHECK(stream(h, buf_b, len_b) == FT_OK);
	CHECK(ft_write_(h, len_b, buf_b, 1) == FT_BAD_PATH);   /* past the size */
	CHECK(ft_close_(h) == FT_OK);
	CHECK(no_temp("/dev") && no_temp("/mnt"));
	CHECK(img_in(1, &B) && act == 0);

	/* and the update from it */
	CHECK(update("update /dev/fw") == 2 && act == 1 && img_in(1, &B) && carried(1));
	CHECK(ecc_twice == 0 && active_writes == 0);

	if (failures) {
		printf("test_ft_fw: %d failures\n", failures);
		return 1;
	}
	printf("test_ft_fw: ok (an image of %u bytes through ft into /dev/fw, updated)\n", (unsigned)len_b);
	return 0;
}
