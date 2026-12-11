/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * lib/ft attacked against the spec (drn-v2spec docs/v2/ft.md, ce6ef84), written by the
 * independent tester on its own in-memory file system (not the coder's fake): path traversal,
 * the free directory's edges, login replay / expiry / brute pacing, writes and reads without a
 * login, duplicated / reordered / oversized WRITEs, resume, two peers at once, the 160-byte limit,
 * big and empty files, overwrite, and random requests.
 */
#include "../ft.h"
#include "../sha256.h"
#include "test.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------ an in-memory file system ------------------------------ */

#define NF 64

typedef struct {
	char path[FT_PATH_MAX + 16];
	uint8_t kind;
	uint32_t size;
	uint8_t *data;
} node_t;

static node_t fs[NF];
static const char *pw = "Pa55-word";
static unsigned long writes, reads, statc;

static node_t *find(const char *p)
{
	for (int i = 0; i < NF; i++) {
		if (fs[i].kind && strcmp(fs[i].path, p) == 0) {
			return &fs[i];
		}
	}
	return NULL;
}

static node_t *mk(const char *p, uint8_t kind)
{
	for (int i = 0; i < NF; i++) {
		if (!fs[i].kind) {
			free(fs[i].data);
			memset(&fs[i], 0, sizeof(fs[i]));
			snprintf(fs[i].path, sizeof(fs[i].path), "%s", p);
			fs[i].kind = kind;
			return &fs[i];
		}
	}
	return NULL;
}

static void putf(const char *p, const void *d, uint32_t n)
{
	node_t *f = find(p) ? find(p) : mk(p, FT_KIND_FILE);

	free(f->data);
	f->data = malloc(n ? n : 1);
	memcpy(f->data, d, n);
	f->size = n;
}

static void reset_fs(void)
{
	for (int i = 0; i < NF; i++) {
		free(fs[i].data);
		memset(&fs[i], 0, sizeof(fs[i]));
	}
	mk("/", FT_KIND_DIR);
	mk("/boot", FT_KIND_DIR);
	mk("/cfg", FT_KIND_DIR);
	mk("/cfg/user", FT_KIND_DIR);
	mk("/cfg/user/sub", FT_KIND_DIR);
	mk("/cfg/username", FT_KIND_DIR);
	putf("/boot/rc", "echo boot\n", 10);
	putf("/cfg/secret", "s3cret", 6);
	putf("/cfg/username/x", "x", 1);
	putf("/cfg/user/a", "free-a", 6);
}

static int o_stat(void *c, const char *p, uint8_t *k, uint32_t *s)
{
	node_t *f = find(p);

	(void)c;
	statc++;
	if (!f) {
		return -1;
	}
	*k = f->kind;
	*s = f->size;
	return 0;
}

static int o_entry(void *c, const char *dir, uint16_t index, uint8_t *k, uint32_t *s, char *name,
		   unsigned int max)
{
	size_t n = strlen(dir);

	(void)c;
	if (strcmp(dir, "/") == 0) {
		n = 0;
	}
	for (int i = 0; i < NF; i++) {
		const char *p = fs[i].path;

		if (!fs[i].kind || strcmp(p, "/") == 0 || strncmp(p, dir, n) != 0 || p[n] != '/' ||
		    strchr(p + n + 1, '/')) {
			continue;
		}
		if (index-- == 0) {
			size_t len = strlen(p + n + 1);

			memcpy(name, p + n + 1, len < max ? len : max);
			*k = fs[i].kind;
			*s = fs[i].size;
			return (int)len;
		}
	}
	return -1;
}

static int o_read(void *c, const char *p, uint32_t off, void *b, unsigned int n)
{
	node_t *f = find(p);

	(void)c;
	reads++;
	if (!f || f->kind != FT_KIND_FILE) {
		return -1;
	}
	if (off >= f->size) {
		return 0;
	}
	if (n > f->size - off) {
		n = f->size - off;
	}
	memcpy(b, f->data + off, n);
	return (int)n;
}

static uint32_t space = 1u << 30;

static int o_write(void *c, const char *p, uint32_t off, const void *b, unsigned int n)
{
	node_t *f = find(p);

	(void)c;
	writes++;
	if (!f && !(f = mk(p, FT_KIND_FILE))) {
		return -1;
	}
	if (f->kind != FT_KIND_FILE || off != f->size) {
		return -1;
	}
	if (off + n > space) {
		n = space > off ? space - off : 0;
	}
	f->data = realloc(f->data, off + n + 1);
	memcpy(f->data + off, b, n);
	f->size += n;
	return (int)n;
}

static int o_remove(void *c, const char *p)
{
	node_t *f = find(p);

	(void)c;
	if (!f || strcmp(p, "/") == 0) {
		return -1;
	}
	if (f->kind == FT_KIND_DIR) {
		size_t n = strlen(p);

		for (int i = 0; i < NF; i++) {
			if (fs[i].kind && strncmp(fs[i].path, p, n) == 0 && fs[i].path[n] == '/') {
				return -1; /* not empty */
			}
		}
	}
	f->kind = 0;
	return 0;
}

static int o_rename(void *c, const char *from, const char *to)
{
	node_t *f = find(from), *t = find(to);

	(void)c;
	if (!f) {
		return -1;
	}
	if (t) {
		t->kind = 0;
	}
	snprintf(f->path, sizeof(f->path), "%s", to);
	return 0;
}

static int o_mac(void *c, const uint8_t *m, unsigned int n, uint8_t *mac)
{
	(void)c;
	if (!pw) {
		return 1;
	}
	if (m) {
		hmac_sha256(pw, strlen(pw), m, n, mac);
	}
	return 0;
}

static uint32_t noise_ctr;

static void o_noise(void *c, uint8_t *b, unsigned int n)
{
	(void)c;
	memset(b, 0, n); /* the worst case: no noise at all (only counter and clock vary) */
	(void)noise_ctr;
}

static const ft_ops_t ops = {o_stat, o_entry, o_read, o_write, o_remove, o_rename, o_mac, o_noise, 0, NULL, NULL, NULL};

/* ------------------------------ a client ------------------------------ */

static ft_t ft;
static uint8_t q[512], a[FT_MSG_MAX + 32];
static unsigned int qn;
static int an;
static uint32_t now = 1000;
static const char *who = "1.2.3";

static void B(uint8_t t)
{
	qn = 0;
	q[qn++] = t;
}
static void U8(uint8_t v)
{
	q[qn++] = v;
}
static void U16(uint16_t v)
{
	U8((uint8_t)(v >> 8));
	U8((uint8_t)v);
}
static void U32(uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		U8((uint8_t)(v >> (8 * i)));
	}
}
static void S8n(const char *s, unsigned int n)
{
	U8((uint8_t)n);
	memcpy(q + qn, s, n);
	qn += n;
}
static void S8(const char *s)
{
	S8n(s, (unsigned int)strlen(s));
}
static void D(const void *d, unsigned int n)
{
	memcpy(q + qn, d, n);
	qn += n;
}
static uint32_t A32(int i)
{
	return ((uint32_t)a[i] << 24) | ((uint32_t)a[i + 1] << 16) | ((uint32_t)a[i + 2] << 8) | a[i + 3];
}

