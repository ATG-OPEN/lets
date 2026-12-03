/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The independent tester's attacks on the ft program (opt/ft.c) on the real kernel, vfs and tfs:
 * a tty (byte8 with CRC16 over a pair of PC pipes) and over a fake DRN app port (/drn/224 with
 * its /drn/.224: payloads from senders, answers AUTO to the last one). The password is the
 * shell's (`passwd`), built with SHELL_PASSWORD_HMAC (TEST_NO_HMAC: without it).
 *
 * The free directory is its own tfs at /user: a mount point cannot be inside another mount (tfs is
 * flat), so a board's /cfg/user would have to be a device (a partition) of its own.
 *
 * The program's task is called straight from here (its slot's entry), one request at a time.
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../bin/shell.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/ramdisk.h"
#include "../lib/byte8.h"
#include "../lib/ft.h"
#include "../lib/sha256.h"
#include "../kernel/alloc.h"

#include <lets-app.h>
#include <poll.h>
#include <errno.h>

static int fails;

#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			fails++;                                                  \
		}                                                                 \
	} while (0)

LETS_STORAGE(0, 0, 24, 12, 0, 32768);

LETS_COMMAND(ft_main)

int hp_pipe(int fd[2]);
int hp_read(int fd, void *buf, unsigned int n);
int hp_write(int fd, const void *buf, unsigned int n);

static uint64_t fake_us;

static uint64_t fake_clock(void)
{
	return fake_us += 50u;
}

/* ------------------------------ the tty: two pipes ------------------------------ */

static int to_ft[2], from_ft[2]; /* [0] read end, [1] write end */

static int tty_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	return hp_read(to_ft[0], buf, n);
}

static int tty_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	return hp_write(from_ft[1], buf, n);
}

static const vfs_handler_t tty = {.read_handler = tty_read, .write_handler = tty_write};

/* ------------------------------ the DRN port ------------------------------ */

typedef struct {
	char peer[32];
	uint8_t len;
	uint8_t b[200];
} msg_t;

static msg_t inbox[8], outbox[8];
static int in_n, out_n;
static char last_from[32];
static int full_once, port_writes;

static int port_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	if (in_n == 0) {
		return 0; /* nothing: 0, as router-fs on LETS */
	}
	if (n < inbox[0].len) {
		return -1; /* EMSGSIZE: it stays */
	}
	memcpy(buf, inbox[0].b, inbox[0].len);
	strcpy(last_from, inbox[0].peer);
	int k = inbox[0].len;
	memmove(inbox, inbox + 1, sizeof(msg_t) * (size_t)--in_n);
	return k;
}

static int port_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	port_writes++;
	if (n == 0 || n > FT_MSG_MAX || !last_from[0]) {
		return -1;
	}
	if (full_once) {
		full_once = 0;
		return 0; /* the way is full: nothing written */
	}
	msg_t *m = &outbox[out_n++];
	strcpy(m->peer, last_from); /* AUTO: to the sender of the last payload read */
	m->len = (uint8_t)n;
	memcpy(m->b, buf, n);
	return (int)n;
}

static int port_poll(void *args, int events)
{
	(void)args;
	return (in_n > 0) ? (events & POLLIN) : 0;
}

static int dot_read(void *args, void *buf, unsigned int n)
{
	(void)args;
	size_t k = strlen(last_from);
	if (n < k) {
		return -1;
	}
	memcpy(buf, last_from, k);
	return (int)k;
}

static int dot_write(void *args, void *buf, unsigned int n)
{
	(void)args;
	return (n == 4 && memcmp(buf, "AUTO", 4) == 0) ? 4 : -1;
}

static const vfs_handler_t port = {.read_handler = port_read, .write_handler = port_write,
				   .poll_handler = port_poll};
static const vfs_handler_t dot = {.read_handler = dot_read, .write_handler = dot_write};

/* ------------------------------ the client ------------------------------ */

