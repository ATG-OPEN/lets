/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* ft, file transfer (port 224): the protocol server, see ft.h and the DRN v2 spec ft.md. */
#include "ft.h"
#include "sha256.h"

#include <string.h>

/* ------------------------------ helpers ------------------------------ */

static uint32_t get32(const uint8_t *p)
{
	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

uint32_t ft_crc32(uint32_t crc, const void *data, unsigned int n)
{
	const uint8_t *p = data;

	crc = ~crc;

	while (n--) {
		crc ^= *p++;

		for (int k = 0; k < 8; k++) {
			crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
		}
	}

	return ~crc;
}

int ft_path(const char *in, unsigned int n, char *out)
{
	unsigned int o = 0, i = 0;

	if (n == 0 || in[0] != '/') {
		return -1;
	}

	while (i < n) {
		while (i < n && in[i] == '/') {
			i++;
		}

		unsigned int s = i;

		while (i < n && in[i] != '/') {
			uint8_t c = (uint8_t)in[i++];

			if (c < 0x20 || c == 0x7F) {
				return -1;
			}
		}

		unsigned int len = i - s;

		if (len == 0 || (len == 1 && in[s] == '.')) {
			continue;
		}

		if (len == 2 && in[s] == '.' && in[s + 1] == '.') {
			return -1;
		}

		if (o + 1 + len >= FT_PATH_MAX) {
			return -1;
		}

		out[o++] = '/';
		memcpy(out + o, in + s, len);
		o += len;
	}

	if (o == 0) {
		out[o++] = '/';
	}

	out[o] = '\0';

	return 0;
}

int ft_temp_path(const char *target, uint32_t size, uint32_t crc, char *out)
{
	static const char hex[] = "0123456789abcdef";
	const char *slash = strrchr(target, '/');
	unsigned int dir = (unsigned int)(slash - target) + 1u; /* with the '/' */
	uint8_t b[8];

	if (slash == NULL || dir + 12u >= FT_PATH_MAX) {
		return -1;
	}

	put32(b, size);
	put32(b + 4, crc);

	uint32_t h = ft_crc32(ft_crc32(0, target, (unsigned int)strlen(target)), b, 8);

	memcpy(out, target, dir);
	out[dir] = '~';

	for (int k = 0; k < 8; k++) {
		out[dir + 1u + (unsigned int)k] = hex[(h >> (28 - 4 * k)) & 15u];
	}

	memcpy(out + dir + 9u, ".ft", 4);

	return 0;
}

/* ------------------------------ the server ------------------------------ */

void ft_init(ft_t *ft, const ft_ops_t *ops, void *ctx, const char *free_dir)
{
	memset(ft, 0, sizeof(*ft));
	ft->ops = ops;
	ft->ctx = ctx;
	ft->free_dir = (free_dir != NULL) ? free_dir : "";
}

/* the open write ends; a device is closed (its write is not finished: /dev/fw keeps no image) */
static void ft_drop(ft_t *ft)
{
	if (ft->handle != 0 && ft->dev) {
		ft->ops->dev_close(ft->ctx);
	}

	ft->dev = 0;
	ft->handle = 0;
}

/* the login, the nonce and the open write end (the temporary file stays) */
static void ft_end(ft_t *ft)
{
	ft->logged = 0;
	ft->nonce_ok = 0;
	ft_drop(ft);
}

/* a path under the free directory: @self, the free directory itself counts too */
static int ft_free(const ft_t *ft, const char *path, int self)
{
	const char *f = ft->free_dir;
	size_t n = strlen(f);

	if (n == 0) {
		return 0;
	}

	if (n == 1) { /* "/": everything */
		return self || path[1] != '\0';
	}

	if (strncmp(path, f, n) != 0) {
		return 0;
	}

	return (path[n] == '/') || (self && path[n] == '\0');
}

/* may the peer reach @path (@write: change it)? */
static int ft_allowed(ft_t *ft, const char *path, int write)
{
	return ft->logged || ft_free(ft, path, !write);
}

/* a request being parsed */
typedef struct {
	const uint8_t *p;
	unsigned int n;
	int bad; /* ran past the end */
} ft_in_t;

static const uint8_t *ft_take(ft_in_t *in, unsigned int k)
{
	if (in->bad || in->n < k) {
		in->bad = 1;
		return NULL;
	}

	const uint8_t *p = in->p;

	in->p += k;
	in->n -= k;

	return p;
}

static uint8_t ft_u8(ft_in_t *in)
{
	const uint8_t *p = ft_take(in, 1);

	return p ? *p : 0;
}

/* a str8 path, normalized into @out: 0, -1 a bad path (in->bad: too short) */
static int ft_str_path(ft_in_t *in, char *out)
{
	uint8_t len = ft_u8(in);
	const uint8_t *p = ft_take(in, len);

	return (p == NULL) ? -1 : ft_path((const char *)p, len, out);
}

static int ft_status(uint8_t *a, uint8_t status)
{
	a[1] = status;
	return 2;
}

static int ft_identify(uint8_t *a)
{
	static const uint8_t id[] = {0x80, 9, 'a', 'm', '.', 'a', 't', 'g', '.', 'f', 't',
				     0x01, 0x00, 1, 5, 'F', 'i', 'l', 'e', 's'};

	memcpy(a, id, sizeof(id));

	return (int)sizeof(id);
}

static int ft_challenge(ft_t *ft, uint32_t now, uint8_t *a)
{
	/* brute pacing: one guess per FT_LOGIN_DELAY_MS, for every peer (a guesser has many) */
	if (ft->failed) {
		if ((uint32_t)(now - ft->failed_at) < FT_LOGIN_DELAY_MS) {
			return ft_status(a, FT_REFUSED);
		}

		ft->failed = 0;
	}

	/* SHA-256 of a counter, the clock, the peer and the glue's noise (chip id, timer bits) */
	uint8_t b[8 + 16];
	uint8_t d[SHA256_SIZE];
	sha256_t s;

	put32(b, ++ft->counter);
	put32(b + 4, now);
	ft->ops->noise(ft->ctx, b + 8, 16);

	sha256_init(&s);
	sha256_update(&s, b, sizeof(b));
	sha256_update(&s, ft->peer, strlen(ft->peer));
	sha256_update(&s, ft->nonce, sizeof(ft->nonce)); /* the one before */
	sha256_final(&s, d);

	memcpy(ft->nonce, d, FT_NONCE_SIZE);
	ft->nonce_at = now;
	ft->nonce_ok = 1;

	a[1] = FT_OK;
	memcpy(a + 2, ft->nonce, FT_NONCE_SIZE);

	return 2 + FT_NONCE_SIZE;
}

static int ft_login(ft_t *ft, uint32_t now, const uint8_t *mac, uint8_t *a)
{
	uint8_t want[FT_MAC_SIZE];
	int fresh = ft->nonce_ok && (uint32_t)(now - ft->nonce_at) <= FT_NONCE_MS;

	ft->nonce_ok = 0; /* one LOGIN per nonce, right or wrong */
	ft->logged = 0;

	if (!fresh) {
		return ft_status(a, FT_REFUSED);
	}

	int r = ft->ops->mac(ft->ctx, ft->nonce, FT_NONCE_SIZE, want);

	if (r != 0) {
		/* no password to check against (never "open"): outside the free directory nothing */
		memset(want, 0, sizeof(want));
		return ft_status(a, FT_IO);
	}
	ft->logged = (uint8_t)sha256_equal(want, mac, FT_MAC_SIZE);

	memset(want, 0, sizeof(want));

	if (!ft->logged) {
		ft->failed = 1;
		ft->failed_at = now;
	}

	return ft_status(a, ft->logged ? FT_OK : FT_REFUSED);
}

static int ft_stat(ft_t *ft, const char *path, uint8_t *a)
{
	uint8_t kind = FT_KIND_NONE;
	uint32_t size = 0;
	int r = ft->ops->stat(ft->ctx, path, &kind, &size);

	if (r < 0) {
		kind = FT_KIND_NONE;
		size = 0;
	}

	a[1] = (r < 0) ? FT_NOT_FOUND : FT_OK;
	a[2] = kind;
	put32(a + 3, size);

	return 7;
}

static int ft_list(ft_t *ft, const char *dir, uint16_t index, uint8_t *a)
{
	uint8_t kind;
	uint32_t size;
	unsigned int o = 5;
	uint8_t n = 0;

	if (ft->ops->stat(ft->ctx, dir, &kind, &size) < 0) {
		return ft_status(a, FT_NOT_FOUND);
	}

	if (kind != FT_KIND_DIR) {
		return ft_status(a, FT_BAD_PATH);
	}

	for (;;) {
		unsigned int room = FT_MSG_MAX - o;

		if (index == 0xFFFFu || room < 7u) {
			break;
		}

		/* the name straight into the answer, after kind, size and its length */
		unsigned int max = room - 6u;
		int len = ft->ops->entry(ft->ctx, dir, index, &kind, &size, (char *)a + o + 6, max);

		if (len < 0) {
			index = 0xFFFFu;
			break;
		}

		if ((unsigned int)len > max) {
			if (n > 0) {
				break; /* in the next answer */
			}

			len = (int)max; /* alone and still too long: cut */
		}

		a[o] = kind;
		put32(a + o + 1, size);
		a[o + 5] = (uint8_t)len;
		o += 6u + (unsigned int)len;
		n++;
		index++;
	}

	a[1] = FT_OK;
	a[2] = (uint8_t)(index >> 8);
	a[3] = (uint8_t)index;
	a[4] = n;

	return (int)o;
}

static int ft_read(ft_t *ft, const char *path, uint32_t offset, uint8_t len, uint8_t *a)
{
	uint8_t kind;
	uint32_t size;

	if (ft->ops->stat(ft->ctx, path, &kind, &size) < 0) {
		return ft_status(a, FT_NOT_FOUND);
	}

	if (kind != FT_KIND_FILE) {
		return ft_status(a, FT_BAD_PATH);
	}

	unsigned int k = (len > FT_DATA_MAX) ? FT_DATA_MAX : len;
	int r = (offset >= size) ? 0 : ft->ops->read(ft->ctx, path, offset, a + 6, k);

	if (r < 0) {
		return ft_status(a, FT_IO);
	}

	a[1] = FT_OK;
	put32(a + 2, offset);

	return 6 + r;
}

static int ft_open(ft_t *ft, const char *path, uint32_t size, uint32_t crc, uint8_t *a)
{
	char temp[FT_PATH_MAX];
	uint8_t kind;
	uint32_t have;

	if (ft->handle != 0) {
		return ft_status(a, FT_BUSY);
	}

	if (strcmp(path, "/") == 0 || ft_temp_path(path, size, crc, temp) < 0) {
		return ft_status(a, FT_BAD_PATH);
	}

	/* a name the file system cannot keep: refused now, not at CLOSE after all the data */
	if (ft->ops->name_max != 0 && strlen(strrchr(path, '/') + 1) > ft->ops->name_max) {
		return ft_status(a, FT_BAD_PATH);
	}

	/* a device node: written in place from 0 (no temporary file, rename or resume) */
	int dev = (ft->ops->dev_open != NULL) ? ft->ops->dev_open(ft->ctx, path) : 0;

	if (dev < 0) {
		return ft_status(a, FT_IO);
	}

	uint32_t resume = 0; /* a device: from 0 */

	if (dev == 1) {
		goto take;
	}

	if (ft->ops->stat(ft->ctx, path, &kind, &have) == 0 && kind != FT_KIND_FILE) {
		return ft_status(a, FT_BAD_PATH);
	}

	/* its directory must be there */
	char *slash = strrchr(temp, '/');

	*slash = '\0';

	int dir_ok = (slash == temp) ||
		     (ft->ops->stat(ft->ctx, temp, &kind, &have) == 0 && kind == FT_KIND_DIR);

	*slash = '/';

	if (!dir_ok) {
		return ft_status(a, FT_NOT_FOUND);
	}

	/* a temporary file of this path, size and CRC (by its name): resume after what it holds */
	if (ft->ops->stat(ft->ctx, temp, &kind, &have) == 0) {
		if (kind == FT_KIND_FILE && have <= size) {
			resume = have;
		} else if (kind != FT_KIND_FILE || ft->ops->remove(ft->ctx, temp) < 0) {
			return ft_status(a, FT_IO);
		}
	}

take: /* the handle, for a file and a device alike */
	if (++ft->handles == 0) {
		ft->handles = 1;
	}

	ft->handle = ft->handles;
	ft->size = size;
	ft->crc = crc;
	ft->done = resume;
	ft->dev = (uint8_t)(dev == 1);
	ft->dev_crc = 0;
	strcpy(ft->target, path);

	a[1] = FT_OK;
	a[2] = ft->handle;
	put32(a + 3, resume);

	return 7;
}

static int ft_write(ft_t *ft, uint8_t handle, uint32_t offset, const uint8_t *data, unsigned int k,
		    uint8_t *a)
{
	char temp[FT_PATH_MAX];
	uint8_t status = FT_OK;

	if (handle == 0 || handle != ft->handle) {
		return ft_status(a, FT_NOT_FOUND);
	}

	if (offset >= ft->done) {
		/* the next chunk (a repeated one, already written, is only answered again) */
		if (offset != ft->done || k > FT_DATA_MAX || k > ft->size - ft->done) {
			status = FT_BAD_PATH;
		} else if (k > 0) {
			int r;

			if (ft->dev) {
				r = ft->ops->dev_write(ft->ctx, data, k);
				if (r > 0) {
					ft->dev_crc = ft_crc32(ft->dev_crc, data, (unsigned int)r);
				}
			} else {
				ft_temp_path(ft->target, ft->size, ft->crc, temp);
				r = ft->ops->write(ft->ctx, temp, offset, data, k);
			}

			if (r < 0) {
				status = FT_IO;
			} else {
				ft->done += (uint32_t)r;
				status = ((unsigned int)r < k) ? FT_NO_SPACE : FT_OK;
			}
		}
	}

	a[1] = status;
	put32(a + 2, ft->done);

	return 6;
}

static int ft_close(ft_t *ft, uint8_t handle, uint8_t *a)
{
	char temp[FT_PATH_MAX];
	uint8_t kind;
	uint32_t size, crc = 0, at = 0;

	if (handle == 0 || handle != ft->handle) {
		return ft_status(a, FT_NOT_FOUND);
	}

	if (ft->dev) {
		/* a device: what was written stays written; the CRC says whether it was all of it */
		int closed = ft->ops->dev_close(ft->ctx);

		ft->dev = 0;
		ft->handle = 0;
		if (ft->done != ft->size || ft->dev_crc != ft->crc) {
			return ft_status(a, FT_CRC);
		}

		return ft_status(a, (closed < 0) ? FT_IO : FT_OK);
	}

	ft->handle = 0;
	ft_temp_path(ft->target, ft->size, ft->crc, temp);

	if (ft->ops->stat(ft->ctx, temp, &kind, &size) < 0) {
		/* nothing written: an empty file is created here */
		if (ft->size != 0 || ft->ops->write(ft->ctx, temp, 0, a, 0) < 0) {
			return ft_status(a, (ft->size != 0) ? FT_CRC : FT_IO);
		}

		size = 0;
	}

	/* the CRC of the whole temporary file, read through the answer's buffer */
	while (at < size) {
		int r = ft->ops->read(ft->ctx, temp, at, a, FT_MSG_MAX);

		if (r <= 0) {
			return ft_status(a, FT_IO); /* it stays: a resume may still finish it */
		}

		crc = ft_crc32(crc, a, (unsigned int)r);
		at += (uint32_t)r;
	}

	if (size != ft->size || crc != ft->crc) {
		ft->ops->remove(ft->ctx, temp);
		return ft_status(a, FT_CRC);
	}

	return ft_status(a, ft->ops->rename(ft->ctx, temp, ft->target) < 0 ? FT_IO : FT_OK);
}

static int ft_error(uint8_t *a, uint8_t type, uint8_t code)
{
	a[0] = FT_ERROR;
	a[1] = type;
	a[2] = code;

	return 3;
}

int ft_request(ft_t *ft, const char *peer, uint32_t now, const uint8_t *req, unsigned int n,
	       uint8_t *a)
{
	char path[FT_PATH_MAX];

	if (n == 0) {
		return 0;
	}

	if (peer == NULL) {
		peer = "";
	}

	/* a peer name ft->peer cannot hold (FT_PEER_MAX - 1 characters): refused, nothing changed.
	   Kept cut it never matched again (each request ended the login and an open write), and a
	   shorter compare would let two peers of the same first 63 characters share one login */
	if (strlen(peer) >= FT_PEER_MAX) {
		a[0] = (uint8_t)(req[0] | 0x80u);
		return ft_status(a, FT_REFUSED);
	}

	/* a new peer, or a long silence: what the last one had ends */
	if (strncmp(peer, ft->peer, FT_PEER_MAX) != 0 || (uint32_t)(now - ft->heard) > FT_IDLE_MS) {
		ft_end(ft);
		strncpy(ft->peer, peer, FT_PEER_MAX - 1);
		ft->peer[FT_PEER_MAX - 1] = '\0';
	}

	ft->heard = now;

	uint8_t type = req[0];
	ft_in_t in = {req + 1, n - 1, 0};
	int r = 0, p = 0;

	a[0] = (uint8_t)(type | 0x80u);

	/* the fields; a path is checked for access only once the request is whole */
	switch (type) {
	case FT_IDENTIFY:
	case FT_CHALLENGE:
	case FT_LOGOUT:
		break;
	case FT_LOGIN:
		ft_take(&in, FT_MAC_SIZE);
		break;
	case FT_STAT:
	case FT_DELETE:
		p = ft_str_path(&in, path);
		break;
	case FT_LIST:
		p = ft_str_path(&in, path);
		ft_take(&in, 2);
		break;
	case FT_READ:
		p = ft_str_path(&in, path);
		ft_take(&in, 5);
		break;
	case FT_OPEN:
		p = ft_str_path(&in, path);
		ft_take(&in, 8);
		break;
	case FT_WRITE:
		ft_take(&in, 5);
		break;
	case FT_CLOSE:
		ft_take(&in, 1);
		break;
	default:
		return ft_error(a, type, 1);
	}

	if (in.bad) {
		return ft_error(a, type, 2);
	}

	if (p < 0) {
		return ft_status(a, FT_BAD_PATH);
	}

	const uint8_t *f = req + 1; /* the fields again, now known to be there */
	int change = (type == FT_OPEN || type == FT_DELETE);

	switch (type) {
	case FT_STAT:
	case FT_LIST:
	case FT_READ:
	case FT_OPEN:
	case FT_DELETE:
		if (!ft_allowed(ft, path, change)) {
			return ft_status(a, FT_REFUSED);
		}

		f += 1u + f[0]; /* after the path */
		break;
	default:
		break;
	}

	switch (type) {
	case FT_IDENTIFY:
		r = ft_identify(a);
		break;
	case FT_CHALLENGE:
		r = ft_challenge(ft, now, a);
		break;
	case FT_LOGIN:
		r = ft_login(ft, now, f, a);
		break;
	case FT_LOGOUT:
		ft_end(ft);
		r = ft_status(a, FT_OK);
		break;
	case FT_STAT:
		r = ft_stat(ft, path, a);
		break;
	case FT_LIST:
		r = ft_list(ft, path, (uint16_t)((f[0] << 8) | f[1]), a);
		break;
	case FT_READ:
		r = ft_read(ft, path, get32(f), f[4], a);
		break;
	case FT_OPEN:
		r = ft_open(ft, path, get32(f), get32(f + 4), a);
		break;
	case FT_WRITE:
		r = ft_write(ft, f[0], get32(f + 1), f + 5, n - 6u, a);
		break;
	case FT_CLOSE:
		r = ft_close(ft, f[0], a);
		a[0] = 0x80u | FT_CLOSE; /* the answer's buffer held the file */
		break;
	case FT_DELETE: {
		uint8_t kind;
		uint32_t size;

		if (ft->ops->stat(ft->ctx, path, &kind, &size) < 0) {
			r = ft_status(a, FT_NOT_FOUND);
		} else if (ft->handle != 0 && strcmp(path, ft->target) == 0) {
			r = ft_status(a, FT_BUSY);
		} else {
			r = ft_status(a, ft->ops->remove(ft->ctx, path) < 0 ? FT_IO : FT_OK);
		}
		break;
	}
	default:
		break;
	}

	return r;
}