/* sends q, returns the status (or -1: no answer, 0x100 + code: FF error) */
static int go(void)
{
	memset(a, 0xEE, sizeof(a));
	an = ft_request(&ft, who, now, q, qn, a);
	CHECK(an <= (int)FT_MSG_MAX);
	CHECK(a[FT_MSG_MAX] == 0xEE); /* nothing past 160 */
	if (an <= 0) {
		return -1;
	}
	if (a[0] == 0xFF) {
		CHECK(an == 3 && a[1] == q[0]);
		return 0x100 + a[2];
	}
	CHECK(a[0] == (q[0] | 0x80));
	return an >= 2 ? a[1] : -1;
}

static int stat_(const char *p)
{
	B(FT_STAT);
	S8(p);
	return go();
}
static int read_(const char *p, uint32_t off, uint8_t len)
{
	B(FT_READ);
	S8(p);
	U32(off);
	U8(len);
	return go();
}
static int list_(const char *p, uint16_t i)
{
	B(FT_LIST);
	S8(p);
	U16(i);
	return go();
}
static int del_(const char *p)
{
	B(FT_DELETE);
	S8(p);
	return go();
}
static int open_(const char *p, uint32_t size, uint32_t crc)
{
	B(FT_OPEN);
	S8(p);
	U32(size);
	U32(crc);
	return go();
}
static int write_(uint8_t h, uint32_t off, const void *d, unsigned int n)
{
	B(FT_WRITE);
	U8(h);
	U32(off);
	D(d, n);
	return go();
}
static int close_(uint8_t h)
{
	B(FT_CLOSE);
	U8(h);
	return go();
}

static uint8_t nonce[16];

static int challenge(void)
{
	B(FT_CHALLENGE);
	int s = go();

	if (s == 0) {
		CHECK(an == 18);
		memcpy(nonce, a + 2, 16);
	}
	return s;
}

static int login_mac(const uint8_t *mac)
{
	B(FT_LOGIN);
	D(mac, 32);
	return go();
}

static int login(const char *word)
{
	uint8_t mac[32];

	if (challenge() != 0) {
		return -1;
	}
	hmac_sha256(word, strlen(word), nonce, 16, mac);
	return login_mac(mac);
}

static int logout(void)
{
	B(FT_LOGOUT);
	return go();
}