static int drn; /* the transport now: 0 tty, 1 DRN */
static const char *peer = "1.3.4.67";
static byte8_t rx = {.mode = BYTE8_CRC16_MODE};
static uint8_t raw[1024];
static unsigned int raw_n;
static int ft_slot = -1;

static void cl_send(const uint8_t *req, unsigned int n)
{
	if (drn) {
		msg_t *m = &inbox[in_n++];
		strcpy(m->peer, peer);
		m->len = (uint8_t)n;
		memcpy(m->b, req, n);
	} else {
		uint8_t frame[BYTE8_MAX_FRAME_SIZE];
		int k = byte8_encode(req, n, frame, BYTE8_CRC16_MODE);
		CHECK(hp_write(to_ft[1], frame, (unsigned int)k) == k);
	}
}

static int cl_recv(uint8_t *ans)
{
	if (drn) {
		if (out_n == 0) {
			return 0;
		}
		CHECK(strcmp(outbox[0].peer, peer) == 0); /* answered to its sender */
		int k = outbox[0].len;
		memcpy(ans, outbox[0].b, (size_t)k);
		memmove(outbox, outbox + 1, sizeof(msg_t) * (size_t)--out_n);
		return k;
	}
	raw_n += (unsigned int)hp_read(from_ft[0], raw + raw_n, sizeof(raw) - raw_n);
	while (raw_n > 0) {
		unsigned int used;
		int k = byte8_feed(raw, raw_n, ans, FT_MSG_MAX, &rx, &used);
		memmove(raw, raw + used, raw_n - used);
		raw_n -= used;
		if (k > 0) {
			return k;
		}
	}
	return 0;
}

/* the ft task, once (as the scheduler would) */
static void ft_run(void)
{
	task_t *t = &task_table[ft_slot];
	t->entry(t->arg, fake_us);
}

/* starts `ft ARGS` and finds its task */
static void ft_start(const char *cmd)
{
	int before = -1;

	for (int i = 0; i < (int)task_table_max; i++) {
		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, "ft") == 0) {
			task_table[i].state = TASK_UNUSED; /* an old one: gone, as after a reset */
			before = i;
		}
	}
	(void)before;
	CHECK(system(cmd) == 0);
	ft_slot = -1;
	for (int i = 0; i < (int)task_table_max; i++) {
		if (task_table[i].state != TASK_UNUSED && strcmp(task_table[i].info.name, "ft") == 0) {
			ft_slot = i;
		}
	}
	CHECK(ft_slot >= 0);
}

static uint8_t req[FT_MSG_MAX], ans[FT_MSG_MAX];
static unsigned int rn;
static int an;

static void begin(uint8_t type)
{
	rn = 0;
	req[rn++] = type;
}

static void u8(uint8_t v)
{
	req[rn++] = v;
}

static void u32(uint32_t v)
{
	for (int i = 3; i >= 0; i--) {
		u8((uint8_t)(v >> (8 * i)));
	}
}

static void str8(const char *s)
{
	u8((uint8_t)strlen(s));
	memcpy(req + rn, s, strlen(s));
	rn += (unsigned int)strlen(s);
}


static uint32_t at32(int i)
{
	return ((uint32_t)ans[i] << 24) | ((uint32_t)ans[i + 1] << 16) | ((uint32_t)ans[i + 2] << 8) |
	       ans[i + 3];
}



static int file_is(const char *path, const uint8_t *data, unsigned int n)
{
	static uint8_t b[80000];
	int fd = open(path, O_RDONLY, 0);
	int k = 0;

	if (fd < 0) {
		return 0;
	}
	for (;;) {
		int r = read(fd, b + k, sizeof(b) - (unsigned int)k);

		if (r <= 0) {
			break;
		}
		k += r;
	}
	close(fd);
	return k == (int)n && memcmp(b, data, n) == 0;
}

