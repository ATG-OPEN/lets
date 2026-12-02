/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The ft program (opt/ft.c) on the real kernel, vfs and tfs (RAM disks): the same session over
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

#include <lets-app.h>
#include <poll.h>

static int fails;

#define SHELL_PASSWORD_DEFAULT_TEST "123456" /* bin/shell.c's SHELL_PASSWORD_DEFAULT */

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

/* one request, its answer: the status byte (-1 none) */
static int rq(void)
{
	cl_send(req, rn);
	for (int i = 0; i < 4; i++) {
		ft_run();
		an = cl_recv(ans);
		if (an > 0) {
			CHECK(ans[0] == (req[0] | 0x80u) || ans[0] == 0xFF);
			return an >= 2 ? ans[1] : -1;
		}
	}
	return -1;
}

static uint32_t at32(int i)
{
	return ((uint32_t)ans[i] << 24) | ((uint32_t)ans[i + 1] << 16) | ((uint32_t)ans[i + 2] << 8) |
	       ans[i + 3];
}

static int st(const char *path)
{
	begin(FT_STAT);
	str8(path);
	return rq();
}

static int login(const char *word)
{
	uint8_t mac[32];

	begin(FT_CHALLENGE);
	if (rq() != FT_OK || an != 18) {
		return -1;
	}
	hmac_sha256(word, strlen(word), ans + 2, 16, mac);
	begin(FT_LOGIN);
	memcpy(req + 1, mac, 32);
	rn = 33;
	return rq();
}

static int file_is(const char *path, const uint8_t *data, unsigned int n)
{
	uint8_t b[1200];
	int fd = open(path, O_RDONLY, 0);
	int k = (fd >= 0) ? read(fd, b, sizeof(b)) : -1;

	if (fd >= 0) {
		close(fd);
	}
	return k == (int)n && memcmp(b, data, n) == 0;
}

static void put(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0);

	CHECK(fd >= 0 && write(fd, (void *)text, (unsigned int)strlen(text)) == (int)strlen(text));
	close(fd);
}

/* ------------------------------ the session ------------------------------ */