/* a whole put; @lose: every n-th answer is lost (the request repeated); returns CLOSE's status */
static int put(const char *path, const uint8_t *d, uint32_t n, int dup_every)
{
	uint32_t crc = ft_crc32(0, d, n);
	int s = open_(path, n, crc);

	if (s != 0) {
		return 0x200 + s;
	}
	uint8_t h = a[2];
	uint32_t off = A32(3);
	int i = 0;

	while (off < n) {
		unsigned int k = (n - off > FT_DATA_MAX) ? FT_DATA_MAX : n - off;

		if (write_(h, off, d + off, k) != 0) {
			return 0x300 + a[1];
		}
		if (dup_every && ++i % dup_every == 0) {
			/* the same WRITE again (its answer was lost): answered, nothing written twice */
			CHECK(write_(h, off, d + off, k) == 0 && A32(2) == off + k);
		}
		CHECK(A32(2) == off + k);
		off = A32(2);
	}
	return close_(h);
}

static int file_is(const char *p, const void *d, uint32_t n)
{
	node_t *f = find(p);

	return f && f->kind == FT_KIND_FILE && f->size == n && (n == 0 || memcmp(f->data, d, n) == 0);
}

static int temps(void)
{
	int k = 0;

	for (int i = 0; i < NF; i++) {
		if (fs[i].kind && strstr(fs[i].path, "/~") && strstr(fs[i].path, ".ft")) {
			k++;
		}
	}
	return k;
}

static void fresh(void)
{
	reset_fs();
	ft_init(&ft, &ops, NULL, "/cfg/user");
	now = 1000;
	who = "1.2.3";
	pw = "Pa55-word";
	space = 1u << 30;
}

/* ------------------------------ the attacks ------------------------------ */

static void t_paths(void)
{
	fresh();
	/* traversal out of the free directory, in every spelling */
	const char *bad[] = {"/cfg/user/../secret",	 "/cfg/user/..",	  "/cfg/user/../../boot/rc",
			     "/cfg/user/sub/../../secret", "/../cfg/secret",	  "/cfg/user/./../secret",
			     "/cfg/user//..//secret",	   "/cfg/user/../user/a", "..",
			     "cfg/user/a",		   "",			  "/cfg/user/a/.."};

	for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		int s = stat_(bad[i]);

		CHECK(s == FT_BAD_PATH);
		if (s != FT_BAD_PATH) {
			printf("  path '%s' -> %d\n", bad[i], s);
		}
		CHECK(read_(bad[i], 0, 10) == FT_BAD_PATH);
		CHECK(open_(bad[i], 1, 0) == FT_BAD_PATH);
		CHECK(del_(bad[i]) == FT_BAD_PATH);
	}
	CHECK(find("/cfg/secret") && find("/boot/rc"));

	/* the free directory's prefix is not a free directory */
	CHECK(stat_("/cfg/username/x") == FT_REFUSED);
	CHECK(read_("/cfg/username/x", 0, 1) == FT_REFUSED);
	CHECK(open_("/cfg/username/y", 1, 0) == FT_REFUSED);
	CHECK(stat_("/cfg/use") == FT_REFUSED);
	CHECK(stat_("/cfg") == FT_REFUSED);
	CHECK(list_("/cfg", 0) == FT_REFUSED);
	CHECK(list_("/", 0) == FT_REFUSED);

	/* '//', '/./' and a trailing '/' are the same path; '...' is a plain name */
	CHECK(stat_("//cfg//user//a") == FT_OK && a[2] == FT_KIND_FILE);
	CHECK(stat_("/cfg/./user/./a/") == FT_OK && a[2] == FT_KIND_FILE);
	CHECK(stat_("/cfg/user/") == FT_OK && a[2] == FT_KIND_DIR);
	CHECK(list_("/cfg/user/", 0) == FT_OK);
	CHECK(stat_("/cfg/user/...") == FT_NOT_FOUND);

	/* a 0 byte (and other control bytes) in a name */
	CHECK(stat_("/cfg/user/a") == FT_OK);
	B(FT_STAT);
	S8n("/cfg/user/a\0/../../secret", 25);
	CHECK(go() == FT_BAD_PATH);
	B(FT_OPEN);
	S8n("/cfg/user/b\0", 12);
	U32(1);
	U32(0);
	CHECK(go() == FT_BAD_PATH);
	CHECK(stat_("/cfg/user/\x7f") == FT_BAD_PATH);
	CHECK(stat_("/cfg/user/a\nb") == FT_BAD_PATH);

	/* long names: 63 bytes fit, 64 do not; a str8 longer than the request */
	char p[300];

	strcpy(p, "/cfg/user/");
	memset(p + 10, 'n', 53);
	p[63] = 0;
	CHECK(stat_(p) == FT_NOT_FOUND);
	p[63] = 'n';
	p[64] = 0;
	CHECK(stat_(p) == FT_BAD_PATH);
	memset(p + 10, 'n', 200);
	p[210] = 0;
	B(FT_STAT);
	S8n(p, 155);
	q[1] = 200; /* claims more than there is */
	CHECK(go() == 0x102);
	/* 63 bytes of '/' collapse to "/" (not the free dir: refused, not a crash) */
	memset(p, '/', 150);
	B(FT_STAT);
	S8n(p, 150);
	CHECK(go() == FT_REFUSED);

	/* OPEN of a long name whose temporary file cannot sit next to it */
	strcpy(p, "/cfg/user/");
	memset(p + 10, 'z', 53);
	p[63] = 0;
	int s = open_(p, 1, ft_crc32(0, "z", 1));
	CHECK(s == FT_OK); /* the temp is DIR/~XXXXXXXX.ft: short, fits */
	if (s == FT_OK) {
		uint8_t h = a[2];

		CHECK(write_(h, 0, "z", 1) == FT_OK);
		CHECK(close_(h) == FT_OK && file_is(p, "z", 1));
	}
}