static void put(const char *path, const uint8_t *text, unsigned int n)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0);

	CHECK(fd >= 0);
	if (n > 0) {
		CHECK(write(fd, (void *)text, n) == (int)n);
	}
	close(fd);
}

/* ------------------------------ block devices that count, and lose power ------------------------------ */

static uint8_t boot_mem[16384], cfg_mem[8192], user_mem[160 * 1024];
static uint8_t boot_snap[sizeof(boot_mem)], user_snap[sizeof(user_mem)];
static ramdisk_t boot0, cfg0, user0;
static int (*ram_write)(vfs_blk_t *, uint32_t, const void *, unsigned int);
static long budget = -1;   /* block writes left before the power goes; -1: no cut */
static int cut;		   /* the power went */
static unsigned long blk_writes, blk_bytes;

static int cnt_write(vfs_blk_t *blk, uint32_t addr, const void *buf, unsigned int n)
{
	if (cut) {
		return -1;
	}
	if (budget == 0) {
		cut = 1;
		if (getenv("FTT_DEBUG")) {
			printf("    cut: %s write at %lu, %u bytes\n", blk == &boot0.blk ? "boot" : "user",
			       (unsigned long)addr, n);
		}
		memcpy(boot_snap, boot_mem, sizeof(boot_mem)); /* what the memories hold at the cut */
		memcpy(user_snap, user_mem, sizeof(user_mem));
		return -1;
	}
	if (budget > 0) {
		budget--;
	}
	blk_writes++;
	blk_bytes += n;
	return ram_write(blk, addr, buf, n);
}

/* ------------------------------ a client ------------------------------ */

/* a request, asked again up to 5 times as the spec's client does */
static int rq5(void)
{
	for (int t = 0; t < 6; t++) {
		cl_send(req, rn);
		for (int i = 0; i < 8; i++) {
			ft_run();
			an = cl_recv(ans);
			if (an > 0) {
				return an >= 2 ? ans[1] : -1;
			}
		}
	}
	return -1;
}

/* a whole put: OPEN (resume), WRITEs, CLOSE; @noise: garbage on the tty before each request */
static int noise_on;

static void tty_noise(void)
{
	uint8_t g[64];
	int n = rand() % 64;

	for (int i = 0; i < n; i++) {
		g[i] = (uint8_t)rand();
	}
	if (noise_on && !drn && n > 0) {
		hp_write(to_ft[1], g, (unsigned int)n);
	}
}

static uint32_t last_resume;

static int put_ft(const char *path, const uint8_t *d, uint32_t n)
{
	tty_noise();
	begin(FT_OPEN);
	str8(path);
	u32(n);
	u32(ft_crc32(0, d, n));
	int s = rq5();

	if (s != FT_OK) {
		return 0x200 + s;
	}
	uint8_t h = ans[2];
	uint32_t off = at32(3);

	last_resume = off;
	while (off < n) {
		unsigned int k = (n - off > FT_DATA_MAX) ? FT_DATA_MAX : n - off;

		tty_noise();
		begin(FT_WRITE);
		u8(h);
		u32(off);
		memcpy(req + rn, d + off, k);
		rn += k;
		s = rq5();
		if (s != FT_OK) {
			return 0x300 + s;
		}
		off = at32(2);
	}
	tty_noise();
	begin(FT_CLOSE);
	u8(h);
	return rq5();
}

static int login5(const char *word)
{
	uint8_t mac[32];

	begin(FT_CHALLENGE);
	if (rq5() != FT_OK || an != 18) {
		return -1;
	}
	hmac_sha256(word, strlen(word), ans + 2, 16, mac);
	begin(FT_LOGIN);
	memcpy(req + 1, mac, 32);
	rn = 33;
	return rq5();
}

/* opt/ft.c's state, its first fields (to clean up after a kill: see below) */
typedef struct {
	ft_t ft;
	int fd, dot;
	byte8_t *link;
} ftd_head_t;

typedef struct {
	void *step;
	void *end;
	void *ctx;
} spawn_head_t;

