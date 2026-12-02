/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* lib/ft: the whole protocol on an in-memory file system (a fake ft_ops_t). */
#include "../ft.h"
#include "../sha256.h"
#include "test.h"

#include <string.h>

/* ------------------------------ a file system in memory ------------------------------ */

#define FILES 24
#define FSIZE 4096

typedef struct {
	char path[FT_PATH_MAX];
	uint8_t kind;
	uint32_t size;
	uint8_t data[FSIZE];
} file_t;

static file_t files[FILES];
static const char *password = "secret";
static int fail_rename, space = FSIZE, renames;

static file_t *find(const char *path)
{
	for (int i = 0; i < FILES; i++) {
		if (files[i].kind && strcmp(files[i].path, path) == 0) {
			return &files[i];
		}
	}

	return NULL;
}

static file_t *make(const char *path, uint8_t kind)
{
	for (int i = 0; i < FILES; i++) {
		if (!files[i].kind) {
			memset(&files[i], 0, sizeof(files[i]));
			strcpy(files[i].path, path);
			files[i].kind = kind;
			return &files[i];
		}
	}

	return NULL;
}

static void put(const char *path, const char *text)
{
	file_t *f = find(path) ? find(path) : make(path, FT_KIND_FILE);

	f->size = (uint32_t)strlen(text);
	memcpy(f->data, text, f->size);
}

static int m_stat(void *ctx, const char *path, uint8_t *kind, uint32_t *size)
{
	file_t *f = find(path);

	(void)ctx;

	if (strcmp(path, "/") == 0) {
		*kind = FT_KIND_DIR;
		*size = 0;
		return 0;
	}

	if (!f) {
		return -1;
	}

	*kind = f->kind;
	*size = f->size;
	return 0;
}

/* entries of dir in table order */
static int m_entry(void *ctx, const char *dir, uint16_t index, uint8_t *kind, uint32_t *size,
		   char *name, unsigned int max)
{
	size_t n = strlen(dir);

	(void)ctx;

	for (int i = 0; i < FILES; i++) {
		const char *p = files[i].path;

		if (!files[i].kind || strncmp(p, dir, n) != 0 || p[n] != '/' || strchr(p + n + 1, '/')) {
			continue;
		}

		if (index-- == 0) {
			size_t len = strlen(p + n + 1);

			memcpy(name, p + n + 1, len < max ? len : max);
			*kind = files[i].kind;
			*size = files[i].size;
			return (int)len;
		}
	}

	return -1;
}

static int m_read(void *ctx, const char *path, uint32_t offset, void *buf, unsigned int n)
{
	file_t *f = find(path);

	(void)ctx;

	if (!f || f->kind != FT_KIND_FILE) {
		return -1;
	}

	if (offset >= f->size) {
		return 0;
	}

	if (n > f->size - offset) {
		n = f->size - offset;
	}

	memcpy(buf, f->data + offset, n);
	return (int)n;
}

static int m_write(void *ctx, const char *path, uint32_t offset, const void *buf, unsigned int n)
{
	file_t *f = find(path);

	(void)ctx;

	if (!f && !(f = make(path, FT_KIND_FILE))) {
		return -1;
	}

	if (offset != f->size) {
		return -1; /* ft writes at the end only */
	}

	if (offset + n > (uint32_t)space) {
		n = (unsigned int)(space - (int)offset);
	}

	memcpy(f->data + offset, buf, n);
	f->size += n;
	return (int)n;
}

static int m_remove(void *ctx, const char *path)
{
	file_t *f = find(path);

	(void)ctx;

	if (!f) {
		return -1;
	}

	f->kind = 0;
	return 0;
}

static int m_rename(void *ctx, const char *from, const char *to)
{
	file_t *f = find(from), *t = find(to);

	(void)ctx;

	if (!f || fail_rename) {
		return -1;
	}

	if (t) {
		t->kind = 0;
	}

	strcpy(f->path, to);
	renames++;
	return 0;
}

static int m_mac(void *ctx, const uint8_t *msg, unsigned int n, uint8_t *mac)
{
	(void)ctx;

	if (password == NULL) {
		return 1;
	}

	if (msg != NULL) {
		hmac_sha256(password, strlen(password), msg, n, mac);
	}

	return 0;
}

static unsigned int noise_n;

