/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * fwup host test (opt/fwup.c) on a model of a PIC24FJ1024GA606 in dual partition mode
 * (DS30010074H 4.1.2, DS70005156B 3.2): two partitions of 0x56000 program addresses, the active
 * one at 0, the inactive one at 0x400000; 1024-instruction erase pages (0x800), double-word
 * programming that ANDs (a double word programmed twice between erases is counted: ECC), the
 * boot sequence word FBTSEQ at 0x55FFC (BSEQ 11:0, IBSEQ 23:12 its complement; invalid or
 * blank = 0xFFF), BOOTSWP (the partitions trade places, the new one starts from its reset), a
 * reset (the lower valid BSEQ boots, equal or none: partition 1).
 *
 * The cases: images refused (bad SHA, other chip, too big, over /boot+/cfg, sets FBTSEQ), an
 * update from a file and from /dev/fw (written in odd chunks, read back), /boot+/cfg carried,
 * the trial confirmed by itself and by `update -c`, a rollback (reset on trial), no update while
 * on trial, a second update back to partition 1, the boot sequence used up; and a power loss
 * at every flash operation of a whole update (+ its confirmation): after it the chip must boot
 * an intact firmware (the old, or the new once confirmed) with its /boot+/cfg, and a new update
 * must then work.
 */
#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/ramdisk.h"
#include "../lib/sha256.h"
#include "../opt/fwup.h"
#include "../vfs/tfs.h"
#include "../vfs/dev/flash24.h"

#include <setjmp.h>

int lets_version_show(void); /* opt/fwup.c, for `uname` */

ALLOC_INIT_HEAP(16384);

static int failures;
#define CHECK(c)                                                                     \
	do {                                                                         \
		if (!(c)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			failures++;                                                  \
		}                                                                    \
	} while (0)

/* ---- the chip ---- */

#define SPAN	   0x56000u
#define WORDS	   (SPAN / 2u)
#define OTHER	   0x400000u
#define PAGE	   0x800u
#define SEQ	   0x55FFCu
#define CHIP	   0x6018u
#define INFO	   0x4C000u
#define CARRY	   0x4C800u
#define CARRY_SIZE 0x9000u /* /cfg 16 pages, /boot 2 */
#define BLANK	   0xFFFFFFu

static uint32_t part[2][WORDS];
static uint8_t done[2][WORDS / 2u]; /* double word programmed since its erase */
static int act;			    /* the active partition: 0 = partition 1 */
static bool swapped, can_swap = true;
static long ops, power_at; /* flash operations; the one the power fails in (0: none) */
static int ecc_twice, active_writes;
static jmp_buf jb; /* 1: power lost, 2: swapped */
static uint32_t rnd = 1;

static uint32_t rand24(void)
{
	rnd = rnd * 1103515245u + 12345u;
	return (rnd >> 4) & BLANK;
}

static uint32_t *cell(uint32_t a, int *p)
{
	*p = (a >= OTHER) ? 1 - act : act;
	a = (a >= OTHER) ? a - OTHER : a;
	if (a >= SPAN || (a & 1u)) {
		fprintf(stderr, "FAIL: flash address %x\n", a);
		exit(1);
	}
	return &part[*p][a / 2u];
}

int fwup_hw_chip(fwup_chip_t *c)
{
	c->chip = CHIP;
	c->span = SPAN;
	c->other = OTHER;
	c->page = PAGE;
	c->seq = SEQ;
	c->active = (uint8_t)(act + 1);
	c->swapped = swapped;
	c->can_swap = can_swap;
	return 0;
}

uint32_t fwup_hw_read(uint32_t a)
{
	int p;

	return *cell(a, &p);
}

