/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Kernel host test: scheduler timing, task memory ownership, nodes, command dispatch and stdout
 * redirection. tasks_start() never returns, so the checks run as tasks and the last one exits.
 */
#undef clock_gettime /* the PC's own clock (port/host/prelude.h renamed the kernel's) */
#include "../kernel/task.h"
#include "../kernel/alloc.h"
#include "../bin/shell.h"
#include "../bin/kill.h"
#include "../bin/reboot.h"
#include "../bin/top.h"
#include "../vfs/vfs.h"

#include <time.h>

ALLOC_INIT_HEAP(8192);

static int failures;
#define CHECK(c)                                                                     \
	do {                                                                         \
		if (!(c)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			failures++;                                                  \
		}                                                                    \
	} while (0)

static uint64_t now_us(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000000u + (uint64_t)t.tv_nsec / 1000u;
}

/* -------------------------------------------------------------------------- */
/* a node that records what is written to it and returns a fixed text when read */

static char sink[2048];
static unsigned sink_len;

static int sink_write(void *args, void *buffer, unsigned int length)
{
	(void)args;
	if (sink_len + length < sizeof(sink)) {
		memcpy(sink + sink_len, buffer, length);
		sink_len += length;
		sink[sink_len] = '\0';
	}
	return (int)length;
}

static int sink_read(void *args, void *buffer, unsigned int length)
{
	const char *text = args;
	unsigned n = (unsigned)strlen(text);
	if (n > length)
		n = length;
	memcpy(buffer, text, n);
	return (int)n;
}

static vfs_handler_t sink_node = {.write_handler = sink_write, .read_handler = sink_read};

/* a terminal: read() returns the keys given to type(), once; writes go to sink */
static const char *keys = "";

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

static vfs_handler_t term_node = {.write_handler = sink_write, .read_handler = term_read};

/* a port that holds what is put in it until read */
typedef struct {
	char data[128];
	unsigned head, tail;
} queue_t;

static queue_t qa, qb, qd;

static int queue_read(void *args, void *buffer, unsigned int length)
{
	queue_t *q = args;
	unsigned n = 0;

	while (n < length && q->head < q->tail)
		((char *)buffer)[n++] = q->data[q->head++];
	return (int)n;
}

static void queue_put(queue_t *q, const char *text)
{
	q->head = q->tail = 0;
	strcpy(q->data, text);
	q->tail = (unsigned)strlen(text);
}

static vfs_handler_t queue_node = {.write_handler = sink_write, .read_handler = queue_read};

/* a packet port: its driver says when the next read comes from another peer */
static int peer_next;

static int peer_read(void *args, void *buffer, unsigned int length)
{
	int n = queue_read(args, buffer, length);

	if (n > 0 && peer_next) {
		peer_next = 0;
		vfs_peer_new();
	}
	return n;
}

static vfs_handler_t peer_node = {.write_handler = sink_write, .read_handler = peer_read};

/* a port whose queue is full every other write, as a packet port's is: write() returns 0 */
static char narrow[2048];
static int ls_shown;
static unsigned narrow_len;
static unsigned narrow_writes;

static int narrow_write(void *args, void *buffer, unsigned int length)
{
	(void)args;
	if (narrow_writes++ % 2 == 0 || narrow_len + length >= sizeof(narrow))
		return 0;
	memcpy(narrow + narrow_len, buffer, length);
	narrow_len += length;
	narrow[narrow_len] = '\0';
	return (int)length;
}

static vfs_handler_t narrow_node = {.write_handler = narrow_write};

static unsigned count_of(const char *text, const char *what)
{
	unsigned n = 0;
	for (const char *p = strstr(text, what); p != NULL; p = strstr(p + 1, what))
		n++;
	return n;
}

int shell_loop(void *args, uint64_t system_time); /* bin/shell.c: the shell task */

/* types @p text on the terminal and lets the shell take all of it */
static void type(const char *text)
{
	keys = text;
	while (*keys != '\0')
		shell_loop(NULL, 0);
}

/* -------------------------------------------------------------------------- */
/* a command that leaves a task behind: it goes on on the command's stdout */

static int hold_task(void *arg, uint64_t now)
{
	(void)arg;
	(void)now;
	write(1, "from the task\n", 14);
	return -1;
}

