/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Firmware update (fwup.h, docs/fwup.md): /dev/fw, the inactive partition as a file, and the
 * `update` command. The chip's part is fwup_hw_*() (port/pic24/fwup.c).
 *
 * Two ways in, one code: bytes written to /dev/fw go through fw_take() (the header checked,
 * the payload hashed and programmed double word by double word, each read back; at the end the
 * header is kept in the partition's info page); `update FILE` checks FILE, then feeds it to
 * fw_take() too. Then, as a task, a step a call: the whole image hashed again from the flash,
 * the carried pages copied, the swap. The active partition is only ever written by
 * fwup_confirm(): one double word, the boot sequence word.
 */
#include "fwup.h"
#include "../lib/sha256.h"
#include "../kernel/task.h"
#include "../vfs/vfs.h"
#include "../bin/reboot.h"
#include "../bin/shell.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define FW_BLANK   0xFFFFFFul
#define FW_PAGES   256u /* pages in a partition at most (the erased map) */
#define FW_CHUNK   96u	/* bytes a job step reads, instructions x 3 */
#define FW_SHA_OFF 32u	/* the SHA-256 in the header */
#define FW_VER_OFF 64u	/* the version text */
#define FW_SEG_OFF 128u /* the segments */
#define FW_NONE	   0xFFFFFFFFul /* no such page */

/* job steps (fwup_t.step) */
enum { FW_STREAM, FW_CHECK, FW_WRITE, FW_VERIFY, FW_CARRY, FW_SWAP, FW_GO };

typedef struct {
	uint8_t hdr[FWUP_HEADER]; /* the image header, as in the file */
	sha256_t sha;
	uint32_t pos;		    /* image bytes taken */
	uint32_t addr;		    /* the next double word, in the partition */
	uint32_t left;		    /* instructions left in the segment */
	uint8_t seg;		    /* the segment */
	uint8_t n;		    /* bytes in dw */
	uint8_t dw[6];		    /* a double word being filled */
	uint8_t erased[FW_PAGES / 8]; /* pages erased by this image */
	int8_t err;		    /* errno of a failed image, 0 */
	bool done;		    /* the image is complete and its header kept */
	uint8_t step;		    /* FW_STREAM: /dev/fw; else the job's step */
	bool check_only;	    /* update -v */
	int fd;			    /* the job's file, -1 */
	uint32_t at;		    /* the job's progress */
	uint8_t buf[FW_CHUNK];
} fwup_t;

static const fwup_layout_t *fw_layout;
static fwup_chip_t fw_chip;
static bool fw_dual;		/* fwup_hw_chip() said yes */
static fwup_t *fw;		/* the image being written or the job, NULL */
static task_t *fw_task;		/* the job's task (it owns fw) */
static uint32_t fw_rpos;	/* /dev/fw read position */
static uint16_t fw_confirm_left; /* s until the trial confirms itself, 0: not counting */

static uint32_t le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint16_t le16(const uint8_t *p)
{
	return (uint16_t)(p[0] | (p[1] << 8));
}

/* an instruction word: 3 bytes, low first */
static uint32_t le24(const uint8_t *p)
{
	return p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
}

static uint32_t seg_addr(const uint8_t *h, unsigned i)
{
	return le32(h + FW_SEG_OFF + 8u * i);
}

static uint32_t seg_count(const uint8_t *h, unsigned i)
{
	return le32(h + FW_SEG_OFF + 8u * i + 4u);
}

static int fw_job(void *arg, uint64_t now);

/* fw, unless a killed job left it dangling. Only the task is looked at, never fw first: a killed
   job's block is freed (and maybe someone else's now). fw_task is set only while a job owns fw
   (NULL for a /dev/fw stream); its slot gone, or reused by another task, ends it */
static fwup_t *fw_get(void)
{
	if (fw != NULL && fw_task != NULL &&
	    (fw_task->state == TASK_UNUSED || fw_task->arg != fw || fw_task->entry != fw_job)) {
		fw = NULL;
		fw_task = NULL;
	}

	return fw;
}

/* ---- the boot sequence word ---- */

/* the boot sequence number of the partition at @base (0 or fw_chip.other), -1: none */
static int fw_seq(uint32_t base)
{
	uint32_t w = fwup_hw_read(base + fw_chip.seq);
	uint16_t b = (uint16_t)(w & 0xFFFu);

	return ((b ^ (uint16_t)(w >> 12)) & 0xFFFu) == 0xFFFu ? (int)b : -1;
}

static bool fw_seq_blank(uint32_t base)
{
	return fwup_hw_read(base + fw_chip.seq) == FW_BLANK &&
	       fwup_hw_read(base + fw_chip.seq + 2u) == FW_BLANK;
}

int fwup_confirm(void)
{
	if (!fw_dual) {
		return -1;
	}

	if (fw_seq(0) >= 0) {
		fw_confirm_left = 0;
		return 0;
	}

	if (!fw_seq_blank(0)) {
		return -1; /* half programmed: not again (ECC); a reset boots the other one */
	}

	int o = fw_seq(fw_chip.other);

	if (o == 0) {
		return -1;
	}

	uint32_t n = (o < 0) ? FWUP_SEQ_FIRST : (uint32_t)o - 1u;
	uint32_t w = n | ((~n & 0xFFFul) << 12);

	if (fwup_hw_program(fw_chip.seq, w, FW_BLANK) < 0 || fw_seq(0) != (int)n) {
		return -1;
	}

	fw_confirm_left = 0;

	return 0;
}

/* why the running firmware can't take an update now (an errno, a message), 0: it can */
static int fw_refused(const char **why)
{
	int s = fw_seq(0);

	if (!fw_dual) {
		*why = "the chip is not in dual partition mode";
		return ENOTSUP;
	}

	if (!fw_chip.can_swap) {
		*why = "BOOTSWP is disabled in the configuration bits";
		return ENOTSUP;
	}

	if (s < 0) {
		*why = "the running firmware is on trial: `update -c` first";
		return EBUSY;
	}

	if (s == 0) {
		*why = "no lower boot sequence number left";
		return ENOSPC;
	}

	return 0;
}

/* ---- the header ---- */

static bool fw_overlaps(uint32_t a, uint32_t end, uint32_t b, uint32_t size)
{
	return size > 0u && a < b + size && b < end;
}

static void fw_bytes(uint32_t addr, uint32_t off, uint8_t *b, unsigned n);

/* where an image keeps its header and its files: what its header says (flags bit 1, fwup.h),
   else the running firmware's own layout */
typedef struct {
	uint32_t info, carry, size;
} fw_where_t;

static void fw_where(const uint8_t *h, fw_where_t *w)
{
	if (le32(h + 12) & FWUP_FLAG_LAYOUT) {
		w->info = (uint32_t)le16(h + 26) * fw_chip.page;
		w->carry = (uint32_t)le16(h + 28) * fw_chip.page;
		w->size = (uint32_t)le16(h + 30) * fw_chip.page;
	} else {
		w->info = fw_layout->info;
		w->carry = fw_layout->carry;
		w->size = fw_layout->carry_size;
	}
}

/* is the header at @a (in the partition at @base) the one of the image there: an image that
   gives its layout names its own page; one that doesn't sits in the board's info page */
static bool fw_info_here(uint32_t base, uint32_t a)
{
	uint8_t h[32];

	fw_bytes(base + a, 0, h, sizeof(h));
	if (le32(h) != FWUP_MAGIC) {
		return false;
	}

	if (!(le32(h + 12) & FWUP_FLAG_LAYOUT)) {
		return a == fw_layout->info;
	}

	return (uint32_t)le16(h + 26) * fw_chip.page == a;
}

/* the info page of the image in the partition at @base (0 or fw_chip.other), FW_NONE: none.
   The board's own first, else every page (an image whose layout moved it) */
static uint32_t fw_info_of(uint32_t base)
{
	if (fw_info_here(base, fw_layout->info)) {
		return fw_layout->info;
	}

	for (uint32_t a = 0; a < fw_chip.span; a += fw_chip.page) {
		if (a != fw_layout->info && fw_info_here(base, a)) {
			return a;
		}
	}

	return FW_NONE;
}

/* a header this chip and board take: 0, or an errno with @why */
static int fw_check(const uint8_t *h, const char **why)
{
	uint32_t length = 0, end = 0, seq_page;
	unsigned count = le16(h + 24);
	fw_where_t w;

	if (le32(h) != FWUP_MAGIC || le16(h + 4) != FWUP_FORMAT || le16(h + 6) != FWUP_HEADER) {
		*why = "not a firmware image";
		return EINVAL;
	}

	if (le32(h + 8) != fw_chip.chip || !(le32(h + 12) & FWUP_FLAG_DUAL) ||
	    le32(h + 16) != fw_chip.span) {
		*why = "an image for another chip or partition mode";
		return ENODEV;
	}

	if (count == 0u || count > FWUP_SEGMENTS || memchr(h + FW_VER_OFF, 0, FWUP_VERSION) == NULL) {
		*why = "a bad header";
		return EINVAL;
	}

	/* its layout: the info page and the carried range inside the partition, apart, and both
	   off the boot sequence word's page */
	fw_where(h, &w);
	seq_page = fw_chip.seq - fw_chip.seq % fw_chip.page;
	if (w.info >= fw_chip.span || w.carry > fw_chip.span || w.size > fw_chip.span - w.carry ||
	    w.info == seq_page || fw_overlaps(seq_page, seq_page + fw_chip.page, w.carry, w.size) ||
	    fw_overlaps(w.info, w.info + fw_chip.page, w.carry, w.size) ||
	    (w.size == 0u && (le32(h + 12) & FWUP_FLAG_LAYOUT))) {
		*why = "a bad layout in the header";
		return EINVAL;
	}

	for (unsigned i = 0; i < count; i++) {
		uint32_t a = seg_addr(h, i), c = seg_count(h, i);

		/* a below the span first: span - a must not wrap (a header damaged in transit
		   reaches here on /dev/fw, its SHA-256 is known only at the end of the stream) */
		if ((a & 3u) || (c & 1u) || c == 0u || a < end || a >= fw_chip.span ||
		    c > (fw_chip.span - a) / 2u) {
			*why = "a segment out of the partition";
			return EFBIG;
		}

		end = a + 2u * c;

		if (fw_overlaps(a, end, w.info, fw_chip.page) || fw_overlaps(a, end, w.carry, w.size)) {
			*why = "a segment over the info page or /boot and /cfg";
			return EINVAL;
		}

		length += 3u * c;
	}

	if (length != le32(h + 20)) {
		*why = "a bad payload length";
		return EINVAL;
	}

	return 0;
}

/* the SHA-256 of the header with its SHA field zeroed */
static void fw_sha_header(sha256_t *s, const uint8_t *h)
{
	static const uint8_t zero[32] = {0};

	sha256_init(s);
	sha256_update(s, h, FW_SHA_OFF);
	sha256_update(s, zero, sizeof(zero));
	sha256_update(s, h + FW_SHA_OFF + 32u, FWUP_HEADER - FW_SHA_OFF - 32u);
}

static bool fw_sha_ok(fwup_t *f)
{
	uint8_t d[SHA256_SIZE];

	sha256_final(&f->sha, d);

	return sha256_equal(d, f->hdr + FW_SHA_OFF, SHA256_SIZE) != 0;
}

/* @n bytes from offset @off of the bytes packed 3 an instruction from @addr */
static void fw_bytes(uint32_t addr, uint32_t off, uint8_t *b, unsigned n)
{
	while (n-- > 0u) {
		*b++ = (uint8_t)(fwup_hw_read(addr + 2u * (off / 3u)) >> (8u * (off % 3u)));
		off++;
	}
}

/* ---- writing the inactive partition ---- */

static void fw_begin(fwup_t *f)
{
	f->pos = 0;
	f->n = 0;
	f->seg = 0;
	f->err = 0;
	f->done = false;
	memset(f->erased, 0, sizeof(f->erased));
}

/* the page of @a (in the partition) erased once for this image */
static int fw_page(fwup_t *f, uint32_t a)
{
	uint32_t p = a / fw_chip.page;

	if (a >= fw_chip.span || p >= FW_PAGES) {
		return -1; /* never outside the inactive partition, whatever the caller */
	}

	if (f->erased[p / 8u] & (1u << (p % 8u))) {
		return 0;
	}

	task_busy();

	if (fwup_hw_erase(fw_chip.other + p * fw_chip.page) < 0) {
		return -1;
	}

	f->erased[p / 8u] |= (uint8_t)(1u << (p % 8u));

	return 0;
}

/* a double word at @a of the inactive partition, erased first, read back */
static int fw_put(fwup_t *f, uint32_t a, uint32_t w0, uint32_t w1)
{
	uint32_t at = fw_chip.other + a;

	if (fw_page(f, a) < 0) {
		return -1;
	}

	if ((w0 & w1) != FW_BLANK && fwup_hw_program(at, w0, w1) < 0) {
		return -1;
	}

	return (fwup_hw_read(at) == w0 && fwup_hw_read(at + 2u) == w1) ? 0 : -1;
}

/* the header is good: the info page and the boot sequence page erased first (no image, no
   boot sequence number there from now on), then the first segment */
static int fw_start(fwup_t *f)
{
	const char *why;
	int e = fw_refused(&why);

	if (e == 0) {
		e = fw_check(f->hdr, &why);
	}

	if (e != 0) {
		printf("update: %s\n", why);
		return -e;
	}

	/* the image's info page, the board's, and wherever the image there now keeps its header:
	   one header in a partition, the new one */
	fw_where_t w;
	uint32_t old = fw_info_of(fw_chip.other);

	fw_where(f->hdr, &w);
	if (fw_page(f, w.info) < 0 || fw_page(f, fw_layout->info) < 0 ||
	    (old != FW_NONE && fw_page(f, old) < 0) || fw_page(f, fw_chip.seq) < 0) {
		return -EIO;
	}

	fw_sha_header(&f->sha, f->hdr);
	f->addr = seg_addr(f->hdr, 0);
	f->left = seg_count(f->hdr, 0);

	return 0;
}

/* the image is all in and its SHA-256 right: its header into the info page, read back */
static int fw_finish(fwup_t *f)
{
	uint8_t b[6];
	fw_where_t w;

	fw_where(f->hdr, &w);
	if (!fw_sha_ok(f)) {
		printf("update: SHA-256 does not match: the image is damaged\n");
		return -EIO;
	}

	for (unsigned i = 0; i < FWUP_INFO_WORDS; i += 2u) {
		for (unsigned k = 0; k < 6u; k++) {
			unsigned at = 3u * i + k;

			b[k] = (at < FWUP_HEADER) ? f->hdr[at] : 0xFFu;
		}

		uint32_t w0 = le24(b), w1 = le24(b + 3);

		if (fw_put(f, w.info + 2u * i, w0, w1) < 0) {
			return -EIO;
		}
	}

	f->done = true;

	return 0;
}

/* one payload double word in f->dw */
static int fw_word(fwup_t *f)
{
	const uint8_t *d = f->dw;
	uint32_t w0 = le24(d), w1 = le24(d + 3);

	/* the boot sequence word stays erased: the confirmation programs it */
	if (f->addr == fw_chip.seq && (w0 & w1) != FW_BLANK) {
		printf("update: the image sets the boot sequence word\n");
		return -EINVAL;
	}

	if (fw_put(f, f->addr, w0, w1) < 0) {
		return -EIO;
	}

	f->n = 0;
	f->addr += 4u;
	f->left -= 2u;

	if (f->left == 0u && ++f->seg < le16(f->hdr + 24)) {
		f->addr = seg_addr(f->hdr, f->seg);
		f->left = seg_count(f->hdr, f->seg);
	}

	return 0;
}

/* @n image bytes: the bytes taken, or -1 with errno (and every later call -1) */
static int fw_take(fwup_t *f, const uint8_t *b, unsigned n)
{
	unsigned k = 0;
	int r = 0;

	if (f->err != 0 || f->done) {
		errno = f->err ? f->err : EFBIG;
		return -1;
	}

	while (k < n && r == 0) {
		if (f->pos < FWUP_HEADER) {
			f->hdr[f->pos++] = b[k++];
			if (f->pos == FWUP_HEADER) {
				r = fw_start(f);
			}
			continue;
		}

		/* payload: as many bytes as are left of the image, hashed in one go */
		uint32_t left = FWUP_HEADER + le32(f->hdr + 20) - f->pos;
		unsigned m = (n - k < left) ? n - k : (unsigned)left;

		if (m == 0u) {
			r = -EFBIG;
			break;
		}

		sha256_update(&f->sha, b + k, m);
		f->pos += m;

		while (m-- > 0u && r == 0) {
			f->dw[f->n++] = b[k++];
			if (f->n == 6u) {
				r = fw_word(f);
			}
		}

		if (r == 0 && f->pos == FWUP_HEADER + le32(f->hdr + 20)) {
			r = fw_finish(f);
			break;
		}
	}

	if (r < 0) {
		f->err = (int8_t)-r;
		errno = -r;
		return -1;
	}

	return (int)k;
}

/* ---- /dev/fw ---- */

static int fw_open(void *args, int flags)
{
	fwup_t *f = fw_get();

	fw_rpos = 0;

	if ((flags & O_ACCMODE) == O_RDONLY || (f != NULL && f->step != FW_STREAM)) {
		return 0;
	}

	if (f == NULL) {
		f = malloc(sizeof(*f));
		if (f == NULL) {
			return -1;
		}
		f->step = FW_STREAM;
		f->fd = -1;
		fw = f;
		fw_task = NULL; /* a stream: no job owns it (fw_get()) */
	}

	fw_begin(f);

	return 0;
}

static int fw_write(void *args, void *buffer, unsigned int length)
{
	fwup_t *f = fw_get();

	if (f == NULL || f->step != FW_STREAM) {
		errno = EBUSY;
		return -1;
	}

	return fw_take(f, buffer, length);
}

/* the image in the inactive partition, as it was written: header, payload */
static int fw_read(void *args, void *buffer, unsigned int length)
{
	uint32_t base, info;
	uint8_t h[28], *b = buffer;
	unsigned k = 0;

	if (fw_get() != NULL) {
		errno = EBUSY;
		return -1;
	}

	info = fw_info_of(fw_chip.other);
	if (info == FW_NONE) {
		return 0; /* no image there */
	}
	base = fw_chip.other + info;

	fw_bytes(base, 0, h, sizeof(h));
	if (le32(h) != FWUP_MAGIC || le16(h + 24) > FWUP_SEGMENTS) {
		return 0; /* no image there */
	}

	uint32_t end = FWUP_HEADER + le32(h + 20);
	unsigned count = le16(h + 24);

	while (k < length && fw_rpos < end) {
		if (fw_rpos < FWUP_HEADER) {
			fw_bytes(base, fw_rpos, b + k, 1);
			k++;
			fw_rpos++;
			continue;
		}

		/* the payload byte: its segment, then its instruction */
		uint32_t off = fw_rpos - FWUP_HEADER, seg_bytes = 0;
		uint8_t s[8];
		unsigned i;

		for (i = 0; i < count; i++) {
			fw_bytes(base, FW_SEG_OFF + 8u * i, s, 8);
			seg_bytes = 3u * le32(s + 4);
			if (off < seg_bytes) {
				break;
			}
			off -= seg_bytes;
		}

		if (i == count) {
			break;
		}

		/* the rest of this segment, as far as the buffer goes */
		uint32_t n = seg_bytes - off;

		if (n > length - k) {
			n = length - k;
		}

		fw_bytes(fw_chip.other + le32(s), off, b + k, (unsigned)n);
		k += (unsigned)n;
		fw_rpos += n;
	}

	return (int)k;
}

static int fw_close(void *args)
{
	fwup_t *f = fw_get();

	if (f != NULL && f->step == FW_STREAM) {
		if (f->pos > 0u && !f->done && f->err == 0) {
			printf("update: /dev/fw closed at %lu of %lu bytes: no image\n",
			       (unsigned long)f->pos,
			       (unsigned long)(FWUP_HEADER + le32(f->hdr + 20)));
		}
		free(f);
		fw = NULL;
	}

	return 0;
}

static const vfs_handler_t fw_handlers = {
	.open_handler = fw_open,
	.write_handler = fw_write,
	.read_handler = fw_read,
	.close_handler = fw_close,
};

/* ---- the job: check, write, verify, carry, swap; a step a call ---- */

static int fw_fail(fwup_t *f, const char *what)
{
	if (what != NULL) {
		printf("update: %s\n", what);
	}

	if (f->fd >= 0) {
		close(f->fd);
	}

	fw = NULL;
	fw_task = NULL;

	return -1; /* the task stops, f freed with it */
}

/* the page at @a (active partition) the same as the one at @at (inactive) */
static bool fw_same(uint32_t a, uint32_t at)
{
	for (uint32_t i = 0; i < fw_chip.page; i += 2u) {
		if (fwup_hw_read(a + i) != fwup_hw_read(at + i)) {
			return false;
		}
	}

	return true;
}

/* the page at @a copied from the active partition to the inactive one, unless the same */
static int fw_carry_page(uint32_t a);

/* page @a of the new firmware's carried range: copied when the running firmware carries it
   too, else erased (what the running one keeps there is no file of the new one) */
static int fw_carry_to(uint32_t a)
{
	uint32_t at = fw_chip.other + a;

	if (a >= fw_layout->carry && a - fw_layout->carry < fw_layout->carry_size) {
		return fw_carry_page(a);
	}

	for (uint32_t i = 0; i < fw_chip.page; i += 2u) {
		if (fwup_hw_read(at + i) != FW_BLANK) {
			task_busy();
			return fwup_hw_erase(at) < 0 ? -1 : 1;
		}
	}

	return 0;
}

static int fw_carry_page(uint32_t a)
{
	uint32_t at = fw_chip.other + a, i;

	if (fw_same(a, at)) {
		return 0;
	}

	task_busy();

	if (fwup_hw_erase(at) < 0) {
		return -1;
	}

	for (i = 0; i < fw_chip.page; i += 4u) {
		uint32_t w0 = fwup_hw_read(a + i), w1 = fwup_hw_read(a + i + 2u);

		if ((w0 & w1) != FW_BLANK && fwup_hw_program(at + i, w0, w1) < 0) {
			return -1;
		}
	}

	return fw_same(a, at) ? 1 : -1;
}

static int fw_job(void *arg, uint64_t now)
{
	fwup_t *f = arg;
	uint32_t total = FWUP_HEADER + le32(f->hdr + 20);
	fw_where_t where;
	int r;

	switch (f->step) {
	case FW_CHECK: /* FILE: header, then everything hashed */
		r = (int)read(f->fd, f->buf, sizeof(f->buf));
		if (r < 0) {
			return fw_fail(f, "read error");
		}
		for (int k = 0; k < r; k++) {
			if (f->at < FWUP_HEADER) {
				f->hdr[f->at++] = f->buf[k];
				if (f->at < FWUP_HEADER) {
					continue;
				}
				const char *why;

				if (fw_check(f->hdr, &why) != 0) {
					return fw_fail(f, why);
				}
				fw_sha_header(&f->sha, f->hdr);
				total = FWUP_HEADER + le32(f->hdr + 20);
				continue;
			}
			uint32_t m = (uint32_t)(r - k);

			if (f->at + m > total) {
				return fw_fail(f, "the file is longer than its image");
			}
			sha256_update(&f->sha, f->buf + k, m);
			f->at += m;
			break;
		}
		if (r > 0) {
			return 0;
		}
		if (f->at < FWUP_HEADER || f->at != total) {
			return fw_fail(f, "the file is shorter than its image");
		}
		if (!fw_sha_ok(f)) {
			return fw_fail(f, "SHA-256 does not match: the file is damaged");
		}
		printf("update: \"%s\", %lu bytes, SHA-256 ok\n", (char *)f->hdr + FW_VER_OFF,
		       (unsigned long)total);
		if (f->check_only) {
			return fw_fail(f, NULL);
		}
		if (lseek(f->fd, 0, SEEK_SET) != 0) {
			return fw_fail(f, "the file can't be read again");
		}
		fw_begin(f);
		f->step = FW_WRITE;
		return 0;

	case FW_WRITE: /* FILE into the inactive partition, as /dev/fw takes it */
		r = (int)read(f->fd, f->buf, sizeof(f->buf));
		if (r <= 0) {
			return fw_fail(f, r < 0 ? "read error" : "the file ended early");
		}
		if (fw_take(f, f->buf, (unsigned)r) != r) {
			return fw_fail(f, "writing the flash failed");
		}
		if (!f->done) {
			return 0;
		}
		close(f->fd);
		f->fd = -1;
		f->step = FW_VERIFY;
		f->at = 0;
		return 0;

	case FW_VERIFY: /* the image hashed again, from the flash */
		if (f->at == 0u) {
			const char *why;

			uint32_t info = fw_info_of(fw_chip.other);

			if (info != FW_NONE) {
				fw_bytes(fw_chip.other + info, 0, f->hdr, FWUP_HEADER);
			}
			if (info == FW_NONE || le32(f->hdr) != FWUP_MAGIC) {
				return fw_fail(f, "no image in /dev/fw");
			}
			if (fw_check(f->hdr, &why) != 0) {
				return fw_fail(f, why);
			}
			fw_sha_header(&f->sha, f->hdr);
			f->seg = 0;
			f->at = FWUP_HEADER;
			f->addr = seg_addr(f->hdr, 0);
			f->left = seg_count(f->hdr, 0);
			printf("update: verifying \"%s\"\n", (char *)f->hdr + FW_VER_OFF);
			return 0;
		}
		if (f->at < total) {
			unsigned w = (f->left < FW_CHUNK / 3u) ? (unsigned)f->left : FW_CHUNK / 3u;

			fw_bytes(fw_chip.other + f->addr, 0, f->buf, 3u * w);
			sha256_update(&f->sha, f->buf, 3u * w);
			f->at += 3u * w;
			f->addr += 2u * w;
			f->left -= w;
			if (f->left == 0u && ++f->seg < le16(f->hdr + 24)) {
				f->addr = seg_addr(f->hdr, f->seg);
				f->left = seg_count(f->hdr, f->seg);
			}
			return 0;
		}
		if (!fw_sha_ok(f)) {
			return fw_fail(f, "the flash does not hold the image (SHA-256)");
		}
		f->step = FW_CARRY;
		f->at = 0;
		vfs_sync();
		return 0;

	case FW_CARRY: /* /boot, /cfg: a page a call */
		fw_where(f->hdr, &where);
		if (f->at < where.size) {
			if (fw_carry_to(where.carry + f->at) < 0) {
				return fw_fail(f, "copying /boot and /cfg failed");
			}
			f->at += fw_chip.page;
			return 0;
		}
		printf("update: starting \"%s\" on trial\n", (char *)f->hdr + FW_VER_OFF);
		f->step = FW_SWAP;
		return REBOOT_WAIT_MS; /* the ttys drain */

	case FW_SWAP: /* what changed in /boot and /cfg meanwhile, then the swap: one call */
		vfs_sync();
		fw_where(f->hdr, &where);
		for (uint32_t a = 0; a < where.size; a += fw_chip.page) {
			if (fw_carry_to(where.carry + a) < 0) {
				return fw_fail(f, "copying /boot and /cfg failed");
			}
		}
		fwup_hw_swap();
		return fw_fail(f, "the swap did not happen");
	}

	return fw_fail(f, NULL);
}

/* `update FILE` and `update /dev/fw`: the job as a task the shell waits for */
static int fw_update(const char *path, bool check_only)
{
	const char *why;
	vfs_path_t p;
	bool dev = vfs_resolve(path, &p) == 0 && p.kind == VFS_NODE &&
		   vfs_nodes_get()[p.node].handlers == &fw_handlers;
	int e = check_only ? 0 : fw_refused(&why);

	if (e != 0) {
		printf("update: %s\n", why);
		return -1;
	}

	if (fw_get() != NULL || (dev && check_only)) {
		printf("update: /dev/fw is busy\n");
		return -1;
	}

	fwup_t *f = malloc(sizeof(*f));

	if (f == NULL) {
		printf("update: no memory\n");
		return -1;
	}

	memset(f, 0, sizeof(*f));
	f->fd = -1;
	f->check_only = check_only;
	f->step = dev ? FW_VERIFY : FW_CHECK;

	if (!dev && (f->fd = open(path, O_RDONLY, 0)) < 0) {
		printf("update: no %s\n", path);
		free(f);
		return -1;
	}

	fw_task = task_create("update", fw_job, f);
	if (fw_task == NULL) {
		if (f->fd >= 0) {
			close(f->fd);
		}
		free(f);
		printf("update: no task\n");
		return -1;
	}

	/* the file is the job's: closed also when `kill update` stops it */
	if (f->fd >= 0) {
		ioctl(f->fd, LETS_IOC_GIVE, task_pid(fw_task));
	}

	fw = f;
	shell_wait(fw_task);

	return 0;
}

/* ---- the trial: confirmed after confirm_s of running ---- */

static int fw_confirm_task(void *arg, uint64_t now)
{
	if (fw_confirm_left == 0u) {
		return -1; /* confirmed, or `update -a 0` */
	}

	if (--fw_confirm_left > 0u) {
		return 1000;
	}

	if (fwup_confirm() == 0) {
		printf("update: confirmed (boot sequence %d)\n", fw_seq(0));
	} else {
		printf("update: the confirmation failed: a reset boots the other firmware\n");
	}

	return -1;
}

static void fw_confirm_in(uint16_t s)
{
	static task_t *t;

	fw_confirm_left = (fw_dual && fw_seq(0) < 0) ? s : 0u;

	if (fw_confirm_left == 0u ||
	    (t != NULL && t->state != TASK_UNUSED && t->entry == fw_confirm_task)) {
		return;
	}

	t = task_create("fwup", fw_confirm_task, NULL);
	if (t == NULL) {
		fw_confirm_left = 0;
	}
}

/* ---- `update` ---- */

static void fw_show(const char *name, uint32_t base)
{
	uint8_t h[FW_VER_OFF];
	char v[40];
	int s = fw_seq(base);

	printf("%s seq ", name);
	if (s >= 0) {
		printf("%d", s);
	} else {
		printf("%s", fw_seq_blank(base) ? "none" : "bad"); /* a literal format: smart-io */
	}

	uint32_t info = fw_info_of(base);

	if (info == FW_NONE) {
		printf(", no image header\n");
		return;
	}

	fw_bytes(base + info, 0, h, sizeof(h));
	fw_bytes(base + info, FW_VER_OFF, (uint8_t *)v, sizeof(v) - 1u);
	v[sizeof(v) - 1u] = 0;
	printf(", \"%s\", sha256 %02x%02x%02x%02x..\n", v, h[FW_SHA_OFF], h[FW_SHA_OFF + 1],
	       h[FW_SHA_OFF + 2], h[FW_SHA_OFF + 3]);
}

/* `uname` (bin/bin.c): the version text of the running image's header */
int lets_version_show(void)
{
	char v[FWUP_VERSION];
	uint32_t info = fw_dual ? fw_info_of(0) : FW_NONE;

	if (info == FW_NONE) {
		return -1;
	}
	fw_bytes(info, FW_VER_OFF, (uint8_t *)v, sizeof(v) - 1u);
	v[sizeof(v) - 1u] = 0;
	printf("%s\n", v);
	return 0;
}

static int fw_status(void)
{
	if (!fw_dual) {
		printf("update: not in dual partition mode: no update\n");
		return -1;
	}

	printf("partition %u active (%s), ", fw_chip.active, fw_chip.swapped ? "swap" : "reset");
	if (fw_seq(0) >= 0) {
		printf("confirmed\n");
	} else if (fw_confirm_left > 0u) {
		printf("on trial: confirmed in %u s\n", fw_confirm_left);
	} else {
		printf("on trial: `update -c` confirms it\n");
	}

	fw_show("active  ", 0);
	fw_show("inactive", fw_chip.other);

	return 0;
}

int fwup_execute(void *args, int argc, char *argv[])
{
	if (argc == 2 && strcmp(argv[1], "-s") == 0) {
		return fw_status();
	}

	if (argc == 2 && strcmp(argv[1], "-c") == 0) {
		if (fwup_confirm() < 0) {
			printf("update: can't confirm\n");
			return -1;
		}
		printf("update: confirmed (boot sequence %d)\n", fw_seq(0));
		return 0;
	}

	if (argc == 3 && strcmp(argv[1], "-a") == 0) {
		fw_confirm_in((uint16_t)atoi(argv[2]));
		return 0;
	}

	if (argc == 3 && strcmp(argv[1], "-v") == 0) {
		return fw_update(argv[2], true);
	}

	if (argc == 2 && argv[1][0] != '-') {
		return fw_update(argv[1], false);
	}

	printf("usage: update FILE | update /dev/fw | update -s | update -c | update -a S | "
	       "update -v FILE\n");

	return -1;
}

int fwup_initialize(const fwup_layout_t *layout)
{
	fw_layout = layout;
	fw = NULL;
	fw_task = NULL;
	fw_dual = false;
	vfs_register_app("update", fwup_execute);

	if (fwup_hw_chip(&fw_chip) < 0 || fw_chip.page == 0u || fw_chip.span / fw_chip.page > FW_PAGES) {
		return -1;
	}

	fw_dual = true;
	fw_confirm_left = 0;
	fw_confirm_in(layout->confirm_s);

	return vfs_node_create("/dev/fw", false, NULL, &fw_handlers) < 0 ? -1 : 0;
}

#if !defined(__XC16__)
/*
 * A port without a back end (a PC, a single partition chip): no dual partition, `update`
 * says so. A PIC24FJ1024GA610/GB610 project links port/pic24/fwup.c; a host test its own.
 */
int __attribute__((weak)) fwup_hw_chip(fwup_chip_t *c)
{
	(void)c;
	errno = ENOTSUP;

	return -1;
}

uint32_t __attribute__((weak)) fwup_hw_read(uint32_t addr)
{
	(void)addr;

	return FW_BLANK;
}

int __attribute__((weak)) fwup_hw_erase(uint32_t addr)
{
	(void)addr;

	return -1;
}

int __attribute__((weak)) fwup_hw_program(uint32_t addr, uint32_t w0, uint32_t w1)
{
	(void)addr;
	(void)w0;
	(void)w1;

	return -1;
}

void __attribute__((weak)) fwup_hw_swap(void)
{
}
#endif