static size_t heap_free_before_ft; /* the heap free before the first ft: the same after each kill */
static int restarts;

/* `kill ft` and start it again (hundreds of times). Its port and node were given to its task
   (LETS_IOC_GIVE), its state and link block too (lets_spawn(), lets_give()): the kill closes and
   frees them all, the heap is back where it was before the first ft (board 2026-12-03: 646 B lost
   a restart before). */
static void restart(const char *cmd)
{
	if (ft_slot >= 0 && task_table[ft_slot].state != TASK_UNUSED) {
		spawn_head_t *sp = task_table[ft_slot].arg;
		ftd_head_t *s = sp->ctx;
		int fd = s->fd, dot = s->dot;

		(void)task_stop_byname("ft");
		CHECK(close(fd) == -1); /* closed with the task */
		if (dot >= 0) {
			CHECK(close(dot) == -1);
		}
		CHECK(alloc_free_size() == heap_free_before_ft);
		restarts++;
	} else {
		heap_free_before_ft = alloc_free_size();
	}
	ft_start(cmd);
}

static void kill_leak(void)
{
	size_t before = alloc_free_size();

	(void)task_stop_byname("ft");
	size_t after = alloc_free_size();

	printf("  INFO: `kill ft` gives back %ld bytes of heap (its handles closed with it); %d restarts, "
	       "the heap the same after each\n", (long)after - (long)before, restarts);
	CHECK(after == heap_free_before_ft);
	ft_slot = -1;
}

/* ------------------------------ the attacks ------------------------------ */

static uint8_t big[70001];

