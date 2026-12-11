/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

#ifndef SHELL_H
#define SHELL_H

#include <stdbool.h>
#include <stdint.h>

#include "../kernel/task.h"

/**
 * @brief Registers the built-in commands and starts the shell.
 *
 * The shell is a task that reads command lines from stdin and runs each with
 * system(). The commands (ls, cat, cd, kill, top, std, passwd, reboot, ...) are
 * the built-in ones of vfs/bin.c, in flash; vfs_bin_initialize() adds the prompt
 * with the working directory and Tab on paths.
 *
 * This shell is on the console, where `std` points. The command `shell` starts
 * more, each on its own streams: `shell -t < ttyS1 > ttyS1`.
 *
 * After `std <node>`, or for a `shell`, one read() is one command line, with no
 * echo: the mode for a program on the other end. After each command, also one
 * that wrote nothing, it sends the prompt (as a terminal shows it, "/tmp$ "), so
 * the program knows the command is done. After `std -t <node>`, or for a
 * `shell -t`, it is a terminal for a person (screen, PuTTY): a prompt, echo, Backspace, Ctrl-U, Ctrl-C,
 * Up / Down for the last SHELL_HISTORY lines (default 2, 128 bytes each, taken
 * from the heap when the terminal is first used; -DSHELL_HISTORY=0 for none)
 * and Tab to complete a name.
 *
 * -DSHELL_NO_TERMINAL leaves the terminal mode out, for a full flash: a program
 * or the node `sys` (sys.h) gives the commands.
 *
 * The board's startup is not the shell's: main() runs it after its inits,
 * e.g. system("/boot/rc") with argscript as the interpreter.
 *
 * @return 0.
 */
int shell_initialize(void);

/**
 * @brief Makes the shell a command was typed into wait for the task @p t.
 *
 * For a command that leaves its work to a task, such as `top`: until @p t ends
 * the shell shows no prompt and runs no input (Ctrl-C stops @p t, on a terminal
 * and on a link; a link's other bytes wait), so the task's output comes before the next prompt and the next
 * command. Outside a command typed into a shell (rc, argscript) it does nothing.
 */
void shell_wait(task_t *t);

/**
 * @brief shell_wait(), and the key @p key stops @p t too (`top -d`: `q`; a letter in either case).
 * Ctrl-C (0x03) stops a waited task on a terminal and on a link (a payload with 0x03 in it,
 * netsh); on a link the key counts alone on its line (`q`, `Q\n`), and so does any other whole
 * line (it runs after the task: the user wants the shell back). The shell ends a line after the
 * stopped task's output before its prompt. On a link a waited task also stops when the session
 * ends: a new party on the input (vfs_peer_new(): netsh's next sender or its idle end; its line is
 * then the password) or a line `logout`. Without a key (shell_wait()) the other bytes that come
 * while waiting are kept for the lines after the wait.
 */
void shell_wait_key(task_t *t, char key);

/**
 * @brief The `passwd` command: passwd WORD, in the startup script, locks every shell
 *        until WORD is given on its input; `passwd -` restores the built-in default (the
 *        password is never switched off: there is no run time way to an open shell). A WORD
 *        starting with '-' (`passwd -h`) or an empty one prints the usage and changes nothing.
 *
 * **A default is built in: SHELL_PASSWORD_DEFAULT, "123456".** It is known to everyone:
 * set your own with `passwd WORD` in the startup script (or build with
 * -DSHELL_PASSWORD_DEFAULT=\"...\"). Without a `passwd` line every shell asks for the
 * default. The default cannot be empty (an empty one does not build).
 *
 * A shell asks once per input stream (a tty: once after power-up), and again when its
 * input moves (`std`) or the input's driver signals a new peer (vfs_peer_new(), e.g. a
 * packet port whose packets now come from another address). A terminal shows
 * "Password: " and echoes nothing; a program link gets "Password:" back for each line
 * it sent while locked, and the prompt when the word is taken. A wrong word runs nothing, drops the rest of what was read and
 * makes the shell read nothing for SHELL_PASSWORD_DELAY ms (2000). Only a 32-bit hash
 * of the word is kept in RAM. -DSHELL_NO_PASSWORD leaves it out.
 *
 * It guards what a shell reads, nothing else: the word goes in clear over the link, and
 * whatever else runs commands or writes files is outside it (the node `sys` of vfs/sys.c runs
 * a line written to it; a service that can write /boot/rc or a script in /home runs it at the
 * next boot or call). Keep those off a link a stranger can reach. A new `passwd` does not log
 * out a shell that was given the old word.
 */