static void m_noise(void *ctx, uint8_t *buf, unsigned int n)
{
	(void)ctx;
	memset(buf, 0, n);
	buf[0] = (uint8_t)noise_n; /* poor noise: the counter must still make every nonce new */
}

static const ft_ops_t ops = {m_stat, m_entry, m_read, m_write, m_remove, m_rename, m_mac, m_noise, 15, NULL, NULL, NULL};

/* ------------------------------ requests ------------------------------ */

static ft_t ft;
static uint32_t now = 1000;
static const char *peer = "1.2.3";
static uint8_t a[FT_MSG_MAX];
static int alen;

static uint8_t *req_p;
static uint8_t req[400];

static void begin(uint8_t type)
{
	req_p = req;
	*req_p++ = type;
}

static void u8(uint8_t v)
{
	*req_p++ = v;
}

static void u16(uint16_t v)
{
	u8((uint8_t)(v >> 8));
	u8((uint8_t)v);
}

static void u32(uint32_t v)
{
	u16((uint16_t)(v >> 16));
	u16((uint16_t)v);
}

static void str8(const char *s)
{
	u8((uint8_t)strlen(s));
	memcpy(req_p, s, strlen(s));
	req_p += strlen(s);
}

static void bytes(const void *b, unsigned int n)
{
	memcpy(req_p, b, n);
	req_p += n;
}

/* sends the request, returns the status byte (the answer in a / alen) */
static int xfer(void)
{
	alen = ft_request(&ft, peer, now, req, (unsigned int)(req_p - req), a);
	CHECK(alen >= 2 && alen <= (int)FT_MSG_MAX);
	return alen >= 2 ? a[1] : -1;
}

static uint32_t at32(int i)
{
	return ((uint32_t)a[i] << 24) | ((uint32_t)a[i + 1] << 16) | ((uint32_t)a[i + 2] << 8) | a[i + 3];
}

static int stat_(const char *path)
{
	begin(FT_STAT);
	str8(path);
	return xfer();
}

static int login(const char *word)
{
	uint8_t mac[32];

	begin(FT_CHALLENGE);
	CHECK(xfer() == FT_OK && alen == 18 && a[0] == 0x8A);
	hmac_sha256(word, strlen(word), a + 2, 16, mac);
	begin(FT_LOGIN);
	bytes(mac, 32);
	return xfer();
}

static int open_(const char *path, uint32_t size, uint32_t crc)
{
	begin(FT_OPEN);
	str8(path);
	u32(size);
	u32(crc);
	return xfer();
}

static int write_(uint8_t h, uint32_t off, const void *d, unsigned int n)
{
	begin(FT_WRITE);
	u8(h);
	u32(off);
	bytes(d, n);
	return xfer();
}

static int close_(uint8_t h)
{
	begin(FT_CLOSE);
	u8(h);
	return xfer();
}

static int delete_(const char *path)
{
	begin(FT_DELETE);
	str8(path);
	return xfer();
}

/* the whole upload of @data to @path: status of CLOSE */
static int upload(const char *path, const void *data, uint32_t n)
{
	uint32_t crc = ft_crc32(0, data, n);

	if (open_(path, n, crc) != FT_OK) {
		return -1;
	}

	uint8_t h = a[2];
	uint32_t off = at32(3);

	while (off < n) {
		unsigned int k = (n - off > FT_DATA_MAX) ? FT_DATA_MAX : n - off;

		if (write_(h, off, (const uint8_t *)data + off, k) != FT_OK) {
			return -2;
		}

		off = at32(2);
	}

	return close_(h);
}

/* ------------------------------ the tests ------------------------------ */

static void reset(void)
{
	memset(files, 0, sizeof(files));
	make("/cfg", FT_KIND_DIR);
	make("/cfg/user", FT_KIND_DIR);
	make("/boot", FT_KIND_DIR);
	put("/boot/rc", "pin led RF1 out\n");
	put("/cfg/user/a.txt", "hello");
	password = "secret";
	fail_rename = 0;
	space = FSIZE;
	peer = "1.2.3";
	ft_init(&ft, &ops, NULL, "/cfg/user");
}