int fwup_hw_erase(uint32_t a)
{
	int p;
	uint32_t *w = cell(a, &p);

	if (a < OTHER) {
		active_writes++;
	}
	a = (a >= OTHER) ? a - OTHER : a;
	if (a % PAGE) {
		return -1;
	}
	if (++ops == power_at) { /* half erased: anything */
		for (unsigned i = 0; i < PAGE / 2u; i++) {
			if (rand24() & 1u) {
				w[i] = rand24();
			}
		}
		memset(&done[p][a / 4u], 1, PAGE / 4u);
		longjmp(jb, 1);
	}
	for (unsigned i = 0; i < PAGE / 2u; i++) {
		w[i] = BLANK;
	}
	memset(&done[p][a / 4u], 0, PAGE / 4u);
	return 0;
}

int fwup_hw_program(uint32_t a, uint32_t w0, uint32_t w1)
{
	int p;
	uint32_t *w = cell(a, &p), i = ((a >= OTHER) ? a - OTHER : a) / 4u;

	if (a & 3u) {
		return -1;
	}
	if (a < OTHER && a != SEQ) {
		active_writes++;
	}
	if (done[p][i]) {
		ecc_twice++;
	}
	done[p][i] = 1;
	if (++ops == power_at) { /* half programmed: some of its zeros */
		w[0] &= w0 | rand24();
		w[1] &= w1 | rand24();
		longjmp(jb, 1);
	}
	w[0] &= w0;
	w[1] &= w1;
	return 0;
}

void fwup_hw_swap(void)
{
	if (!can_swap) {
		return;
	}
	act = 1 - act;
	swapped = true;
	longjmp(jb, 2);
}

static int seq_of(int p)
{
	uint32_t w = part[p][SEQ / 2u], b = w & 0xFFFu;

	return ((b ^ (w >> 12)) & 0xFFFu) == 0xFFFu ? (int)b : -1;
}

/* DS70005156B 3.2.4.1: the lower valid number; one valid: that one; none or equal: partition 1 */
static void chip_reset(void)
{
	int s0 = seq_of(0), s1 = seq_of(1);

	act = (s0 >= 0 && s1 >= 0) ? (s1 < s0) : (s1 >= 0 && s0 < 0);
	swapped = false;
}

/* ---- images ---- */

typedef struct {
	char version[32];
	unsigned count;
	uint32_t addr[4], n[4];
	uint32_t data[3][4096];
	uint8_t hdr[FWUP_HEADER];
	uint32_t chip, span, flags;
	uint32_t info, carry, carry_size; /* flags FWUP_FLAG_LAYOUT: the image's own layout */
} img_t;

static void put32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)v;
	p[1] = (uint8_t)(v >> 8);
	p[2] = (uint8_t)(v >> 16);
	p[3] = (uint8_t)(v >> 24);
}

/* code from 0, a gap, a block, the configuration row (its FBTSEQ double word blank) */
static void img_make(img_t *m, const char *version, uint32_t seed)
{
	static const uint32_t addr[3] = {0x0, 0x3000, 0x55F00}, n[3] = {4096, 1024, 128};

	memset(m, 0, sizeof(*m));
	strcpy(m->version, version);
	m->chip = CHIP;
	m->span = SPAN;
	m->flags = FWUP_FLAG_DUAL;
	m->count = 3;
	rnd = seed;
	for (unsigned s = 0; s < 3; s++) {
		m->addr[s] = addr[s];
		m->n[s] = n[s];
		for (unsigned i = 0; i < n[s]; i++) {
			m->data[s][i] = rand24();
		}
	}
	m->data[2][(SEQ - 0x55F00u) / 2u] = BLANK;
	m->data[2][(SEQ - 0x55F00u) / 2u + 1u] = BLANK;
}

static uint32_t img_length(const img_t *m)
{
	uint32_t l = 0;

	for (unsigned s = 0; s < m->count; s++) {
		l += 3u * m->n[s];
	}
	return l;
}