static int cmd_hold(void *args, int argc, char *argv[])
{
	return (task_create("hold", hold_task, NULL) == NULL) ? -1 : 0;
}

static uint8_t link_cwd; /* the working directory before the link test moved it */

/* the same, but the shell the command was typed into waits for the task */
static int cmd_held(void *args, int argc, char *argv[])
{
	task_t *t = task_create("hold", hold_task, NULL);

	shell_wait(t);
	return (t == NULL) ? -1 : 0;
}

/* a line with no end */
static int cmd_part(void *args, int argc, char *argv[])
{
	printf("x");
	return 0;
}

static void file_is(const char *path, const char *text)
{
	char got[64] = {0};
	int fd = open(path, 0, 0);

	CHECK(fd > 2);
	read(fd, got, sizeof(got) - 1);
	close(fd);
	CHECK(strcmp(got, text) == 0);
}

/* -------------------------------------------------------------------------- */
/* a block device that holds its writes back, as a flash page kept in RAM; and the reset */

static int syncs;
static uint64_t reset_at, typed_at;

static int held_sync(vfs_blk_t *blk)
{
	syncs++;
	return 0;
}

static vfs_blk_t held = {.size = 64, .sync = held_sync};

static void finish(void) __attribute__((noreturn));

/* the port's reset (reboot()): the test ends there */
void port_wdt_reset_now(void)
{
	reset_at = now_us();
	finish();
}

/* -------------------------------------------------------------------------- */
/* a command */

static int last_argc, probes;
static char last_arg[32];

static int cmd_probe(void *args, int argc, char *argv[])
{
	(void)args;
	probes++;
	last_argc = argc;
	if (argc > 1)
		strncpy(last_arg, argv[1], sizeof(last_arg) - 1);
	return argc == 3 ? 0 : -1;
}

/* -------------------------------------------------------------------------- */
/* tasks */

static int ticks_fast, ticks_slow;
static uint64_t first_slow, last_slow;

static int fast(void *args, uint64_t t)
{
	ticks_fast++;
	return 0; /* every loop */
}

static int slow(void *args, uint64_t t)
{
	if (ticks_slow == 0)
		first_slow = t;
	last_slow = t;
	ticks_slow++;
	return 20; /* sleep 20 ms */
}

static int ends(void *args, uint64_t t)
{
	return -1; /* stop: its memory is freed */
}

static uint8_t where_cwd = 255;

static int where(void *args, uint64_t now)
{
	where_cwd = vfs_cwd();
	return -1;
}

static bool selfstop_done;

static int selfstop(void *args, uint64_t now)
{
	char *memory = task_alloc(32);

	strcpy(memory, "alive");
	CHECK(task_stop_byname("selfstop") == 0 && task_stopping());
	CHECK(task_stop_byname("selfstop") == -1);
	CHECK(strcmp(memory, "alive") == 0); /* nothing freed yet */
	selfstop_done = true;
	return 0;
}

static int twin(void *args, uint64_t now)
{
	return 1000;
}

static int twin_a, twin_b;

static int beats;
static uint64_t beat_first, beat_last;

static int beat(void *args, uint64_t now)
{
	/* it takes 1 ms of the 5 */
	uint64_t start = now_us();

	while (now_us() - start < 1000) {
	}

	if (beats++ == 0) {
		beat_first = now;
	}

	if (beats == 11) {
		beat_last = now;
	}

	return 5;
}