static void test_path(void)
{
	char o[FT_PATH_MAX];

	CHECK(ft_path("/a//b/./c/", 10, o) == 0 && strcmp(o, "/a/b/c") == 0);
	CHECK(ft_path("/", 1, o) == 0 && strcmp(o, "/") == 0);
	CHECK(ft_path("//./", 4, o) == 0 && strcmp(o, "/") == 0);
	CHECK(ft_path("/a/../b", 7, o) < 0);
	CHECK(ft_path("/..", 3, o) < 0);
	CHECK(ft_path("/a/..x", 6, o) == 0 && strcmp(o, "/a/..x") == 0);
	CHECK(ft_path("a/b", 3, o) < 0);
	CHECK(ft_path("", 0, o) < 0);
	CHECK(ft_path("/a\nb", 4, o) < 0);
	CHECK(ft_path("/a\0b", 4, o) < 0);

	char longp[80];

	memset(longp, 'x', sizeof(longp));
	longp[0] = '/';
	CHECK(ft_path(longp, 63, o) == 0 && strlen(o) == 63);
	CHECK(ft_path(longp, 64, o) < 0);

	CHECK(ft_crc32(0, "123456789", 9) == 0xCBF43926u);
	CHECK(ft_crc32(ft_crc32(0, "1234", 4), "56789", 5) == 0xCBF43926u);
	CHECK(ft_temp_path("/cfg/user/x", 5, 7, o) == 0 && strncmp(o, "/cfg/user/~", 11) == 0 &&
	      strlen(o) == 22 && strcmp(o + 19, ".ft") == 0);
	CHECK(ft_temp_path("/x", 5, 7, o) == 0 && strlen(o) == 13);
}

static void test_identify_errors(void)
{
	static const uint8_t id[] = {0x80, 9, 'a', 'm', '.', 'a', 't', 'g', '.', 'f', 't',
				     1, 0, 1, 5, 'F', 'i', 'l', 'e', 's'};

	reset();
	begin(FT_IDENTIFY);
	xfer();
	CHECK(alen == (int)sizeof(id) && memcmp(a, id, sizeof(id)) == 0);

	/* unknown type, too short */
	begin(0x42);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[1] == 0x42 && a[2] == 1);
	begin(0x82);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[1] == 0x82 && a[2] == 1);
	begin(FT_STAT);
	u8(10);
	bytes("/cfg", 4);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[1] == FT_STAT && a[2] == 2);
	begin(FT_READ);
	str8("/cfg/user/a.txt");
	u32(0);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[2] == 2);
	begin(FT_LOGIN);
	bytes("short", 5);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[1] == FT_LOGIN && a[2] == 2);
	begin(FT_WRITE);
	u8(1);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[2] == 2);
	begin(FT_CLOSE);
	xfer();
	CHECK(alen == 3 && a[0] == 0xFF && a[2] == 2);
	CHECK(ft_request(&ft, peer, now, req, 0, a) == 0);

	/* a bad path: 4, a path with '..' too */
	CHECK(stat_("cfg") == FT_BAD_PATH && a[0] == 0x82);
	CHECK(stat_("/cfg/user/../../boot/rc") == FT_BAD_PATH);
	CHECK(stat_("") == FT_BAD_PATH);
}