/* the file: the header, the payload; the SHA-256 over both, its own field 0 */
static uint32_t img_file(img_t *m, uint8_t *out)
{
	uint8_t *h = m->hdr, *p = out + FWUP_HEADER;
	uint8_t d[SHA256_SIZE];

	memset(h, 0, FWUP_HEADER);
	put32(h, FWUP_MAGIC);
	h[4] = FWUP_FORMAT;
	h[7] = 1; /* 256 */
	put32(h + 8, m->chip);
	put32(h + 12, m->flags);
	put32(h + 16, m->span);
	put32(h + 20, img_length(m));
	h[24] = (uint8_t)m->count;
	if (m->flags & FWUP_FLAG_LAYOUT) {
		h[26] = (uint8_t)(m->info / PAGE);
		h[27] = (uint8_t)(m->info / PAGE >> 8);
		h[28] = (uint8_t)(m->carry / PAGE);
		h[29] = (uint8_t)(m->carry / PAGE >> 8);
		h[30] = (uint8_t)(m->carry_size / PAGE);
		h[31] = (uint8_t)(m->carry_size / PAGE >> 8);
	}
	strcpy((char *)h + 64, m->version);
	for (unsigned s = 0; s < m->count; s++) {
		put32(h + 128 + 8 * s, m->addr[s]);
		put32(h + 132 + 8 * s, m->n[s]);
		for (unsigned i = 0; i < m->n[s]; i++) {
			*p++ = (uint8_t)m->data[s][i];
			*p++ = (uint8_t)(m->data[s][i] >> 8);
			*p++ = (uint8_t)(m->data[s][i] >> 16);
		}
	}
	memcpy(out, h, FWUP_HEADER);
	sha256(out, (size_t)(p - out), d);
	memcpy(h + 32, d, 32);
	memcpy(out + 32, d, 32);
	return (uint32_t)(p - out);
}

/* partition @p holds @m: its segments (but the boot sequence word) and its header in the info page */
static bool img_in(int p, const img_t *m)
{
	for (unsigned s = 0; s < m->count; s++) {
		for (unsigned i = 0; i < m->n[s]; i++) {
			if (m->addr[s] + 2u * i == SEQ) {
				i++; /* FBTSEQ: the confirmation's */
				continue;
			}
			if (part[p][m->addr[s] / 2u + i] != m->data[s][i]) {
				return false;
			}
		}
	}
	uint32_t info = (m->flags & FWUP_FLAG_LAYOUT) ? m->info : INFO;

	for (unsigned i = 0; i < FWUP_HEADER; i++) {
		if ((uint8_t)(part[p][info / 2u + i / 3u] >> (8u * (i % 3u))) != m->hdr[i]) {
			return false;
		}
	}
	return true;
}

/* the factory: @m programmed into partition 1 (PICkit, the device hex), BSEQ 0xFFE, /boot and
   /cfg some data, partition 2 erased */
static uint32_t carry_ref[CARRY_SIZE / 2u];

static void factory(const img_t *m)
{
	for (unsigned k = 0; k < 2; k++) {
		for (unsigned i = 0; i < WORDS; i++) {
			part[k][i] = BLANK;
		}
		memset(done[k], 0, sizeof(done[k]));
	}
	for (unsigned s = 0; s < m->count; s++) {
		memcpy(&part[0][m->addr[s] / 2u], m->data[s], m->n[s] * 4u);
	}
	for (unsigned i = 0; i < FWUP_HEADER; i += 3u) {
		uint32_t w = 0;

		for (unsigned k = 0; k < 3u; k++) {
			w |= (uint32_t)((i + k < FWUP_HEADER) ? m->hdr[i + k] : 0xFFu) << (8u * k);
		}
		part[0][INFO / 2u + i / 3u] = w;
	}
	part[0][SEQ / 2u] = 0xFFEu | (0x001u << 12);
	rnd = 77;
	for (unsigned i = 0; i < CARRY_SIZE / 2u; i++) {
		carry_ref[i] = ((i % 1024u) < 96u) ? rand24() : BLANK; /* a few files a page */
	}
	memcpy(&part[0][CARRY / 2u], carry_ref, sizeof(carry_ref));
	act = 0;
	swapped = false;
	can_swap = true;
	ops = 0;
	power_at = 0;
}

static bool carried(int p)
{
	return memcmp(&part[p][CARRY / 2u], carry_ref, sizeof(carry_ref)) == 0;
}

/* ---- the firmware on the chip: LETS booted, /mnt on a RAM disk that keeps its files ---- */