static void t_free_dir_edges(void)
{
	fresh();
	/* the free directory itself: STAT / LIST yes, OPEN / DELETE of it no */
	CHECK(stat_("/cfg/user") == FT_OK);
	CHECK(list_("/cfg/user", 0) == FT_OK);
	CHECK(del_("/cfg/user") == FT_REFUSED);
	CHECK(open_("/cfg/user", 0, 0) == FT_REFUSED);
	CHECK(find("/cfg/user") != NULL);

	/* a sub directory of it: free (DELETE of a non-empty one fails, an empty one goes) */
	CHECK(del_("/cfg/user/sub") == FT_OK);
	CHECK(open_("/cfg/user/sub/f", 0, 0) == FT_NOT_FOUND); /* its directory is gone */

	/* OPEN of a directory as a file */
	mk("/cfg/user/d", FT_KIND_DIR);
	CHECK(open_("/cfg/user/d", 0, 0) == FT_BAD_PATH);
	CHECK(read_("/cfg/user/d", 0, 10) == FT_BAD_PATH);

	/* nothing outside without a login: write, delete, read, list, stat */
	CHECK(open_("/boot/rc", 3, 0) == FT_REFUSED);
	CHECK(open_("/boot/new", 3, 0) == FT_REFUSED);
	CHECK(del_("/boot/rc") == FT_REFUSED);
	CHECK(read_("/boot/rc", 0, 100) == FT_REFUSED && an == 2);
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	CHECK(list_("/boot", 0) == FT_REFUSED);
	CHECK(file_is("/boot/rc", "echo boot\n", 10));

	/* no free directory at all: nothing without a login */
	ft_init(&ft, &ops, NULL, "");
	CHECK(stat_("/cfg/user/a") == FT_REFUSED);
	ft_init(&ft, &ops, NULL, NULL);
	CHECK(read_("/cfg/user/a", 0, 3) == FT_REFUSED);
}

