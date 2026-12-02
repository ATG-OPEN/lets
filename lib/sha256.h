/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file sha256.h
 * @brief SHA-256 (FIPS 180-4) and HMAC-SHA256 (RFC 2104), small: plain C99, no malloc, no tables
 *        in RAM.
 *
 * @code
 * uint8_t d[SHA256_SIZE];
 * sha256("abc", 3, d);                              // ba7816bf...
 *
 * uint8_t mac[SHA256_SIZE];
 * hmac_sha256("key", 3, msg, n, mac);
 *
 * // a key kept without the key itself: two hash states (64 B), then any number of MACs
 * hmac_sha256_key_t k;
 * hmac_sha256_key(&k, password, strlen(password));
 * hmac_sha256_mac(&k, nonce, 16, mac);
 * if (sha256_equal(mac, given, SHA256_SIZE)) ...    // constant time
 * @endcode
 *
 * A message may be up to 2^32 - 1 bytes. The stack takes about 100 B (a 16-word schedule).
 */

#ifndef SHA256_H
#define SHA256_H

#include <stdint.h>
#include <stddef.h>

#define SHA256_SIZE	  32u /**< Bytes of a digest. */
#define SHA256_BLOCK_SIZE 64u /**< Bytes of a block (and of an HMAC key's pad). */

/** A hash being computed. Start it with sha256_init(). */
typedef struct {
	uint32_t h[8];			 /**< The state. */
	uint32_t len;			 /**< Bytes hashed so far. */
	uint8_t buf[SHA256_BLOCK_SIZE];	 /**< The block being filled. */
} sha256_t;

/** @brief Starts a hash. */
void sha256_init(sha256_t *s);

/** @brief Adds @p n bytes. */
void sha256_update(sha256_t *s, const void *data, size_t n);

/** @brief Ends the hash: the digest into @p out (SHA256_SIZE bytes). @p s must be started again. */
void sha256_final(sha256_t *s, uint8_t *out);

/** @brief The digest of @p n bytes, in one call. */
void sha256(const void *data, size_t n, uint8_t *out);

/**
 * An HMAC-SHA256 key, prepared: the states after the inner and outer pads (64 B). It does not
 * hold the key, and the key cannot be read back from it.
 */
typedef struct {
	uint32_t in[8];	 /**< State after key XOR ipad. */
	uint32_t out[8]; /**< State after key XOR opad. */
} hmac_sha256_key_t;

/** @brief Prepares @p key of @p n bytes (longer than 64: hashed first, as RFC 2104 says). */
void hmac_sha256_key(hmac_sha256_key_t *k, const void *key, size_t n);

/** @brief HMAC-SHA256 of @p n bytes with a prepared key: SHA256_SIZE bytes into @p mac. */
void hmac_sha256_mac(const hmac_sha256_key_t *k, const void *msg, size_t n, uint8_t *mac);

/** @brief HMAC-SHA256 in one call. */
void hmac_sha256(const void *key, size_t key_n, const void *msg, size_t n, uint8_t *mac);

/** @brief Compares @p n bytes in a time that does not depend on where they differ. @return 1 same, 0 not. */
int sha256_equal(const void *a, const void *b, size_t n);

#endif /* SHA256_H */