static uint64_t fake_clock(void)
{
	return 0;
}

static uint8_t disk_mem[262144];
static ramdisk_t disk;
static fwup_layout_t layout = {INFO, CARRY, CARRY_SIZE, FWUP_CONFIRM_S}; /* the firmware's */

/* a reset: what the RAM held is gone (the test's heap given back), the flash stays */
static size_t heap_free;

static void boot(void)
{
	task_t *t = task_get_data();

	for (unsigned i = 0; i < task_table_max; i++) {
		if (t[i].state != TASK_UNUSED && t[i].arg != NULL) {
			free(t[i].arg);
		}
	}
	for (unsigned k = 0; k < vfs_fds_max; k++) {
		if (vfs_fds[k].holders > 0) {
			close(VFS_FD_FIRST + (int)k);
		}
	}
	umount("/mnt");
	if (heap_free == 0) {
		heap_free = alloc_free_size();
	}
	CHECK(alloc_free_size() == heap_free);
	task_initialize(fake_clock);
	vfs_initialize();
	vfs_blk_register("ram0", &disk.blk);
	CHECK(vfs_mount("ram0", "/mnt", true) == 0);
	CHECK(fwup_initialize(&layout) == 0);
}

/* the scheduler, for one task: calls until it stops (its memory freed with it) */
static int run(const char *name, int calls)
{
	task_t *t = task_get_data();

	for (unsigned i = 0; i < task_table_max; i++, t++) {
		if (t->state == TASK_UNUSED || strcmp(t->info.name, name) != 0) {
			continue;
		}
		for (int k = 0; k < calls; k++) {
			if (t->entry(t->arg, 0) < 0) {
				free(t->arg);
				t->arg = NULL;
				t->state = TASK_UNUSED;
				return k + 1;
			}
		}
		return -2; /* still running */
	}
	return -1; /* no such task */
}

static void file(const char *path, const uint8_t *b, uint32_t n)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0);

	CHECK(fd >= 0);
	CHECK(write(fd, (void *)b, n) == (int)n);
	CHECK(close(fd) == 0);
}

static uint8_t buf_a[20000], buf_b[20000], buf_c[20000], buf_x[20000];
static uint32_t len_a, len_b, len_c;
static img_t A, B, C;

/* `update PATH` to the swap: 2 swapped, 1 power lost, 0 the job stopped without a swap */
static int update(const char *path)
{
	int j = setjmp(jb);

	if (j != 0) {
		return j;
	}
	if (system(path) != 0) {
		return 0;
	}
	run("update", 1000000);
	return 0;
}

/* the confirmation's 60 s */
static int trial(void)
{
	int j = setjmp(jb);

	if (j != 0) {
		return j;
	}
	return run("fwup", 1000);
}

/* ---- the cases ---- */

static void refused(void)
{
	img_t m;
	uint32_t n;

	factory(&A);
	boot();

	/* a byte of the payload changed: SHA-256 */
	memcpy(buf_x, buf_a, len_a);
	buf_x[1000] ^= 1u;
	file("/mnt/bad.img", buf_x, len_a);
	CHECK(update("update -v /mnt/bad.img") == 0);
	CHECK(update("update /mnt/bad.img") == 0 && act == 0 && ops == 0);

	/* the same image is fine */
	file("/mnt/a.img", buf_a, len_a);
	CHECK(system("update -v /mnt/a.img") == 0 && run("update", 1000) > 0 && ops == 0);

	/* another chip, single partition, too big, over /cfg, cut short */
	img_make(&m, "other chip", 5);
	m.chip = 0x6010;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.chip = CHIP;
	m.flags = 0;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.flags = FWUP_FLAG_DUAL;
	m.addr[2] = 0x55F80u; /* past the partition's end */
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.addr[2] = 0x55F00u;
	m.addr[1] = CARRY + 0x1000u;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.addr[1] = 0x3000u;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n - 10u);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);

	/* an image that programs FBTSEQ: refused while it is written, nothing swapped */
	m.data[2][(SEQ - 0x55F00u) / 2u] = 0x00E0F1Fu;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && act == 0 && !swapped);
	CHECK(img_in(0, &A) && seq_of(0) == 0xFFE && seq_of(1) < 0);

	/* no BOOTSWP in the configuration bits */
	can_swap = false;
	boot();
	CHECK(system("update /mnt/a.img") == -1);
	can_swap = true;

	CHECK(ecc_twice == 0 && active_writes == 0);
}

