/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104): see sha256.h. */
#include "sha256.h"

#include <string.h>

static const uint32_t sha256_k[64] = {
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
	0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
	0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
	0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
	0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
	0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

static const uint32_t sha256_h0[8] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

static uint32_t ror(uint32_t x, unsigned int n)
{
	return (x >> n) | (x << (32u - n));
}

/* one block into the state; the schedule is kept as 16 words, rolled */
static void sha256_block(uint32_t *h, const uint8_t *p)
{
	uint32_t w[16], v[8];
	unsigned int i;

	for (i = 0; i < 16; i++) {
		w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) |
		       ((uint32_t)p[4 * i + 2] << 8) | p[4 * i + 3];
	}

	memcpy(v, h, sizeof(v));

	for (i = 0; i < 64; i++) {
		uint32_t x;

		if (i >= 16) {
			uint32_t a = w[(i + 1) & 15], b = w[(i + 14) & 15];

			x = (ror(a, 7) ^ ror(a, 18) ^ (a >> 3)) + (ror(b, 17) ^ ror(b, 19) ^ (b >> 10));
			w[i & 15] += x + w[(i + 9) & 15];
		}

		uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) +
			      ((v[4] & v[5]) ^ (~v[4] & v[6])) + sha256_k[i] + w[i & 15];
		uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) +
			      ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));

		memmove(v + 1, v, 7 * sizeof(uint32_t));
		v[4] += t1;
		v[0] = t1 + t2;
	}

	for (i = 0; i < 8; i++) {
		h[i] += v[i];
	}
}

void sha256_init(sha256_t *s)
{
	memcpy(s->h, sha256_h0, sizeof(s->h));
	s->len = 0;
}

void sha256_update(sha256_t *s, const void *data, size_t n)
{
	const uint8_t *p = data;

	while (n > 0) {
		unsigned int used = s->len & (SHA256_BLOCK_SIZE - 1u);
		unsigned int k = SHA256_BLOCK_SIZE - used;

		if (k > n) {
			k = (unsigned int)n;
		}

		memcpy(s->buf + used, p, k);
		s->len += k;
		p += k;
		n -= k;

		if (used + k == SHA256_BLOCK_SIZE) {
			sha256_block(s->h, s->buf);
		}
	}
}

void sha256_final(sha256_t *s, uint8_t *out)
{
	uint32_t bits_hi = s->len >> 29, bits_lo = s->len << 3;
	unsigned int used = s->len & (SHA256_BLOCK_SIZE - 1u), i;

	s->buf[used++] = 0x80;

	if (used > SHA256_BLOCK_SIZE - 8u) {
		memset(s->buf + used, 0, SHA256_BLOCK_SIZE - used);
		sha256_block(s->h, s->buf);
		used = 0;
	}

	memset(s->buf + used, 0, SHA256_BLOCK_SIZE - 8u - used);

	for (i = 0; i < 4; i++) {
		s->buf[56 + i] = (uint8_t)(bits_hi >> (24 - 8 * i));
		s->buf[60 + i] = (uint8_t)(bits_lo >> (24 - 8 * i));
	}

	sha256_block(s->h, s->buf);

	for (i = 0; i < 32; i++) {
		out[i] = (uint8_t)(s->h[i >> 2] >> (24 - 8 * (i & 3)));
	}
}

void sha256(const void *data, size_t n, uint8_t *out)
{
	sha256_t s;

	sha256_init(&s);
	sha256_update(&s, data, n);
	sha256_final(&s, out);
}

/* the state after one block of key XOR pad */
static void hmac_pad(uint32_t *h, const uint8_t *key, uint8_t pad)
{
	uint8_t b[SHA256_BLOCK_SIZE];

	for (unsigned int i = 0; i < SHA256_BLOCK_SIZE; i++) {
		b[i] = key[i] ^ pad;
	}

	memcpy(h, sha256_h0, 8 * sizeof(uint32_t));
	sha256_block(h, b);
	memset(b, 0, sizeof(b));
}

void hmac_sha256_key(hmac_sha256_key_t *k, const void *key, size_t n)
{
	uint8_t k0[SHA256_BLOCK_SIZE];

	memset(k0, 0, sizeof(k0));

	if (n > SHA256_BLOCK_SIZE) {
		sha256(key, n, k0);
	} else if (n > 0) {
		memcpy(k0, key, n);
	}

	hmac_pad(k->in, k0, 0x36);
	hmac_pad(k->out, k0, 0x5c);
	memset(k0, 0, sizeof(k0));
}

void hmac_sha256_mac(const hmac_sha256_key_t *k, const void *msg, size_t n, uint8_t *mac)
{
	sha256_t s;

	memcpy(s.h, k->in, sizeof(s.h));
	s.len = SHA256_BLOCK_SIZE;
	sha256_update(&s, msg, n);
	sha256_final(&s, mac);

	memcpy(s.h, k->out, sizeof(s.h));
	s.len = SHA256_BLOCK_SIZE;
	sha256_update(&s, mac, SHA256_SIZE);
	sha256_final(&s, mac);
}

void hmac_sha256(const void *key, size_t key_n, const void *msg, size_t n, uint8_t *mac)
{
	hmac_sha256_key_t k;

	hmac_sha256_key(&k, key, key_n);
	hmac_sha256_mac(&k, msg, n, mac);
	memset(&k, 0, sizeof(k));
}

int sha256_equal(const void *a, const void *b, size_t n)
{
	const volatile uint8_t *x = a, *y = b;
	uint8_t d = 0;

	for (size_t i = 0; i < n; i++) {
		d |= (uint8_t)(x[i] ^ y[i]);
	}

	return d == 0;
}