static void test_login(void)
{
	uint8_t mac[32];

	reset();

	/* outside the free directory: refused before LOGIN, also LIST / READ / STAT (F2) */
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	CHECK(stat_("/cfg") == FT_REFUSED);
	CHECK(stat_("/cfg/username") == FT_REFUSED); /* a prefix only, not under it */
	begin(FT_LIST);
	str8("/boot");
	u16(0);
	CHECK(xfer() == FT_REFUSED);
	begin(FT_READ);
	str8("/boot/rc");
	u32(0);
	u8(10);
	CHECK(xfer() == FT_REFUSED);
	CHECK(open_("/boot/rc", 1, 0) == FT_REFUSED);
	CHECK(delete_("/boot/rc") == FT_REFUSED);

	/* LOGIN without a CHALLENGE */
	begin(FT_LOGIN);
	bytes(mac, 32);
	CHECK(xfer() == FT_REFUSED && a[0] == 0x81 && alen == 2);

	/* a wrong password, then the right one */
	CHECK(login("wrong") == FT_REFUSED);
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	now += FT_LOGIN_DELAY_MS; /* brute pacing: see test_pacing() */
	CHECK(login("secret") == FT_OK);
	CHECK(stat_("/boot/rc") == FT_OK && a[2] == FT_KIND_FILE && at32(3) == 16);

	/* replayed: the same MAC again (its nonce is used) */
	memcpy(mac, req + 1, 32);
	begin(FT_LOGIN);
	bytes(mac, 32);
	CHECK(xfer() == FT_REFUSED);
	CHECK(stat_("/boot/rc") == FT_REFUSED); /* a failed LOGIN logs out */

	/* every nonce differs, even with the same noise and time */
	uint8_t n1[16];

	begin(FT_CHALLENGE);
	xfer();
	memcpy(n1, a + 2, 16);
	begin(FT_CHALLENGE);
	xfer();
	CHECK(memcmp(n1, a + 2, 16) != 0);

	/* an older nonce is no good once a new one is given */
	hmac_sha256("secret", 6, n1, 16, mac);
	begin(FT_LOGIN);
	bytes(mac, 32);
	CHECK(xfer() == FT_REFUSED);

	/* expired: more than 30 s */
	begin(FT_CHALLENGE);
	xfer();
	hmac_sha256("secret", 6, a + 2, 16, mac);
	now += FT_NONCE_MS + 1;
	begin(FT_LOGIN);
	bytes(mac, 32);
	CHECK(xfer() == FT_REFUSED);

	/* just in time */
	begin(FT_CHALLENGE);
	xfer();
	hmac_sha256("secret", 6, a + 2, 16, mac);
	now += FT_NONCE_MS;
	begin(FT_LOGIN);
	bytes(mac, 32);
	CHECK(xfer() == FT_OK);

	/* a nonce given to one peer is not good for another */
	begin(FT_CHALLENGE);
	xfer();
	hmac_sha256("secret", 6, a + 2, 16, mac);
	peer = "1.2.4";
	begin(FT_LOGIN);
	bytes(mac, 32);
	CHECK(xfer() == FT_REFUSED);
	peer = "1.2.3";

	/* LOGOUT */
	CHECK(login("secret") == FT_OK);
	begin(FT_LOGOUT);
	CHECK(xfer() == FT_OK && a[0] == 0x89);
	CHECK(stat_("/boot/rc") == FT_REFUSED);

	/* another peer ends the login */
	CHECK(login("secret") == FT_OK);
	peer = "9.9";
	CHECK(stat_("/cfg/user/a.txt") == FT_OK);
	peer = "1.2.3";
	CHECK(stat_("/boot/rc") == FT_REFUSED);

	/* 10 min idle ends it; a request before keeps it */
	CHECK(login("secret") == FT_OK);
	now += FT_IDLE_MS;
	CHECK(stat_("/boot/rc") == FT_OK);
	now += FT_IDLE_MS + 1;
	CHECK(stat_("/boot/rc") == FT_REFUSED);

	/* the clock wrapping does not matter */
	now = 0xFFFFFFF0u;
	CHECK(login("secret") == FT_OK);
	now += 0x40;
	CHECK(stat_("/boot/rc") == FT_OK);

	/* no password on the node (mac answers 1): never open (owner 2026-12-02); LOGIN answers
	   7 and only the free directory is reached */
	password = NULL;
	begin(FT_LOGOUT);
	xfer();
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	CHECK(login("anything") == FT_IO);
	CHECK(stat_("/boot/rc") == FT_REFUSED && stat_("/cfg/user/a.txt") == FT_OK);
	password = "secret";
	now = 1000;
}

static void test_free_dir(void)
{
	reset();

	CHECK(stat_("/cfg/user/a.txt") == FT_OK && a[0] == 0x82 && alen == 7 && a[2] == FT_KIND_FILE &&
	      at32(3) == 5);
	CHECK(stat_("/cfg/user//./a.txt") == FT_OK);
	CHECK(stat_("/cfg/user") == FT_OK && a[2] == FT_KIND_DIR);
	CHECK(stat_("/cfg/user/none") == FT_NOT_FOUND && a[2] == FT_KIND_NONE && alen == 7);

	/* writes, reads and deletes there without LOGIN */
	CHECK(upload("/cfg/user/b", "bee", 3) == FT_OK);
	CHECK(find("/cfg/user/b") && find("/cfg/user/b")->size == 3);
	CHECK(delete_("/cfg/user/b") == FT_OK && a[0] == 0x88);
	CHECK(delete_("/cfg/user/b") == FT_NOT_FOUND);

	/* but not the free directory itself, and nothing through '..' */
	CHECK(delete_("/cfg/user") == FT_REFUSED);
	CHECK(open_("/cfg/user", 1, 0) == FT_REFUSED);
	CHECK(open_("/cfg/user/../rc", 1, 0) == FT_BAD_PATH);
	CHECK(delete_("/cfg/user/../../boot/rc") == FT_BAD_PATH);
	CHECK(find("/boot/rc") != NULL);

	/* no free directory: everything needs LOGIN */
	ft_init(&ft, &ops, NULL, "");
	CHECK(stat_("/cfg/user/a.txt") == FT_REFUSED);
	ft_init(&ft, &ops, NULL, NULL);
	CHECK(stat_("/cfg/user/a.txt") == FT_REFUSED);

	/* "/" free: everything but the root itself for writing */
	ft_init(&ft, &ops, NULL, "/");
	CHECK(stat_("/boot/rc") == FT_OK);
	CHECK(stat_("/") == FT_OK);
	CHECK(delete_("/") == FT_REFUSED);
}