static void session(const char *node)
{
	uint8_t data[1000];
	char cmd[64];

	for (int i = 0; i < 1000; i++) {
		data[i] = (uint8_t)(i * 13 + drn);
	}
	uint32_t crc = ft_crc32(0, data, sizeof(data));

	snprintf(cmd, sizeof(cmd), "ft -f /user/ %s", node);
	ft_start(cmd);
	put("/boot/rc", "echo old\n");
	put("/user/a", "free file");

	/* IDENTIFY */
	begin(FT_IDENTIFY);
	CHECK(rq() == 9 && an == 20 && memcmp(ans + 2, "am.atg.ft", 9) == 0);

	/* the free directory without a login; the rest refused */
	CHECK(st("/user/a") == FT_OK && ans[2] == FT_KIND_FILE && at32(3) == 9);
	CHECK(st("/user") == FT_OK && ans[2] == FT_KIND_DIR);
	CHECK(st("/boot/rc") == FT_REFUSED);
	CHECK(st("/user/../../boot/rc") == FT_BAD_PATH);
	begin(FT_READ);
	str8("/user/a");
	u32(5);
	u8(100);
	CHECK(rq() == FT_OK && an == 10 && memcmp(ans + 6, "file", 4) == 0);

#ifdef TEST_NO_HMAC
	/* the shell built without SHELL_PASSWORD_HMAC: nothing can be checked, LOGIN fails */
	CHECK(login("pw123") == FT_IO);
	CHECK(st("/boot/rc") == FT_REFUSED);
	return;
#endif

	/* LOGIN with the shell's password; a wrong one first */
	CHECK(login("123456") == FT_REFUSED);
	CHECK(login("pw123") == -1); /* brute pacing: no CHALLENGE for 2 s after a wrong LOGIN */
	fake_us += (uint64_t)FT_LOGIN_DELAY_MS * 1000u;
	CHECK(login("pw123") == FT_OK);
	CHECK(st("/boot/rc") == FT_OK && at32(3) == 9);

	/* /boot/rc replaced: OPEN, WRITE (one repeated), CLOSE */
	begin(FT_OPEN);
	str8("/boot/rc");
	u32(1000);
	u32(crc);
	CHECK(rq() == FT_OK && at32(3) == 0);
	uint8_t h = ans[2];
	uint32_t off = 0;
	int repeated = 0;

	while (off < 1000) {
		unsigned int k = (1000 - off > FT_DATA_MAX) ? FT_DATA_MAX : 1000 - off;

		begin(FT_WRITE);
		u8(h);
		u32(off);
		memcpy(req + rn, data + off, k);
		rn += k;
		if (rq() != FT_OK) {
			CHECK(0);
			break;
		}
		if (!repeated && off > 0) {
			repeated = 1;
			CHECK(rq() == FT_OK && at32(2) == off + k); /* the same again: answered, not written */
		}
		off = at32(2);
	}
	CHECK(file_is("/boot/rc", (const uint8_t *)"echo old\n", 9)); /* not before CLOSE */
	begin(FT_CLOSE);
	u8(h);
	CHECK(rq() == FT_OK);
	CHECK(file_is("/boot/rc", data, 1000));

	/* READ it back */
	begin(FT_READ);
	str8("/boot/rc");
	u32(154);
	u8(200);
	CHECK(rq() == FT_OK && an == 160 && memcmp(ans + 6, data + 154, 154) == 0);

	/* LIST the free directory */
	put("/user/b", "bb");
	begin(FT_LIST);
	str8("/user");
	u8(0);
	u8(0);
	CHECK(rq() == FT_OK && ans[2] == 0xFF && ans[4] == (drn ? 3 : 2)); /* a, b (and big from the tty run) */

	/* a resume after a reset: half written, the program and the file system started again */
	begin(FT_OPEN);
	str8("/user/big");
	u32(1000);
	u32(crc);
	CHECK(rq() == FT_OK);
	h = ans[2];
	begin(FT_WRITE);
	u8(h);
	u32(0);
	memcpy(req + rn, data, 154);
	rn += 154;
	CHECK(rq() == FT_OK && at32(2) == 154);
	CHECK(umount("/user") == 0 && vfs_mount("user0", "/user", false) == 0);
	ft_start(cmd);
	begin(FT_OPEN);
	str8("/user/big");
	u32(1000);
	u32(crc);
	CHECK(rq() == FT_OK && at32(3) == 154);
	h = ans[2];
	for (off = 154; off < 1000;) {
		unsigned int k = (1000 - off > FT_DATA_MAX) ? FT_DATA_MAX : 1000 - off;

		begin(FT_WRITE);
		u8(h);
		u32(off);
		memcpy(req + rn, data + off, k);
		rn += k;
		if (rq() != FT_OK) {
			CHECK(0);
			break;
		}
		off = at32(2);
	}
	begin(FT_CLOSE);
	u8(h);
	CHECK(rq() == FT_OK && file_is("/user/big", data, 1000));

	/* a bad CRC: the target stays */
	begin(FT_OPEN);
	str8("/user/b");
	u32(3);
	u32(12345);
	CHECK(rq() == FT_OK);
	h = ans[2];
	begin(FT_WRITE);
	u8(h);
	u32(0);
	memcpy(req + rn, "xyz", 3);
	rn += 3;
	CHECK(rq() == FT_OK);
	begin(FT_CLOSE);
	u8(h);
	CHECK(rq() == FT_CRC && file_is("/user/b", (const uint8_t *)"bb", 2));

	/* DELETE, LOGOUT (the new ft has no login: a reset ends it) */
	begin(FT_DELETE);
	str8("/user/b");
	CHECK(rq() == FT_OK && st("/user/b") == FT_NOT_FOUND);
	CHECK(st("/boot/rc") == FT_REFUSED);
	CHECK(login("pw123") == FT_OK && st("/boot/rc") == FT_OK);
	begin(FT_LOGOUT);
	CHECK(rq() == FT_OK && st("/boot/rc") == FT_REFUSED);

	/* errors */
	begin(0x33);
	CHECK(rq() == 0x33 && an == 3 && ans[0] == 0xFF && ans[2] == 1);
	begin(FT_STAT);
	u8(40);
	CHECK(rq() == FT_STAT && an == 3 && ans[2] == 2);

	if (drn) {
		/* another sender: its own answers; it ends the first one's login */
		CHECK(login("pw123") == FT_OK);
		peer = "1.3.9";
		CHECK(st("/user/a") == FT_OK);
		peer = "1.3.4.67";
		CHECK(st("/boot/rc") == FT_REFUSED);

		/* a full way: the answer is dropped, not written again */
		full_once = 1;
		port_writes = 0;
		begin(FT_IDENTIFY);
		CHECK(rq() == -1 && port_writes == 1);
		CHECK(rq() == 9); /* the client asks again */
	} else {
		/* a damaged packet: no answer; the next one is answered */
		uint8_t frame[BYTE8_MAX_FRAME_SIZE];
		uint8_t id = FT_IDENTIFY;
		int k = byte8_encode(&id, 1, frame, BYTE8_CRC16_MODE);

		frame[k - 1] ^= 0x01;
		hp_write(to_ft[1], frame, (unsigned int)k);
		ft_run();
		CHECK(cl_recv(ans) == 0);
		begin(FT_IDENTIFY);
		CHECK(rq() == 9);
	}
}

/* no `passwd` ran (a board without /cfg/passwd): the shell's built-in default is ft's password
   too; nothing outside the free directory without LOGIN, a wrong or no word refused */