int shell_passwd(void *args, int argc, char *argv[]);

/**
 * @brief HMAC-SHA256(key = the shell's password, @p msg of @p n bytes) into @p mac (32 bytes):
 *        a program checks the same password by challenge and response without seeing it (ft's
 *        LOGIN). There is one password on a node, this one.
 *
 * Built with -DSHELL_PASSWORD_HMAC=1 (and lib/sha256.c in the project): the shell then keeps
 * the word also as a prepared HMAC key (64 B of RAM; the word itself is not kept).
 *
 * @param msg NULL: only tells whether there is a password.
 * @return 0 done (there is always a password: the default until `passwd WORD`); 1 the shell
 *         was built with -DSHELL_NO_PASSWORD (nothing to check: refuse); -1 the shell was built
 *         without SHELL_PASSWORD_HMAC (nothing can be checked: refuse).
 */
int shell_password_mac(const void *msg, unsigned int n, uint8_t *mac);

/**
 * @brief The `logout` command: locks the shell it is typed into again, as a new peer would;
 *        its next input line is a password (the rest of the line after `logout;` does not run).
 *
 * For a shell on a stream that more than one party reaches (a packet port, a shared link):
 * once given, the password holds for whoever writes next until the shell is locked again.
 * A program that serves such a stream calls vfs_peer_new() in its read handler when the
 * party changes; a party leaving types `logout`. A shell opened straight on a shared stream
 * without either stays open to the next party: that is the setup's choice, not the shell's.
 */
int shell_logout(void *args, int argc, char *argv[]);

/** @brief The `shell` command: shell [-t] < in > out, a shell on these streams. */
int shell_start(void *args, int argc, char *argv[]);

/**
 * @brief Replaces the prompt (default "> "), of a terminal and of a link.
 *
 * @p prompt prints it with write(2, ...); vfs_bin_initialize() installs one
 * that shows the working directory, as a Linux shell does ("/tmp$ ").
 * NULL: the default.
 */
void shell_prompt_set(void (*prompt)(void));

/**
 * @brief A mode of a command (`nn -i`): the lines typed at this shell go to @p take, whole (no
 *        ';', '&' or redirection), until it returns 0 or less, or Ctrl-C; its own @p prompt
 *        (a constant string) meanwhile.
 *
 * Only from a command typed at a shell (a terminal or a link: netsh, drn-sh), not from a script.
 * @p take runs as the typed line did: it may start a task and shell_wait() it. NULL: ends the mode.
 * @return 0, or -1 when not called from a typed line.
 */
int shell_take(int (*take)(char *line), const char *prompt);

/**
 * @brief Writes to the terminal with the shell's echo: a prompt uses it, so
 *        the prompt and the line go out together, in one write.
 */
void shell_write(const void *data, unsigned int length);

/**
 * @brief Lists the names Tab may complete a word with.
 * @param word      The word being completed, as typed (it may be a path).
 * @param command   true for the first word of the line (a command to run).
 * @param candidate Call it with each name (the last part of a path only) and
 *                  whether it is a directory; it returns true when the name
 *                  starts with what is typed.
 */
typedef void (*shell_names_t)(const char *word, bool command,
			      bool (*candidate)(const char *name, bool dir));

/**
 * @brief The default: every name in the node table (for a command, the ones
 *        that execute). Directories are not known here.
 */
void shell_node_names(const char *word, bool command, bool (*candidate)(const char *, bool));

/**
 * @brief Replaces the names Tab uses, e.g. with ones that follow the
 *        directories of vfs (vfs_bin_initialize() does it). NULL: the default.
 */
void shell_names_set(shell_names_t names);

/**
 * @brief Registers the file commands' prompt and Tab completion, and the node `date` (call after
 * shell_initialize()). The commands themselves are the table vfs_commands, in bin/bin.c. @return 0.
 */
int vfs_bin_initialize(void);

/**
 * @brief The `ed` command (bin/ed.c, optional): edits a file one line per command.
 *
 * @code
 * vfs_register_app("ed", vfs_ed);
 * @endcode
 * ed FILE lists it numbered; ed FILE Nc TEXT changes line N, Na adds after
 * it (0a: first), Ni inserts before it, Nd deletes it. FILE is a file of a
 * mounted file system (a new one may be a RAM file). The file is copied to
 * a new version of itself (O_TRUNC) 16 bytes at a time with the edit made on
 * the way, so a file larger than the free heap can be edited, and an edit
 * that fails (or a line number past the end) leaves the file as it was.
 */
int vfs_ed(void *args, int argc, char *argv[]);

#endif /* SHELL_H */
