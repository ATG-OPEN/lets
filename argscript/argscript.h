/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

#ifndef ARGSCRIPT_H
#define ARGSCRIPT_H

/**
 * @file argscript.h
 * @brief ArgScript: a tiny line-based script language for the kernel (docs/argscript.md).
 *
 * Every line that is not a keyword is passed to system(), so a plain list of
 * shell commands is already a valid script. Each script runs as its own task
 * and never blocks: it runs lines for about 4 ms per call, and `wait` / `recv`
 * sleep through the task's return value while the other tasks keep running.
 *
 * @code{.unparsed}
 *   # comment                 also after a blank: set x 5   # five
 *   :name                     label
 *   set x 5                   x = "5"
 *   set x $a * 2              math, three words: + - * / % & |
 *   set s any text            text otherwise
 *   if A == B ... else if C ... else ... end    == != < > <= >=, A in 0..9, and, or
 *   case $t / of 1 2 / of 3 / else / end
 *   while COND ... end        repeat N ... end        break
 *   goto name                 wait ms                 exit
 *   run TASK name             new script task from :name, with a copy of the variables
 *   read x node / write node text / get x node / put node value
 *   recv port [ms] / take x u8 / pack u8:1 / send port 0x80 str8:hi
 *   recv node [ms [n]]        any other node (a tty, /dev/spi1): n bytes, or what came in ms
 *   send /dev/ttyS3 0xFF $a 0 0x20 0 0 sum8:1    sum8 / xor8 [:from], msg [:from] (pack only)
 *   $x $0..$9 $# $?           a variable, the arguments, their count, the last result
 *   anything else             command line for system(), $? = its result
 * @endcode
 *
 * The sizes below are LETS's defaults; a project changes one by defining it before this header
 * is included. ARGSCRIPT_VARS=0 builds the variables out.
 */

#ifndef ARGSCRIPT_VARS
#define ARGSCRIPT_VARS 8 /**< Most variables per script (on the heap, 32 B each, once they exist). */
#endif

#ifndef ARGSCRIPT_NAME_SIZE
#define ARGSCRIPT_NAME_SIZE 8 /**< Variable name length, with the 0. */
#endif

#ifndef ARGSCRIPT_TEXT_SIZE
#define ARGSCRIPT_TEXT_SIZE 24 /**< Variable text length, with the 0. */
#endif

#ifndef ARGSCRIPT_DEPTH
#define ARGSCRIPT_DEPTH 6 /**< Deepest nesting of if / case / while / repeat. */
#endif

#ifndef ARGSCRIPT_LINE_SIZE
#define ARGSCRIPT_LINE_SIZE 96 /**< Longest line after $ expansion. */
#endif

/**
 * @brief Starts a script as a new task.
 * @param name   Task name, and $0.
 * @param source Script text. It is not copied, so it must stay valid while
 *               the script runs (a string constant in flash is ideal).
 * @return 0, or -1 when the heap or the task table is full.
 * Not built with ARGSCRIPT_NO_TEXT (a board that runs only script files).
 */
int argscript_start(const char *name, const char *source);

/**
 * @brief Starts the script in the file @p path as the task @p name, with $0 = @p name and
 * $1..$9 = @p argv[0..argc-1] (a command made of a script file: argcmd).
 *
 * The file (anything lseek() can size: a file of a mounted file system, a RAM file; under
 * 64 KB) is not copied: only its path and the arguments are kept, and each line is read from the
 * file when it runs. A running script must be restarted after its file is edited.
 * Prints why when it fails ("open failed", "not a file", "bad argument", "out of memory").
 *
 * @return 0, or -1 on error.
 */
int argscript_run(const char *name, const char *path, int argc, char *const argv[]);

/**
 * @brief The `as FILE [ARGS...]` command: runs the script in FILE as a task named after the
 * file, with ARGS as $1..$9.
 *
 * Also the interpreter of vfs (vfs_interpreter_set()): it calls with {"exec", path, name}.
 * @return 0, or -1 on error.
 */
int argscript_execute(void *args, int argc, char *argv[]);

#endif /* ARGSCRIPT_H */
