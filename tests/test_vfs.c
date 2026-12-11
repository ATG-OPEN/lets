/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * vfs host test: the tiny file system on a RAM disk and on emulated SPI chips (25LC1024 EEPROM,
 * 23LC1024 SRAM, SST25VF flash, byte by byte as the real ones answer), power loss, and the tree over the node
 * table: paths, bare names, /bin, /dev, /opt, /tmp, mounts, open / read / write / lseek and
 * the shell commands.
 */
#include <errno.h>

#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../bin/date.h"

/* a clock the test moves (0: as without one, before the date test) */
static uint64_t fake_us;

static uint64_t fake_clock(void)
{
	return fake_us;
}
#include "../lib/args.h"
#include "../vfs/vfs.h"
#include "../vfs/dev/ramdisk.h"
#include "../vfs/dev/ee25.h"
#include "../vfs/dev/sram23.h"
#include "../vfs/dev/flash24.h"
#include "../vfs/dev/part.h"
#include "../vfs/dev/sst25.h"

#include <time.h> /* the C library's calendar, to check date_format() against */

ALLOC_INIT_HEAP(8192);

static int failures;
#define CHECK(c)                                                                     \
	do {                                                                         \
		if (!(c)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			failures++;                                                  \
		}                                                                    \
	} while (0)

/* -------------------------------------------------------------------------- */
/* an SPI memory chip, emulated: 25xx EEPROM (WREN, page wrap, WIP) or 23xx SRAM */

#define CHIP_SIZE 131072u

typedef struct {
	uint8_t mem[CHIP_SIZE];
	bool eeprom;
	uint16_t page;
	bool selected, wel;
	int busy;  /* status reads until a page write is done */
	int count; /* bytes since select */
	uint8_t cmd;
	uint32_t addr, base;
	unsigned writes; /* page writes */
} chip_t;

static chip_t ee_chip = {.eeprom = true, .page = 256};
static chip_t ram_chip = {.eeprom = false};
static chip_t *bus_chip;

static uint8_t chip_exchange(chip_t *c, uint8_t b)
{
	int n = c->count++;

	if (n == 0) {
		c->cmd = b;
		c->addr = 0;
		if (c->eeprom && b == 0x06) {
			c->wel = true;
		}
		return 0xFF;
	}

	if (c->cmd == 0x05) { /* RDSR */
		if (c->busy > 0) {
			c->busy--;
			return 0x03;
		}
		return c->wel ? 0x02 : 0x00;
	}

	if (c->cmd == 0x01) { /* WRMR */
		return 0xFF;
	}

	if (n <= 3) { /* 3 address bytes */
		c->addr = (c->addr << 8) | b;
		c->base = c->addr;
		return 0xFF;
	}

	uint32_t a = c->addr % CHIP_SIZE;

	if (c->cmd == 0x03) {
		c->addr++;
		return c->mem[a];
	}

	if (c->cmd == 0x02 && (!c->eeprom || c->wel)) {
		c->mem[a] = b;
		if (c->eeprom) { /* the address wraps inside the page, as on the chip */
			uint32_t page = c->base & ~(uint32_t)(c->page - 1u);
			c->addr = page + ((c->addr + 1 - page) % c->page);
		} else {
			c->addr++;
		}
	}

	return 0xFF;
}

static void chip_select(chip_t *c, bool on)
{
	if (!on && c->selected && c->eeprom && c->cmd == 0x02 && c->count > 4 && c->wel) {
		c->wel = false;
		c->busy = 3;
		c->writes++;
	}
	c->selected = on;
	c->count = 0;
}

static void ee_select(bool on)
{
	bus_chip = &ee_chip;
	chip_select(&ee_chip, on);
}

static void ram_select(bool on)
{
	bus_chip = &ram_chip;
	chip_select(&ram_chip, on);
}

static uint8_t bus_exchange(uint8_t b)
{
	return chip_exchange(bus_chip, b);
}

static const vfs_spi_t ee_spi = {ee_select, bus_exchange};
static const vfs_spi_t ram_spi = {ram_select, bus_exchange};

/* -------------------------------------------------------------------------- */

static uint8_t pattern(uint32_t i)
{
	return (uint8_t)(i * 7u + (i >> 8));
}

static int fill_file(tfs_t *fs, const char *name, uint32_t size, uint8_t mode)
{
	tfs_file_t f;
	uint8_t buf[50];

	if (tfs_open(fs, &f, name, mode) < 0) {
		return -1;
	}
	for (uint32_t i = 0; i < size;) {
		unsigned n = (size - i < sizeof(buf)) ? (unsigned)(size - i) : sizeof(buf);
		for (unsigned k = 0; k < n; k++)
			buf[k] = pattern(i + k);
		if (tfs_write(&f, buf, n) != (int)n)
			return -1;
		i += n;
	}
	return tfs_close(&f);
}

static bool check_file(tfs_t *fs, const char *name, uint32_t size)
{
	tfs_file_t f;
	uint8_t buf[37];
	uint32_t i = 0;
	int n;

	if (tfs_open(fs, &f, name, 0) < 0 || f.size != size)
		return false;
	while ((n = tfs_read(&f, buf, sizeof(buf))) > 0) {
		for (int k = 0; k < n; k++, i++)
			if (buf[k] != pattern(i))
				return false;
	}
	return i == size;
}