static int checks(void *args, uint64_t t)
{
	static uint64_t start;
	static int step;
	static int step_waits;
	static size_t heap;
	if (start == 0)
		start = t;
	uint64_t ms = (t - start) / 1000;

	if (step == 0 && ms >= 210) {
		/* scheduler: sleeping tasks wake on time, running ones every loop */
		CHECK(ticks_slow >= 9 && ticks_slow <= 12);
		double period = (double)(last_slow - first_slow) / 1000.0 / (ticks_slow - 1);
		CHECK(period >= 19.5 && period <= 23.0);
		CHECK(ticks_fast > ticks_slow * 5);

		/* memory: a task owns its args, a negative return frees them */
		size_t before = alloc_free_size();
		void *mem = malloc(500);
		CHECK(mem != NULL && alloc_free_size() < before);
		CHECK(task_create("ends", ends, mem) != NULL);
		step = 1;
		return 0;
	}
	if (step == 1) {
		CHECK(alloc_free_size() >= 8192 - 2048); /* the 500 bytes came back */
		size_t free_now = alloc_free_size();
		void *a = malloc(100);
		free(a);
		CHECK(alloc_free_size() == free_now);

		/* two tasks of one name: the one of an argument stops */
		CHECK(task_create("twin", twin, &twin_a) != NULL);
		CHECK(task_create("twin", twin, &twin_b) != NULL);
		CHECK(task_stop_arg("twin", &twin_b) == 0);
		CHECK(task_stop_arg("twin", &twin_b) == -1);
		CHECK(task_stop_arg("twin", &twin_a) == 0);
		CHECK(task_stop_byname("twin") == -1);

		/* nodes: open by name, write, read */
		CHECK(vfs_node_create("sink", false, "pong", &sink_node) >= 0);
		vfs_path_t node;
		CHECK(vfs_resolve("sink", &node) == 0 && node.kind == VFS_NODE);
		void *device = vfs_nodes_get()[node.node].args;
		CHECK(!vfs_device_open(device));
		int fd = open("sink", O_RDWR, 0);
		CHECK(fd > 2 && vfs_device_open(device)); /* a port's tty is not written behind it */
		CHECK(write(fd, "ping", 4) == 4);
		CHECK(strcmp(sink, "ping") == 0);
		char buf[8] = {0};
		CHECK(read(fd, buf, sizeof(buf) - 1) == 4 && strcmp(buf, "pong") == 0);
		CHECK(close(fd) == 0 && !vfs_device_open(device));
		CHECK(open("nothing", 0, 0) < 0);

		/* commands: system() parses the line and dispatches */
		CHECK(vfs_register_app("probe", cmd_probe) == 0);
		CHECK(system("probe alpha \"two words\"") == 0);
		CHECK(last_argc == 3 && strcmp(last_arg, "alpha") == 0);
		CHECK(system("probe") == -1);
		CHECK(system("no_such_command") < 0);

		/* stdout redirection: `std <node>` sends handle 1 to it, line buffered */
		sink_len = 0;
		sink[0] = '\0';
		/* the built-in default password (SHELL_PASSWORD_DEFAULT) until the startup script sets one */
		CHECK(vfs_node_create("qd", false, &qd, &queue_node) >= 0 && system("std qd") == 0);
		probes = 0;
		queue_put(&qd, "probe d\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 0);
		queue_put(&qd, "123456\nprobe d\n");
		shell_loop(NULL, 0);
		CHECK(probes == 1);
		/* `passwd -` is the default again, never off (owner 2026-12-02): every new input below
		   logs in with 123456 */
		CHECK(system("passwd -") == 0);
		sink_len = 0;
		sink[0] = '\0';
		CHECK(system("std sink") == 0);
		CHECK(write(1, "line one\n", 9) == 9);
		CHECK(strcmp(sink, "line one\n") == 0);

		/* printf of a task with no stdout of its own follows the console set by `std`
		 * too, not the C library's stdout */
		CHECK(task_streams()->out < 0);
		sink_len = 0;
		sink[0] = '\0';
		CHECK(printf("printf %d\n", 2) == 9);
		CHECK(strcmp(sink, "printf 2\n") == 0);

		/* `std -t`: a person on a terminal - echo, editing, Tab, history, "\r\n" */
		CHECK(vfs_node_create("term", false, NULL, &term_node) >= 0);
		CHECK(system("std -t term") == 0 && vfs_terminal());
		sink_len = 0;
		sink[0] = '\0';
		type("pro\t"); /* the only name starting with "pro" */
		CHECK(strcmp(sink, "> probe ") == 0);
		type("x\r");
		CHECK(last_argc == 2 && strcmp(last_arg, "x") == 0);
		CHECK(strstr(sink, "> probe x\r\n") != NULL);
		sink_len = 0;
		type("/bin/prob\t\x15"); /* a path: the part after the last '/' */
		CHECK(strstr(sink, "/bin/probe ") != NULL);
		CHECK(vfs_register_app("prompt", cmd_probe) == 0);
		sink_len = 0;
		type("si\t\x15"); /* the first word: only what executes, so not sink */
		CHECK(strncmp(sink, "si\r", 3) == 0); /* nothing added */
		sink_len = 0;
		type("probe si\t\x15"); /* an argument: any node */
		CHECK(strstr(sink, "probe sink ") != NULL);
		sink_len = 0;
		type("pro\t"); /* probe, prompt: completes the common "pro" */
		type("\t");    /* nothing more in common: lists both */
		CHECK(strstr(sink, "probe  prompt  \r\n\r> pro") != NULL);
		type("\x15probX\x7f"
		     "e y\r\n"); /* Ctrl-U, typo, Backspace, "\r\n" Enter */
		CHECK(last_argc == 2 && strcmp(last_arg, "y") == 0);
		last_argc = 0;
		type("probe zz\x03"); /* Ctrl-C drops the line */
		CHECK(last_argc == 0);
		type("\x1b[A\r"); /* Up: the last line run again */
		CHECK(last_argc == 2 && strcmp(last_arg, "y") == 0);
		sink_len = 0;
		CHECK(write(1, "two\n", 4) == 4);
		CHECK(strcmp(sink, "two\r\n") == 0);
		CHECK(system("std sink") == 0 && !vfs_terminal());

		/* several commands on a line; `std` moves the shell at once, and what it had read from
		 * the old input after that is dropped: it no longer reads there */
		CHECK(vfs_node_create("qa", false, &qa, &queue_node) >= 0);
		CHECK(vfs_node_create("qb", false, &qb, &queue_node) >= 0);
		CHECK(system("std qa") == 0);
		queue_put(&qa, "probe a b; probe \"c;d\" e\nstd qb; probe f g\nprobe frames\n");
		probes = 0;
		shell_loop(NULL, 0);
		CHECK(probes == 3 && last_argc == 3 && strcmp(last_arg, "f") == 0);
		CHECK(qa.head == qa.tail);
		queue_put(&qa, "probe x y\n");
		shell_loop(NULL, 0);
		CHECK(probes == 3 && qa.head == 0); /* not read */
		/* a new input: the password first; logout after, so the grant does not pass on to the
		   next input that gets the same handle number */
		queue_put(&qb, "123456\nprobe h i\nlogout\n");
		shell_loop(NULL, 0);
		CHECK(probes == 4 && strcmp(last_arg, "h") == 0);
		CHECK(system("std sink") == 0);
		sink_len = 0;
		CHECK(write(1, "three\n", 6) == 6 && strcmp(sink, "three\n") == 0);

		/* passwd: a link gets "Password:" and runs nothing until the word came on it */
		CHECK(system("passwd a b") == -1 && system("passwd s3cret") == 0);
		/* an option or an empty word is never the password: usage, nothing changed (board
		   2026-12-02: `passwd -h` made the password "-h") */
		CHECK(system("passwd -h") == -1 && system("passwd --") == -1 && system("passwd -x1") == -1 &&
		      system("passwd \"\"") == -1);
		CHECK(system("std qa") == 0);
		sink_len = 0;
		sink[0] = '\0';
		probes = 0;
		queue_put(&qa, "probe a\nprobe b\n");
		CHECK(shell_loop(NULL, 0) == 2000); /* refused: the shell waits */
		CHECK(probes == 0 && strcmp(sink, "Password:\n") == 0);
		queue_put(&qa, "s3cre\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 0);
		queue_put(&qa, "s3cret\nprobe c\n");
		CHECK(shell_loop(NULL, 0) == 10 && probes == 1 && strcmp(last_arg, "c") == 0);
		/* nothing echoed; a prompt when the word is taken, another after probe c */
		CHECK(strcmp(sink, "Password:\nPassword:\n> > ") == 0);
		queue_put(&qa, "probe d\n");
		shell_loop(NULL, 0);
		CHECK(probes == 2); /* the same stream: asked once */

		/* another stream asks again; on it, a new peer asks again too */
		CHECK(vfs_node_create("qp", false, &qb, &peer_node) >= 0);
		CHECK(system("std qp") == 0);
		queue_put(&qb, "probe e\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 2);
		queue_put(&qb, "s3cret\nprobe f\n");
		shell_loop(NULL, 0);
		CHECK(probes == 3 && strcmp(last_arg, "f") == 0);
		peer_next = 1;
		queue_put(&qb, "probe g\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 3);
		peer_next = 1;
		queue_put(&qb, "s3cret\nprobe h\n");
		shell_loop(NULL, 0);
		CHECK(probes == 4 && strcmp(last_arg, "h") == 0);
		/* logout: locked again, the rest of its line and the next line do not run */
		queue_put(&qb, "logout; probe x\nprobe y\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 4);
		queue_put(&qb, "s3cret\nprobe z\n");
		shell_loop(NULL, 0);
		CHECK(probes == 5 && strcmp(last_arg, "z") == 0);
		CHECK(system("logout x") == -1);

		/* a terminal: "Password: ", no echo, then the prompt */
		CHECK(system("std -t term") == 0);
		sink_len = 0;
		sink[0] = '\0';
		type("probe i\r");
		CHECK(probes == 5 && strstr(sink, "probe") == NULL);
		CHECK(strncmp(sink, "Password: \r\n", 12) == 0);
		type("s3cret\r");
		CHECK(strstr(sink, "s3cret") == NULL && strstr(sink, "Password: \r\n> ") != NULL);
		type("probe j\r");
		CHECK(probes == 6 && strcmp(last_arg, "j") == 0);
		/* a typed line over 127 characters: refused at Enter, not run cut */
		{
			char longl[200];

			strcpy(longl, "probe ");
			memset(longl + 6, 'k', 150);
			strcpy(longl + 156, "\r");
			sink_len = 0;
			sink[0] = '\0';
			type(longl);
			CHECK(probes == 6 && strstr(sink, "line too long") != NULL);
			type("probe l\r");
			CHECK(probes == 7 && strcmp(last_arg, "l") == 0);
		}
		/* `passwd -`: the built-in default again, never no password (owner 2026-12-02) */
		CHECK(system("passwd") == -1 && system("passwd -") == 0);
		CHECK(system("std qa") == 0);
		queue_put(&qa, "probe m\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 7); /* still asked */
		queue_put(&qa, "s3cret\nprobe m\n");
		CHECK(shell_loop(NULL, 0) == 2000 && probes == 7); /* the old word: refused */
		queue_put(&qa, "123456\nprobe m\n");
		shell_loop(NULL, 0);
		CHECK(probes == 8 && strcmp(last_arg, "m") == 0);
		CHECK(system("std sink") == 0);
		step = 2;
		return 0;
	}
	if (step == 2) {
		/* the commands (their messages go to the console, sink, here) */
		vfs_register_app("kill", kill_execute);
		vfs_register_app("top", top);
		vfs_bin_initialize(); /* ls, cat, echo, mv, touch, rm, ... */

		CHECK(system("touch f") == 0 && system("touch f") == 0); /* the second: no-op */
		CHECK(system("echo hello  world > f") == 0 && system("echo again >> f") == 0);
		char text[32] = {0};
		int fd = open("f", 0, 0);
		CHECK(read(fd, text, sizeof(text) - 1) == 18 && close(fd) == 0);
		CHECK(strcmp(text, "hello world\nagain\n") == 0);
		CHECK(system("cat f") == 18 && system("cat -x f") == 18);
		CHECK(system("cat") == -1 && system("cat -y f") == -1 && system("cat nothing") == -1);
		CHECK(system("echo a > new") == 0 && system("rm new") == 0); /* > creates a RAM file */

		/* `<`, `>` and `>>` belong to system(), the command never sees them */
		CHECK(system("echo a > f b") == 0);
		file_is("f", "a b\n"); /* `>` replaces a RAM file too; words go on after it */
		CHECK(system("> f echo first") == 0);
		file_is("f", "first\n");
		CHECK(system("echo no blanks>f") == 0 && system("echo more>>f") == 0);
		file_is("f", "no blanks\nmore\n");
		CHECK(system("echo \"a > b\" > f") == 0);
		file_is("f", "a > b\n"); /* quoted: text */
		CHECK(system("echo \">\" > \"f\"") == 0);
		file_is("f", ">\n");
		CHECK(system("echo x > f > h") == 0);
		file_is("f", "");
		file_is("h", "x\n");
		CHECK(system("cat < h > f") == 2);
		file_is("f", "x\n");
		CHECK(system("cat -x < h") == 2);
		CHECK(system("echo a >") == -1 && system("cat <") == -1 && system("cat < nothing") == -1);
		CHECK(system("rm h") == 0);

		task_streams_t *streams = task_streams();

		CHECK(streams->in == -1 && streams->out == -1 && streams->terminal == -1);

		/* a file is not a terminal, whatever the console is */
		CHECK(system("std -t term") == 0 && system("echo plain > f") == 0 && vfs_terminal());
		file_is("f", "plain\n");
		CHECK(system("std sink") == 0);

		CHECK(system("mv f g") == 0 && open("f", 0, 0) < 0 && (fd = open("g", 0, 0)) > 2 && close(fd) == 0);
		CHECK(system("mv g sink") == -1);		  /* taken */
		CHECK(system("mv g 0123456789abcdef") == -1); /* too long */
		CHECK(system("mv stdout x") == -1);		  /* the standard streams stay */
		CHECK(system("mv nothing x") == -1);

		CHECK(system("rm sink") == -1 && (fd = open("sink", 0, 0)) > 2 && close(fd) == 0); /* not a RAM file */
		CHECK(system("rm g") == 0 && system("rm g") == -1);

		CHECK(system("ls") > 0 && system("ls -l /bin") > 0 && system("ls -a /dev") >= system("ls /dev"));
		CHECK(system("ls -x") == -1 && system("ls a") == -1);
		CHECK(system("kill nothing") == -1 && system("kill") == -1);
		CHECK(system("top") == 0 && system("top x") == -1);

		/* a link: after each command the prompt (the working directory and "$ ", as a terminal
		 * shows it), also when the command wrote nothing or failed, so a program knows it is
		 * done; after what the command wrote, also a line with no end */
		link_cwd = task_streams()->cwd;

		CHECK(vfs_register_app("held", cmd_held) == 0 && vfs_register_app("part", cmd_part) == 0);
		CHECK(system("std qa") == 0 && !vfs_terminal());
		sink_len = 0;
		sink[0] = '\0';
		queue_put(&qa, "cd /dev\n");
		shell_loop(NULL, 0);
		CHECK(strcmp(sink, "/dev$ ") == 0);
		sink_len = 0;
		queue_put(&qa, "echo\nno_such_command\r\npwd\npart\n");
		shell_loop(NULL, 0);
		CHECK(strcmp(sink, "\n/dev$ not found\n/dev$ /dev\n/dev$ x/dev$ ") == 0);
		sink_len = 0;
		queue_put(&qa, "\n\r\n");
		shell_loop(NULL, 0);
		CHECK(sink_len == 0); /* no command, no prompt */

		/* a command that leaves a task the shell waits for: the prompt when the task has ended */
		queue_put(&qa, "held\n");
		shell_loop(NULL, 0);
		CHECK(sink_len == 0);

		/* a task started under a redirect stays on it */
		CHECK(vfs_register_app("hold", cmd_hold) == 0);
		CHECK(system("hold > log") == 0);
		step = 3;
		return 0;
	}
	if (step == 3) {
		shell_loop(NULL, 0);
		/* (top, from before, may have written too) */
		CHECK(sink_len > 20 && strcmp(sink + sink_len - 20, "from the task\n/dev$ ") == 0);
		CHECK(count_of(sink, "$ ") == 1);
		CHECK(system("std sink") == 0);
		task_streams()->cwd = link_cwd;
		file_is("log", "from the task\n");

		/* `shell`: its own task on its own streams; the console stays where it is */
		shell_initialize();
		task_stop_byname("shell");
		CHECK(system("shell") == -1 && system("shell -x < term") == -1);
		sink_len = 0;
		sink[0] = '\0';
		keys = "123456\recho mine\r"; /* the default password first */
		CHECK(system("shell -t < term > term") == 0);
		step = 4;
		return 0;
	}
	if (step == 4) {
		if (strstr(sink, "\r\nmine\r\n") == NULL && step_waits++ < 1000) {
			return 1;
		}

		/* an echo, then "\r\n" (top, left from before, may write between the two) */
		CHECK(strstr(sink, "Password: \r\n/$ echo mine") != NULL && strstr(sink, "\r\nmine\r\n") != NULL);

		/* a redirect from inside it, and it stops itself */
		keys = "echo in file > f\rkill shell\r";
		step = 5;
		return 10;
	}
	if (step == 5) {
		if (*keys != '\0') {
			return 1;
		}

		file_is("f", "in file\n");
		CHECK(task_stop_byname("shell") == -1);

		/* a shell gives back all it had, history too */
		heap = alloc_free_size();
		keys = "";
		CHECK(system("shell -t < term > term") == 0);
		step = 6;
		return 30;
	}
	if (step == 6) {
		CHECK(alloc_free_size() < heap); /* it made its history */
		CHECK(system("kill shell") == 0 && alloc_free_size() == heap);

		/* the stopped shell's memory, taken by others: a command that leaves a task (top),
		 * run outside a typed line, writes nothing into it */
		{
			unsigned char *held[24];
			unsigned int sizes[24], n = 0;

			for (unsigned int size = 4096; size >= 32; size /= 2) {
				while (n < 24 && alloc_free_size() > size + 400 && (held[n] = malloc(size)) != NULL) {
					memset(held[n], 0xFF, size);
					sizes[n++] = size;
				}
			}

			CHECK(system("top > toplog") == 0); /* a RAM file: full soon, top ends */

			bool intact = true;

			for (unsigned int i = 0; i < n; i++) {
				for (unsigned int k = 0; k < sizes[i]; k++) {
					intact = intact && held[i][k] == 0xFF;
				}
				free(held[i]);
			}
			CHECK(intact);
		}

		/* on a link, lines: two in one read, one in two reads, one with no end */
		sink_len = 0;
		sink[0] = '\0';
		keys = "123456\necho one\necho two\necho th"; /* the password: a prompt when taken */
		CHECK(system("shell < term > term") == 0);
		step = 7;
		return 30;
	}
	if (step == 7) {
		CHECK(strcmp(sink, "/$ one\n/$ two\n/$ ") == 0); /* a prompt after each command */
		keys = "ree\necho no end";
		step = 8;
		return 30;
	}
	if (step == 8) {
		if (strstr(sink, "no end") == NULL && step_waits++ < 2000) {
			return 1;
		}

		CHECK(strcmp(sink, "/$ one\n/$ two\n/$ three\n/$ no end\n/$ ") == 0);
		CHECK(system("kill shell") == 0);

		/* each task has its own working directory, and gets its creator's */
		CHECK(system("cd /tmp") == 0 && vfs_cwd() != VFS_ROOT);
		task_create("where", where, NULL);
		CHECK(system("cd /") == 0 && vfs_cwd() == VFS_ROOT);

		/* a task that stops itself keeps its memory until it returns */
		task_create("selfstop", selfstop, NULL);
		task_create("beat", beat, NULL);
		step = 9;
		return 1;
	}
	if (step == 9) {
		if ((!selfstop_done || beats < 11) && step_waits++ < 4000) {
			return 1;
		}

		CHECK(selfstop_done && task_stop_byname("selfstop") == -1);
		CHECK(where_cwd != VFS_ROOT && where_cwd != 255);

		/* a period stays one, whatever the task takes: 10 periods of 5 ms */
		CHECK(beat_last - beat_first >= 49000 && beat_last - beat_first < 52000);
		task_stop_byname("beat");

		/* top into a port that is full every other write: every line, once */
		CHECK(vfs_node_create("narrow", false, NULL, &narrow_node) >= 0);
		CHECK(system("top > narrow") == 0);
		step = 10;
		step_waits = 0;
		return 1;
	}
	if (step == 10) {
		/* until top has ended on its own: its task is gone */
		bool running = false;
		task_t *table = task_get_data();
		for (int i = 0; i < TASKS_MAX_COUNT; i++)
			running |= table[i].state != TASK_UNUSED && strcmp(table[i].info.name, "top") == 0;
		if (running && step_waits++ < 1000) {
			return 1;
		}
		CHECK(!running);

		/* "tasks N" in the first line, then memory, the header and N rows */
		const char *at = strstr(narrow, "tasks ");
		unsigned tasks = at ? (unsigned)atoi(at + 6) : 0;

		CHECK(strncmp(narrow, "up ", 3) == 0 && strstr(narrow, "\nheap ") != NULL);
		CHECK(count_of(narrow, " ID NAME") == 1 && count_of(narrow, "up ") == 1);
		CHECK(tasks > 0 && count_of(narrow, "\n") == tasks + 3);
		CHECK(strstr(narrow, " checks ") != NULL && strstr(narrow, " top ") != NULL);

		/* cat of a file into it: a line at a time from a task of its own, every line once, in order */
		/* a RAM file holds 126 bytes: 20 short lines */
		system("rm /tmp/many");
		CHECK(system("touch /tmp/many") == 0);
		for (int i = 0; i < 20; i++) {
			char line[40];
			snprintf(line, sizeof(line), "echo l%02d >> /tmp/many", i);
			CHECK(system(line) == 0);
		}
		narrow_len = 0;
		narrow[0] = '\0';
		CHECK(system("cat /tmp/many > narrow") > 0);
		step = 30;
		step_waits = 0;
		return 1;
	}
	if (step == 30 || step == 31) {
		const char *name = (step == 30) ? "cat" : "ls";
		bool running = false;
		task_t *table = task_get_data();
		for (int i = 0; i < TASKS_MAX_COUNT; i++)
			running |= table[i].state != TASK_UNUSED && strcmp(table[i].info.name, name) == 0;
		if (running && step_waits++ < 1000) {
			return 1;
		}
		CHECK(!running);

		if (step == 30) {
			bool in_order = count_of(narrow, "\n") == 20;
			for (int i = 0; i < 20 && in_order; i++) {
				char line[40];
				snprintf(line, sizeof(line), "l%02d\n", i);
				in_order = strncmp(narrow + i * (int)strlen(line), line, strlen(line)) == 0;
			}
			CHECK(in_order);

			/* ls -l of /bin, a line a command */
			int shown = system("ls /bin");
			narrow_len = 0;
			narrow[0] = '\0';
			CHECK(shown > 4 && system("ls -l /bin > narrow") == shown);
			step = 31;
			step_waits = 0;
			ls_shown = shown;
			return 1;
		}

		CHECK(count_of(narrow, "\n") == (unsigned)ls_shown && strncmp(narrow, "---x", 4) == 0);

		/* typed on a terminal: the shell waits for top, its prompt comes after the last line */
		sink_len = 0;
		sink[0] = '\0';
		keys = "123456\r"; /* the default password */
		CHECK(system("shell -t < term > term") == 0);
		step = 11;
		step_waits = 0;
		return 30;
	}
	if (step == 11) {
		/* what the shell shows after the password: its prompt */
		static char prompt[16];

		if (prompt[0] == '\0') {
			const char *after = strstr(sink, "Password: \r\n");

			CHECK(after != NULL);
			after = (after != NULL) ? after + 12 : sink;
			CHECK(strlen(after) > 0 && strlen(after) < sizeof(prompt));
			strncpy(prompt, after, sizeof(prompt) - 1);
			keys = "top\r";
			return 30;
		}

		if ((count_of(sink, prompt) < 2 || strstr(sink, " top ") == NULL) && step_waits++ < 1000) {
			return 1;
		}

		const char *rows = strstr(sink, " ID NAME");

		CHECK(rows != NULL && count_of(sink, prompt) == 2);
		CHECK(rows != NULL && count_of(rows, prompt) == 1); /* none in between */

		size_t end = strlen(sink) - strlen(prompt);
		CHECK(strcmp(sink + end, prompt) == 0 && sink[end - 2] == '\r' && sink[end - 1] == '\n');
		CHECK(system("kill shell") == 0);

		/* sync: every block device writes what it holds back; reboot syncs, lets the ttys
		 * drain, syncs again and resets */
		CHECK(vfs_blk_register("held0", &held) == 0);
		CHECK(system("sync") == 0 && syncs == 1);
		sink_len = 0;
		sink[0] = '\0';
		CHECK(system("std sink") == 0);
		CHECK(write(1, "unfinished", 10) == 10 && sink_len == 0);
		typed_at = now_us();
		CHECK(system("reboot") == 0);
		CHECK(syncs == 2 && reset_at == 0);
		CHECK(strcmp(sink, "unfinished") == 0); /* stdout was passed on */
		step = 12;
		return 1;
	}
	if (step == 12) {
		if (reset_at == 0 && now_us() - typed_at < 4 * REBOOT_WAIT_MS * 1000u) {
			return 1;
		}

		finish(); /* no reset: fails */
	}
	return 1;
}

static void finish(void)
{
	CHECK(reset_at != 0 && reset_at - typed_at >= REBOOT_WAIT_MS * 1000u && syncs == 3);

	fprintf(stderr, "kernel: %s\n", failures ? "FAILED" : "ok");
	exit(failures != 0);
}

int main(void)
{
	task_initialize(now_us);
	vfs_initialize();
	task_create("fast", fast, NULL);
	task_create("slow", slow, NULL);
	task_create("checks", checks, NULL);
	tasks_start();
	return 1;
}
