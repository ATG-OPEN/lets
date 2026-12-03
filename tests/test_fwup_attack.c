/* SPDX-License-Identifier: Apache-2.0 */
/* Tester's attacks on opt/fwup.c, on the same chip model as tests/test_fwup.c. */
#include <errno.h>
#define main fwup_main
#define fwup_hw_erase model_erase
#include "test_fwup.c"
#undef main
#undef fwup_hw_erase

static bool monotone;
/* the model's erase, but an interrupted erase only sets bits (monotone) when @monotone */
int fwup_hw_erase(uint32_t a)
{
	int p;
	uint32_t *w;

	if (!monotone || ops + 1 != power_at) {
		return model_erase(a);
	}
	w = cell(a, &p);
	a = (a >= OTHER) ? a - OTHER : a;
	ops++;
	for (unsigned i = 0; i < PAGE / 2u; i++) {
		w[i] |= rand24();
	}
	memset(&done[p][a / 4u], 1, PAGE / 4u);
	longjmp(jb, 1);
}
static uint32_t lle32(const uint8_t *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static int afail;
#define ACHECK(c, what)                                                    \
	do {                                                               \
		if (!(c)) {                                                \
			fprintf(stderr, "ATTACK FAIL %s:%d: %s (%s)\n", __FILE__, __LINE__, what, #c); \
			afail++;                                           \
		}                                                          \
	} while (0)

/* 1: a segment that starts beyond the partition (header not yet SHA-checked while streaming) */
static void seg_beyond(void)
{
	img_t m;
	uint32_t n;

	factory(&A);
	boot();
	img_make(&m, "beyond", 9);
	m.addr[2] = 0x60000u; /* > SPAN: span - a underflows */
	n = img_file(&m, buf_x);
	file("/mnt/x.img", buf_x, n);
	long o = ops;
	int r = update("update /mnt/x.img");
	ACHECK(r == 0 && ops == o, "file: segment beyond the partition refused before any flash op");
}

static void seg_beyond_dev(void)
{
	img_t m;
	uint32_t n;

	factory(&A);
	boot();
	img_make(&m, "beyond", 9);
	m.addr[2] = 0x60000u;
	n = img_file(&m, buf_x);
	int fd = open("/dev/fw", O_WRONLY, 0);
	int w = write(fd, buf_x, n);
	close(fd);
	ACHECK(w < 0, "/dev/fw: segment beyond the partition refused");
}

/* 2: `update /dev/fw` with no new stream after a confirmed update: the inactive partition still
   holds the previous image (valid, higher seq). */
static void stale_swap(void)
{
	factory(&A);
	boot();
	file("/mnt/b.img", buf_b, len_b);
	ACHECK(update("update /mnt/b.img") == 2, "A->B");
	boot();
	ACHECK(trial() > 0 && seq_of(1) == 0xFFD, "B confirmed");
	chip_reset();
	boot();
	/* now B active (P2, 0xFFD), A inactive (P1, 0xFFE, header in its info page) */
	int r = update("update /dev/fw");
	printf("stale: update /dev/fw -> %d, act=P%d swapped=%d seq P1=%d P2=%d\n", r, act + 1, swapped,
	       seq_of(0), seq_of(1));
	if (r == 2) {
		boot();
		printf("stale: status after swap:\n");
		system("update -s");
		int t = run("fwup", 100);
		printf("stale: confirm task -> %d (-1: none running)\n", t);
		chip_reset();
		printf("stale: after a reset P%d runs (%s)\n", act + 1, img_in(act, &A) ? "A" : "B");
		ACHECK(0, "update /dev/fw swapped to the stale previous image; status says confirmed, a reset returns to B");
	}
}

/* 3: power loss in every flash op of a SECOND update (inactive P1 holds A with a valid seq 0xFFE);
   erase interruption modelled monotone (bits only go to 1), program monotone (bits only to 0). */
static void second_update_power(void)
{
	long total;
	int lost = 0, bad = 0;

	/* reference run */
	factory(&A);
	boot();
	file("/mnt/b.img", buf_b, len_b);
	file("/mnt/c.img", buf_c, len_c);
	update("update /mnt/b.img");
	boot();
	trial();
	chip_reset();
	boot();
	long o0 = ops;
	ACHECK(update("update /mnt/c.img") == 2, "B->C");
	boot();
	ACHECK(trial() > 0 && seq_of(0) == 0xFFC, "C confirmed 0xFFC");
	total = ops - o0;

	for (long n = 1; n <= total; n++) {
		factory(&A);
		boot();
		update("update /mnt/b.img");
		boot();
		trial();
		chip_reset();
		boot();
		power_at = ops + n;
		int r = update("update /mnt/c.img");
		if (r == 2) {
			boot();
			r = trial();
		}
		if (r != 1) {
			continue;
		}
		lost++;
		power_at = 0;
		chip_reset();
		bool ok = (img_in(act, &B) && carried(act) && seq_of(act) == 0xFFD) ||
			  (img_in(act, &C) && carried(act) && seq_of(act) == 0xFFC);
		if (!ok) {
			if (bad < 5)
				printf("second update, power lost at op %ld/%ld: P%d boots, not an intact B/C (seq P1=%d P2=%d)\n",
				       n, total, act + 1, seq_of(0), seq_of(1));
			bad++;
		}
	}
	printf("second update: %d power losses, %d bad\n", lost, bad);
	ACHECK(bad == 0, "second update power loss leaves an intact firmware");
}

/* 4: two writers on /dev/fw at once */
static void two_writers(void)
{
	factory(&A);
	boot();
	int f1 = open("/dev/fw", O_WRONLY, 0);
	ACHECK(write(f1, buf_b, 4000) == 4000, "w1");
	int f2 = open("/dev/fw", O_WRONLY, 0);
	int w2 = write(f2, buf_c, 4000);
	int w1 = write(f1, buf_b + 4000, len_b - 4000);
	printf("two writers: second open %d, w2 %d, w1 rest %d errno %d\n", f2, w2, w1, errno);
	close(f2);
	int w1b = write(f1, buf_b, 10);
	printf("two writers: after f2 closed, w1 %d errno %d\n", w1b, errno);
	close(f1);
	ACHECK(!(w1 == (int)(len_b - 4000) && !img_in(1, &B) && seq_of(1) >= 0), "no mixed image accepted");
}

/* 5: file longer than its image */
static void longer(void)
{
	factory(&A);
	boot();
	memcpy(buf_x, buf_b, len_b);
	memset(buf_x + len_b, 0xAA, 100);
	file("/mnt/l.img", buf_x, len_b + 100);
	long o = ops;
	ACHECK(update("update /mnt/l.img") == 0 && ops == o, "longer file refused");
}

/* 6: header length field huge / segment count 0 / 17 */
static void hdr_fuzz(void)
{
	factory(&A);
	boot();
	int crashes = 0;
	int iters = getenv("FUZZ_N") ? atoi(getenv("FUZZ_N")) : 2000;
	for (int k = 0; k < iters; k++) {
		memcpy(buf_x, buf_b, len_b);
		rnd = 1000 + k;
		int nb = 1 + (int)(rand24() % 4);
		for (int j = 0; j < nb; j++) {
			unsigned pos = rand24() % 256u;
			if (pos >= 32 && pos < 64) pos = 128 + (pos & 63); /* hit segment table more */
			buf_x[pos] = (uint8_t)rand24();
		}
		long ops0 = ops; /* a header refused does no flash op: the info page then is the last iteration's */
		int fd = open("/dev/fw", O_WRONLY, 0);
		uint32_t at = 0;
		while (at < len_b) {
			uint32_t n = len_b - at > 500 ? 500 : len_b - at;
			if (write(fd, buf_x + at, n) < 0) break;
			at += n;
		}
		close(fd);
		/* an image accepted must be B exactly */
		uint8_t h[4];
		for (int i = 0; i < 4; i++) h[i] = (uint8_t)(part[1 - act][INFO / 2u + i / 3u] >> (8u * (i % 3u)));
		if (ops != ops0 && lle32(h) == FWUP_MAGIC && memcmp(buf_x, buf_b, len_b) != 0) crashes++;
	}
	ACHECK(crashes == 0, "fuzzed header accepted as an image");
	ACHECK(active_writes == 0 && ecc_twice == 0, "fuzz: no active write / ECC");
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
	monotone = true;

	longer();
	two_writers();
	stale_swap();
	second_update_power();
	seg_beyond();
	seg_beyond_dev();
	hdr_fuzz(); /* on c13d1ff: a flash op past the partition (the model exits), as seg_beyond */
	printf("attack: %d failures, %d base failures\n", afail, failures);
	return afail != 0;
}
/*
 * Built and run by make test (build/test_fwup_attack).
 * On c13d1ff: longer, two_writers, stale_swap (refused by the SHA, as FBTSEQ is in the config
 * segment), second_update_power (0 bad of 2674, monotone erase model) pass; seg_beyond fails: a
 * segment at 0x60000 (> span) passes fw_check (span - a underflows) and is erased/programmed.
 * Fixed after c13d1ff: fw_check refuses a >= span, fw_page and the pic24 erase stay in the partition.
 */