static void t_login(void)
{
	uint8_t mac[32], old[32];

	fresh();
	/* LOGIN with no CHALLENGE */
	memset(mac, 0, 32);
	CHECK(login_mac(mac) == FT_REFUSED);

	/* right, then the same MAC replayed (on a new and on no nonce) */
	CHECK(challenge() == 0);
	hmac_sha256(pw, strlen(pw), nonce, 16, old);
	CHECK(login_mac(old) == FT_OK);
	CHECK(stat_("/boot/rc") == FT_OK);
	CHECK(logout() == FT_OK);
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	CHECK(login_mac(old) == FT_REFUSED);	       /* nonce used */
	CHECK(challenge() == 0 && login_mac(old) == FT_REFUSED); /* another nonce */
	now += FT_LOGIN_DELAY_MS; /* that was a wrong MAC: paced */
	CHECK(stat_("/boot/rc") == FT_REFUSED);

	/* a wrong LOGIN while logged in ends the login */
	CHECK(login(pw) == FT_OK);
	CHECK(login("nope") == FT_REFUSED && stat_("/boot/rc") == FT_REFUSED);
	now += FT_LOGIN_DELAY_MS;

	/* the nonce is good 30 s */
	CHECK(challenge() == 0);
	hmac_sha256(pw, strlen(pw), nonce, 16, mac);
	now += FT_NONCE_MS + 1;
	CHECK(login_mac(mac) == FT_REFUSED);
	CHECK(challenge() == 0);
	hmac_sha256(pw, strlen(pw), nonce, 16, mac);
	now += FT_NONCE_MS;
	CHECK(login_mac(mac) == FT_OK);

	/* a LOGIN too short / too long */
	B(FT_LOGIN);
	D(mac, 31);
	CHECK(go() == 0x102);

	/* nonces never repeat, even with no noise and a frozen clock, and differ per peer */
	uint8_t seen[64][16];

	for (int i = 0; i < 64; i++) {
		CHECK(challenge() == 0);
		memcpy(seen[i], nonce, 16);
		for (int j = 0; j < i; j++) {
			CHECK(memcmp(seen[i], seen[j], 16) != 0);
		}
	}

	/* after a reset (ft_init) with the same clock: the nonce must not be the one before */
	fresh();
	CHECK(challenge() == 0);
	memcpy(old, nonce, 16);
	fresh();
	CHECK(challenge() == 0);
	if (memcmp(old, nonce, 16) == 0) {
		printf("  NOTE: same clock + same noise after a reset gives the same nonce (the glue's "
		       "noise is all that keeps nonces apart across resets)\n");
	}

	/* the nonce of one peer is not good for another, and a login is not shared */
	fresh();
	who = "1.2.3";
	CHECK(challenge() == 0);
	hmac_sha256(pw, strlen(pw), nonce, 16, mac);
	who = "1.2.4";
	CHECK(login_mac(mac) == FT_REFUSED);
	who = "1.2.3";
	CHECK(login_mac(mac) == FT_REFUSED); /* it ended with the other peer */
	CHECK(login(pw) == FT_OK);
	who = "1.2.4";
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	who = "1.2.3";
	CHECK(stat_("/boot/rc") == FT_REFUSED); /* spec: a new peer ends the login */

	/* a peer name longer than FT_PEER_MAX - 1: refused, and the login of the last peer stays */
	{
		static char longp[FT_PEER_MAX + 8];

		memset(longp, 'p', sizeof(longp) - 1);
		CHECK(login(pw) == FT_OK && stat_("/boot/rc") == FT_OK);
		who = longp;
		CHECK(challenge() != 0 && stat_("/boot/rc") == FT_REFUSED);
		who = "1.2.3";
		CHECK(stat_("/boot/rc") == FT_OK); /* untouched by the long one */
		who = longp;
		longp[FT_PEER_MAX - 1] = '\0'; /* 63 characters: held whole, a peer as any */
		CHECK(login(pw) == FT_OK && stat_("/boot/rc") == FT_OK && stat_("/boot/rc") == FT_OK);
		who = "1.2.3";
		CHECK(stat_("/boot/rc") == FT_REFUSED); /* the 63-character peer's login ended */
	}

	/* idle 10 min */
	CHECK(login(pw) == FT_OK);
	now += FT_IDLE_MS;
	CHECK(stat_("/boot/rc") == FT_OK);
	now += FT_IDLE_MS + 1;
	CHECK(stat_("/boot/rc") == FT_REFUSED);

	/* brute pacing: one guess per FT_LOGIN_DELAY_MS, whatever peer asks */
	fresh();
	int answered = 0;

	for (int i = 0; i < 1000; i++) {
		char w[16];

		snprintf(w, sizeof(w), "guess%d", i);
		if (login(w) == FT_REFUSED) {
			answered++;
		}
	}
	CHECK(answered == 1);
	CHECK(challenge() == FT_REFUSED && an == 2); /* no nonce while paced */
	who = "9.9.9";				      /* another peer too */
	CHECK(challenge() == FT_REFUSED);
	now += FT_LOGIN_DELAY_MS - 1;
	CHECK(challenge() == FT_REFUSED);
	now += 1;
	CHECK(login(pw) == FT_OK);
	/* 3 wrong ones in 3 delays, then the right one */
	answered = 0;
	for (int i = 0; i < 3; i++) {
		now += FT_LOGIN_DELAY_MS;
		answered += login("guess") == FT_REFUSED;
	}
	now += FT_LOGIN_DELAY_MS;
	CHECK(answered == 3 && login(pw) == FT_OK);
	/* a LOGIN on no or an old nonce is not a guess: not paced */
	memset(mac, 0, 32);
	CHECK(login_mac(mac) == FT_REFUSED && challenge() == 0);
	/* the price of pacing all peers together: a guesser who sends one wrong LOGIN as soon as each
	   delay ends keeps every other peer out (spec: any peer can already end a login) */
	{
		int got = 0;

		fresh();
		for (int i = 0; i < 100; i++) {
			who = "6.6.6";
			(void)login("guess");
			now += 700;
			who = "1.2.3";
			got += login(pw) == FT_OK;
			now += FT_LOGIN_DELAY_MS - 700;
		}
		printf("  INFO: a guesser with one wrong LOGIN per %u ms: the owner logged in %d of 100 "
		       "times\n", FT_LOGIN_DELAY_MS, got);
		now += FT_LOGIN_DELAY_MS;
		CHECK(login(pw) == FT_OK); /* the guesser gone: in again */
	}
	printf("  INFO: brute pacing: of 1000 wrong LOGINs in one millisecond 1 was checked, the "
	       "rest got no nonce (one guess per %u ms)\n", FT_LOGIN_DELAY_MS);
}

