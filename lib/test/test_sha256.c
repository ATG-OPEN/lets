/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* lib/sha256: FIPS 180-4 examples and RFC 4231 HMAC-SHA256 test cases. */
#include "../sha256.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails;

static void hex(const char *h, uint8_t *out, size_t *n)
{
	size_t k = 0;

	for (; h[0] && h[1]; h += 2) {
		unsigned int v;

		sscanf(h, "%2x", &v);
		out[k++] = (uint8_t)v;
	}

	if (n) {
		*n = k;
	}
}

static void check(const char *what, const uint8_t *got, const char *want, size_t n)
{
	uint8_t w[64];

	hex(want, w, NULL);

	if (memcmp(got, w, n) != 0) {
		printf("FAIL %s\n", what);
		fails++;
	}
}

static void digest(const char *what, const void *m, size_t n, const char *want)
{
	uint8_t d[32];

	sha256(m, n, d);
	check(what, d, want, 32);

	/* the same in pieces of every size */
	for (size_t step = 1; step < 70 && n > 0; step += 13) {
		sha256_t s;

		sha256_init(&s);

		for (size_t i = 0; i < n; i += step) {
			sha256_update(&s, (const uint8_t *)m + i, (n - i < step) ? n - i : step);
		}

		sha256_final(&s, d);
		check(what, d, want, 32);
	}
}

static void hmac(const char *what, const char *key_hex, const char *msg_hex, const char *want, size_t n)
{
	static uint8_t k[256], m[256];
	size_t kn, mn;
	uint8_t mac[32];
	hmac_sha256_key_t pk;

	hex(key_hex, k, &kn);
	hex(msg_hex, m, &mn);
	hmac_sha256(k, kn, m, mn, mac);
	check(what, mac, want, n);

	hmac_sha256_key(&pk, k, kn);
	hmac_sha256_mac(&pk, m, mn, mac);
	check(what, mac, want, n);
	hmac_sha256_mac(&pk, m, mn, mac); /* a prepared key is used again */
	check(what, mac, want, n);
}

static char *rep(const char *s, int times)
{
	static char b[1024];

	b[0] = 0;

	for (int i = 0; i < times; i++) {
		strcat(b, s);
	}

	return b;
}

int main(void)
{
	/* FIPS 180-4 examples (NIST CSRC "SHA256.pdf") */
	digest("empty", "", 0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
	digest("abc", "abc", 3, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
	digest("448 bits", "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 56,
	       "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
	digest("896 bits",
	       "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmnhijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
	       112, "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1");

	char *a = malloc(1000000);

	memset(a, 'a', 1000000);
	digest("million a", a, 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
	free(a);

	/* RFC 4231 */
	hmac("4231-1", rep("0b", 20), "4869205468657265",
	     "b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7", 32);
	hmac("4231-2", "4a656665", "7768617420646f2079612077616e7420666f72206e6f7468696e673f",
	     "5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843", 32);

	char msg[256];

	strcpy(msg, rep("dd", 50));
	hmac("4231-3", rep("aa", 20), msg,
	     "773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe", 32);
	strcpy(msg, rep("cd", 50));
	hmac("4231-4", "0102030405060708090a0b0c0d0e0f10111213141516171819", msg,
	     "82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b", 32);
	hmac("4231-5", rep("0c", 20), "546573742057697468205472756e636174696f6e",
	     "a3b6167473100ee06e0c796c2955552b", 16);

	char key[512];

	strcpy(key, rep("aa", 131));
	hmac("4231-6", key,
	     "54657374205573696e67204c6172676572205468616e20426c6f636b2d53697a65204b6579202d2048617368204b6579204669727374",
	     "60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54", 32);
	hmac("4231-7", key,
	     "5468697320697320612074657374207573696e672061206c6172676572207468616e20626c6f636b2d73697a65206b657920616e642061206c6172676572207468616e20626c6f636b2d73697a6520646174612e20546865206b6579206e6565647320746f20626520686173686564206265666f7265206265696e6720757365642062792074686520484d414320616c676f726974686d2e",
	     "9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2", 32);

	if (!sha256_equal("abc", "abc", 3) || sha256_equal("abc", "abd", 3)) {
		printf("FAIL equal\n");
		fails++;
	}

	if (fails) {
		return 1;
	}

	printf("sha256: ok\n");
	return 0;
}
