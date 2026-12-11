/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * The shell: a task that reads command lines from stdin and runs them.
 *
 * shell_initialize() starts one on the console, and it goes where `std` points.
 * The command `shell` starts one on streams of its own, as many as memory allows:
 *
 *   shell -t < ttyS1 > ttyS1
 *
 * Typed into a shell, `shell` on that shell's own input (bare, or `<` of the same node) is
 * refused: it would be a second reader of the stream, left running after the session.
 *
 * Two modes:
 *
 * - shell, std <node>: a link to a program. Lines end with '\n' or '\r', so a
 *   file can be read and a line can come in pieces. One with no end runs when
 *   the input stops for a moment, as programs that send a line per packet do.
 *   No echo. After each command, the prompt a terminal shows ("/tmp$ "), also
 *   when the command wrote nothing: the program knows it is done and need not
 *   wait for a timeout. A command that leaves a task the shell waits for gets
 *   it when the task ends; a line moving the input away (`std`), none.
 * - shell -t, std -t <node>: a terminal with a person typing. Keys are collected
 *   into a line and echoed; Enter runs it. Backspace, Ctrl-U (clear the line),
 *   Ctrl-C (drop it), Up / Down (earlier lines) and Tab (complete a name:
 *   commands, devices, files in the node table, or the last part of a path)
 *   work as in a PC shell.
 *
 * A line can hold several commands split by ';'. When one moves the console
 * away (`std`), the shell follows at once and drops what it had read from the
 * old one: a tty handed to a program is not read from any more, so
 *
 *   link /dev/port ttyS1; std /dev/port
 *
 * typed on ttyS1 gives the tty to the link with nothing read in between.
 *
 * Password: a shell runs nothing on its input until the password is given there. Built in is
 * SHELL_PASSWORD_DEFAULT ("123456", a known default: change it with `passwd WORD` in the
 * startup script; `passwd -` restores the default; it cannot be empty: there is no way to switch
 * the password off at run time). It is asked once per input stream (a tty: once after power-up), and again
 * when the input moves (`std`) or its driver says a new peer is on the other end
 * (vfs_peer_new(): a packet port whose packets come from another address). A terminal shows
 * "Password: " and does not echo; a link gets "Password:" after each line it sent while locked,
 * and the prompt when the word is taken.
 * A wrong word: no command runs, the rest of what was read is dropped and the shell reads
 * nothing for SHELL_PASSWORD_DELAY ms. Only a 32-bit hash of the word is kept.
 * -DSHELL_PASSWORD_HMAC=1 also keeps the word as a prepared HMAC-SHA256 key (lib/sha256, 64 B
 * of RAM, not the word itself): shell_password_mac() lets a program check the same password by
 * challenge and response without seeing it (ft's LOGIN).
 * `logout` locks the shell it is typed into again: its next line is a password.
 */

#include "../vfs/vfs.h"

#include "../kernel/task.h"

#include "shell.h"

#include <errno.h>
#include <unistd.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>

#ifndef SHELL_PASSWORD_HMAC
#define SHELL_PASSWORD_HMAC 0 /* 1: shell_password_mac() (lib/sha256.c linked) */
#endif
#if SHELL_PASSWORD_HMAC && !defined(SHELL_NO_PASSWORD)
#include "../lib/sha256.h"
#endif

#define SHELL_BUFFER_SIZE 128 /* a command line with its end: 127 characters at most */

#ifndef SHELL_HISTORY
#define SHELL_HISTORY 2 /* earlier lines kept for Up / Down (0 = none), 128 B each */
#endif

#define SHELL_PROMPT "> "
#define SHELL_TOO_LONG "line too long\n" /* a line over 127 characters: refused whole */

#ifndef SHELL_PASSWORD_DEFAULT
#define SHELL_PASSWORD_DEFAULT "123456" /* known to everyone: set your own in the startup script */
#endif
/* the default is never empty: no build or run time state leaves the shell without a password
   (only -DSHELL_NO_PASSWORD, which leaves the password out of the shell altogether) */
typedef char shell_password_default_not_empty[(sizeof(SHELL_PASSWORD_DEFAULT) > 1) ? 1 : -1];

#ifndef SHELL_PASSWORD_DELAY
#define SHELL_PASSWORD_DELAY 2000 /* ms after a wrong password */
#endif
#define SHELL_LINE_WAIT 5 /* polls with no input before a line with no end runs */

/* keys */
#define KEY_CTRL_C    0x03
#define KEY_BACKSPACE 0x08
#define KEY_TAB	      0x09
#define KEY_CTRL_U    0x15
#define KEY_ESC	      0x1B
#define KEY_DELETE    0x7F

/*
 * The echo goes to stderr: the same terminal as stdout, but not line buffered.
 * It is collected and written once per batch of keys: on a packet port each write
 * is a packet, and a burst of one-byte packets overflows the port's queue.
 */
#ifndef SHELL_OUT_SIZE
#define SHELL_OUT_SIZE 64
#endif

typedef struct {
	char buffer[SHELL_BUFFER_SIZE]; /* the line */
	unsigned int length; /* characters in buffer */
	bool started;	     /* it has run */
	bool prompted;	     /* the prompt for this line is shown */
	bool done;	     /* a link: a line ran, its prompt is still to go */
	bool last_cr;	     /* the previous key was '\r' (a "\r\n" Enter) */
	bool overlong;	     /* a line longer than the buffer: what comes is dropped up to its end,
				then "line too long"; nothing of it runs */
	uint8_t escape;	     /* 0, or 1 after ESC, 2 after ESC [ */
	uint8_t idle;	     /* polls with no input, on a link */
	char quit;	     /* a key that stops it too (shell_wait_key(): `q` of top -d), 0 none
				(here, next to the bytes: no padding) */
	task_t *wait;	     /* a task a command left running: no prompt, no input until it ends */
	int (*wait_entry)(void *arg, uint64_t system_time); /* its function: the slot may be reused */
#if SHELL_HISTORY > 0
	char (*history)[SHELL_BUFFER_SIZE]; /* [0] is the newest; from the heap, on first use */
	int recalled;			    /* 0: the line is new, k: history[k - 1] is shown */
#endif
	char out[SHELL_OUT_SIZE];
	unsigned int out_length;
#ifndef SHELL_NO_PASSWORD
	uint8_t granted; /* the input handle + 1 the password was given on, 0: none */
#endif
	bool hangup; /* its input said EIO: the other end is gone (netsh ended), the shell ends */
	int (*take)(char *line); /* shell_take(): its typed lines go there, not to system() */
	const char *take_prompt; /* and its prompt */
} shell_t;

static shell_t shell_console;		   /* the one shell_initialize() starts */
static shell_t *shell = &shell_console;	   /* the one running */
static bool shell_console_idle;		   /* it is there, and no console yet */
static shell_t *shell_typed;		   /* the shell whose typed line runs now, else NULL */
static int8_t shell_typed_in;		   /* its own input (a handle, -1 the console) */

/* read(0): -1 with EIO is a hang-up, as a terminal's on Linux (the program behind a node such as
   netsh's /dev/sh250 ended): the shell ends (not the console's) */
static int shell_read(void *buffer, unsigned int length)
{
	int size = read(0, buffer, length);

	if (size < 0 && errno == EIO) {
		shell->hangup = true;
	}

	return size;
}

/*
 * What is collected goes out. A stream that takes part or nothing now (a full way: netsh's write
 * returns 0) keeps the rest here for the next poll, so the prompt is not lost; no stream at all
 * (a write < 0): dropped.
 */
static void shell_flush(void)
{
	if (shell->out_length > 0) {
		int w = write(2, shell->out, shell->out_length);

		w = (w < 0) ? (int)shell->out_length : w;
		shell->out_length -= (unsigned int)w;
		memmove(shell->out, shell->out + w, shell->out_length);
	}
}

void shell_write(const void *data, unsigned int length)
{
	const char *p = data;

	while (length > 0) {
		unsigned int n = SHELL_OUT_SIZE - shell->out_length;

		if (n == 0) {
			return; /* the stream took nothing of a full buffer: the rest is lost */
		}

		if (n > length) {
			n = length;
		}

		memcpy(shell->out + shell->out_length, p, n);
		shell->out_length += n;
		p += n;
		length -= n;

		if (shell->out_length == SHELL_OUT_SIZE) {
			shell_flush();
		}
	}
}

void shell_wait_key(task_t *t, char key)
{
	/* not `shell`: outside a typed line it may be a shell that was stopped and freed */
	if (t != NULL && shell_typed != NULL) {
		shell_typed->wait = t;
		shell_typed->wait_entry = t->entry;
		shell_typed->quit = key;
	}
}

void shell_wait(task_t *t)
{
	shell_wait_key(t, 0);
}

static void shell_print(const char *text);

/* the waited task stopped (Ctrl-C, its quit key, the session's end): a clean line after it */
static void shell_wait_stop(bool ctrl_c)
{
	task_t *t = shell->wait;

	shell->wait = NULL;
	if (t->state != TASK_UNUSED && t->entry == shell->wait_entry) {
		task_stop_arg(t->info.name, t->arg); /* this one, not another of its name */
	}
	if (isatty(0)) {
		shell_print(ctrl_c ? "^C\r\n" : "\r\n");
	} else {
		shell_print("\n");
	}
	shell_flush();
}

/* @p c stops the waited task: its quit key, either case (`q`, `Q`) */
static bool shell_quit_key(char c)
{
	char q = shell->quit;

	if (q == 0) {
		return false;
	}
	if ((q >= 'a' && q <= 'z') || (q >= 'A' && q <= 'Z')) {
		return (c | 0x20) == (q | 0x20);
	}
	return c == q;
}

/* the buffer holds a whole line `logout`: the session ends */
static bool shell_logout_line(void)
{
	const char *b = shell->buffer;
	unsigned int n = shell->length;

	for (unsigned int i = 0; i + 6u < n + 1u; i++) {
		if ((i == 0u || b[i - 1] == '\n' || b[i - 1] == '\r') && i + 6u < n &&
		    memcmp(b + i, "logout", 6) == 0 && (b[i + 6] == '\n' || b[i + 6] == '\r')) {
			return true;
		}
	}
	return false;
}

static bool shell_eol(char c)
{
	return c == '\n' || c == '\r';
}

/* a link: the line at the buffer's end is too long; it goes, and the rest of it as it comes */
static void shell_cut_tail(void)
{
	while (shell->length > 0 && !shell_eol(shell->buffer[shell->length - 1])) {
		shell->length--;
	}
	shell->overlong = true;
}

/*
 * A link: @p size bytes just read to @p b. While a cut line is dropped, its bytes up to its end go
 * and "line too long" is said (with the prompt after it); returns the bytes kept, moved to @p b.
 */
static unsigned int shell_link_cut(char *b, unsigned int size)
{
	unsigned int i = 0;

	if (!shell->overlong) {
		return size;
	}
	while (i < size && !shell_eol(b[i])) {
		i++;
	}
	if (i == size) {
		return 0;
	}
	shell->overlong = false;
	shell_print(SHELL_TOO_LONG);
	shell->done = true;
	memmove(b, b + i + 1u, size - i - 1u);
	return size - i - 1u;
}

/*
 * A link while a command's task runs: what comes is read on.
 * - Ctrl-C (0x03 anywhere in a payload) stops the task.
 * - A new party on the input (vfs_peer_new(): netsh's next sender, or the same one after its idle
 *   time) ends the session: the task stops, what the old party sent is dropped, the new bytes
 *   are its password line.
 * - A task waited with a quit key (`top -d`: q): q or Q alone on its line stops it, and so does
 *   any other whole line (the user wants the shell back: `logout`, drn-sh's blank line of a new
 *   session); that line runs after it.
 * - Any other task (a long listing, a script): the bytes are kept for the lines after the wait,
 *   and a line `logout` stops it (the session ends).
 * The buffer full: the next bytes are still read, for Ctrl-C and a new party; the line at the
 * buffer's end then is too long, it is refused (not run in pieces) and the bytes after its end
 * are kept as far as there is room.
 */
static void shell_link_keys(void)
{
	char spare[16];
	bool full = shell->length >= SHELL_BUFFER_SIZE;
	char *b = full ? spare : shell->buffer + shell->length;
	int size = shell_read(b, full ? sizeof(spare) : SHELL_BUFFER_SIZE - shell->length);
	bool stop = false, ctrl_c = false, line = false;
	int k = 0;

	if (size <= 0) {
		return;
	}

#ifndef SHELL_NO_PASSWORD
	if (vfs_peer_changed(0)) {
		/* a new party: the old one's command and bytes go; its line is a password */
		if (!full) {
			memmove(shell->buffer, b, (size_t)size);
			shell->length = (unsigned int)size;
		} else {
			shell->length = 0;
		}
		shell->overlong = false;
		shell->granted = 0;
		shell->take = NULL; /* the old party's mode (nn -i) goes with it */
		shell_wait_stop(false);
		return;
	}
#endif

	for (int i = 0; i < size; i++) {
		if (b[i] == 0x03) {
			stop = ctrl_c = true;
			continue;
		}
		bool line_start = (full ? k == 0 : shell->length + (unsigned)k == 0u) ||
				  (k > 0 && (b[k - 1] == '\n' || b[k - 1] == '\r')) ||
				  (k == 0 && !full && (shell->buffer[shell->length - 1] == '\n' ||
						       shell->buffer[shell->length - 1] == '\r'));

		/* the quit key alone on its line (`q`, `Q\n`): a link has no single keys */
		if (shell_quit_key(b[i]) && line_start &&
		    (i + 1 == size || b[i + 1] == '\n' || b[i + 1] == '\r')) {
			stop = true;
			while (i + 1 < size && (b[i + 1] == '\n' || b[i + 1] == '\r')) {
				i++;
			}
			continue;
		}
		line |= (b[i] == '\n' || b[i] == '\r');
		b[k++] = b[i];
	}

	if (full && k > 0) {
		shell_cut_tail();
	}
	k = (int)shell_link_cut(b, (unsigned int)k);
	if (full && (unsigned int)k > SHELL_BUFFER_SIZE - shell->length) {
		k = (int)(SHELL_BUFFER_SIZE - shell->length); /* no room: lost */
	}
	if (full) {
		memmove(shell->buffer + shell->length, spare, (size_t)k);
	}
	shell->length += (unsigned int)k;

	if (shell->quit != 0 && line) {
		stop = true; /* an interactive task: a whole line takes the shell back */
	} else if (line && shell_logout_line()) {
		stop = true;
	}

	if (ctrl_c) {
		shell->take = NULL; /* Ctrl-C also ends a shell_take() mode */
	}
	if (stop) {
		shell_wait_stop(ctrl_c);
	}
}

#ifndef SHELL_NO_PASSWORD
static uint32_t shell_password; /* FNV-1a of the password, 0: not taken yet */
static bool shell_password_set; /* passwd ran, or the default is taken */
static bool shell_asking;	/* the running shell is locked: its input is a password */
static bool shell_refused;	/* a wrong password: wait before reading again */
static bool shell_out;		/* `logout` ran: the rest of its line does not */

static uint32_t shell_hash(const char *word)
{
	uint32_t h = 2166136261u;

	while (*word != '\0') {
		h = (h ^ (uint8_t)*word++) * 16777619u;
	}

	return h | 1u; /* never 0 */
}

#if SHELL_PASSWORD_HMAC
static hmac_sha256_key_t shell_password_key; /* the word as an HMAC-SHA256 key */
#endif

/* the password from now on: @word (never empty) */
static void shell_password_take(const char *word)
{
	shell_password = shell_hash(word);
	shell_password_set = true;
#if SHELL_PASSWORD_HMAC
	hmac_sha256_key(&shell_password_key, word, strlen(word));
#endif
}

/* the built-in password, until passwd runs */
static void shell_password_default(void)
{
	if (!shell_password_set) {
		shell_password_take(SHELL_PASSWORD_DEFAULT);
	}
}

int shell_passwd(void *args, int argc, char *argv[])
{
	/* an option (`passwd -h`) or an empty word is never taken as the password */
	if (argc != 2 || argv[1][0] == '\0' || (argv[1][0] == '-' && argv[1][1] != '\0')) {
		printf("usage: passwd WORD | passwd -   (WORD not starting with '-'; - the default again)\n");
		return -1;
	}

	/* `passwd -`: the built-in default again (never off) */
	shell_password_take((strcmp(argv[1], "-") == 0) ? SHELL_PASSWORD_DEFAULT : argv[1]);

	return 0;
}

int shell_password_mac(const void *msg, unsigned int n, uint8_t *mac)
{
	shell_password_default();

#if SHELL_PASSWORD_HMAC
	if (msg != NULL) {
		hmac_sha256_mac(&shell_password_key, msg, n, mac);
	}

	return 0;
#else
	(void)msg;
	(void)n;
	(void)mac;
	return -1;
#endif
}

int shell_logout(void *args, int argc, char *argv[])
{
	(void)args;
	(void)argv;

	if (argc != 1) {
		printf("usage: logout\n");
		return -1;
	}

	if (shell_typed != NULL) {
		shell_typed->granted = 0;
		shell_out = true;
	}

	return 0;
}

/* true while the running shell wants the password on its input */
static bool shell_locked(void)
{
	int in = vfs_stream(0);

	shell_password_default();

	if (vfs_peer_changed(0) || shell->granted != (uint8_t)(in + 1)) {
		shell->granted = 0;
	}

	shell_asking = (shell->granted == 0);

	/* a locked shell (a new party, logout) has no mode: a shell_take() of the last party ends,
	   so the next one logs in to the shell, not into `nn -i` */
	if (shell_asking) {
		shell->take = NULL;
	}

	return shell_asking;
}

/* a line given while locked; the line is cleared from memory */
static void shell_password_try(char *line)
{
	if (shell_hash(line) == shell_password) {
		shell->granted = (uint8_t)(vfs_stream(0) + 1);
		shell_asking = false;
	} else {
		shell_refused = true;
	}

	memset(line, 0, strlen(line));
}
#else
#define shell_locked() false

int shell_password_mac(const void *msg, unsigned int n, uint8_t *mac)
{
	(void)msg;
	(void)n;
	(void)mac;
	return 1; /* built without a password: nothing to check, a program refuses */
}
#endif

/* a command ending in " &" (not "&&"): the '&' goes, and the shell waits for no task it starts */
static bool shell_background(char *command)
{
	size_t n = strlen(command);

	while (n > 0 && command[n - 1] == ' ') {
		n--;
	}

	if (n == 0 || command[n - 1] != '&' || (n > 1 && command[n - 2] != ' ')) {
		return false;
	}

	command[n - 1] = '\0';

	return true;
}

/*
 * Runs a line typed here: commands split by ';' (not in quotes) run one after the other before
 * the shell reads again, so `link ... ttyS0; std port` hands a tty over with nothing read between.
 * A command ending in " &" runs in the background: the shell does not wait for its task (`as FILE &`).
 */
static void shell_run(char *line)
{
	shell_typed = shell;

	/* `logout` is the shell's own word, also in a mode: it ends the mode and logs out */
	if (shell->take != NULL && strcmp(line, "logout") == 0) {
		shell->take = NULL;
	}

	if (shell->take != NULL) {
		/* a program took the lines (shell_take()): the whole line is its, no ';' or '&' */
		shell_typed_in = task_streams()->in;
		if (shell->take(line) <= 0) {
			shell->take = NULL;
		}
		shell_typed = NULL;
		return;
	}

	while (line != NULL && !task_stopping()) {
#ifndef SHELL_NO_PASSWORD
		if (shell_out) {
			break; /* `logout; cmd`: cmd waits for the password */
		}
#endif
		char *command = line;
		bool quoted = false;
		char *p = line;

		for (line = NULL; *p != '\0'; p++) {
			quoted ^= (*p == '"');

			if (*p == ';' && !quoted) {
				*p = '\0';
				line = p + 1;
				break;
			}
		}

		shell_typed = shell_background(command) ? NULL : shell;
		shell_typed_in = task_streams()->in; /* before system()'s `<` */
		system(command);
		shell_typed = shell;
	}

	shell_typed = NULL;
#ifndef SHELL_NO_PASSWORD
	shell_out = false;
#endif
}

/* a command's task still runs: true while the shell waits for it */
static bool shell_waiting(void)
{
	task_t *t = shell->wait;

	if (t == NULL) {
		return false;
	}

	if (t->state == TASK_UNUSED || t->entry != shell->wait_entry) {
		shell->wait = NULL;
		return false;
	}

	return true;
}

static void shell_print(const char *text)
{
	shell_write(text, strlen(text));
}

static void shell_prompt_default(void)
{
	shell_print(SHELL_PROMPT);
}

static void (*shell_prompt_print)(void) = shell_prompt_default;

void shell_prompt_set(void (*prompt)(void))
{
	shell_prompt_print = (prompt != NULL) ? prompt : shell_prompt_default;
}

int shell_take(int (*take)(char *line), const char *prompt)
{
	if (shell_typed == NULL) {
		return -1; /* not a line typed at a shell (a script, rc, a background command) */
	}
	shell_typed->take = take;
	shell_typed->take_prompt = prompt;
	return 0;
}

/* the prompt: a shell_take() mode's, else the shell's */
static void shell_prompt_out(void)
{
	if (shell->take != NULL && shell->take_prompt != NULL) {
		shell_print(shell->take_prompt);
	} else {
		shell_prompt_print();
	}
}

/*
 * A link: once a line has run (and a task it left has ended), the prompt, after what the command
 * wrote, so a program knows the command is done, also when it wrote nothing.
 */
static void shell_done(void)
{
	if (shell->done && !shell_waiting() && !task_stopping()) {
		shell->done = false;
		fsync(1);
		shell_prompt_out();
		shell_flush();
	}
}

#ifndef SHELL_NO_TERMINAL

/* the prompt, or "Password: " while the shell is locked */
static void shell_prompt_show(void)
{
#ifndef SHELL_NO_PASSWORD
	if (shell_asking) {
		shell_print("Password: ");
		return;
	}
#endif
	shell_prompt_out();
}

static void shell_prompt(void)
{
	shell_prompt_show();
	shell->prompted = true;
}

/* replaces what is shown after the prompt with the line in shell->buffer */
static void shell_redraw(unsigned int shown)
{
	shell_print("\r");
	shell_prompt_out();
	shell_write(shell->buffer, shell->length);

	/* blank out what is left of a longer line, then step back */
	for (unsigned int i = shell->length; i < shown; i++) {
		shell_print(" ");
	}
	for (unsigned int i = shell->length; i < shown; i++) {
		shell_print("\b");
	}
}

/* -------------------------------------------------------------------------- */
/* Tab: complete the word under the cursor with the names in the node table */

/* the name of node @p i as typed, NULL for an unused node */
static const char *shell_node_name(int i)
{
	vfs_node_t *n = vfs_nodes_get() + i;

	if (n->handlers == NULL || n->name[0] == '\0') {
		return NULL;
	}

	const char *name = n->name;

	if ((uint8_t)name[0] & 0x80) {
		name++; /* in a vfs directory: the first byte is the directory */
	}

	return name;
}

void shell_node_names(const char *word, bool command, bool (*candidate)(const char *, bool))
{
	for (unsigned int i = 0; command && i < vfs_commands_count; i++) {
		candidate(vfs_commands[i].name, false);
	}

	for (int i = 0; i < (int)vfs_nodes_max; i++) {
		const char *name = shell_node_name(i);

		if (name == NULL) {
			continue;
		}

		if (command && vfs_nodes_get()[i].handlers->execute_handler == NULL) {
			continue; /* the first word is run: only what executes */
		}

		candidate(name, false);
	}
}

static shell_names_t shell_names = shell_node_names;

void shell_names_set(shell_names_t names)
{
	shell_names = (names != NULL) ? names : shell_node_names;
}

/* what Tab found so far: the names that start with what is typed (on shell_complete()'s stack,
   only while Tab runs; shell_candidate() reaches it through shell_tab) */
typedef struct {
	const char *typed;   /* the part being completed (after the last ' ' or '/') */
	unsigned int length; /* its characters */
	bool listing;	     /* second pass: print the names */
	int matches;	     /* names that match */
	unsigned int common; /* characters all of them share */
	bool dir;	     /* the one match is a directory */
	char first[VFS_NODE_NAME_MAX]; /* the first match */
} shell_tab_t;

static shell_tab_t *shell_tab;

static bool shell_candidate(const char *name, bool dir)
{
	shell_tab_t *t = shell_tab;

	if (strncmp(name, t->typed, t->length) != 0) {
		return false;
	}

	if (t->listing) {
		shell_print(name);
		shell_print(dir ? "/  " : "  ");
		return true;
	}

	if (t->matches++ == 0) {
		strncpy(t->first, name, sizeof(t->first) - 1);
		t->first[sizeof(t->first) - 1] = '\0';
		t->common = strlen(t->first);
		t->dir = dir;
	} else {
		unsigned int k = t->length;

		while (k < t->common && name[k] == t->first[k]) {
			k++;
		}
		t->common = k;
	}

	return true;
}

static void shell_complete(void)
{
	/* the word: from the last space to the end of the line */
	unsigned int word = shell->length;

	while (word > 0 && shell->buffer[word - 1] != ' ') {
		word--;
	}

	/* the part to complete: after the last '/' of the word */
	unsigned int part = shell->length;

	while (part > word && shell->buffer[part - 1] != '/') {
		part--;
	}

	shell->buffer[shell->length] = '\0';

	shell_tab_t tab;

	memset(&tab, 0, sizeof(tab));
	shell_tab = &tab;
	tab.typed = shell->buffer + part;
	tab.length = shell->length - part;

	/* the first word, without a path, is a command */
	bool command = (word == 0 && part == word);

	shell_names(shell->buffer + word, command, shell_candidate);

	if (tab.matches == 0) {
		return;
	}

	if (tab.matches == 1 || tab.common > tab.length) {
		/* add the shared part; after a whole name a space, or '/' for a directory */
		unsigned int add = tab.common - tab.length;
		const char *rest = tab.first + tab.length;

		if (shell->length + add + 1 >= SHELL_BUFFER_SIZE) {
			return;
		}

		memcpy(shell->buffer + shell->length, rest, add);
		shell->length += add;
		shell_write(rest, add);

		if (tab.matches == 1) {
			char end = tab.dir ? '/' : ' ';

			shell->buffer[shell->length++] = end;
			shell_write(&end, 1);
		}
		return;
	}

	/* nothing more in common: list the choices, then the line again */
	shell_print("\r\n");
	tab.listing = true;
	shell_names(shell->buffer + word, command, shell_candidate);
	shell_print("\r\n");
	shell_redraw(0);
}

/* -------------------------------------------------------------------------- */
/* Up / Down */

#if SHELL_HISTORY > 0
static void shell_history_add(void)
{
	if (shell->history == NULL || shell->length == 0 ||
	    strcmp(shell->history[0], shell->buffer) == 0) {
		return;
	}

	memmove(shell->history[1], shell->history[0], (SHELL_HISTORY - 1) * SHELL_BUFFER_SIZE);
	strcpy(shell->history[0], shell->buffer);
}

static void shell_history_show(int step)
{
	int entry = shell->recalled + step;

	if (shell->history == NULL || entry < 0 || entry > SHELL_HISTORY) {
		return;
	}

	if (entry > 0 && shell->history[entry - 1][0] == '\0') {
		return;
	}

	unsigned int shown = shell->length;

	shell->recalled = entry;

	if (entry == 0) {
		shell->length = 0; /* below the newest entry: an empty line */
	} else {
		strcpy(shell->buffer, shell->history[entry - 1]);
		shell->length = strlen(shell->buffer);
	}

	shell_redraw(shown);
}
#endif

/* -------------------------------------------------------------------------- */

static void shell_enter(void)
{
	shell_print("\r\n");
	shell->buffer[shell->length] = '\0';

#if SHELL_HISTORY > 0
	shell_history_add();
	shell->recalled = 0;
#endif

	unsigned int length = shell->length;

	shell->length = 0;
	shell->prompted = false;

	/* keys were dropped at the full line: none of it runs (a cut line could do anything) */
	if (shell->overlong) {
		shell->overlong = false;
		shell_print(SHELL_TOO_LONG);
		return;
	}

	/* an empty line: the new line and the prompt go out together */
	if (length > 0) {
		shell_flush(); /* the line ends before the command's output */
		shell_run(shell->buffer);
	}
}

/* one key typed on the terminal */
static void shell_key(char c)
{
	if (shell->escape == 1) {
		shell->escape = (c == '[') ? 2 : 0;
		return;
	}

	if (shell->escape == 2) {
		shell->escape = 0;
#if SHELL_HISTORY > 0
#ifndef SHELL_NO_PASSWORD
		if (shell_asking) {
			return;
		}
#endif
		if (c == 'A') {
			shell_history_show(1);
		} else if (c == 'B') {
			shell_history_show(-1);
		}
#endif
		return; /* other keys (Left, Right, ...) are ignored */
	}

	bool after_cr = shell->last_cr;

	shell->last_cr = (c == '\r');

#ifndef SHELL_NO_PASSWORD
	/* the password: no echo, no history, no Tab */
	if (shell_asking) {
		if (c == '\r' || (c == '\n' && !after_cr)) {
			shell_print("\r\n");
			shell->buffer[shell->length] = '\0';
			shell->length = 0;
			shell->prompted = false;
			shell_password_try(shell->buffer);
		} else if (c == KEY_BACKSPACE || c == KEY_DELETE) {
			shell->length -= (shell->length > 0) ? 1u : 0u;
		} else if (c == KEY_CTRL_U || c == KEY_CTRL_C) {
			shell->length = 0;
		} else if (c == KEY_ESC) {
			shell->escape = 1;
		} else if ((unsigned char)c >= ' ' && shell->length < SHELL_BUFFER_SIZE - 1) {
			shell->buffer[shell->length++] = c;
		}
		return;
	}
#endif

	switch (c) {
	case '\r':
		shell_enter();
		break;
	case '\n':
		if (!after_cr) {
			shell_enter(); /* a terminal that sends only '\n' */
		}
		break;
	case KEY_BACKSPACE:
	case KEY_DELETE:
		if (shell->length > 0) {
			shell->length--;
			shell_print("\b \b");
		}
		break;
	case KEY_CTRL_U: {
		unsigned int shown = shell->length;

		shell->length = 0;
		shell->overlong = false;
		shell_redraw(shown);
		break;
	}
	case KEY_CTRL_C:
		shell_print("^C\r\n");
		shell->take = NULL; /* also ends a shell_take() mode */
		shell->length = 0;
		shell->overlong = false;
		shell->prompted = false;
		break;
	case KEY_TAB:
		shell_complete();
		break;
	case KEY_ESC:
		shell->escape = 1;
		break;
	default:
		if ((unsigned char)c >= ' ' && shell->length < SHELL_BUFFER_SIZE - 1) {
			shell->buffer[shell->length++] = c;
			shell_write(&c, 1);
		} else if ((unsigned char)c >= ' ') {
			shell->overlong = true; /* not echoed; Enter refuses the line */
		}
		break;
	}
}

#else

void shell_node_names(const char *word, bool command, bool (*candidate)(const char *, bool))
{
}

void shell_names_set(shell_names_t names)
{
}

#endif /* SHELL_NO_TERMINAL */

/* runs the lines in the buffer; @p all: also what has no line end */
static void shell_lines(bool all)
{
	char *buf = shell->buffer;

	while (shell->length > 0 && !task_stopping()) {
		unsigned int n = 0;
		char *c = (shell->take != NULL) ? memchr(buf, 0x03, shell->length) : NULL;

		/* a link's Ctrl-C ends a shell_take() mode (what came before it goes too) */
		if (c != NULL) {
			n = (unsigned int)(c - buf) + 1u;
			shell->length -= n;
			memmove(buf, buf + n, shell->length);
			shell->take = NULL;
			shell_print("^C\n");
			shell->done = true;
			continue;
		}

		while (n < shell->length && buf[n] != '\n' && buf[n] != '\r') {
			n++;
		}

		/* no end yet: it may still come */
		if (n == shell->length && !all && shell->length < SHELL_BUFFER_SIZE) {
			return;
		}

		/*
		 * Longer than the buffer: never run in pieces (the rest would be a command of its own).
		 * It is dropped up to its end as it comes, then "line too long" and the prompt.
		 */
		if (n == SHELL_BUFFER_SIZE) {
			shell_cut_tail();
			return;
		}

		buf[n] = '\0';

		int in = vfs_stream(0);

		if (n > 0 && shell_locked()) {
#ifndef SHELL_NO_PASSWORD
			shell_password_try(buf);

			if (shell_refused) {
				shell_print("Password:\n");
				shell_flush();
				shell->length = 0; /* what came with it is dropped */
				return;
			}
#endif
		} else if (n > 0) {
			shell_run(buf);
		}

		shell->done = (n > 0); /* a command ran, or the password was taken: the prompt is due */

		n += (n < shell->length) ? 1u : 0u;
		shell->length -= n;
		memmove(buf, buf + n, shell->length);

		/* the input moved (`std`): what is left came from the old one, which is not ours now */
		if (vfs_stream(0) != in) {
			shell->length = 0;
			shell->done = false;
			return;
		}

		/* the command left a task running: the next lines wait for it */
		if (shell_waiting()) {
			return;
		}

		shell_done();
	}
}

/* one poll of the shell (inlined in shell_loop(): a call frame less under every command) */
static inline __attribute__((always_inline)) int shell_poll(void *args)
{
	if (args != NULL) {
		shell = args;
	}

	/* as a login: rc's `cd` is rc's own */
	if (!shell->started) {
		shell->started = true;
		chdir(VFS_HOME);
	}

	/* what a full way did not take last time (the prompt) */
	shell_flush();

	/*
	 * A command's task still writes: no prompt and no input until it ends,
	 * so its output comes before the prompt. Ctrl-C on a terminal stops it.
	 */
	if (shell_waiting()) {
#ifndef SHELL_NO_TERMINAL
		if (isatty(0)) {
			char keys[8];
			int size = shell_read(keys, sizeof(keys));

			for (int i = 0; i < size; i++) {
				if (keys[i] == 0x03 || shell_quit_key(keys[i])) {
					shell_wait_stop(keys[i] == 0x03);
					break;
				}
			}

			return 10;
		}
#endif
		shell_link_keys();
		return 10;
	}

	/* a link: the prompt of a line whose task has ended; then the lines left behind by the wait */
	if (!isatty(0)) {
		shell_done();
	}

	if (!isatty(0) && shell->length > 0) {
		shell_lines(false);

		if (shell_waiting()) {
			return 10;
		}
	}

#ifndef SHELL_NO_TERMINAL
	if (isatty(0)) {
		char keys[16];

		if (!shell->prompted) {
			shell_locked();
#if SHELL_HISTORY > 0
			if (shell->history == NULL) {
				/* only a terminal needs it; freed with the shell */
				shell->history = task_alloc(SHELL_HISTORY * SHELL_BUFFER_SIZE);

				if (shell->history != NULL) {
					memset(shell->history, 0, SHELL_HISTORY * SHELL_BUFFER_SIZE);
				}
			}
#endif
			shell_prompt();
		}

		int in = vfs_stream(0);
		int size = shell_read(keys, sizeof(keys));

		shell_locked();

		/* the keys after one that moved the input (`std`) were typed on the old one */
		for (int i = 0; i < size && !task_stopping() && vfs_stream(0) == in; i++) {
			shell_key(keys[i]);

			/* a command left a task running: the prompt comes when it ends */
			if (shell_waiting()) {
				break;
			}

#ifndef SHELL_NO_PASSWORD
			if (shell_refused) {
				break; /* the next prompt after the wait */
			}
#endif

			if (!shell->prompted && isatty(0) && !task_stopping()) {
				shell_prompt(); /* the command is done: the next line */
			}
		}

		shell_flush();

		return 10;
	}

#endif

	shell->prompted = false;

	int size = shell_read(shell->buffer + shell->length, SHELL_BUFFER_SIZE - shell->length);

	if (size > 0) {
		shell->length += shell_link_cut(shell->buffer + shell->length, (unsigned int)size);
		shell->idle = 0;
		shell_lines(false);
		shell_done();
	} else if (shell->overlong && ++shell->idle >= SHELL_LINE_WAIT) {
		/* a too long line with no end: the input stopped */
		shell->overlong = false;
		shell_print(SHELL_TOO_LONG);
		shell->done = true;
		shell_done();
	} else if (shell->length > 0 && ++shell->idle >= SHELL_LINE_WAIT) {
		shell_lines(true);
	}

	return 10;
}

/* the shell task: polls stdin every 10 ms */
int shell_loop(void *args, uint64_t system_time)
{
	int ms = shell_poll(args);

	if (shell->hangup) {
		shell->hangup = false;
#ifndef VFS_NO_REDIRECT
		/* the console's memory (a `shell` on a board with no console took it): free again */
		shell_console_idle = shell_console_idle || (shell == &shell_console);
#endif
		return -1; /* hung up: the task ends, its memory and streams go */
	}

#ifndef SHELL_NO_PASSWORD
	if (shell_refused) {
		shell_refused = false;
		ms = SHELL_PASSWORD_DELAY;
	}
#endif

	return ms;
}

#ifndef VFS_NO_REDIRECT
/* shell [-t] < in > out: a shell on these streams, until `kill shell` */
int shell_start(void *args, int argc, char *argv[])
{
	bool terminal = (argc == 2 && strcmp(argv[1], "-t") == 0);

	if (argc > 2 || (argc == 2 && !terminal) || task_streams()->in < 0) {
		printf("usage: shell [-t] < in > out\n");
		return -1;
	}

	/* typed into a shell, on that shell's own input (bare `shell` on netsh, or `< /dev/sh250` of
	   it): a second reader of one stream, resident after the session; refused */
	if (shell_typed != NULL) {
		int in = task_streams()->in;
		vfs_node_t *n = vfs_fd_node(in);

		if (in == shell_typed_in || (n != NULL && n == vfs_fd_node(shell_typed_in))) {
			printf("shell: this input has its shell (shell [-t] < OTHER > OTHER)\n");
			return -1;
		}
	}

	shell_t *s = &shell_console;

	/* nobody is on the console: this shell takes over the memory of that one */
	if (shell_console_idle && vfs_console() < 0) {
		shell_console_idle = false;
		task_stop_arg("shell", &shell_console); /* not another shell */
	} else {
		s = malloc(sizeof(shell_t));

		if (s == NULL) {
			printf("out of memory\n");
			return -1;
		}
	}

	memset(s, 0, sizeof(shell_t));

	task_t *t = task_create("shell", shell_loop, s);

	if (t == NULL) {
		if (s != &shell_console) {
			free(s);
		}

		printf("out of memory\n");
		return -1;
	}

	t->streams.terminal = terminal ? 1 : 0;

	return 0;
}
#endif

int shell_initialize(void)
{
#ifndef VFS_NO_REDIRECT
	shell_console_idle = true;
#endif

	task_create("shell", shell_loop, &shell_console);

	return 0;
}