static void t_writes(void)
{
	static uint8_t big[70001];
	uint8_t d[400];

	fresh();
	for (unsigned i = 0; i < sizeof(big); i++) {
		big[i] = (uint8_t)(i * 2654435761u >> 13);
	}
	for (unsigned i = 0; i < sizeof(d); i++) {
		d[i] = (uint8_t)i;
	}

	/* the free directory: no login; a big file with every 3rd WRITE repeated */
	CHECK(put("/cfg/user/big", big, sizeof(big), 3) == FT_OK);
	CHECK(file_is("/cfg/user/big", big, sizeof(big)));
	CHECK(temps() == 0);
	CHECK(read_("/cfg/user/big", 70000, 200) == FT_OK && an == 7 && a[6] == big[70000]);
	CHECK(read_("/cfg/user/big", 69900, 255) == FT_OK && an == 6 + 101);
	CHECK(read_("/cfg/user/big", 1000, 255) == FT_OK && an == 160 && memcmp(a + 6, big + 1000, 154) == 0);
	CHECK(read_("/cfg/user/big", 0xFFFFFFFFu, 10) == FT_OK && an == 6);

	/* an empty file, and an overwrite of an existing one with an empty one */
	CHECK(put("/cfg/user/empty", d, 0, 0) == FT_OK && file_is("/cfg/user/empty", d, 0));
	CHECK(put("/cfg/user/a", d, 0, 0) == FT_OK && file_is("/cfg/user/a", d, 0));
	CHECK(put("/cfg/user/a", d, 400, 1) == FT_OK && file_is("/cfg/user/a", d, 400));
	CHECK(temps() == 0);

	/* reordered: a WRITE ahead of what is written is refused and changes nothing */
	uint32_t crc = ft_crc32(0, d, 400);

	CHECK(open_("/cfg/user/r", 400, crc) == FT_OK);
	uint8_t h = a[2];

	CHECK(write_(h, 154, d + 154, 154) == FT_BAD_PATH && A32(2) == 0);
	CHECK(write_(h, 0, d, 154) == FT_OK && A32(2) == 154);
	CHECK(write_(h, 308, d + 308, 92) == FT_BAD_PATH && A32(2) == 154);
	CHECK(write_(h, 154, d + 154, 154) == FT_OK && A32(2) == 308);
	/* an old WRITE with other data (a late duplicate): not written */
	CHECK(write_(h, 0, "XXXX", 4) == FT_OK && A32(2) == 308);
	/* too much: past the size, or over 154 */
	CHECK(write_(h, 308, big, 93) == FT_BAD_PATH);
	B(FT_WRITE);
	U8(h);
	U32(308);
	D(big, 155);
	CHECK(go() == FT_BAD_PATH);
	CHECK(write_(h, 308, d + 308, 92) == FT_OK && A32(2) == 400);
	CHECK(write_(h, 400, d, 0) == FT_OK); /* empty WRITE at the end: harmless */
	CHECK(close_(h) == FT_OK && file_is("/cfg/user/r", d, 400));
	CHECK(close_(h) == FT_NOT_FOUND); /* the handle is gone */
	CHECK(write_(h, 400, d, 1) == FT_NOT_FOUND);

	/* CRC mismatch: the target stays, the temporary goes */
	putf("/cfg/user/keep", "keep", 4);
	CHECK(open_("/cfg/user/keep", 400, crc ^ 1) == FT_OK);
	h = a[2];
	for (uint32_t o = 0; o < 400; o += 100) {
		CHECK(write_(h, o, d + o, 100) == FT_OK);
	}
	CHECK(close_(h) == FT_CRC && file_is("/cfg/user/keep", "keep", 4) && temps() == 0);

	/* size claimed small, data longer: refused */
	CHECK(open_("/cfg/user/s", 2, 0) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, "abc", 3) == FT_BAD_PATH);
	CHECK(close_(h) == FT_CRC && temps() == 0);

	/* handle guessing: 0 and all others */
	CHECK(open_("/cfg/user/g", 4, ft_crc32(0, "gggg", 4)) == FT_OK);
	h = a[2];
	CHECK(h != 0);
	for (int g = 0; g < 256; g++) {
		if (g != h) {
			CHECK(write_((uint8_t)g, 0, "x", 1) == FT_NOT_FOUND);
		}
	}
	/* a second OPEN of the same peer: busy */
	CHECK(open_("/cfg/user/g2", 1, 0) == FT_BUSY);
	CHECK(del_("/cfg/user/g") == FT_NOT_FOUND); /* not there until CLOSE */
	CHECK(write_(h, 0, "gggg", 4) == FT_OK && close_(h) == FT_OK && file_is("/cfg/user/g", "gggg", 4));

	/* no space: status 3, the temporary file stays for a resume */
	space = 1000;
	CHECK(put("/cfg/user/nospace", big, 5000, 0) == 0x300 + FT_NO_SPACE);
	space = 1u << 30;
}