static void from_file(void)
{
	factory(&A);
	boot();
	file("/mnt/b.img", buf_b, len_b);
	file("/mnt/c.img", buf_c, len_c);
	CHECK(system("update -s") == 0);

	/* A -> B: written, carried, swapped; B on trial */
	CHECK(update("update /mnt/b.img") == 2);
	CHECK(act == 1 && swapped && img_in(1, &B) && carried(1) && img_in(0, &A) && carried(0));
	CHECK(seq_of(1) < 0 && seq_of(0) == 0xFFE);
	boot();
	CHECK(system("update -s") == 0);
	CHECK(system("update /mnt/c.img") == -1); /* on trial */

	/* confirmed by itself after 60 s: BSEQ 0xFFD; a reset keeps B */
	CHECK(trial() == FWUP_CONFIRM_S);
	CHECK(seq_of(1) == 0xFFD);
	chip_reset();
	CHECK(act == 1);
	boot();
	CHECK(system("update -s") == 0 && run("fwup", 10) == -1);

	/* B -> C: into partition 1, confirmed with update -c: 0xFFC, partition 1 boots */
	CHECK(update("update /mnt/c.img") == 2);
	CHECK(act == 0 && img_in(0, &C) && carried(0) && img_in(1, &B));
	boot();
	CHECK(system("update -c") == 0 && seq_of(0) == 0xFFC);
	CHECK(run("fwup", 10) > 0); /* sees the confirmation, stops */
	chip_reset();
	CHECK(act == 0 && swapped == false);

	/* C -> B, not confirmed: the reset rolls back to C */
	boot();
	CHECK(update("update /mnt/b.img") == 2 && act == 1);
	boot();
	CHECK(system("update -a 0") == 0 && run("fwup", 10) > 0); /* no auto confirmation */
	chip_reset();
	CHECK(act == 0 && img_in(0, &C) && seq_of(1) < 0);
	boot();
	CHECK(run("fwup", 1) == -1); /* C is confirmed: no countdown */
	CHECK(ecc_twice == 0 && active_writes == 0);
}

/* /dev/fw: the image streamed in pieces of odd sizes (as ft writes), read back, updated */
static void dev_fw(void)
{
	factory(&A);
	boot();

	int fd = open("/dev/fw", O_WRONLY, 0);
	uint32_t at = 0, k = 1;

	CHECK(fd >= 0);
	while (at < len_b) {
		uint32_t n = (k * 37u) % 211u + 1u;

		n = (n > len_b - at) ? len_b - at : n;
		CHECK(write(fd, buf_b + at, n) == (int)n);
		at += n;
		k++;
	}
	CHECK(write(fd, buf_b, 1) == -1); /* past its end */
	CHECK(close(fd) == 0);
	CHECK(img_in(1, &B) && act == 0);

	/* read back: the same file */
	memset(buf_x, 0, sizeof(buf_x));
	fd = open("/dev/fw", O_RDONLY, 0);
	at = 0;
	for (int r; (r = read(fd, buf_x + at, 333)) > 0;) {
		at += (uint32_t)r;
	}
	close(fd);
	CHECK(at == len_b && memcmp(buf_x, buf_b, len_b) == 0);

	/* a reboot in between: the image is still there */
	boot();
	CHECK(update("update /dev/fw") == 2 && act == 1 && img_in(1, &B) && carried(1));
	boot();
	CHECK(system("update -c") == 0 && seq_of(1) == 0xFFD);

	/* a stream cut short leaves no image: update /dev/fw refuses */
	fd = open("/dev/fw", O_WRONLY, 0);
	CHECK(write(fd, buf_c, 5000) == 5000 && close(fd) == 0);
	CHECK(update("update /dev/fw") == 0 && act == 1);
	CHECK(ecc_twice == 0 && active_writes == 0);
}