static void test_list_read(void)
{
	char name[40];

	reset();

	/* enough files for three answers */
	for (int i = 0; i < 14; i++) {
		snprintf(name, sizeof(name), "/cfg/user/file-with-a-long-name-%02d", i);
		put(name, "x");
	}

	int got = 0, answers = 0;
	uint16_t index = 0;

	while (index != 0xFFFF && answers < 10) {
		begin(FT_LIST);
		str8("/cfg/user");
		u16(index);
		CHECK(xfer() == FT_OK && a[0] == 0x83);
		answers++;

		uint16_t next = (uint16_t)((a[2] << 8) | a[3]);
		int n = a[4], o = 5;

		for (int i = 0; i < n; i++) {
			int len = a[o + 5];

			CHECK(a[o] == FT_KIND_FILE);
			CHECK(at32(o + 1) == (memcmp(a + o + 6, "a.txt", 5) == 0 ? 5u : 1u));
			o += 6 + len;
		}

		CHECK(o == alen);
		got += n;
		index = next;
	}

	CHECK(got == 15 && answers == 4);

	/* an index past the end; a file is no directory; a missing one */
	begin(FT_LIST);
	str8("/cfg/user");
	u16(200);
	CHECK(xfer() == FT_OK && a[4] == 0 && a[2] == 0xFF && a[3] == 0xFF);
	begin(FT_LIST);
	str8("/cfg/user/a.txt");
	u16(0);
	CHECK(xfer() == FT_BAD_PATH);
	begin(FT_LIST);
	str8("/cfg/user/none");
	u16(0);
	CHECK(xfer() == FT_NOT_FOUND);

	/* a name too long for an answer is cut, not lost */
	reset();
	char longname[FT_PATH_MAX];

	strcpy(longname, "/cfg/user/");
	memset(longname + 10, 'n', 52);
	longname[62] = 0;
	put(longname, "z");
	begin(FT_LIST);
	str8("/cfg/user");
	u16(0);
	CHECK(xfer() == FT_OK && a[4] == 2 && a[2] == 0xFF);

	/* READ */
	uint8_t big[600];

	for (int i = 0; i < 600; i++) {
		big[i] = (uint8_t)(i * 7);
	}

	file_t *f = make("/cfg/user/big", FT_KIND_FILE);

	memcpy(f->data, big, 600);
	f->size = 600;

	begin(FT_READ);
	str8("/cfg/user/big");
	u32(100);
	u8(255); /* more than fits: FT_DATA_MAX */
	CHECK(xfer() == FT_OK && a[0] == 0x84 && at32(2) == 100 && alen == 160);
	CHECK(memcmp(a + 6, big + 100, FT_DATA_MAX) == 0);
	begin(FT_READ);
	str8("/cfg/user/big");
	u32(590);
	u8(50);
	CHECK(xfer() == FT_OK && alen == 16 && memcmp(a + 6, big + 590, 10) == 0);
	begin(FT_READ);
	str8("/cfg/user/big");
	u32(600);
	u8(50);
	CHECK(xfer() == FT_OK && alen == 6);
	begin(FT_READ);
	str8("/cfg/user/none");
	u32(0);
	u8(50);
	CHECK(xfer() == FT_NOT_FOUND);
	begin(FT_READ);
	str8("/cfg/user");
	u32(0);
	u8(50);
	CHECK(xfer() == FT_BAD_PATH);
}