static void t_protected(void)
{
	uint8_t d[300];

	fresh();
	for (unsigned i = 0; i < sizeof(d); i++) {
		d[i] = (uint8_t)(i ^ 0x5A);
	}
	/* /boot/rc only after a LOGIN, replaced only at CLOSE */
	CHECK(put("/boot/rc", d, 300, 0) == 0x200 + FT_REFUSED);
	CHECK(login(pw) == FT_OK);
	CHECK(open_("/boot/rc", 300, ft_crc32(0, d, 300)) == FT_OK);
	uint8_t h = a[2];

	CHECK(write_(h, 0, d, 154) == FT_OK);
	CHECK(file_is("/boot/rc", "echo boot\n", 10));
	/* DELETE of the open target: busy */
	CHECK(del_("/boot/rc") == FT_BUSY);
	CHECK(write_(h, 154, d + 154, 146) == FT_OK);
	CHECK(close_(h) == FT_OK && file_is("/boot/rc", d, 300) && temps() == 0);

	/* LOGOUT ends the open write; a WRITE after it is refused (handle gone) */
	CHECK(open_("/boot/x", 300, ft_crc32(0, d, 300)) == FT_OK);
	h = a[2];
	CHECK(write_(h, 0, d, 154) == FT_OK);
	CHECK(logout() == FT_OK);
	CHECK(write_(h, 154, d + 154, 146) == FT_NOT_FOUND);
	CHECK(close_(h) == FT_NOT_FOUND && !find("/boot/x"));
	/* the temporary file of /boot stays, and it is not reachable from the free directory */
	CHECK(temps() == 1);
	/* re-OPEN without a login: refused; with one: resume at 154 */
	CHECK(open_("/boot/x", 300, ft_crc32(0, d, 300)) == FT_REFUSED);
	CHECK(login(pw) == FT_OK && open_("/boot/x", 300, ft_crc32(0, d, 300)) == FT_OK && A32(3) == 154);
	h = a[2];
	CHECK(write_(h, 154, d + 154, 146) == FT_OK && close_(h) == FT_OK && file_is("/boot/x", d, 300));

	/* the node has no password (mac answers 1): never open (owner 2026-12-02), outside the
	   free directory refused, LOGIN answers 7 whatever it sends */
	fresh();
	pw = NULL;
	CHECK(stat_("/boot/rc") == FT_REFUSED);
	CHECK(login("") == FT_IO && login("Pa55-word") == FT_IO && stat_("/boot/rc") == FT_REFUSED);
	CHECK(stat_("/cfg/user/a") == FT_OK);
	pw = "Pa55-word";
}

static void t_two_peers(void)
{
	static uint8_t fa[3000], fb[3000];

	fresh();
	for (int i = 0; i < 3000; i++) {
		fa[i] = (uint8_t)i;
		fb[i] = (uint8_t)(i * 7 + 1);
	}
	/* two clients put at once, each doing what dcp does: on NOT_FOUND (its handle ended by the
	   other peer), OPEN again and resume */
	struct {
		const char *who, *path;
		uint8_t *d;
		uint8_t h;
		uint32_t off;
		int open, done, reopens;
	} c[2] = {{"1.1", "/cfg/user/A", fa, 0, 0, 0, 0, 0}, {"2.2", "/cfg/user/B", fb, 0, 0, 0, 0, 0}};
	int steps = 0;

	while ((!c[0].done || !c[1].done) && steps < 20000) {
		int i = steps++ & 1;

		if (c[i].done) {
			continue;
		}
		who = c[i].who;
		if (!c[i].open) {
			int s = open_(c[i].path, 3000, ft_crc32(0, c[i].d, 3000));

			if (s == FT_OK) {
				c[i].open = 1;
				c[i].h = a[2];
				c[i].off = A32(3);
				c[i].reopens++;
			}
			continue;
		}
		if (c[i].off < 3000) {
			unsigned k = 3000 - c[i].off > 154 ? 154 : 3000 - c[i].off;
			int s = write_(c[i].h, c[i].off, c[i].d + c[i].off, k);

			if (s == FT_OK) {
				c[i].off = A32(2);
			} else {
				CHECK(s == FT_NOT_FOUND);
				c[i].open = 0;
			}
		} else {
			int s = close_(c[i].h);

			if (s == FT_OK) {
				c[i].done = 1;
			} else {
				CHECK(s == FT_NOT_FOUND);
				c[i].open = 0;
			}
		}
	}
	printf("  INFO: two peers strictly alternating: %s after %d requests, %d + %d OPENs, A at %u, "
	       "B at %u bytes (each request of the other peer ends a write: a livelock)\n",
	       (c[0].done && c[1].done) ? "done" : "NOT done", steps, c[0].reopens, c[1].reopens,
	       (unsigned)c[0].off, (unsigned)c[1].off);

	/* the same two, each backing off a random 0..2^k turns after losing its write (as dcp) */
	fresh();
	srand(3);
	int wait[2] = {0, 0}, lost[2] = {0, 0};

	for (int i = 0; i < 2; i++) {
		c[i].h = 0;
		c[i].off = 0;
		c[i].open = c[i].done = c[i].reopens = 0;
	}
	steps = 0;
	while ((!c[0].done || !c[1].done) && steps < 200000) {
		int i = rand() & 1;

		steps++;
		if (c[i].done || wait[i]-- > 0) {
			continue;
		}
		who = c[i].who;
		int s;

		if (!c[i].open) {
			s = open_(c[i].path, 3000, ft_crc32(0, c[i].d, 3000));
			if (s == FT_OK) {
				c[i].open = 1;
				c[i].h = a[2];
				c[i].off = A32(3);
				c[i].reopens++;
			}
			continue;
		}
		if (c[i].off < 3000) {
			unsigned k = 3000 - c[i].off > 154 ? 154 : 3000 - c[i].off;

			s = write_(c[i].h, c[i].off, c[i].d + c[i].off, k);
			if (s == FT_OK) {
				c[i].off = A32(2);
				lost[i] = 0;
				continue;
			}
		} else {
			s = close_(c[i].h);
			if (s == FT_OK) {
				c[i].done = 1;
				continue;
			}
		}
		CHECK(s == FT_NOT_FOUND);
		c[i].open = 0;
		lost[i] += lost[i] < 10;
		wait[i] = rand() % (1 << lost[i]);
	}
	CHECK(c[0].done && c[1].done);
	CHECK(file_is("/cfg/user/A", fa, 3000) && file_is("/cfg/user/B", fb, 3000));
	CHECK(temps() == 0);
	printf("  INFO: two peers backing off: done after %d turns, %d + %d OPENs\n", steps,
	       c[0].reopens, c[1].reopens);

	/* a logged-in peer's upload to /boot is cancelled by any free-dir request of another */
	fresh();
	who = "9.9";
	CHECK(login(pw) == FT_OK && open_("/boot/rc", 4, ft_crc32(0, "boot", 4)) == FT_OK);
	uint8_t h = a[2];

	who = "6.6"; /* no login, only a STAT in the free directory */
	CHECK(stat_("/cfg/user/a") == FT_OK);
	who = "9.9";
	CHECK(write_(h, 0, "boot", 4) == FT_NOT_FOUND);

	/* a second peer's OPEN never sees BUSY (spec: one write at a time per server, 6 for a
	   second OPEN); the first one's write is silently ended */
	CHECK(login(pw) == FT_OK && open_("/boot/rc", 4, ft_crc32(0, "boot", 4)) == FT_OK);
	who = "6.6";
	int s = open_("/cfg/user/z", 1, 0);
	printf("  INFO: a 2nd peer's OPEN while the 1st writes: status %d (spec 3: 6 busy; 2: a new "
	       "peer ends the write)\n",
	       s);
}