/* an image that moves the layout (flags bit 1): /user grows 16 pages down into the old code and
   the info page moves below it. The running firmware writes the header where the image says,
   copies the pages it carries itself, erases the new ones (old code there), and the new
   firmware (its own layout) takes the next update the same way */
#define INFO2	    (INFO - 0x8000u)
#define CARRY2	    (CARRY - 0x8000u)
#define CARRY2_SIZE (CARRY_SIZE + 0x8000u)

static void moved(void)
{
	img_t m, e;
	uint32_t n;

	img_make(&m, "test moved", 11);
	m.flags = FWUP_FLAG_DUAL | FWUP_FLAG_LAYOUT;
	m.info = INFO2;
	m.carry = CARRY2;
	m.carry_size = CARRY2_SIZE;

	/* refused: a segment in the new carried range, the info page in it, no carried range */
	factory(&A);
	boot();
	m.addr[1] = CARRY2 + 0x1000u;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.addr[1] = 0x3000u;
	m.info = CARRY2 + PAGE;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.info = INFO2;
	m.carry_size = 0;
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	CHECK(update("update /mnt/x.img") == 0 && ops == 0);
	m.carry_size = CARRY2_SIZE;

	/* the old firmware's code where the new /user goes, in both partitions */
	factory(&A);
	rnd = 5;
	for (uint32_t a = CARRY2; a < INFO; a += 2u) {
		part[0][a / 2u] = rand24();
		part[1][a / 2u] = rand24();
	}
	boot();
	n = img_file(&m, buf_x);
	file("/mnt/m.img", buf_x, n);
	CHECK(update("update /mnt/m.img") == 2);
	CHECK(act == 1 && img_in(1, &m) && carried(1) && img_in(0, &A));
	for (uint32_t a = CARRY2; a < CARRY; a += 2u) {
		if (part[1][a / 2u] != BLANK) {
			CHECK(part[1][a / 2u] == BLANK); /* the new /user pages and the old info page */
			break;
		}
	}

	/* the new firmware runs with its layout: confirmed, shown, and the next update */
	layout.info = INFO2;
	layout.carry = CARRY2;
	layout.carry_size = CARRY2_SIZE;
	boot();
	CHECK(trial() > 0 && seq_of(1) == 0xFFD);
	CHECK(system("update -s") == 0);
	CHECK(lets_version_show() == 0); /* "test moved", from its moved info page */
	img_make(&e, "test moved 2", 12);
	e.flags = m.flags;
	e.info = INFO2;
	e.carry = CARRY2;
	e.carry_size = CARRY2_SIZE;
	n = img_file(&e, buf_x);
	file("/mnt/e.img", buf_x, n);
	CHECK(update("update /mnt/e.img") == 2 && act == 0 && img_in(0, &e) && carried(0));
	CHECK(fwup_hw_read(INFO) == BLANK); /* A's header: its page is /user now */
	CHECK(ecc_twice == 0 && active_writes == 0);
	layout.info = INFO;
	layout.carry = CARRY;
	layout.carry_size = CARRY_SIZE;
}

/* the boot sequence used up: no update below 0 */
static void exhausted(void)
{
	factory(&A);
	part[0][SEQ / 2u] = 0x0u | (0xFFFu << 12); /* BSEQ 0 */
	boot();
	file("/mnt/b.img", buf_b, len_b);
	CHECK(system("update /mnt/b.img") == -1 && ops == 0);
}