static void attacks(const char *node)
{
	char cmd[64];
	uint8_t old[10] = "echo old\n";

	snprintf(cmd, sizeof(cmd), "ft -f /user %s", node);
	restart(cmd);
	put("/boot/rc", old, 9);

	/* a big file (64 KB+) into the free directory, with noise on the tty */
	noise_on = 1;
	blk_writes = blk_bytes = 0;
	CHECK(put_ft("/user/big", big, sizeof(big)) == FT_OK);
	CHECK(file_is("/user/big", big, sizeof(big)));
	printf("  INFO %s: 70001 bytes put: %lu block writes, %lu bytes written to the memory (%.1fx)\n",
	       drn ? "drn" : "tty", blk_writes, blk_bytes, (double)blk_bytes / sizeof(big));
	/* and read back whole */
	{
		static uint8_t back[sizeof(big)];
		uint32_t off = 0;

		while (off < sizeof(big)) {
			tty_noise();
			begin(FT_READ);
			str8("/user/big");
			u32(off);
			u8(255);
			if (rq5() != FT_OK || at32(2) != off || an <= 6) {
				CHECK(0);
				break;
			}
			memcpy(back + off, ans + 6, (size_t)(an - 6));
			off += (uint32_t)(an - 6);
		}
		CHECK(off == sizeof(big) && memcmp(back, big, sizeof(big)) == 0);
	}
	noise_on = 0;

	/* an empty file; an overwrite of the big one with a small one */
	CHECK(put_ft("/user/empty", big, 0) == FT_OK && file_is("/user/empty", big, 0));
	CHECK(put_ft("/user/big", big + 5, 300) == FT_OK && file_is("/user/big", big + 5, 300));

	/* /boot without a login: refused; nothing changed */
	CHECK(put_ft("/boot/rc", big, 100) == 0x200 + FT_REFUSED && file_is("/boot/rc", old, 9));
	begin(FT_DELETE);
	str8("/boot/rc");
	CHECK(rq5() == FT_REFUSED);

	/* a long free-dir name: tfs keeps 15 characters */
	int s = put_ft("/user/a-very-long-file-name.txt", big, 10);

	int left = 0;
	{
		DIR *d = opendir("/user");
		struct dirent *e;

		while (d && (e = readdir(d)) != NULL) {
			left += e->d_name[0] == '~';
		}
		if (d) {
			closedir(d);
		}
	}
	printf("  INFO %s: put of a 27-character name into tfs (15 max): status 0x%x (0x204 wanted: refused "
	       "at OPEN), %d temporary file(s) left in /user\n",
	       drn ? "drn" : "tty", s, left);
	/* spec: 4 = bad path or too long; it should come at OPEN, before the data is sent */
	CHECK(s == 0x200 + FT_BAD_PATH);
	CHECK(left == 0);

	/* the edge: 15 characters are kept, 16 are refused at OPEN */
	s = put_ft("/user/abcdefghijklmno", big, 10);
	printf("  INFO %s: 15-character name: status 0x%x (0 wanted)\n", drn ? "drn" : "tty", s);
	CHECK(s == FT_OK && file_is("/user/abcdefghijklmno", big, 10));
	s = put_ft("/user/abcdefghijklmnop", big, 10);
	printf("  INFO %s: 16-character name: status 0x%x (0x204 wanted)\n", drn ? "drn" : "tty", s);
	CHECK(s == 0x200 + FT_BAD_PATH);
	begin(FT_DELETE);
	str8("/user/abcdefghijklmno");
	CHECK(rq5() == FT_OK);

	/* the power goes at every block write of a put to /boot/rc: after the restart /boot/rc is the
	   old file or the new one, never a mix, and the put then finishes (resume) */
	CHECK(login5("pw123") == FT_OK);
	budget = -1;
	blk_writes = 0;
	s = put_ft("/boot/rc", big + 100, 700);
	CHECK(s == FT_OK && file_is("/boot/rc", big + 100, 700));
	if (s != FT_OK) {
		printf("  baseline put to /boot/rc: 0x%x\n", s);
	}
	unsigned long total = blk_writes;
	int resumed = 0, bad = 0;

	for (unsigned long c = 0; c <= total + 2; c++) {
		/* back to the old file */
		budget = -1;
		cut = 0;
		put("/boot/rc", old, 9);
		CHECK(login5("pw123") == FT_OK);
		budget = (long)c;
		s = put_ft("/boot/rc", big + 100, 700);
		budget = -1;
		if (!cut) {
			CHECK(s == FT_OK && file_is("/boot/rc", big + 100, 700));
			continue;
		}
		/* the reset: the memories as they were at the cut, mounted again, ft started again */
		int um = umount("/boot");

		CHECK(um == 0);
		memcpy(boot_mem, boot_snap, sizeof(boot_mem));
		cut = 0;
		int mo = vfs_mount("boot0", "/boot", false);

		CHECK(mo == 0);
		if (getenv("FTT_DEBUG")) {
			printf("    cut %lu: umount %d mount %d\n", c, um, mo);
		}
		restart(cmd);
		int is_old = file_is("/boot/rc", old, 9), is_new = file_is("/boot/rc", big + 100, 700);

		if (!is_old && !is_new) {
			bad++;
			printf("  FAIL cut at block write %lu: /boot/rc is neither old nor new\n", c);
			DIR *d = opendir("/boot");
			struct dirent *e;
			struct stat sb;

			while (d && (e = readdir(d)) != NULL) {
				char full[40];

				snprintf(full, sizeof(full), "/boot/%s", e->d_name);
				printf("    /boot/%s %ld\n", e->d_name, stat(full, &sb) == 0 ? (long)sb.st_size : -1L);
			}
			if (d) {
				closedir(d);
			}
			int fd = open("/boot/rc", O_RDONLY, 0);
			uint8_t b[800];
			int k = fd >= 0 ? read(fd, b, sizeof(b)) : -9;

			printf("    open %d errno %d read %d\n", fd, errno, k);
			int fc = open("/cfg/probe", O_WRONLY | O_CREAT, 0);
			printf("    /cfg/probe open %d errno %d; /boot is %s\n", fc, errno, opendir("/boot") ? "a dir" : "no dir");
			if (fc >= 0) {
				close(fc);
			}
			if (fd >= 0) {
				close(fd);
			}
		}
		CHECK(login5("pw123") == FT_OK);
		s = put_ft("/boot/rc", big + 100, 700);
		if (last_resume > 0) {
			resumed++;
		}
		CHECK(s == FT_OK && file_is("/boot/rc", big + 100, 700));
		if (s != FT_OK) {
			printf("  FAIL cut at block write %lu: the put after the restart: 0x%x\n", c, s);
		}
	}
	CHECK(bad == 0);
	printf("  INFO %s: power cut at each of %lu block writes of a 700-byte put to /boot/rc: %d bad, "
	       "%d resumed\n",
	       drn ? "drn" : "tty", total, bad, resumed);

	/* no temporary file left in /boot */
	{
		DIR *d = opendir("/boot");
		struct dirent *e;
		int t = 0;

		while (d && (e = readdir(d)) != NULL) {
			if (e->d_name[0] == '~') {
				t++;
				printf("  left: /boot/%s\n", e->d_name);
			}
		}
		if (d) {
			closedir(d);
		}
		CHECK(t == 0);
	}

	if (drn) {
		/* the way full for every other answer: the client asks again, the server never loops */
		begin(FT_LOGOUT);
		CHECK(rq5() == FT_OK);
		int ok = 0;

		for (int i = 0; i < 50; i++) {
			full_once = 1;
			port_writes = 0;
			begin(FT_STAT);
			str8("/user/big");
			cl_send(req, rn);
			ft_run();
			ft_run();
			CHECK(port_writes == 1 && cl_recv(ans) == 0);
			if (rq5() == FT_OK) {
				ok++;
			}
		}
		CHECK(ok == 50);

		/* a sender path too long for ft (63+): not answered, nothing breaks */
		peer = "1.2.3.4.5.6.7.8.9.10.11.12.13.14.15.16.17.18.19.20.21.22.23.24.25";
		/* the harness keeps 32 bytes of a peer: skip, see the lib test */
		peer = "1.3.4.67";
	}
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();

	for (unsigned i = 0; i < sizeof(big); i++) {
		big[i] = (uint8_t)((i * 2654435761u) >> 11);
	}
	CHECK(ramdisk_init(&boot0, boot_mem, sizeof(boot_mem)) == 0 && vfs_blk_register("boot0", &boot0.blk) == 0);
	CHECK(ramdisk_init(&cfg0, cfg_mem, sizeof(cfg_mem)) == 0 && vfs_blk_register("cfg0", &cfg0.blk) == 0);
	CHECK(ramdisk_init(&user0, user_mem, sizeof(user_mem)) == 0 && vfs_blk_register("user0", &user0.blk) == 0);
	ram_write = boot0.blk.write;
	boot0.blk.write = cnt_write;
	user0.blk.write = cnt_write;
	CHECK(vfs_mount("boot0", "/boot", true) == 0);
	CHECK(vfs_mount("cfg0", "/cfg", true) == 0);
	CHECK(vfs_mount("user0", "/user", true) == 0);

	CHECK(hp_pipe(to_ft) == 0 && hp_pipe(from_ft) == 0);
	CHECK(vfs_node_create("ttyF", false, NULL, &tty) >= 0);
	CHECK(mkdir("/drn", 0) == 0);
	CHECK(vfs_node_create("/drn/224", false, NULL, &port) >= 0);
	CHECK(vfs_node_create("/drn/.224", false, NULL, &dot) >= 0);
	CHECK(vfs_register_app("ft", LETS_COMMAND_OF(ft_main)) == 0);
	CHECK(system("passwd pw123") == 0);

	srand(11);
	drn = 0;
	attacks("ttyF");
	drn = 1;
	attacks("/drn/224");

	kill_leak();

	if (fails) {
		fprintf(stderr, "ft attack program: FAILED\n");
		return 1;
	}
	printf("ft attack program: ok\n");
	return 0;
}