static void t_limits_and_fuzz(void)
{
	fresh();
	/* LIST: many long names, every answer within 160, all names come out exactly once */
	char p[FT_PATH_MAX];
	int made = 0;

	for (int i = 0; i < 30; i++) {
		snprintf(p, sizeof(p), "/cfg/user/%02d_%.*s", i, 40 + (i % 13), "nnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnnn");
		if (strlen(p) < FT_PATH_MAX && mk(p, FT_KIND_FILE)) {
			made++;
		}
	}
	int got = 0, rounds = 0;
	uint16_t idx = 0;

	while (rounds++ < 100) {
		CHECK(list_("/cfg/user", idx) == FT_OK);
		uint8_t n = a[4];
		int o = 5;

		for (int i = 0; i < n; i++) {
			CHECK(o + 6 + a[o + 5] <= an);
			o += 6 + a[o + 5];
			got++;
		}
		CHECK(o == an);
		uint16_t next = (uint16_t)((a[2] << 8) | a[3]);

		if (next == 0xFFFF) {
			break;
		}
		CHECK(n > 0 && next > idx);
		idx = next;
	}
	CHECK(got == made + 2); /* + a and sub */
	if (got != made + 2) {
		printf("  LIST gave %d names, %d made\n", got, made + 2);
	}

	/* a name longer than one answer can hold: cut, never past 160 */
	memset(p, 0, sizeof(p));

	/* random requests: never past 160, never a crash (ASan) */
	srand(7);
	for (int i = 0; i < 300000; i++) {
		qn = (unsigned)(rand() % 170);
		for (unsigned j = 0; j < qn; j++) {
			q[j] = (uint8_t)rand();
		}
		if (qn > 0) {
			q[0] = (uint8_t)(rand() % 12);
			if (qn > 1 && (rand() & 1)) {
				/* a plausible path */
				const char *ps[] = {"/cfg/user/a", "/cfg/user", "/boot/rc", "/", "/cfg/user/big"};
				const char *s = ps[rand() % 5];
				unsigned l = (unsigned)strlen(s);

				if (1 + 1 + l <= qn) {
					q[1] = (uint8_t)l;
					memcpy(q + 2, s, l);
				}
			}
		}
		who = (rand() & 3) ? "1.2.3" : "4.5";
		now += (uint32_t)(rand() % 1000);
		go();
	}
	CHECK(find("/boot/rc") && file_is("/boot/rc", "echo boot\n", 10)); /* never changed without login */
	CHECK(find("/cfg/secret") != NULL);
}

int main(void)
{
	t_paths();
	t_free_dir_edges();
	t_login();
	t_writes();
	t_protected();
	t_two_peers();
	t_limits_and_fuzz();
	TEST_END("ft attack");
}