/* a power loss in every flash operation of an update and its confirmation */
static void power(void)
{
	long total;
	int lost = 0, kept_new = 0;

	factory(&A);
	boot();
	file("/mnt/b.img", buf_b, len_b);
	CHECK(update("update /mnt/b.img") == 2);
	boot();
	CHECK(trial() > 0 && seq_of(1) == 0xFFD);
	total = ops;
	printf("power loss in each of %ld flash operations\n", total);

	for (long n = 1; n <= total; n++) {
		int r;

		factory(&A);
		boot();
		power_at = n;
		r = update("update /mnt/b.img");
		if (r == 2) {
			boot();
			r = trial();
		}
		if (r != 1) {
			CHECK(r == 1);
			continue;
		}
		lost++;

		/* the power is back: an intact firmware boots, with its /boot and /cfg */
		power_at = 0;
		chip_reset();
		if (img_in(act, &A)) {
			CHECK(act == 0 && carried(0) && seq_of(0) == 0xFFE);
		} else {
			CHECK(img_in(act, &B) && carried(act) && seq_of(act) >= 0);
			kept_new++;
		}

		/* and it takes the update again */
		boot();
		if (act == 0) {
			CHECK(update("update /mnt/b.img") == 2 && img_in(1, &B));
			boot();
			CHECK(trial() > 0 && seq_of(1) == 0xFFD);
		}
	}
	printf("%d power losses, %d with the new firmware confirmed\n", lost, kept_new);
	CHECK(lost == total && kept_new <= 1);
	CHECK(ecc_twice == 0 && active_writes == 0);
}

/* ---- /boot on the chip: LETS flash24 (two pages, the newer header wins) + tfs, as the boards ----
   (2026-12-11: a PDU24 found its /boot empty but for the recovery rc after updates and resets) */

#define BOOT_AT (CARRY + CARRY_SIZE - 2u * PAGE) /* the carried range's last 2 pages, as the boards */

uint32_t flash24_hw_read(uint32_t a)
{
	return fwup_hw_read(a);
}

int flash24_hw_erase(uint32_t a)
{
	return fwup_hw_erase(a);
}

int flash24_hw_program(uint32_t a, uint32_t w0, uint32_t w1)
{
	return fwup_hw_program(a, w0, w1);
}

static flash24_t bootdev;
static int boot_formats;		/* /boot found unmountable and formatted (vfs_boot()) */
static char rc2_text[560], man_text[506];

static int put_file(tfs_t *fs, const char *name, const char *text, uint8_t extra)
{
	tfs_file_t f;

	if (tfs_open(fs, &f, name, TFS_WRITE | TFS_CREATE | extra) < 0) {
		return -1;
	}
	int n = tfs_write(&f, text, (unsigned)strlen(text));
	return (tfs_close(&f) == 0 && n == (int)strlen(text)) ? 0 : -1;
}

static bool file_is(tfs_t *fs, const char *name, const char *text)
{
	tfs_file_t f;
	char b[600];
	int n;

	if (tfs_open(fs, &f, name, 0) < 0) {
		return false;
	}
	n = tfs_read(&f, b, sizeof(b));
	tfs_close(&f);
	return n == (int)strlen(text) && memcmp(b, text, (size_t)n) == 0;
}

/* vfs_boot(): /boot mounted, formatted when it does not mount, the recovery rc when none */
static void boot_files(void)
{
	tfs_t fs;
	tfs_file_t f;

	flash24_init(&bootdev, BOOT_AT);
	if (tfs_mount(&fs, &bootdev.blk) < 0) {
		boot_formats++;
		tfs_format(&bootdev.blk, 0, 0);
		tfs_mount(&fs, &bootdev.blk);
	}
	if (tfs_open(&fs, &f, "rc", TFS_WRITE | TFS_CREATE | TFS_EXCL) == 0) {
		tfs_write(&f, "ttyS1 -b 9600\nstd ttyS1\n", 24);
		tfs_close(&f);
	}
}

static bool boot_ok(int p)
{
	tfs_t fs;
	int was = act;

	act = p; /* read partition p as the active one */
	flash24_init(&bootdev, BOOT_AT);
	bool ok = tfs_mount(&fs, &bootdev.blk) == 0 && file_is(&fs, "rc2", rc2_text) &&
		  file_is(&fs, "manifest", man_text);
	act = was;
	return ok;
}