static void test_write(void)
{
	uint8_t data[1000];
	char temp[FT_PATH_MAX];

	for (int i = 0; i < 1000; i++) {
		data[i] = (uint8_t)(i ^ 0x5A);
	}

	uint32_t crc = ft_crc32(0, data, 1000);

	reset();

	/* a whole file, outside the free dir after LOGIN: replaces the old one */
	CHECK(login("secret") == FT_OK);
	CHECK(upload("/boot/rc", data, 1000) == FT_OK && a[0] == 0x87);
	CHECK(find("/boot/rc")->size == 1000 && memcmp(find("/boot/rc")->data, data, 1000) == 0);
	ft_temp_path("/boot/rc", 1000, crc, temp);
	CHECK(find(temp) == NULL);

	/* OPEN, WRITE, a repeated WRITE, a bad offset, too much data */
	CHECK(open_("/cfg/user/f", 1000, crc) == FT_OK && a[0] == 0x85 && alen == 7 && at32(3) == 0);
	uint8_t h = a[2];

	CHECK(write_(h, 0, data, 100) == FT_OK && a[0] == 0x86 && at32(2) == 100);
	CHECK(write_(h, 0, data, 100) == FT_OK && at32(2) == 100); /* again: not written twice */
	ft_temp_path("/cfg/user/f", 1000, crc, temp);
	CHECK(find(temp) && find(temp)->size == 100);
	CHECK(write_(h, 200, data + 200, 100) == FT_BAD_PATH && at32(2) == 100);
	CHECK(write_(h, 100, data + 100, FT_DATA_MAX + 1) == FT_BAD_PATH);
	CHECK(write_(h + 1, 100, data + 100, 10) == FT_NOT_FOUND);
	CHECK(write_(h, 100, data + 100, 0) == FT_OK && at32(2) == 100);

	/* a second OPEN while one is open: busy; DELETE of the target: busy */
	CHECK(open_("/cfg/user/g", 5, 0) == FT_BUSY);
	CHECK(delete_("/cfg/user/f") == FT_NOT_FOUND);
	put("/cfg/user/f", "old");
	CHECK(delete_("/cfg/user/f") == FT_BUSY);

	/* "reset": a new server; OPEN again resumes after the 100 bytes */
	ft_init(&ft, &ops, NULL, "/cfg/user");
	CHECK(open_("/cfg/user/f", 1000, crc) == FT_OK && at32(3) == 100);
	h = a[2];
	for (uint32_t off = 100; off < 1000;) {
		unsigned int k = (1000 - off > FT_DATA_MAX) ? FT_DATA_MAX : 1000 - off;

		CHECK(write_(h, off, data + off, k) == FT_OK);
		off = at32(2);
	}
	CHECK(write_(h, 1000, data, 1) == FT_BAD_PATH); /* past the size */
	CHECK(close_(h) == FT_OK);
	CHECK(find("/cfg/user/f")->size == 1000 && find(temp) == NULL);
	CHECK(close_(h) == FT_NOT_FOUND); /* the handle is gone */
	CHECK(write_(h, 0, data, 1) == FT_NOT_FOUND);

	/* a bad CRC: the temporary file goes, the target stays */
	put("/cfg/user/f", "old");
	CHECK(open_("/cfg/user/f", 10, 1234) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, "0123456789", 10) == FT_OK);
	CHECK(close_(h) == FT_CRC && a[0] == 0x87);
	ft_temp_path("/cfg/user/f", 10, 1234, temp);
	CHECK(find(temp) == NULL && find("/cfg/user/f")->size == 3);

	/* CLOSE before all of it is there: CRC mismatch too */
	CHECK(open_("/cfg/user/f", 10, ft_crc32(0, "0123456789", 10)) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, "01234", 5) == FT_OK);
	CHECK(close_(h) == FT_CRC);

	/* an empty file */
	CHECK(upload("/cfg/user/empty", "", 0) == FT_OK);
	CHECK(find("/cfg/user/empty") && find("/cfg/user/empty")->size == 0);

	/* a left temporary file bigger than the size (another content with the same name): removed */
	ft_temp_path("/cfg/user/h", 3, ft_crc32(0, "abc", 3), temp);
	put(temp, "toolong");
	CHECK(open_("/cfg/user/h", 3, ft_crc32(0, "abc", 3)) == FT_OK && at32(3) == 0);
	CHECK(find(temp) == NULL);
	h = a[2];
	CHECK(write_(h, 0, "abc", 3) == FT_OK && close_(h) == FT_OK);

	/* the whole temporary file there already: CLOSE at once */
	ft_temp_path("/cfg/user/i", 3, ft_crc32(0, "xyz", 3), temp);
	put(temp, "xyz");
	CHECK(open_("/cfg/user/i", 3, ft_crc32(0, "xyz", 3)) == FT_OK && at32(3) == 3);
	CHECK(close_(a[2]) == FT_OK && find("/cfg/user/i")->size == 3);

	/* no space: 3 and how much went in */
	space = 50;
	CHECK(open_("/cfg/user/j", 100, ft_crc32(0, data, 100)) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, data, 100) == FT_NO_SPACE && at32(2) == 50);
	CHECK(close_(h) == FT_CRC);
	space = FSIZE;

	/* rename fails: I/O error, the temporary file stays for another CLOSE */
	fail_rename = 1;
	CHECK(open_("/cfg/user/k", 3, ft_crc32(0, "abc", 3)) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, "abc", 3) == FT_OK && close_(h) == FT_IO);
	fail_rename = 0;
	CHECK(open_("/cfg/user/k", 3, ft_crc32(0, "abc", 3)) == FT_OK && at32(3) == 3);
	CHECK(close_(a[2]) == FT_OK && find("/cfg/user/k"));

	/* paths: a directory, a missing directory, the root, a path with no room for the temp */
	CHECK(open_("/cfg/user", 1, 0) == FT_REFUSED);
	CHECK(login("secret") == FT_OK);
	CHECK(open_("/cfg/user", 1, 0) == FT_BAD_PATH);
	CHECK(open_("/cfg/none/x", 1, 0) == FT_NOT_FOUND);
	CHECK(open_("/", 1, 0) == FT_BAD_PATH);
	CHECK(open_("/cfg/user/012345678901234567890123456789012345678901234/x", 1, 0) == FT_BAD_PATH);
	/* a name longer than ops.name_max (15): 4 at OPEN, no temporary file; 15 is fine */
	CHECK(open_("/cfg/user/a-very-long-file", 1, 0) == FT_BAD_PATH);
	for (int i = 0; i < FILES; i++) {
		CHECK(!(files[i].kind && strstr(files[i].path, "/~") != NULL));
	}
	CHECK(open_("/cfg/user/0123456789abcde", 3, ft_crc32(0, "abc", 3)) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, "abc", 3) == FT_OK && close_(h) == FT_OK && find("/cfg/user/0123456789abcde"));

	/* LOGOUT, a new peer and idle end the open write; the temp stays for a resume */
	CHECK(open_("/cfg/user/l", 1000, crc) == FT_OK);
	CHECK(write_(a[2], 0, data, 10) == FT_OK);
	begin(FT_LOGOUT);
	xfer();
	CHECK(write_(1, 10, data + 10, 10) == FT_NOT_FOUND);
	CHECK(open_("/cfg/user/l", 1000, crc) == FT_OK && at32(3) == 10);
	peer = "7.7";
	CHECK(open_("/cfg/user/l", 1000, crc) == FT_OK && at32(3) == 10); /* not busy */
	now += FT_IDLE_MS + 1;
	CHECK(open_("/cfg/user/l", 1000, crc) == FT_OK && at32(3) == 10);
	h = a[2];
	CHECK(h != 0);

	/* handles differ and are never 0 */
	for (int i = 0; i < 300; i++) {
		CHECK(close_(h) == FT_CRC);
		CHECK(open_("/cfg/user/m", 1, 0) == FT_OK && a[2] != 0 && a[2] != h);
		h = a[2];
	}
}

/* every answer fits FT_MSG_MAX, whatever comes in */
static void test_fuzz(void)
{
	uint32_t x = 1;

	reset();
	for (int i = 0; i < 200000; i++) {
		unsigned int n = 1 + (x % 200);

		for (unsigned int k = 0; k < n; k++) {
			x = x * 1103515245u + 12345u;
			req[k] = (uint8_t)(x >> 16);
		}

		req[0] &= 0x0F;
		if (req[0] != FT_CLOSE && req[0] != FT_DELETE && n > 2) {
			req[1] &= 0x1F; /* short paths now and then */
		}

		int r = ft_request(&ft, "f", now, req, n, a);

		CHECK(r >= 2 && r <= (int)FT_MSG_MAX);
	}
	CHECK(find("/boot/rc") != NULL);
}

int main(void)
{
	test_path();
	test_identify_errors();
	test_login();
	test_free_dir();
	test_list_read();
	test_write();
	test_fuzz();
	TEST_END("ft");
}