/* the file system itself, on any device */
static void test_tfs(vfs_blk_t *blk, uint16_t bsize)
{
	tfs_t fs;
	tfs_info_t t;
	tfs_file_t f;

	CHECK(tfs_format(blk, bsize, 16) == 0);
	CHECK(tfs_mount(&fs, blk) == 0);
	uint32_t empty = tfs_free(&fs);
	CHECK(empty > 0 && empty <= blk->size);

	/* several blocks, read back, CRC as zlib's */
	CHECK(fill_file(&fs, "image", 5000, TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	CHECK(check_file(&fs, "image", 5000));
	CHECK(tfs_stat(&fs, "image", &t) == 0 && (t.attr & TFS_ATTR_CRC));
	uint8_t all[5000];
	for (int i = 0; i < 5000; i++)
		all[i] = pattern(i);
	CHECK(t.crc == tfs_crc32(0, all, 5000));
	CHECK(tfs_crc32(0, "123456789", 9) == 0xCBF43926ul);
	CHECK(tfs_free(&fs) == empty - ((5000 + bsize - 1) / bsize) * bsize);

	/* seek and read in the middle */
	uint8_t b[10];
	CHECK(tfs_open(&fs, &f, "image", 0) == 0);
	CHECK(tfs_seek(&f, 4321, 0) == 4321);
	CHECK(tfs_read(&f, b, 10) == 10 && b[0] == pattern(4321) && b[9] == pattern(4330));
	CHECK(tfs_seek(&f, -10, 2) == 4990);
	CHECK(tfs_read(&f, b, 10) == 10 && tfs_read(&f, b, 10) == 0);
	CHECK(tfs_seek(&f, 1, 2) == -1);
	CHECK(tfs_close(&f) == 0);

	/* append keeps the CRC going; an overwrite clears it */
	CHECK(tfs_open(&fs, &f, "image", TFS_WRITE | TFS_APPEND) == 0);
	CHECK(tfs_write(&f, "xyz", 3) == 3 && tfs_close(&f) == 0);
	CHECK(tfs_stat(&fs, "image", &t) == 0 && t.size == 5003 && (t.attr & TFS_ATTR_CRC));
	uint8_t tail[3] = {'x', 'y', 'z'};
	CHECK(t.crc == tfs_crc32(tfs_crc32(0, all, 5000), tail, 3));
	CHECK(tfs_open(&fs, &f, "image", TFS_WRITE) == 0);
	CHECK(tfs_write(&f, "A", 1) == 1 && tfs_close(&f) == 0);
	CHECK(tfs_stat(&fs, "image", &t) == 0 && t.size == 5003 && !(t.attr & TFS_ATTR_CRC));

	/* names, rename, remove, listing */
	CHECK(tfs_open(&fs, &f, "image", TFS_CREATE | TFS_EXCL) == -1);
	CHECK(tfs_open(&fs, &f, "nothing", 0) == -1);
	CHECK(tfs_open(&fs, &f, "a/b", TFS_CREATE) == -1);
	CHECK(tfs_open(&fs, &f, "sixteen-chars-xx", TFS_CREATE) == -1);
	CHECK(fill_file(&fs, "cfg", 10, TFS_WRITE | TFS_CREATE) == 0);
	CHECK(tfs_rename(&fs, "cfg", "config") == 0 && tfs_stat(&fs, "cfg", &t) == -1);
	uint8_t idx = 0;
	int count = 0;
	while (tfs_dir(&fs, &idx, &t) == 0)
		count++;
	CHECK(count == 2);
	CHECK(tfs_remove(&fs, "image") == 0 && tfs_remove(&fs, "image") == -1);
	CHECK(tfs_remove(&fs, "config") == 0);
	CHECK(tfs_free(&fs) == empty);

	/* full: a short write, then nothing; the space comes back */
	CHECK(tfs_open(&fs, &f, "big", TFS_WRITE | TFS_CREATE) == 0);
	uint8_t chunk[64];
	memset(chunk, 0x5A, sizeof(chunk));
	uint32_t total = 0;
	int n;
	while ((n = tfs_write(&f, chunk, sizeof(chunk))) > 0)
		total += n;
	CHECK(total == empty && tfs_free(&fs) == 0);
	CHECK(tfs_close(&f) == 0 && tfs_remove(&fs, "big") == 0 && tfs_free(&fs) == empty);

	/* the directory is full */
	char name[8];
	for (int i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "f%d", i);
		CHECK(fill_file(&fs, name, 1, TFS_WRITE | TFS_CREATE) == 0);
	}
	CHECK(fill_file(&fs, "one-more", 1, TFS_WRITE | TFS_CREATE) == -1);
	for (int i = 0; i < 16; i++) {
		snprintf(name, sizeof(name), "f%d", i);
		CHECK(tfs_remove(&fs, name) == 0);
	}

	/* a mount sees the same files */
	CHECK(fill_file(&fs, "keep", 777, TFS_WRITE | TFS_CREATE) == 0);
	tfs_t again;
	CHECK(tfs_mount(&again, blk) == 0 && check_file(&again, "keep", 777));
}

/* a device that loses every write after the first cut_left ones ("power is gone") */
static int cut_left;
static int (*cut_write_real)(vfs_blk_t *, uint32_t, const void *, unsigned int);

static int cut_write(vfs_blk_t *blk, uint32_t addr, const void *buffer, unsigned int length)
{
	if (cut_left == 0)
		return 0;
	cut_left--;
	return cut_write_real(blk, addr, buffer, length);
}

/* tfs_rename() over an existing file, cut after each write: the target is old or new, never gone */
static void test_rename_power_loss(vfs_blk_t *blk)
{
	tfs_t fs;
	tfs_info_t t;

	for (int cut = 0; cut < 4; cut++) {
		CHECK(tfs_format(blk, 64, 8) == 0 && tfs_mount(&fs, blk) == 0);
		uint32_t empty = tfs_free(&fs);
		CHECK(fill_file(&fs, "rc", 100, TFS_WRITE | TFS_CREATE) == 0);
		CHECK(fill_file(&fs, "~tmp", 300, TFS_WRITE | TFS_CREATE) == 0);
		cut_write_real = blk->write;
		blk->write = cut_write;
		cut_left = cut;
		tfs_rename(&fs, "~tmp", "rc");
		blk->write = cut_write_real;
		CHECK(tfs_mount(&fs, blk) == 0);
		CHECK(tfs_stat(&fs, "rc", &t) == 0 && (t.size == 100 || t.size == 300));
		CHECK(check_file(&fs, "rc", t.size));
		if (t.size == 100) {
			CHECK(cut == 0 && check_file(&fs, "~tmp", 300));
		} else {
			CHECK(cut > 0 && tfs_stat(&fs, "~tmp", &t) == -1);
			CHECK(tfs_free(&fs) == empty - 5 * 64);
		}
	}
}

/* power loss: nothing written after the last close counts, nothing leaks */
static void test_power_loss(vfs_blk_t *blk)
{
	tfs_t fs;
	tfs_file_t f;
	tfs_info_t t;

	CHECK(tfs_format(blk, 64, 8) == 0 && tfs_mount(&fs, blk) == 0);
	uint32_t empty = tfs_free(&fs);
	CHECK(fill_file(&fs, "config", 300, TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	uint32_t used = tfs_free(&fs);

	/* a replacement cut off before close: the old file is still there */
	CHECK(tfs_open(&fs, &f, "config", TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	uint8_t junk[200];
	memset(junk, 0xEE, sizeof(junk));
	CHECK(tfs_write(&f, junk, sizeof(junk)) == 200);
	CHECK(check_file(&fs, "config", 300)); /* readers see the old one meanwhile */
	CHECK(tfs_mount(&fs, blk) == 0);       /* "power loss" */
	CHECK(check_file(&fs, "config", 300));
	CHECK(tfs_free(&fs) == used);

	/* the replacement closed: the new one, the old blocks free */
	CHECK(fill_file(&fs, "config", 100, TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	CHECK(check_file(&fs, "config", 100));
	CHECK(tfs_free(&fs) == empty - 2 * 64);

	/* an append cut off before close: the size committed before, no leaked blocks */
	CHECK(tfs_open(&fs, &f, "config", TFS_WRITE | TFS_APPEND) == 0);
	CHECK(tfs_write(&f, junk, sizeof(junk)) == 200);
	CHECK(tfs_mount(&fs, blk) == 0);
	CHECK(check_file(&fs, "config", 100) && tfs_free(&fs) == empty - 2 * 64);

	/* both old and new committed (cut between the two steps of close): the newer wins */
	CHECK(tfs_open(&fs, &f, "config", TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	CHECK(tfs_write(&f, "new", 3) == 3);
	f.mode &= (uint8_t)~0x20u; /* close without dropping the old entry */
	CHECK(tfs_close(&f) == 0);
	CHECK(tfs_mount(&fs, blk) == 0);
	CHECK(tfs_stat(&fs, "config", &t) == 0 && t.size == 3);
	uint8_t idx = 0;
	int count = 0;
	while (tfs_dir(&fs, &idx, &t) == 0)
		count++;
	CHECK(count == 1 && tfs_free(&fs) == empty - 64);

	/* not a file system */
	memset(junk, 0, sizeof(junk));
	CHECK(blk->write(blk, 0, junk, 16) == 0 && tfs_mount(&fs, blk) == -1);
}

/* -------------------------------------------------------------------------- */
/* the tree */

static char sink[512];
static unsigned sink_len;

static int sink_write(void *args, void *buffer, unsigned int length)
{
	if (sink_len + length < sizeof(sink)) {
		memcpy(sink + sink_len, buffer, length);
		sink_len += length;
		sink[sink_len] = '\0';
	}
	return (int)length;
}

static vfs_handler_t sink_node = {.write_handler = sink_write};

/* a terminal for the shell: read() returns the keys given to type(), the echo goes to screen */
static const char *keys = "";
static char screen[512];
static unsigned screen_len;

static int term_read(void *args, void *buffer, unsigned int length)
{
	(void)args;
	unsigned n = (unsigned)strlen(keys);
	if (n > length)
		n = length;
	memcpy(buffer, keys, n);
	keys += n;
	return (int)n;
}

static int term_write(void *args, void *buffer, unsigned int length)
{
	(void)args;
	if (screen_len + length < sizeof(screen)) {
		memcpy(screen + screen_len, buffer, length);
		screen_len += length;
		screen[screen_len] = '\0';
	}
	return (int)length;
}

static vfs_handler_t term_node = {.read_handler = term_read, .write_handler = term_write};

int shell_loop(void *args, uint64_t system_time); /* bin/shell.c: the shell task */

static int hold_task(void *arg, uint64_t now)
{
	return 1;
}

/* a command that leaves a task behind */
static int cmd_hold(void *args, int argc, char *argv[])
{
	return (task_create("hold", hold_task, NULL) == NULL) ? -1 : 0;
}

/* types @p text (then Ctrl-U, so the line is empty again) and returns what was shown */
static const char *type(const char *text)
{
	screen_len = 0;
	screen[0] = '\0';
	keys = text;
	while (*keys != '\0')
		shell_loop(NULL, 0);

	static char shown[sizeof(screen)];
	strcpy(shown, screen);
	keys = "\x15";
	shell_loop(NULL, 0);
	return shown;
}

static int last_argc;
static int cmd_probe(void *args, int argc, char *argv[]);

static char script_path[64], script_name[16];

static int cmd_script(void *args, int argc, char *argv[])
{
	if (argc != 3)
		return -1;
	strcpy(script_path, argv[1]);
	strcpy(script_name, argv[2]);
	return 5;
}

/* runs a script file line by line, at once (argscript would start a task) */
static int line_script(void *args, int argc, char *argv[])
{
	char text[512];
	int fd = open(argv[1], 0, 0);
	int n = (fd < 0) ? -1 : read(fd, text, sizeof(text) - 1);

	if (fd >= 0)
		close(fd);
	if (n < 0)
		return -1;
	text[n] = '\0';

	for (char *line = strtok(text, "\n"); line != NULL; line = strtok(NULL, "\n"))
		if (line[0] != '#')
			system(line);
	return 0;
}

static int gpio_value;

static int gpio_read(void *args, void *buffer, unsigned int length)
{
	(void)args;
	memcpy(buffer, &gpio_value, sizeof(gpio_value));
	return (int)length;
}

static vfs_handler_t gpio_node = {
	.read_handler = gpio_read, .write_handler = sink_write, .execute_handler = cmd_probe};

/* true when directory @p path lists @p name */
static bool dir_has(const char *path, const char *name)
{
	vfs_path_t d;
	vfs_dirent_t e;
	uint16_t index = 0;

	if (vfs_resolve(path, &d) != 0 || d.kind != VFS_DIR)
		return false;
	while (vfs_dir_read(d.dir, &index, &e) == 0)
		if (strcmp(e.name, name) == 0)
			return true;
	return false;
}
static int cmd_probe(void *args, int argc, char *argv[])
{
	last_argc = argc;
	return 7;
}

/* a refusal a caller tells apart by errno: it prints, then says EBUSY */
static int cmd_busy(void *args, int argc, char *argv[])
{
	printf("-busy\n");
	errno = EBUSY;
	return -1;
}

/* a line longer than printf()'s own buffer (256) */
static int cmd_long(void *args, int argc, char *argv[])
{
	char line[401];

	for (int i = 0; i < 400; i++) {
		line[i] = (char)('a' + i % 26);
	}

	line[400] = '\0';

	return printf("%s|\n", line) == 402 ? 0 : -1;
}

/* what a command prints with printf: the console `std` gave, ttyS1 (the sink) here; what the
 * sink held before is kept */
static const char *capture(const char *command)
{
	static char text[512];
	static char kept[sizeof(sink)];
	unsigned kept_len = sink_len;

	memcpy(kept, sink, sizeof(sink));
	sink_len = 0;
	sink[0] = '\0';
	system(command);
	vfs_stdout_flush();
	strncpy(text, sink, sizeof(text) - 1);
	text[sizeof(text) - 1] = '\0';
	memcpy(sink, kept, sizeof(sink));
	sink_len = kept_len;
	return text;
}

static int read_all(const char *path, char *buf, unsigned size)
{
	int fd = open(path, 0, 0);
	if (fd < 0)
		return -1;
	int n = read(fd, buf, size - 1);
	close(fd);
	buf[n < 0 ? 0 : n] = '\0';
	return n;
}

static int rename_read(void *args, void *buffer, unsigned int length)
{
	return 0;
}

static int plain_cmd(void *args, int argc, char *argv[])
{
	return 0;
}

static void test_tree(void)
{
	static uint8_t ram0_mem[4096];
	static ramdisk_t ram0;
	static ee25_t ee0;
	static sram23_t ram1;
	vfs_path_t p;
	char buf[128];

	CHECK(vfs_initialize() == 0);
	shell_initialize();
	CHECK(vfs_bin_initialize() == 0);
	/* the shell password is the default (123456), never off: a terminal below logs in with it */

	/* a plain node is in /dev and found by its bare name from anywhere */
	CHECK(vfs_node_create("ttyS1", false, NULL, &sink_node) >= 0);
	CHECK(vfs_resolve("/dev/ttyS1", &p) == 0 && p.kind == VFS_NODE);
	int tty = open("ttyS1", 0, 0);
	CHECK(tty > 2 && vfs_fd_node(tty) == vfs_nodes_get() + p.node && close(tty) == 0);
	tty = open("/dev/ttyS1", 0, 0);
	CHECK(tty > 2 && close(tty) == 0 && close(tty) == -1);
	CHECK(open("/bin/ttyS1", 0, 0) == -1);
	CHECK(system("std ttyS1") == 0);

	/* commands are in /bin: vfs_register_app, the kernel's and the vfs ones */
	CHECK(vfs_register_app("probe", cmd_probe) == 0);
	CHECK(vfs_register_app("hold", cmd_hold) == 0);
	CHECK(vfs_resolve("/bin/probe", &p) == 0 && p.kind == VFS_NODE);
	CHECK(system("/bin/echo a") == 0); /* a built-in, in flash */
	CHECK(system("probe a b") == 7 && last_argc == 3);
	CHECK(system("/bin/probe a") == 7 && last_argc == 2);
	CHECK(system("ttyS1") == -1 && system("nothing") == -1);

	/* /opt */
	CHECK(vfs_register_app("/opt/tool", cmd_probe) == 0);
	CHECK(vfs_resolve("/opt/tool", &p) == 0 && p.kind == VFS_NODE);
	CHECK(vfs_resolve("/bin/tool", &p) == 0 && p.kind == VFS_NONE);
	CHECK(system("/opt/tool x y z") == 7 && last_argc == 4);
	CHECK(system("tool 1") == 7 && last_argc == 2);

	/* directories */
	CHECK(system("cd /tmp") == 0 && vfs_dir_path(vfs_cwd(), buf, sizeof(buf)) == 0);
	CHECK(strcmp(buf, "/tmp") == 0);
	CHECK(system("mkdir logs") == 0 && system("cd logs") == 0);
	CHECK(vfs_dir_path(vfs_cwd(), buf, sizeof(buf)) == 0 && strcmp(buf, "/tmp/logs") == 0);
	CHECK(system("cd ../..") == 0 && vfs_cwd() == VFS_ROOT);
	CHECK(system("cd /nothing") == -1);
	CHECK(vfs_mkdir("/tmp/logs") == -1 && vfs_mkdir("/bin/x") == -1);
	vfs_path_t tp;
	CHECK(vfs_resolve("/dev/ttyS1", &tp) == 0 && vfs_resolve("/tmp/../dev/./ttyS1", &p) == 0);
	CHECK(p.node == tp.node);

	/* RAM files outside a mount: the kernel's touch, now with paths */
	CHECK(system("touch /tmp/logs/a") == 0);
	CHECK(system("echo hello > /tmp/logs/a") == 0);
	CHECK(read_all("/tmp/logs/a", buf, sizeof(buf)) == 6 && strcmp(buf, "hello\n") == 0);
	{
		/* ls -l shows the bytes stored in a RAM file */
		vfs_path_t d;
		vfs_dirent_t e;
		uint16_t index = 0;
		uint32_t size = 0;

		CHECK(vfs_resolve("/tmp/logs", &d) == 0 && d.kind == VFS_DIR);
		while (vfs_dir_read(d.dir, &index, &e) == 0) {
			if (strcmp(e.name, "a") == 0) {
				size = e.size;
			}
		}
		CHECK(size == 6);
	}
	CHECK(system("rm /tmp/logs") == -1); /* not empty */
	CHECK(system("mv /tmp/logs/a /tmp/b") == 0 && read_all("/tmp/b", buf, sizeof(buf)) == 6);
	CHECK(system("rm /tmp/b") == 0 && system("rm /tmp/logs") == 0);
	CHECK(system("rm ttyS1") == -1); /* devices stay */

	/* block devices in /dev, mounted */
	CHECK(ramdisk_init(&ram0, ram0_mem, sizeof(ram0_mem)) == 0);
	CHECK(ee25_init(&ee0, &ee_spi, CHIP_SIZE, 256) == 0);
	memset(ram_chip.mem, 0x55, sizeof(ram_chip.mem));
	CHECK(sram23_init(&ram1, &ram_spi, CHIP_SIZE) == 0);
	CHECK(vfs_blk_register("ram0", &ram0.blk) == 0);
	CHECK(vfs_blk_register("ee0", &ee0.blk) == 0);
	CHECK(vfs_blk_register("ram1", &ram1.blk) == 0);
	CHECK(vfs_blk_get("/dev/ee0") == &ee0.blk);

	CHECK(system("mount ram1 /tmp") == -1); /* no file system yet */
	CHECK(system("mount -f ram1 /tmp") == 0);
	CHECK(system("mkfs ee0 256 32") == 0);
	CHECK(system("mount ee0 /mnt/ee") == 0);
	CHECK(system("mount ee0 /mnt/again") == -1);
	CHECK(system("mkfs ee0") == -1); /* mounted */
	CHECK(vfs_resolve("/mnt/ee", &p) == 0 && p.kind == VFS_DIR && vfs_mount_get(p.dir, NULL));

	/* files by path: echo, cat, cp, the CRC */
	CHECK(system("echo ram file > /tmp/x") == 0);
	CHECK(read_all("/tmp/x", buf, sizeof(buf)) == 9 && strcmp(buf, "ram file\n") == 0);
	CHECK(system("echo line1 > /mnt/ee/boot.as") == 0);
	CHECK(system("echo line2 >> /mnt/ee/boot.as") == 0);
	CHECK(read_all("/mnt/ee/boot.as", buf, sizeof(buf)) == 12);
	CHECK(strcmp(buf, "line1\nline2\n") == 0);
	/* help without a table in flash (bin/help.c, VFS_HELP_FILE): the cards' file, each after "\fNAME" */
	{
		/* a header longer than a name first: it matches nothing and writes nothing past the name */
		static const char cards[] = "\fa-header-much-longer-than-any-node-name\nlong - LONG\n"
					    "\fls\nls - LS\nusage: ls\n\nmore of ls\n"
					    "\fprobe\nprobe - PROBE\nusage: probe\n\nmore\n";
		int hf = open("/mnt/ee/help.txt", O_WRONLY | O_CREAT | O_TRUNC, 0);

		CHECK(strcmp(capture("help"), "help: no /mnt/ee/help.txt on this board (dcp it: make help-file)\n"
					      "help NAME: NAME's whole card; NAME -h: its usage. A name in /dev (a "
					      "pin, a val) is a command too: help pin-node, help val-node\n") == 0);
		CHECK(hf >= 0 && write(hf, (void *)cards, sizeof(cards) - 1) == (int)sizeof(cards) - 1 &&
		      close(hf) == 0);
		CHECK(strncmp(capture("help"), "long - LONG\nls - LS\nprobe - PROBE\nhelp NAME", 43) == 0);
		CHECK(strcmp(capture("help /bin/ls"), "ls - LS\nusage: ls\n\nmore of ls\n") == 0);
		CHECK(strcmp(capture("ls -h"), "ls - LS\nusage: ls\n") == 0);
		CHECK(strcmp(capture("probe -h"), "probe - PROBE\nusage: probe\n") == 0);
		CHECK(system("help none") == -1);
		CHECK(system("rm /mnt/ee/help.txt") == 0);
	}
	CHECK(system("echo replaced > /mnt/ee/boot.as") == 0);
	/* an O_TRUNC write is not committed while the file it replaces is still open elsewhere (its
	   close would free the blocks the other handle reads): close says -1, the old file stays */
	{
		int a = open("/mnt/ee/boot.as", O_RDONLY, 0);
		int w = open("/mnt/ee/boot.as", O_WRONLY | O_CREAT | O_TRUNC, 0);

		CHECK(a >= 0 && w >= 0 && write(w, "new\n", 4) == 4);
		CHECK(close(w) == -1);
		CHECK(read(a, buf, sizeof(buf)) == 9 && strncmp(buf, "replaced\n", 9) == 0);
		CHECK(close(a) == 0);
		CHECK(read_all("/mnt/ee/boot.as", buf, sizeof(buf)) == 9 && strcmp(buf, "replaced\n") == 0);
		/* the reader opened after the write began: the same */
		w = open("/mnt/ee/boot.as", O_WRONLY | O_CREAT | O_TRUNC, 0);
		a = open("/mnt/ee/boot.as", O_RDONLY, 0);
		CHECK(a >= 0 && w >= 0 && write(w, "new\n", 4) == 4 && close(w) == -1 && close(a) == 0);
		/* the reader closed first (as ed does): replaced */
		a = open("/mnt/ee/boot.as", O_RDONLY, 0);
		w = open("/mnt/ee/boot.as", O_WRONLY | O_CREAT | O_TRUNC, 0);
		CHECK(a >= 0 && w >= 0 && write(w, "new\n", 4) == 4 && close(a) == 0 && close(w) == 0);
		CHECK(read_all("/mnt/ee/boot.as", buf, sizeof(buf)) == 4 && strcmp(buf, "new\n") == 0);
		CHECK(system("echo replaced > /mnt/ee/boot.as") == 0);
	}
	/* an abort of a handle someone else still holds drops only that reference: the slot is not
	   freed under the other holder (open() must not reuse it), and the last close aborts too:
	   the new file is not made */
	{
		int w = open("/mnt/ee/held", O_WRONLY | O_CREAT | O_TRUNC, 0);

		CHECK(w >= 0 && write(w, "x\n", 2) == 2);
		vfs_fd_hold(w);
		CHECK(ioctl(w, LETS_IOC_ABORT) == -1);

		int o = open("/tmp/other", O_WRONLY | O_CREAT, 0);

		CHECK(o >= 0 && o != w && close(o) == 0);
		close(w);
		CHECK(read_all("/mnt/ee/held", buf, sizeof(buf)) < 0);
		CHECK(system("rm /tmp/other") == 0);
	}
	CHECK(read_all("/mnt/ee/boot.as", buf, sizeof(buf)) == 9);

	/* a redirect closes what it opened: this would run out of handles */
	for (int i = 0; i < 20; i++) {
		CHECK(system("echo again > /mnt/ee/again") == 0);
		CHECK(system("cat < /mnt/ee/again > /tmp/again") == 6 && system("rm /tmp/again") == 0);
	}

	/* the command's errno stays what it left, also after its redirection was closed */
	CHECK(vfs_register_app("busy", cmd_busy) == 0);
	errno = 0;
	CHECK(system("busy > /tmp/busy") == -1 && errno == EBUSY);
	errno = 0;
	CHECK(system("busy") == -1 && errno == EBUSY);
	CHECK(read_all("/tmp/busy", buf, sizeof(buf)) == 6 && system("rm /tmp/busy") == 0);

	CHECK(system("echo x > /no/such/dir/x") == -1);
	CHECK(system("echo y > /mnt/ee/a > /no/such/dir/x") == -1);

	/* a task keeps the file open after the command, the last one out closes it */
	CHECK(system("hold > /mnt/ee/held") == 0);

	int held = task_get_data()[1].streams.out;

	CHECK(vfs_file_is(held) && write(held, "held\n", 5) == 5);
	CHECK(vfs_file_is(held) && task_stop_byname("hold") == 0 && !vfs_file_is(held));
	CHECK(read_all("/mnt/ee/held", buf, sizeof(buf)) == 5 && strcmp(buf, "held\n") == 0);

	/* an open file is not removed or replaced under its reader */
	int rd = open("/mnt/ee/held", O_RDONLY, 0);

	CHECK(rd > 2);
	CHECK(system("rm /mnt/ee/held") == -1 && system("mv /mnt/ee/again /mnt/ee/held") == -1);
	CHECK(system("mv /mnt/ee/held /mnt/ee/held2") == 0 && system("mv /mnt/ee/held2 /mnt/ee/held") == 0);
	CHECK(read(rd, buf, sizeof(buf)) == 5 && close(rd) == 0);
	CHECK(system("rm /mnt/ee/held") == 0 && system("rm /mnt/ee/again") == 0);
	system("rm /mnt/ee/a");

	CHECK(system("cd /mnt/ee") == 0 && read_all("boot.as", buf, sizeof(buf)) == 9);
	CHECK(system("cp boot.as /tmp") == 0 && read_all("/tmp/boot.as", buf, sizeof(buf)) == 9);
	CHECK(system("crc boot.as") == 0);
	CHECK(system("mv boot.as rc") == 0 && vfs_resolve("rc", &p) == 0 && p.kind == VFS_FILE);
	CHECK(system("mv rc /tmp/rc") == -1); /* another file system: cp */
	CHECK(system("cat rc") == 9 && strcmp(capture("cat rc"), "replaced\n") == 0);
	CHECK(write(1, "to the console\n", 15) == 15); /* stdout goes to the node `std` gave it */
	CHECK(system("ls -l") == 1);
	CHECK(system("ls /") == 6); /* bin dev opt tmp mnt proc */
	CHECK(system("cd /") == 0);

	/* a device that also takes commands (a GPIO, ttyS1 -b) is in /dev, not /bin */
	CHECK(vfs_node_create("led1", false, NULL, &gpio_node) > 2);
	CHECK(dir_has("/dev", "led1") && dir_has("/dev", "ttyS1") && dir_has("/dev", "ee0"));
	CHECK(!dir_has("/bin", "led1") && !dir_has("/bin", "ttyS1"));
	CHECK(dir_has("/bin", "probe") && dir_has("/bin", "ls") && !dir_has("/dev", "probe"));
	CHECK(system("led1 on") == 7 && last_argc == 2);
	CHECK(system("/dev/led1 a b") == 7 && last_argc == 3);
	CHECK(system("/bin/led1 on") == -1);

	/* Tab on a terminal follows the tree */
	CHECK(vfs_node_create("term", false, NULL, &term_node) > 2);
	CHECK(system("std -t term") == 0);
	/* the password first; the prompt is the directory */
	CHECK(strcmp(type("123456\r"), "Password: \r\n/$ ") == 0);
	CHECK(strcmp(type("pro\t"), "probe ") == 0); /* a command */
	CHECK(strcmp(type("/opt/to\t"), "/opt/tool ") == 0); /* a command by path */
	CHECK(strcmp(type("ls /tm\t"), "ls /tmp/") == 0);    /* a directory gets a '/' */
	CHECK(strcmp(type("ls /dev/tt\t"), "ls /dev/ttyS1 ") == 0);
	CHECK(strcmp(type("ls /dev/le\t"), "ls /dev/led1 ") == 0);
	CHECK(strcmp(type("ls /mnt/ee/r\t"), "ls /mnt/ee/rc ") == 0); /* a file system */
	CHECK(strcmp(type("ls /nothing/x\t"), "ls /nothing/x") == 0);
	CHECK(strcmp(type("cat /tmp/bo\t"), "cat /tmp/boot.as ") == 0);
	type("cd /tmp/\r"); /* the '/' Tab leaves is fine for cd */
	CHECK(vfs_dir_path(vfs_cwd(), buf, sizeof(buf)) == 0 && strcmp(buf, "/tmp") == 0);
	CHECK(strcmp(type("cat bo\t"), "cat boot.as ") == 0); /* the working directory */
	CHECK(strcmp(type("std tt\t"), "std ttyS1 ") == 0);   /* not here: a bare name */
	const char *s = type("ls ../\t");		      /* the directory one up only */
	CHECK(strstr(s, "\r\nbin/  dev/  opt/  tmp/  mnt/  proc/  \r\n") != NULL);
	CHECK(strstr(s, "probe") == NULL && strstr(s, "ttyS1") == NULL);
	CHECK(strcmp(type("ls ../m\t"), "ls ../mnt/") == 0);
	CHECK(strcmp(type("ls ../mnt/\t"), "ls ../mnt/ee/") == 0); /* the only entry */
	s = type("ls /dev/\t");
	CHECK(strstr(s, "ttyS1  ") != NULL && strstr(s, "led1  ") != NULL &&
	      strstr(s, "ee0  ") != NULL && strstr(s, "probe") == NULL);
	s = type("ls /bin/ls\t"); /* ls only: led1 is in /dev (logout too starts with l) */
	CHECK(strcmp(s, "ls /bin/ls ") == 0);
	type("cd ..\r");
	CHECK(vfs_cwd() == VFS_ROOT);
	CHECK(strcmp(type("ls de\t"), "ls dev/") == 0); /* /bin and /dev are in / */
	CHECK(system("std ttyS1") == 0);

	/* a firmware image through open / write / lseek, bigger than a 16-bit int */
	int fd = open("/mnt/ee/fw.bin", O_WRONLY | O_CREAT | O_TRUNC, 0);
	CHECK(fd > 2 && vfs_file_is(fd));
	uint8_t chunk[128];
	for (uint32_t i = 0; i < 40000; i += sizeof(chunk)) {
		for (unsigned k = 0; k < sizeof(chunk); k++)
			chunk[k] = pattern(i + k);
		CHECK(write(fd, chunk, sizeof(chunk)) == sizeof(chunk));
	}
	CHECK(system("umount /mnt/ee") == -1); /* a file is open */
	CHECK(close(fd) == 0);
	fd = open("/mnt/ee/fw.bin", 0, 0);
	CHECK(lseek(fd, 0, 2) == 40064 && lseek(fd, 33000, 0) == 33000);
	CHECK(read(fd, chunk, 4) == 4 && chunk[0] == pattern(33000) && chunk[3] == pattern(33003));
	CHECK(close(fd) == 0);
	CHECK(system("crc /mnt/ee/fw.bin") == 0);
	printf("vfs: 25LC1024 page writes for a 40 KB image and the rest: %u\n", ee_chip.writes);

	/* survives an unmount and a mount (a reboot) */
	CHECK(system("umount /mnt/ee") == 0 && vfs_resolve("/mnt/ee/rc", &p) == 0);
	CHECK(p.kind == VFS_NONE);
	CHECK(system("mount ee0 /mnt/ee") == 0);
	CHECK(read_all("/mnt/ee/rc", buf, sizeof(buf)) == 9 && strcmp(buf, "replaced\n") == 0);
	CHECK(system("df") == 2);

	/* raw device */
	fd = open("/dev/ee0", 0, 0);
	CHECK(fd > 2 && read(fd, chunk, 4) == 4 && memcmp(chunk, "TFS1", 4) == 0);
	CHECK(lseek(fd, 0, 0) == 0 && lseek(fd, 40000, 0) == 40000 && lseek(fd, 0, 2) == (off_t)CHIP_SIZE);
	CHECK(lseek(fd, 1, 1) == -1 && lseek(fd, -1, 0) == -1);
	close(fd);
	fd = open("/dev/ee0", 0, 0); /* a new open starts at 0 */
	CHECK(fd > 2 && read(fd, chunk, 4) == 4 && memcmp(chunk, "TFS1", 4) == 0 && close(fd) == 0);

	/* handles, devices and files alike: a table of their own */
	for (int i = 0; i < VFS_FD_FIRST + (int)VFS_FDS_MAX; i++)
		CHECK(!vfs_file_is(i));
	int used = 0;
	while (used < (int)VFS_FDS_MAX && open("/mnt/ee/rc", 0, 0) >= 0)
		used++;
	CHECK(used > 0 && open("/mnt/ee/rc", 0, 0) == -1); /* all in use */
	for (int i = VFS_FD_FIRST; i < VFS_FD_FIRST + (int)VFS_FDS_MAX; i++)
		if (vfs_file_is(i))
			CHECK(close(i) == 0);

	/* read-only is read-only */
	fd = open("/mnt/ee/rc", O_RDONLY, 0);
	CHECK(fd > 2 && write(fd, "x", 1) == -1 && close(fd) == 0);
	fd = open("/mnt/ee/rc", O_WRONLY, 0);
	CHECK(fd > 2 && read(fd, chunk, 1) == -1 && close(fd) == 0);

	/* a RAM file reads on from where the handle was, each handle for itself */
	CHECK(system("touch /opt/pos") == 0);
	fd = open("/opt/pos", O_RDWR, 0);
	CHECK(write(fd, "abcd", 4) == 4 && read(fd, chunk, 3) == 3 && read(fd, chunk, 3) == 1);
	CHECK(chunk[0] == 'd' && read(fd, chunk, 3) == 0);
	CHECK(lseek(fd, 1, 0) == 1 && read(fd, chunk, 1) == 1 && chunk[0] == 'b');
	int fd9 = open("/opt/pos", O_RDONLY, 0);
	CHECK(read(fd9, chunk, 1) == 1 && chunk[0] == 'a');

	/* a RAM file that is open stays: its node would go to the next one */
	CHECK(system("rm /opt/pos") == -1);
	CHECK(close(fd9) == 0 && system("rm /opt/pos") == -1);
	CHECK(close(fd) == 0 && system("rm /opt/pos") == 0);

	/* a copy that fails leaves the old file */
	/* stdout reached the node it was sent to */
	CHECK(strstr(sink, "to the console") != NULL);

	/* ls as on Linux: names only, -p marks the directories, -l the type and rwx */
	CHECK(strcmp(capture("ls /"), "bin  dev  opt  tmp  mnt  proc\n") == 0);
	CHECK(strcmp(capture("ls -p /"), "bin/  dev/  opt/  tmp/  mnt/  proc/\n") == 0);
	CHECK(strncmp(capture("ls -l /dev/ee0"), "brw-", 4) == 0);
	CHECK(strncmp(capture("ls -l /dev/ttyS1"), "c-w-", 4) == 0);
	CHECK(strncmp(capture("ls -l /mnt/ee/rc"), "-rw-", 4) == 0);
	CHECK(strncmp(capture("ls -l /mnt"), "drwx", 4) == 0);
	CHECK(system("mkdir /opt/empty") == 0 && strcmp(capture("ls /opt/empty"), "") == 0);
	CHECK(system("rm /opt/empty") == 0);

	/* scripts run by name from /home, by path from anywhere; the prompt shows ~ there */
	CHECK(system("mount -f ram0 /home") == 0);
	CHECK(system("echo echo hi > /home/hello") == 0);
	CHECK(system("hello") == -1); /* no interpreter set: a script does not run */
	vfs_interpreter_set(line_script);
	CHECK(strcmp(capture("hello"), "hi\n") == 0);
	CHECK(system("echo # a comment > /home/two") == 0 && system("echo echo two >> /home/two") == 0);
	CHECK(strcmp(capture("/home/two"), "two\n") == 0);
	vfs_interpreter_set(cmd_script);
	CHECK(system("hello") == 5 && strcmp(script_path, "/home/hello") == 0);
	CHECK(strcmp(script_name, "hello") == 0);
	CHECK(system("/mnt/ee/rc") == 5 && strcmp(script_name, "rc") == 0);
	CHECK(system("nothing") == -1);
	CHECK(vfs_resolve("~/hello", &p) == 0 && p.kind == VFS_FILE);
	CHECK(vfs_resolve("~", &p) == 0 && p.kind == VFS_DIR && vfs_mount_get(p.dir, NULL) != NULL);

	/* vfs_boot: a device holding something that does not mount is kept as it is (not formatted,
	   said in vfs_storage_alert: a PDU24's /boot, 2026-12-11); an erased (new) one gets a file
	   system and the recovery rc; an edited rc stays */
	static uint8_t boot_mem[1020]; /* as a PIC24FJ program flash page */
	static ramdisk_t boot0;
	vfs_interpreter_set(line_script);
	memset(boot_mem, 0x5A, sizeof(boot_mem));
	CHECK(ramdisk_init(&boot0, boot_mem, sizeof(boot_mem)) == 0 && vfs_blk_register("boot0", &boot0.blk) == 0);
	vfs_storage_alert[0] = '\0';
	CHECK(vfs_boot("tfs", "boot0") == -1 && strcmp(vfs_storage_alert, "boot0 unreadable, kept") == 0);
	CHECK(boot_mem[0] == 0x5A && boot_mem[sizeof(boot_mem) - 1] == 0x5A); /* not a byte changed */
	CHECK(strstr(capture("cat /proc/stat"), "boot0 unreadable, kept") != NULL);
	CHECK(system("umount /boot") == -1);                                    /* not mounted */
	vfs_storage_alert[0] = '\0';
	CHECK(vfs_mount_keep("boot0", "/mnt/k") == -1 && strcmp(vfs_storage_alert, "boot0 unreadable, kept") == 0);
	memset(boot_mem, 0xFF, sizeof(boot_mem));                               /* erased: new */
	vfs_storage_alert[0] = '\0';
	CHECK(vfs_boot("tfs", "boot0") == 0 && strcmp(vfs_storage_alert, "boot0 new, formatted") == 0);
	vfs_storage_alert[0] = '\0';
	CHECK(read_all("/boot/rc", buf, sizeof(buf)) > 0 && strcmp(buf, VFS_BOOT_RC) == 0);
	CHECK(system("echo echo edited > /boot/rc") == 0 && system("umount /boot") == 0);
	CHECK(vfs_boot("tfs", "boot0") == 0 && strcmp(capture("/boot/rc"), "edited\n") == 0);
	CHECK(system("umount /boot") == 0 && vfs_boot("tfs", "nothing") == -1);

	/* "one": a 256-byte EEPROM holding rc only, as on a small PIC24 board */
	static uint8_t ee_mem[256];
	static ramdisk_t ee256;
	const char *rc100 = "ttyS1 -b 9600\nnmac ttyS1 PRES HOST\nstd nmac\nmv di0 SLDO\nmv di1 SLDU\n"
			    "led -o -1 0.5 1 0.5 0\n";
	memset(ee_mem, 0xFF, sizeof(ee_mem));
	CHECK(ramdisk_init(&ee256, ee_mem, sizeof(ee_mem)) == 0 && vfs_blk_register("ee256", &ee256.blk) == 0);
	CHECK(vfs_fs_register(&vfs_one_type) == 0);
	CHECK(vfs_boot("one", "ee256") == 0 && read_all("/boot/rc", buf, sizeof(buf)) > 0 && strcmp(buf, VFS_BOOT_RC) == 0);
	CHECK(system("echo echo one > /boot/rc") == 0 && strcmp(capture("/boot/rc"), "one\n") == 0);
	CHECK(strcmp(capture("ls /boot"), "rc\n") == 0 && system("touch /boot/other") == -1);
	CHECK(system("echo echo two >> /boot/rc") == 0 && strcmp(capture("/boot/rc"), "one\ntwo\n") == 0);
	CHECK(system("echo echo three > /boot/rc") == 0 && strcmp(capture("/boot/rc"), "three\n") == 0);
	vfs_info_t info;
	/* a device renamed by a bare name stays a device: found from anywhere */
	static vfs_handler_t rename_node = {.read_handler = rename_read};
	vfs_path_t rp;
	CHECK(vfs_node_create("/dev/dn0", false, NULL, &rename_node) >= 0);
	CHECK(vfs_chdir("/") == 0 && system("mv dn0 dn1") == 0);
	CHECK(vfs_chdir("/mnt/ee") == 0 && vfs_resolve("dn1", &rp) == 0 && rp.kind == VFS_NODE);
	CHECK(vfs_resolve("/dev/dn1", &rp) == 0 && rp.kind == VFS_NODE);
	CHECK(vfs_chdir("/") == 0);
	/* /bin and /dev share one name space: a command dn2 in /bin keeps /dev/dn2 and a rename to
	   dn2 out (a bare name would find only one of the two) */
	static vfs_handler_t plain_cmd_node = {.execute_handler = plain_cmd};
	int dn2 = vfs_node_create("dn2", false, NULL, &plain_cmd_node);
	CHECK(dn2 >= 0 && vfs_resolve("/bin/dn2", &rp) == 0 && rp.kind == VFS_NODE);
	CHECK(vfs_node_create("/dev/dn2", false, NULL, &rename_node) < 0);
	CHECK(vfs_chdir("/dev") == 0 && system("mv dn1 dn2") == -1 && vfs_chdir("/") == 0);
	CHECK(vfs_resolve("/dev/dn1", &rp) == 0 && rp.kind == VFS_NODE);

	/* a transfer given up leaves the old file, and no new one */
	int afd = open("/mnt/ee/keep", O_WRONLY | O_CREAT | O_TRUNC, 0);
	CHECK(write(afd, "old", 3) == 3);
	CHECK(close(afd) == 0);
	afd = open("/mnt/ee/keep", O_WRONLY | O_CREAT | O_TRUNC, 0);
	CHECK(write(afd, "new data", 8) == 8);
	CHECK(vfs_file_abort(afd) == 0);
	char ab[16];
	afd = open("/mnt/ee/keep", O_RDONLY, 0);
	CHECK(read(afd, ab, sizeof(ab)) == 3 && memcmp(ab, "old", 3) == 0);
	close(afd);
	afd = open("/mnt/ee/never", O_WRONLY | O_CREAT | O_TRUNC, 0);
	CHECK(write(afd, "x", 1) == 1);
	CHECK(vfs_file_abort(afd) == 0);
	CHECK(open("/mnt/ee/never", O_RDONLY, 0) < 0);
	vfs_remove("/mnt/ee/keep");

	/* the same on "one": the device is written at close, so rc stays */
	char rc_before[128];
	int rc_size = read_all("/boot/rc", rc_before, sizeof(rc_before));
	int ofd = open("/boot/rc", O_WRONLY | O_TRUNC, 0);
	CHECK(write(ofd, "half", 4) == 4);
	CHECK(vfs_file_abort(ofd) == 0);
	CHECK(read_all("/boot/rc", buf, sizeof(buf)) == rc_size && strcmp(buf, rc_before) == 0);

	int efd = open("/boot/rc", O_WRONLY | O_TRUNC, 0);
	CHECK(efd >= 0 && write(efd, (void *)rc100, strlen(rc100)) == (int)strlen(rc100) && close(efd) == 0);
	CHECK(vfs_resolve("/boot/rc", &p) == 0 && vfs_file_info(&p, &info) == 0 && info.size == strlen(rc100));
	char big[300];
	memset(big, 'x', sizeof(big));
	efd = open("/boot/rc", O_WRONLY | O_TRUNC, 0);
	CHECK(efd >= 0 && write(efd, big, sizeof(big)) == 250 && write(efd, big, 1) == -1 && close(efd) == 0);
	CHECK(vfs_resolve("/boot/rc", &p) == 0 && vfs_file_info(&p, &info) == 0 && info.size == 250);
	/* a byte lost (a power cut while writing): rc is missing, the recovery rc comes back */
	ee_mem[100] ^= 1;
	CHECK(system("umount /boot") == 0 && vfs_boot("one", "ee256") == 0);
	CHECK(read_all("/boot/rc", buf, sizeof(buf)) > 0 && strcmp(buf, VFS_BOOT_RC) == 0);
	CHECK(system("rm /boot/rc") == 0 && vfs_resolve("/boot/rc", &p) == 0 && p.kind == VFS_NONE);
	CHECK(system("umount /boot") == 0);

	/* directories, mounts and open files take no node: the table holds only nodes */
	int nodes = 0;
	for (int i = 0; i < VFS_NODES_MAX; i++)
		nodes += vfs_nodes_get()[i].handlers != NULL;
	int fd2 = open("~/hello", 0, 0);
	CHECK(fd2 > 2 && vfs_mkdir("/opt/d1") == 0 && vfs_mkdir("/opt/d1/d2") == 0);
	int now = 0;
	for (int i = 0; i < VFS_NODES_MAX; i++)
		now += vfs_nodes_get()[i].handlers != NULL;
	CHECK(now == nodes && close(fd2) == 0);
	CHECK(vfs_rename("/opt/d1/d2", "/opt/d3") == 0 && vfs_rename("/opt/d1", "/opt/d1/x") == -1);
	CHECK(vfs_remove("/opt/d1") == 0 && vfs_remove("/opt/d3") == 0);

	/* dotted paths: a part that is no number, or too big for a byte, is an error */
	{
		uint8_t path[8];

		CHECK(args_parse_path((char[]){"1.1.2.250"}, path, 8) == 4 && path[3] == 250);
		CHECK(args_parse_path((char[]){"1.x.3"}, path, 8) == -1);
		CHECK(args_parse_path((char[]){"65537"}, path, 8) == -1);
		CHECK(args_parse_path((char[]){"1 2"}, path, 1) == 1 && path[0] == 1);
	}

	/* numbers without strtod */
	{
		char *end;

		CHECK(args_float("0.000244", &end) > 0.000243f && args_float("0.000244", NULL) < 0.000245f);
		CHECK(*end == '\0' && args_float(" -2.5x", &end) == -2.5f && *end == 'x');
		CHECK(args_float("+7", NULL) == 7 && args_float(".5", NULL) == 0.5f);
		CHECK(args_float("5.", NULL) == 5 && args_float("1e3", NULL) == 1000);
		CHECK(args_float("15e-1", NULL) == 1.5f);
		CHECK(args_float("2e", &end) == 2 && *end == 'e');
		const char *none = "abc";
		CHECK(args_float(none, &end) == 0 && end == none);
		CHECK(args_float("-", &end) == 0 && *end == '-');
		/* rounded once, as strtof(): up to 18 digits, 10^-1..10^-11 by a 64-bit division */
		CHECK(args_float("69.08770823", NULL) == 69.08770823f && args_float("2.253589483", NULL) == 2.253589483f);
		CHECK(args_float("0.33333334", NULL) == 1.0f / 3 && args_float("0.3333333", NULL) != 1.0f / 3);
		CHECK(args_float("3.07235835617924839", NULL) == 3.07235835617924839f);
		CHECK(args_float("0.00123456789", NULL) == 0.00123456789f && args_float("-1e-3", NULL) == -0.001f);
		CHECK(args_float("16777217", NULL) == 16777216.0f && args_float("123456789012", NULL) == 123456789012.0f);
		CHECK(args_float("0.000", NULL) == 0 && args_float("1e40", NULL) > 3.4e38f);
		/* every float from 0.001 up is read back from its %.9g text (a sample of them) */
		{
			unsigned bad = 0;

			for (uint32_t u = 0x3A83126Fu; u < 0x5F800000u; u += 4099u) {
				float f;
				char t[24];

				memcpy(&f, &u, sizeof(f));
				snprintf(t, sizeof(t), "%.9g", (double)f);
				bad += (args_float(t, NULL) != f) ? 1u : 0u;
			}

			CHECK(bad == 0);
		}
	}

	/* system time */
	{
		char text[20];
		uint32_t t;

		date_format(0, text);
		CHECK(strcmp(text, "1970-01-01 00:00:00") == 0);
		date_format(1709164800ul, text); /* a leap day */
		CHECK(strcmp(text, "2024-02-29 00:00:00") == 0);
		date_format(4102444799ul, text);
		CHECK(strcmp(text, "2099-12-31 23:59:59") == 0);
		CHECK(date_parse("2024-02-29 00:00:00", &t) == 0 && t == 1709164800ul);
		CHECK(date_parse("2099-12-31 23:59:59\n", &t) == 0 && t == 4102444799ul);
		CHECK(date_parse("1970-01-01", &t) == 0 && t == 0);
		CHECK(date_parse("@1793534400", &t) == 0 && t == 1793534400ul);
		CHECK(date_parse("2026-13-01", &t) == -1 && date_parse("2026-11-01 25:00:00", &t) == -1);
		CHECK(date_parse("yesterday", &t) == -1 && date_parse("2026-11", &t) == -1);
		/* days the month does not have, and numbers too long for their field */
		CHECK(date_parse("2026-02-29", &t) == -1 && date_parse("2026-04-31", &t) == -1);
		CHECK(date_parse("2100-02-29", &t) == -1 && date_parse("2026-12-31", &t) == 0);
		CHECK(date_parse("@99999999999", &t) == -1 && date_parse("19700-01-01", &t) == -1);

		for (uint32_t s = 0; s < 4000000000ul; s += 86399ul * 37ul) {
			date_format(s, text);
			CHECK(date_parse(text, &t) == 0 && t == s);
		}

		/* steps of a day and an hour to 2106, against the C library's calendar */
		bool same = true;

		for (uint64_t s = 0; s <= 0xFFFFFFFFull; s += 86400ull + 3661ull) {
			char ref[32];
			time_t tt = (time_t)s;

			strftime(ref, sizeof(ref), "%Y-%m-%d %H:%M:%S", gmtime(&tt));
			date_format((uint32_t)s, text);
			same = same && strcmp(text, ref) == 0;
		}

		date_format(0xFFFFFFFFul, text);
		CHECK(same && strcmp(text, "2106-02-07 06:28:15") == 0);

		CHECK(!date_is_set() && strstr(capture("date"), "(not set)") != NULL);
		CHECK(system("date -s \"2026-11-01 12:00:00\"") == 0 && date_is_set());
		CHECK(strncmp(capture("date"), "2026-11-01 12:00:0", 18) == 0);
		CHECK(system("date -s nonsense") == -1 && system("date x") == -1);
		CHECK(system("echo 2030-01-02 03:04:05 > /dev/date") == 0);
		int dfd = open("/dev/date", O_RDONLY, 0);
		CHECK(read(dfd, buf, 20) == 20 && close(dfd) == 0);
		CHECK(strncmp(buf, "2030-01-02 03:04:0", 18) == 0 && buf[19] == '\n');
		CHECK(strncmp(capture("uptime"), "up 0 days 00:", 13) == 0);

		/* µs, step, slew (never backwards, 500 µs a second), rate */
		task_initialize(fake_clock);
		fake_us = 1000000ull;
		date_set_us(1794744000000000ull);
		CHECK(date_now_us() == 1794744000000000ull && date_now() == 1794744000ul);
		fake_us += 2000000ull;
		CHECK(date_now_us() == 1794744002000000ull);
		date_adjust_us(-1000);		/* 1 ms back: takes 2 s */
		uint64_t prev = date_now_us();
		int monotonic = 1;
		for (int i = 0; i < 40; i++) {
			fake_us += 100000ull;
			uint64_t n = date_now_us();
			monotonic &= n > prev;
			prev = n;
		}
		CHECK(monotonic && date_now_us() == 1794744006000000ull - 1000ull && date_pending_us() == 0);
		date_adjust_us(250);
		fake_us += 100000ull;		/* 50 µs of it so far */
		CHECK(date_now_us() == 1794744006100000ull - 1000ull + 50ull && date_pending_us() == 200);
		fake_us += 1000000ull;
		CHECK(date_pending_us() == 0);
		date_set_rate_ppb(100000);	/* +100 ppm */
		uint64_t a = date_now_us();
		fake_us += 3600000000ull;	/* an hour: re-anchored on the way */
		CHECK(date_now_us() - a == 3600000000ull + 360000ull && date_rate_ppb() == 100000);
		date_set_rate_ppb(0);
		CHECK(strcmp(capture("date +%s.%N"), "1794747607.459250\n") == 0);
		fake_us = 0;			/* as before: no clock */
	}

	/* printf: a line longer than its buffer is not cut */
	CHECK(vfs_register_app("long", cmd_long) == 0);
	const char *got = capture("long");
	CHECK(strlen(got) == 402 && strncmp(got + 390, "abcdefghij|\n", 12) == 0);

	/* ed: one line per command */
	CHECK(vfs_register_app("ed", vfs_ed) == 0);
	CHECK(system("ed ~/new 0a put led1 1") == 0);		 /* a new file */
	CHECK(system("ed ~/new 1a wait 500") == 0);		 /* after line 1 */
	CHECK(system("ed ~/new 2a put led1 0") == 0);		 /* at the end */
	CHECK(system("ed ~/new 1i \"# a  comment\"") == 0);	 /* before line 1, quoted */
	CHECK(read_all("~/new", buf, sizeof(buf)) > 0);
	CHECK(strcmp(buf, "# a  comment\nput led1 1\nwait 500\nput led1 0\n") == 0);
	CHECK(system("ed ~/new 3c wait 250") == 0 && system("ed ~/new 1d") == 0);
	CHECK(read_all("~/new", buf, sizeof(buf)) > 0);
	CHECK(strcmp(buf, "put led1 1\nwait 250\nput led1 0\n") == 0);
	CHECK(strstr(capture("ed ~/new"), "  2  wait 250\n") != NULL);
	CHECK(system("ed ~/new 9c x") == -1 && system("ed ~/new 0d") == -1);
	CHECK(system("ed ~/new 2x y") == -1 && system("ed ~/new 1d extra") == -1);
	CHECK(system("ed ~/nothing") == -1 && system("ed ttyS1 1d") == -1);
	/* a RAM file or a block device is not edited: the copy would empty or overwrite it */
	CHECK(system("echo keep me > /opt/ram") == 0 && system("ed /opt/ram 1a more") == -1);
	CHECK(read_all("/opt/ram", buf, sizeof(buf)) == 8 && strcmp(buf, "keep me\n") == 0);
	CHECK(system("rm /opt/ram") == 0 && system("ed /dev/ee0 1d") == -1);

	/* a copy or an edit that fails on a full file system leaves what was there */
	{
		static uint8_t full_mem[1024];
		static ramdisk_t full;
		static char fill[300];

		CHECK(ramdisk_init(&full, full_mem, sizeof(full_mem)) == 0);
		CHECK(vfs_blk_register("full", &full.blk) == 0);
		CHECK(system("mkfs full 64 6") == 0 && system("mount full /mnt/full") == 0);
		CHECK(system("echo good > /mnt/full/rc") == 0);
		memset(fill, 'x', sizeof(fill));
		int ff = open("/mnt/full/big", O_WRONLY | O_CREAT | O_TRUNC, 0);
		CHECK(write(ff, fill, sizeof(fill)) == sizeof(fill) && close(ff) == 0);
		ff = open("/mnt/full/fill", O_WRONLY | O_CREAT | O_TRUNC, 0);
		while (write(ff, fill, 64) > 0) {
		}
		CHECK(close(ff) == 0);
		CHECK(system("cp /mnt/full/big /mnt/full/rc") == -1);
		CHECK(read_all("/mnt/full/rc", buf, sizeof(buf)) == 5 && strcmp(buf, "good\n") == 0);
		CHECK(system("umount /mnt/full") == 0);
	}
	CHECK(system("echo last > ~/nonl") == 0 && system("ed ~/nonl 1a after") == 0);
	CHECK(read_all("~/nonl", buf, sizeof(buf)) > 0 && strcmp(buf, "last\nafter\n") == 0);
	CHECK(system("ed ~/new 3d") == 0 && system("ed ~/new 2d") == 0 && system("ed ~/new 1d") == 0);
	CHECK(read_all("~/new", buf, sizeof(buf)) == 0 && system("ed ~/new 1d") == -1);

	/* ed: a file of 1200 bytes with 500 bytes of heap free (the file system holds both versions) */
	{
		int bf = open("~/big", O_WRONLY | O_CREAT | O_TRUNC, 0);

		for (int i = 1; i <= 24; i++) {
			char line[64];
			int n = snprintf(line, sizeof(line), "line %02d .........................................\n", i);

			CHECK(n == 50 && write(bf, line, (unsigned)n) == n);
		}

		CHECK(close(bf) == 0);

		void *fill = malloc(alloc_free_size() - 500u);

		CHECK(fill != NULL && alloc_free_size() < 600u);
		CHECK(system("ed ~/big 20c twenty") == 0 && system("ed ~/big 24a end") == 0);
		free(fill);

		static char big[1400];
		int fd = open("~/big", O_RDONLY, 0);
		int n = read(fd, big, sizeof(big) - 1u);

		close(fd);
		big[n < 0 ? 0 : n] = '\0';
		CHECK(n == 23 * 50 + 7 + 4 && strstr(big, "line 19 .........................................\ntwenty\nline 21") != NULL);
		CHECK(strcmp(big + n - 54, "line 24 .........................................\nend\n") == 0);
		CHECK(system("rm ~/big") == 0);
	}

	CHECK(system("cd") == 0 && vfs_dir_path(vfs_cwd(), buf, sizeof(buf)) == 0);
	CHECK(strcmp(buf, "/home") == 0);
	CHECK(system("std -t term") == 0);
	CHECK(strstr(type("123456\r"), "~$ ") != NULL); /* a new input: the password again */
	CHECK(system("std ttyS1") == 0);
	vfs_interpreter_set(NULL);
}

/* -------------------------------------------------------------------------- */
/* two pages of PIC24FJ flash, emulated: ECC (a double word programmed once per erase), power cuts */

#define NV_BASE 0x14800ul

static uint32_t nv_mem[2048]; /* 2 x 1024 instructions, 24 bits each */
static int nv_budget = -1;    /* flash operations until the power goes, -1: never */
static int nv_ecc_errors, nv_erases, nv_programs;

static bool nv_cut(void)
{
	if (nv_budget == 0)
		return true;
	if (nv_budget > 0)
		nv_budget--;
	return false;
}

uint32_t flash24_hw_read(uint32_t addr)
{
	return nv_mem[(addr - NV_BASE) / 2];
}

int flash24_hw_erase(uint32_t addr)
{
	if (nv_cut())
		return -1;
	uint32_t i = (addr - NV_BASE) / 2;
	if (i % 1024 != 0)
		nv_ecc_errors++;
	for (int k = 0; k < 1024; k++)
		nv_mem[i + k] = 0xFFFFFF;
	nv_erases++;
	return 0;
}

int flash24_hw_program(uint32_t addr, uint32_t w0, uint32_t w1)
{
	if (nv_cut())
		return -1;
	uint32_t i = (addr - NV_BASE) / 2;
	if (i % 2 != 0 || nv_mem[i] != 0xFFFFFF || nv_mem[i + 1] != 0xFFFFFF)
		nv_ecc_errors++;
	nv_mem[i] = w0 & 0xFFFFFF;
	nv_mem[i + 1] = w1 & 0xFFFFFF;
	nv_programs++;
	return 0;
}

static void test_flash24(void)
{
	static flash24_t nv;
	static part_t boot, home;
	tfs_t fs;
	char buf[300];

	memset(nv_mem, 0xFF, sizeof(nv_mem)); /* erased: 0xFFFFFF in 32 bits */
	for (int i = 0; i < 2048; i++)
		nv_mem[i] = 0xFFFFFF;

	CHECK(flash24_init(&nv, NV_BASE + 2) == -1); /* not page aligned */
	CHECK(flash24_init(&nv, NV_BASE) == 0 && nv.blk.size == 2044 && nv.live == 0);
	CHECK(part_init(&boot, &nv.blk, 0, 512) == 0);
	CHECK(part_init(&home, &nv.blk, 512, nv.blk.size - 512) == 0);
	CHECK(part_init(&home, &nv.blk, 512, nv.blk.size) == -1); /* past the end */
	CHECK(part_init(&home, &nv.blk, 512, nv.blk.size - 512) == 0);

	/* both file systems on the one flash */
	CHECK(tfs_format(&boot.blk, 0, 0) == 0 && tfs_format(&home.blk, 32, 8) == 0);
	CHECK(tfs_mount(&fs, &boot.blk) == 0 && fill_file(&fs, "rc", 200, TFS_WRITE | TFS_CREATE) == 0);
	CHECK(tfs_mount(&fs, &home.blk) == 0 && fill_file(&fs, "blink", 300, TFS_WRITE | TFS_CREATE) == 0);
	CHECK(fill_file(&fs, "rgb", 250, TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	CHECK(nv_ecc_errors == 0);
	printf("vfs: flash24 for 2 file systems and 3 files: %d erases, %d double words\n",
	       nv_erases, nv_programs);

	/* after a reset: the newer page */
	CHECK(flash24_init(&nv, NV_BASE) == 0 && nv.gen > 0);
	CHECK(tfs_mount(&fs, &boot.blk) == 0 && check_file(&fs, "rc", 200));
	CHECK(tfs_mount(&fs, &home.blk) == 0 && check_file(&fs, "blink", 300));
	CHECK(check_file(&fs, "rgb", 250));

	/* power cuts at every step of replacing a file: the old file or the new one, never less */
	uint32_t saved[2048];
	CHECK(tfs_mount(&fs, &home.blk) == 0 && fill_file(&fs, "cfg", 100, TFS_WRITE | TFS_CREATE) == 0);
	memcpy(saved, nv_mem, sizeof(saved));
	int olds = 0, news = 0;
	for (int budget = 0; budget < 5000; budget++) {
		memcpy(nv_mem, saved, sizeof(saved));
		CHECK(flash24_init(&nv, NV_BASE) == 0 && tfs_mount(&fs, &home.blk) == 0);
		nv_budget = budget;
		int r = fill_file(&fs, "cfg", 160, TFS_WRITE | TFS_CREATE | TFS_TRUNC);
		nv_budget = -1;
		CHECK(flash24_init(&nv, NV_BASE) == 0 && tfs_mount(&fs, &home.blk) == 0);
		bool old = check_file(&fs, "cfg", 100), new = check_file(&fs, "cfg", 160);
		CHECK(old || new);
		CHECK(check_file(&fs, "blink", 300));
		olds += old;
		news += new;
		if (r == 0)
			break;
	}
	CHECK(olds > 0 && news == 1 && nv_ecc_errors == 0);

	/* the raw device: bytes as written, at odd addresses too (it overwrites both file systems) */
	CHECK(nv.blk.write(&nv.blk, 509, "abcdef", 6) == 0 && nv.blk.read(&nv.blk, 509, buf, 6) == 0);
	CHECK(memcmp(buf, "abcdef", 6) == 0 && nv_ecc_errors == 0);
	CHECK(nv.blk.write(&nv.blk, 2040, "wxyz", 4) == 0 && nv.blk.write(&nv.blk, 2043, "12", 2) == -1);
}

/* -------------------------------------------------------------------------- */
/* an SST25VF flash, emulated: protected at power-up, programming only clears bits, AAI */

#define SF_SIZE 262144u

static struct {
	uint8_t mem[SF_SIZE];
	bool protect, wel, aai, ewsr;
	int busy, count;
	uint8_t cmd;
	uint32_t addr;
	unsigned erases, misuse; /* misuse: a command the chip would ignore or a bad AAI */
} sf_chip = {.protect = true};

static void sf_select(bool on)
{
	if (!on && sf_chip.count > 0) {
		uint8_t c = sf_chip.cmd;

		if (c == 0x20 && sf_chip.count == 4) {
			if (sf_chip.wel && !sf_chip.protect) {
				memset(sf_chip.mem + (sf_chip.addr & ~4095u) % SF_SIZE, 0xFF, 4096);
				sf_chip.erases++;
				sf_chip.busy = 3;
			} else {
				sf_chip.misuse++;
			}
			sf_chip.wel = false;
		}
		if (c == 0x02) {
			sf_chip.wel = false;
			sf_chip.busy = 1;
		}
		if (c == 0xAD) {
			sf_chip.busy = 1;
		}
		if (c == 0x01) {
			sf_chip.ewsr = false;
		}
	}
	sf_chip.count = 0;
}

static uint8_t sf_exchange(uint8_t b)
{
	int n = sf_chip.count++;

	if (n == 0) {
		sf_chip.cmd = b;
		if (sf_chip.aai && b != 0xAD && b != 0x05 && b != 0x04) {
			sf_chip.misuse++;
		}
		if (b == 0x06) {
			sf_chip.wel = true;
		} else if (b == 0x04) {
			sf_chip.wel = false;
			sf_chip.aai = false;
		} else if (b == 0x50) {
			sf_chip.ewsr = true;
		} else if (b == 0xAD && sf_chip.aai) {
			sf_chip.count = 4; /* AAI goes on: data only */
			if (sf_chip.busy > 0) {
				sf_chip.misuse++;
			}
		} else if (b != 0x05 && sf_chip.busy > 0) {
			sf_chip.misuse++;
		}
		return 0xFF;
	}

	switch (sf_chip.cmd) {
	case 0x05:
		if (sf_chip.busy > 0) {
			sf_chip.busy--;
			return 0x01;
		}
		return (uint8_t)((sf_chip.protect ? 0x1C : 0) | (sf_chip.wel ? 0x02 : 0) | (sf_chip.aai ? 0x40 : 0));
	case 0x9F:
		return n == 1 ? 0xBF : n == 2 ? 0x25 : 0x41;
	case 0x01:
		if (sf_chip.ewsr || sf_chip.wel) {
			sf_chip.protect = (b & 0x1C) != 0;
		}
		return 0xFF;
	}

	if (n <= 3) {
		sf_chip.addr = (sf_chip.addr << 8 | b) & 0xFFFFFF;
		if (n == 1) {
			sf_chip.addr = b;
		}
		return 0xFF;
	}

	uint32_t a = sf_chip.addr % SF_SIZE;

	switch (sf_chip.cmd) {
	case 0x03:
		sf_chip.addr++;
		return sf_chip.mem[a];
	case 0x02:
		if (n == 4 && sf_chip.wel && !sf_chip.protect) {
			sf_chip.mem[a] &= b;
		} else {
			sf_chip.misuse++;
		}
		return 0xFF;
	case 0xAD:
		if (n == 4 && !sf_chip.aai) {
			if (!sf_chip.wel || sf_chip.protect || (a & 1u)) {
				sf_chip.misuse++;
			}
			sf_chip.aai = true;
		}
		sf_chip.mem[a] &= b;
		sf_chip.addr++;
		return 0xFF;
	}

	return 0xFF;
}

static const vfs_spi_t sf_spi = {sf_select, sf_exchange};

static void test_sst25(void)
{
	static uint8_t scratch_mem[4096];
	static uint8_t pattern_buf[4096 + 100];
	ramdisk_t scratch;
	sst25_t sf;
	uint8_t buf[64];

	memset(sf_chip.mem, 0x5A, sizeof(sf_chip.mem)); /* old contents */
	ramdisk_init(&scratch, scratch_mem, sizeof(scratch_mem));
	CHECK(sst25_init(&sf, &sf_spi, SF_SIZE, &scratch.blk) == 0);
	CHECK(sf.id == 0xBF2541ul && !sf_chip.protect);

	/* across a sector boundary, over old data: rewrites; then only bits cleared: in place */
	for (unsigned i = 0; i < sizeof(pattern_buf); i++)
		pattern_buf[i] = pattern(i);
	CHECK(sf.blk.write(&sf.blk, 4000, pattern_buf, sizeof(pattern_buf)) == 0);
	CHECK(sf.erases == 3 && sf_chip.erases == 3);
	CHECK(memcmp(sf_chip.mem + 4000, pattern_buf, sizeof(pattern_buf)) == 0);
	CHECK(sf_chip.mem[3999] == 0x5A && sf_chip.mem[4000 + sizeof(pattern_buf)] == 0x5A);
	CHECK(sf.blk.write(&sf.blk, 4001, "\x00", 1) == 0 && sf_chip.erases == 3 && sf_chip.mem[4001] == 0);
	CHECK(sf.blk.read(&sf.blk, 3998, buf, 4) == 0 && buf[0] == 0x5A && buf[2] == pattern(0) && buf[3] == 0);
	CHECK(sf.blk.write(&sf.blk, SF_SIZE - 2, "ab", 3) == -1);

	/* discard: whole sectors only, erased ones are left alone */
	CHECK(sf.blk.discard(&sf.blk, 100, 8192) == 0 && sf_chip.erases == 4);
	CHECK(sf_chip.mem[4096] == 0xFF && sf_chip.mem[4095] != 0xFF && sf_chip.mem[8192] == pattern(8192 - 4000));
	CHECK(sf.blk.discard(&sf.blk, 4096, 4096) == 0 && sf_chip.erases == 4);

	/* the file system: format erases the directory sector, a block is erased once */
	test_tfs(&sf.blk, 4096);
	CHECK(tfs_format(&sf.blk, 0, 0) == 0);
	tfs_t fs;
	CHECK(tfs_mount(&fs, &sf.blk) == 0 && fs.bsize == 4096);
	unsigned before = sf_chip.erases;
	CHECK(fill_file(&fs, "fw.bin", 20000, TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	CHECK(check_file(&fs, "fw.bin", 20000));
	CHECK(sf_chip.erases - before <= 5 + 8);
	/* a replacement: 5 blocks, the rest the directory sector (a link over the end mark
	 * 0xFFFE to an odd block sets a bit, the entry, the commit) */
	before = sf_chip.erases;
	CHECK(fill_file(&fs, "fw.bin", 20000, TFS_WRITE | TFS_CREATE | TFS_TRUNC) == 0);
	CHECK(check_file(&fs, "fw.bin", 20000));
	printf("vfs: SST25VF erases for a 20 KB file replaced: %u\n", sf_chip.erases - before);
	CHECK(sf_chip.erases - before <= 5 + 8);
	test_power_loss(&sf.blk);
	test_rename_power_loss(&sf.blk);
	CHECK(sf_chip.misuse == 0);

	/* partitions pass discard on; no chip: init fails */
	part_t part;
	CHECK(part_init(&part, &sf.blk, 65536, 65536) == 0 && part.blk.discard != NULL);
	memset(sf_chip.mem + 65536, 0, 4096);
	CHECK(part.blk.discard(&part.blk, 0, 4096) == 0 && sf_chip.mem[65536] == 0xFF);
	CHECK(tfs_format(&part.blk, 0, 0) == 0 && tfs_mount(&fs, &part.blk) == 0 && fs.bsize == 4096);
	CHECK(sst25_init(&sf, &ram_spi, SF_SIZE, &scratch.blk) == -1 || sf.id != 0xBF2541ul);
}

int main(void)
{
	static uint8_t mem[8192];
	ramdisk_t disk;
	ee25_t ee;
	sram23_t ram;

	ramdisk_init(&disk, mem, sizeof(mem));
	test_tfs(&disk.blk, 64);
	test_tfs(&disk.blk, 128);
	test_power_loss(&disk.blk);

	/* format without parameters: sized to the device, even a tiny one */
	ramdisk_t tiny;
	tfs_t tfs;
	ramdisk_init(&tiny, mem, 512);
	CHECK(tfs_format(&tiny.blk, 0, 0) == 0 && tfs_mount(&tfs, &tiny.blk) == 0);
	CHECK(tfs.bsize == 32 && tfs.entries == 4 && tfs_free(&tfs) == 320);
	ramdisk_init(&disk, mem, sizeof(mem));
	CHECK(tfs_format(&disk.blk, 0, 0) == 0 && tfs_mount(&tfs, &disk.blk) == 0);
	CHECK(tfs.bsize == 64 && tfs.entries == 32);

	ee25_init(&ee, &ee_spi, CHIP_SIZE, 256);
	test_tfs(&ee.blk, 256);
	test_power_loss(&ee.blk);

	sram23_init(&ram, &ram_spi, CHIP_SIZE);
	test_tfs(&ram.blk, 128);

	test_flash24();
	test_sst25();
	test_tree();

	fprintf(stderr, "vfs: %s\n", failures ? "FAILED" : "ok");
	return failures != 0;
}