static void default_password(void)
{
	drn = 1;
	ft_start("ft -f /user /drn/224");
	put("/boot/rc", "echo old\n");
	put("/cfg/x", "cfg");
	CHECK(st("/user") == FT_OK);
	CHECK(st("/boot/rc") == FT_REFUSED && st("/cfg/x") == FT_REFUSED);
	begin(FT_READ);
	str8("/boot/rc");
	u32(0);
	u8(10);
	CHECK(rq() == FT_REFUSED);
	begin(FT_DELETE);
	str8("/cfg/x");
	CHECK(rq() == FT_REFUSED && file_is("/cfg/x", (const uint8_t *)"cfg", 3));
	begin(FT_OPEN);
	str8("/boot/rc");
	u32(3);
	u32(0);
	CHECK(rq() == FT_REFUSED);
	begin(FT_LIST);
	str8("/cfg");
	u8(0);
	u8(0);
	CHECK(rq() == FT_REFUSED);
#ifndef TEST_NO_HMAC
	CHECK(login("wrong") == FT_REFUSED && st("/boot/rc") == FT_REFUSED && st("/cfg/x") == FT_REFUSED);
	fake_us += (uint64_t)FT_LOGIN_DELAY_MS * 1000u;
	CHECK(login("") == FT_REFUSED && st("/boot/rc") == FT_REFUSED);
	fake_us += (uint64_t)FT_LOGIN_DELAY_MS * 1000u;
	CHECK(login(SHELL_PASSWORD_DEFAULT_TEST) == FT_OK && st("/boot/rc") == FT_OK);
	begin(FT_LOGOUT);
	CHECK(rq() == FT_OK && st("/cfg/x") == FT_REFUSED);
	fake_us += (uint64_t)FT_LOGIN_DELAY_MS * 1000u;
#endif
	remove("/cfg/x");
}

/* `passwd -` after `passwd pw123`: the built-in default again, never no password (owner
   2026-12-02): outside the free directory still needs LOGIN, now with the default */
static void default_again(void)
{
	CHECK(system("passwd -") == 0);
	drn = 1;
	ft_start("ft -f /user /drn/224");
	CHECK(st("/user") == FT_OK && st("/boot/rc") == FT_REFUSED);
#ifndef TEST_NO_HMAC
	fake_us += (uint64_t)FT_LOGIN_DELAY_MS * 1000u;
	CHECK(login("pw123") == FT_REFUSED && st("/boot/rc") == FT_REFUSED);
	fake_us += (uint64_t)FT_LOGIN_DELAY_MS * 1000u;
	CHECK(login(SHELL_PASSWORD_DEFAULT_TEST) == FT_OK && st("/boot/rc") == FT_OK);
	begin(FT_LOGOUT);
	CHECK(rq() == FT_OK && st("/boot/rc") == FT_REFUSED);
#else
	CHECK(login(SHELL_PASSWORD_DEFAULT_TEST) == FT_IO && st("/boot/rc") == FT_REFUSED);
#endif
}

static uint8_t boot_mem[16384], cfg_mem[8192], user_mem[16384];
static ramdisk_t boot0, cfg0, user0;

int main(void)
{
	task_initialize(fake_clock);
	CHECK(vfs_initialize() == 0);
	shell_initialize();
	vfs_bin_initialize();

	CHECK(ramdisk_init(&boot0, boot_mem, sizeof(boot_mem)) == 0 && vfs_blk_register("boot0", &boot0.blk) == 0);
	CHECK(ramdisk_init(&cfg0, cfg_mem, sizeof(cfg_mem)) == 0 && vfs_blk_register("cfg0", &cfg0.blk) == 0);
	CHECK(ramdisk_init(&user0, user_mem, sizeof(user_mem)) == 0 && vfs_blk_register("user0", &user0.blk) == 0);
	CHECK(vfs_mount("boot0", "/boot", true) == 0);
	CHECK(vfs_mount("cfg0", "/cfg", true) == 0);
	CHECK(vfs_mount("user0", "/user", true) == 0);

	CHECK(hp_pipe(to_ft) == 0 && hp_pipe(from_ft) == 0);
	CHECK(vfs_node_create("ttyF", false, NULL, &tty) >= 0);
	CHECK(mkdir("/drn", 0) == 0);
	CHECK(vfs_node_create("/drn/224", false, NULL, &port) >= 0);
	CHECK(vfs_node_create("/drn/.224", false, NULL, &dot) >= 0);
	CHECK(vfs_register_app("ft", LETS_COMMAND_OF(ft_main)) == 0);
	default_password();
	CHECK(system("passwd pw123") == 0);

	/* usage */
	CHECK(system("ft") == -1 && system("ft -f /user") == -1 && system("ft -x a b") == -1);
	CHECK(system("ft -f ../x ttyF") == -1);
	/* a free directory that is not there (tfs is flat: no /cfg/user): said, and ft still runs
	   (prints "ft: free directory /cfg/user is not a directory: every file needs LOGIN") */
	CHECK(system("ft -f /cfg/user ttyF") == 0);

	drn = 0;
	session("ttyF");
	drn = 1;
	session("/drn/224");
	default_again();

	if (fails) {
		fprintf(stderr, "ft program: FAILED\n");
		return 1;
	}
	printf("ft program%s: ok\n",
#ifdef TEST_NO_HMAC
	       " (no SHELL_PASSWORD_HMAC)"
#else
	       ""
#endif
	);
	return 0;
}