/* a booted board: LETS as boot() and its /boot as vfs_boot(); 1: the power went meanwhile */
static int boot_power(void)
{
	int j = setjmp(jb);

	if (j != 0) {
		return j;
	}
	boot();
	boot_files();
	return 0;
}

/* the factory: A, and a /boot as pack.py makes it (a formatted tfs, rc2 then manifest; no rc yet) */
static void factory_boot(void)
{
	tfs_t fs;

	factory(&A);
	for (uint32_t a = BOOT_AT; a < BOOT_AT + 2u * PAGE; a += 2u) {
		part[0][a / 2u] = BLANK;
	}
	memset(done[0], 0, sizeof(done[0]));
	flash24_init(&bootdev, BOOT_AT);
	tfs_format(&bootdev.blk, 0, 0);
	tfs_mount(&fs, &bootdev.blk);
	put_file(&fs, "rc2", rc2_text, 0);
	put_file(&fs, "manifest", man_text, 0);
	memcpy(carry_ref, &part[0][CARRY / 2u], sizeof(carry_ref));
	ops = 0;
	boot_formats = 0;
}

/* the PDU24's day with /boot as on the board: its first start (rc written), A -> B (trial,
   confirmed), a start, B -> C, its start, a reset and a start; the power lost at each flash
   operation of it all: /boot is never formatted, rc2 and manifest are always there */
static void boot_power_loss(void)
{
	long total;
	int lost = 0;

	for (unsigned i = 0; i < sizeof(rc2_text) - 1u; i++) {
		rc2_text[i] = (i % 60u == 59u) ? '\n' : (char)('a' + i % 26u);
	}
	for (unsigned i = 0; i < sizeof(man_text) - 1u; i++) {
		man_text[i] = (i % 50u == 49u) ? '\n' : (char)('A' + i % 26u);
	}

	for (long n = 0;; n++) {
		int r;

		factory_boot();
		power_at = n;
		r = boot_power();
		if (r == 0) {
			r = update("update /mnt/b.img");
		}
		if (r == 2) {
			r = boot_power();
		}
		if (r == 0) {
			r = trial();
			r = (r == 1) ? 1 : 0;
		}
		if (r == 0) {
			chip_reset();
			r = boot_power();
		}
		if (r == 0) {
			r = update("update /mnt/c.img");
		}
		if (r == 2) {
			r = boot_power();
		}
		if (r == 0) {
			r = trial();
			r = (r == 1) ? 1 : 0;
		}
		if (r == 0) {
			chip_reset();
			r = boot_power();
		}
		if (n == 0) {
			total = ops;
			CHECK(r == 0 && boot_formats == 0 && boot_ok(act));
			printf("/boot: %ld flash operations in the day, a power loss in each\n", total);
			continue;
		}
		if (r != 1) {
			CHECK(n > total);
			break;
		}
		lost++;
		/* the power is back: two starts, then /boot as it was made */
		power_at = 0;
		chip_reset();
		CHECK(boot_power() == 0);
		chip_reset();
		CHECK(boot_power() == 0);
		if (boot_formats != 0 || !boot_ok(act)) {
			printf("FAIL /boot after a power loss at flash operation %ld of %ld: %s\n", n, total,
			       boot_formats ? "formatted" : "rc2/manifest wrong");
			failures++;
		}
	}
	printf("/boot: %d power losses, none formatted it\n", lost);
}

int main(void)
{
	CHECK(ramdisk_init(&disk, disk_mem, sizeof(disk_mem)) == 0);
	img_make(&A, "test A", 1);
	img_make(&B, "test B", 2);
	img_make(&C, "test C", 3);
	len_a = img_file(&A, buf_a);
	len_b = img_file(&B, buf_b);
	len_c = img_file(&C, buf_c);

	refused();
	from_file();
	dev_fw();
	exhausted();
	moved();
	power();
	file("/mnt/b.img", buf_b, len_b);
	file("/mnt/c.img", buf_c, len_c);
	boot_power_loss();

	if (failures) {
		printf("test_fwup: %d failures\n", failures);
		return 1;
	}
	printf("test_fwup: ok\n");
	return 0;
}
