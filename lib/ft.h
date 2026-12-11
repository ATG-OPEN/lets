/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file ft.h
 * @brief ft, file transfer (DRN port 224): the protocol, as a server that turns one request into
 *        one answer. No I/O, no clock, no malloc, plain C99.
 *
 * The contract is the DRN v2 spec `docs/v2/ft.md`. In short: a request is a type byte and its
 * fields, an answer is `type | 0x80`, a status byte and fields, big-endian, at most FT_MSG_MAX
 * (160) bytes. Files under the free directory are read, written and deleted without a password;
 * everything else (also LIST, READ and STAT) needs LOGIN: CHALLENGE gives a 16-byte nonce, LOGIN
 * sends HMAC-SHA256(key = the password, message = the nonce). The password itself is the node's
 * (on LETS: the shell's, `passwd`) and is reached only through ft_ops_t.mac. A node is never
 * open: without a password to check (mac answers 1) LOGIN fails and only the free directory is
 * reachable.
 *
 * A file is written to a temporary file next to it, `~XXXXXXXX.ft` (8 hex digits of the CRC-32
 * of the target path, its size and its CRC: a resume finds it by name), and replaces the target
 * with one rename when the CRC-32 of the whole temporary file is right.
 *
 * A device node (ft_ops_t.dev_open says which: a firmware partition `/dev/fw`, a tty) is written
 * in place instead: from byte 0, in order, no temporary file, no rename, no resume (OPEN answers
 * 0 done: the client starts again from 0); CLOSE compares the CRC-32 of the bytes written.
 *
 * The glue (a LETS program, a Linux program, a phone) gives the file operations (ft_ops_t),
 * calls ft_request() for each message with the sender (the peer) and the time, and sends the
 * answer back to that sender:
 *
 * @code
 * static ft_t ft;
 * ft_init(&ft, &my_ops, my_ctx, "/cfg/user");
 * ...
 * int n = ft_request(&ft, peer, now_ms, req, req_len, answer);   // answer: FT_MSG_MAX bytes
 * if (n > 0)
 *         send(answer, n);
 * @endcode
 *
 * Server state: one login (its peer, ended by LOGOUT, a request from another peer or
 * FT_IDLE_MS without a request), one nonce (single use, FT_NONCE_MS), one open write, and the
 * time of the last wrong LOGIN (no CHALLENGE for FT_LOGIN_DELAY_MS after it).
 */

#ifndef FT_H
#define FT_H

#include <stdint.h>

#define FT_PORT	      224u    /**< The DRN port of ft. */
#define FT_MSG_MAX    160u    /**< Longest request or answer, on every transport. */
#define FT_PATH_MAX   64u     /**< Longest normalized path, with its 0. */
#define FT_PEER_MAX   64u     /**< Longest peer name (a DRN path as text), with its 0. */
#define FT_NONCE_SIZE 16u     /**< Bytes of a CHALLENGE nonce. */
#define FT_MAC_SIZE   32u     /**< Bytes of the LOGIN HMAC-SHA256. */
#define FT_DATA_MAX   154u    /**< Most data bytes of a READ answer or a WRITE request. */
#define FT_IDLE_MS    600000u /**< A login or an open write ends after this without a request. */
#define FT_NONCE_MS   30000u  /**< A nonce is good this long, and for one LOGIN. */
/**
 * After a wrong LOGIN, every CHALLENGE answers 1 (refused, no nonce) this long, whoever asks:
 * one password guess per 2 s, as the shell's SHELL_PASSWORD_DELAY (the same password).
 */
#define FT_LOGIN_DELAY_MS 2000u

/** Request types (answers: | 0x80; 0xFF: the request could not be parsed). */
enum ft_type {
	FT_IDENTIFY = 0x00,
	FT_LOGIN = 0x01,
	FT_STAT = 0x02,
	FT_LIST = 0x03,
	FT_READ = 0x04,
	FT_OPEN = 0x05,
	FT_WRITE = 0x06,
	FT_CLOSE = 0x07,
	FT_DELETE = 0x08,
	FT_LOGOUT = 0x09,
	FT_CHALLENGE = 0x0A,
	FT_ERROR = 0xFF, /**< `FF type code`: code 1 unknown type, 2 too short. */
};

/** Status byte of an answer. */
enum ft_status {
	FT_OK = 0,
	FT_REFUSED = 1,	  /**< Login needed, or a wrong / old / used nonce or MAC. */
	FT_NOT_FOUND = 2, /**< No such file, directory or write handle. */
	FT_NO_SPACE = 3,
	FT_BAD_PATH = 4,  /**< Bad path, '..', too long, a directory where a file is wanted, ... */
	FT_CRC = 5,	  /**< CLOSE: the file's CRC-32 is wrong; the temporary file is deleted. */
	FT_BUSY = 6,	  /**< Another write is open. */
	FT_IO = 7,
};

/** What a path is (STAT, LIST). */
enum ft_kind { FT_KIND_NONE = 0, FT_KIND_FILE = 1, FT_KIND_DIR = 2 };

/**
 * The file operations the glue gives. Paths are normalized absolute paths ("/cfg/user/a").
 * Every function gets the @c ctx of ft_init().
 */
typedef struct {
	/** Kind (enum ft_kind) and size of @p path. @return 0, or -1 when it does not exist. */
	int (*stat)(void *ctx, const char *path, uint8_t *kind, uint32_t *size);
	/**
	 * Entry @p index (0, 1, ...) of the directory @p dir: its kind and size, and at most @p max
	 * bytes of its name into @p name (no 0 needed). @return the name's whole length, -1 after the
	 * last entry.
	 */
	int (*entry)(void *ctx, const char *dir, uint16_t index, uint8_t *kind, uint32_t *size,
		     char *name, unsigned int max);
	/** Up to @p n bytes of @p path from @p offset. @return bytes read (0 at the end), -1. */
	int (*read)(void *ctx, const char *path, uint32_t offset, void *buf, unsigned int n);
	/**
	 * Writes @p n bytes at @p offset (the file's end) of @p path, creating it when missing
	 * (@p n may be 0: only create). What it returns must be in the file after a reset, so that
	 * a transfer resumes. @return bytes written (fewer: no space), -1 on an error.
	 */
	int (*write)(void *ctx, const char *path, uint32_t offset, const void *buf, unsigned int n);
	/** Deletes a file (or an empty directory). @return 0, -1. */
	int (*remove)(void *ctx, const char *path);
	/** Renames @p from to @p to in the same directory, replacing @p to in one step. @return 0, -1. */
	int (*rename)(void *ctx, const char *from, const char *to);
	/**
	 * HMAC-SHA256(key = the node's password, @p msg of @p n bytes) into @p mac (FT_MAC_SIZE).
	 * @p msg NULL: only tells whether there is a password. @return 0 done (there is a password),
	 * 1 the node has no password, -1 an error. Anything but 0: LOGIN answers 7 (I/O) and only
	 * the free directory is reachable. A node without a password is never open.
	 */
	int (*mac)(void *ctx, const uint8_t *msg, unsigned int n, uint8_t *mac);
	/** Fills @p buf with @p n bytes that differ every call (the chip's id, timer bits...). */
	void (*noise)(void *ctx, uint8_t *buf, unsigned int n);
	/**
	 * The longest file name (the last part of a path, without its 0) the file system keeps;
	 * 0: no limit but FT_PATH_MAX. OPEN answers 4 for a longer name, before any data is sent
	 * (LETS: LETS_NAME_MAX - 1 = 15).
	 */
	unsigned int name_max;
	/**
	 * Optional (NULL: every path is a file). Opens @p path for an in-place write from its byte 0
	 * when it is a device node (the firmware update's /dev/fw: it must not get a temporary file,
	 * a rename or a resume). @return 1 a device, open now; 0 not a device (written as a file);
	 * -1 a device that does not open.
	 */
	int (*dev_open)(void *ctx, const char *path);
	/** The next @p n bytes to the open device. @return bytes written, -1 on an error. */
	int (*dev_write)(void *ctx, const void *buf, unsigned int n);
	/** Closes the open device. @return 0, -1 when its close failed (a device that checks there). */
	int (*dev_close)(void *ctx);
} ft_ops_t;

/** The server's state: zeroed by ft_init(), then only ft_request() changes it. */
typedef struct {
	const ft_ops_t *ops;	 /**< The file operations. */
	void *ctx;		 /**< Their argument. */
	const char *free_dir;	 /**< Normalized free directory, "" none (kept by the caller). */
	char peer[FT_PEER_MAX];	 /**< The peer of the last request. */
	uint32_t heard;		 /**< When the last request came (ms). */
	uint32_t counter;	 /**< Nonces made. */
	uint32_t nonce_at;	 /**< When the nonce was made. */
	uint8_t nonce[FT_NONCE_SIZE]; /**< The nonce LOGIN must answer. */
	uint8_t nonce_ok;	 /**< 1 while the nonce is unused. */
	uint8_t logged;		 /**< 1 after a good LOGIN. */
	uint8_t failed;		 /**< 1 after a wrong LOGIN, until FT_LOGIN_DELAY_MS passed. */
	uint8_t dev;		 /**< 1: the open write is a device, written in place (here: no padding). */
	uint32_t failed_at;	 /**< When the wrong LOGIN came. */
	uint8_t handle;		 /**< The open write's handle, 0 none. */
	uint8_t handles;	 /**< The last handle given. */
	uint32_t size;		 /**< The open write: the target's size... */
	uint32_t crc;		 /**< ... its CRC-32 ... */
	uint32_t done;		 /**< ... and the bytes in the temporary file (or the device). */
	uint32_t dev_crc;	 /**< The CRC-32 of the bytes written to it so far. */
	char target[FT_PATH_MAX]; /**< The open write's target. */
} ft_t;

/**
 * @brief Starts a server.
 * @param ft       The state.
 * @param ops      The file operations (kept by the caller).
 * @param ctx      Their first argument.
 * @param free_dir The free directory (normalized, e.g. "/cfg/user"; NULL or "": none). The
 *                 caller keeps the string; ft_path() normalizes one.
 */
void ft_init(ft_t *ft, const ft_ops_t *ops, void *ctx, const char *free_dir);

/**
 * @brief Answers one request.
 * @param ft     The state.
 * @param peer   Who sent it: a DRN sender path as text, or "" for the line of a tty.
 * @param now_ms A millisecond clock (it may wrap).
 * @param req    The request.
 * @param n      Its length.
 * @param answer Receives the answer: FT_MSG_MAX bytes.
 * @return The answer's length, 0 when there is none (an empty request).
 */
int ft_request(ft_t *ft, const char *peer, uint32_t now_ms, const uint8_t *req, unsigned int n,
	       uint8_t *answer);

/**
 * @brief Normalizes a path: absolute, '//' and '/./' collapsed, no '/' at the end ("/" stays),
 * no control bytes. Any '..' is refused.
 * @param in  The path, not 0-terminated.
 * @param n   Its length.
 * @param out FT_PATH_MAX bytes.
 * @return 0, or -1 (relative, '..', too long, a bad byte).
 */
int ft_path(const char *in, unsigned int n, char *out);

/** @brief CRC-32 (IEEE, zlib's), continued: start with 0. ft_crc32(0, "123456789", 9) = 0xCBF43926. */
uint32_t ft_crc32(uint32_t crc, const void *data, unsigned int n);

/**
 * @brief The temporary file of a write: `DIR/~XXXXXXXX.ft` next to the target, XXXXXXXX the
 * CRC-32 of the target path, its size and its CRC (big-endian).
 * @param target The target (normalized).
 * @param size   Its size.
 * @param crc    Its CRC-32.
 * @param out    FT_PATH_MAX bytes.
 * @return 0, -1 when it does not fit.
 */
int ft_temp_path(const char *target, uint32_t size, uint32_t crc, char *out);

#endif /* FT_H */
