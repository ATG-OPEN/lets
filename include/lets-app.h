/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file lets-app.h
 * @brief The one LETS piece of a program: running its step as a task.
 *
 * A program on LETS is a POSIX program (standard headers only: <fcntl.h>, <unistd.h>, <poll.h>,
 * <time.h>, ... from lets/include) whose command is `int NAME_main(int argc, char *argv[])`. LETS
 * tasks are cooperative, so a program that runs on does not loop in main(): main() opens its files
 * and hands a step to lets_spawn(); the step does what can be done now and returns the ms to sleep
 * (poll() wakes it sooner), or -1 when it ends:
 * @code
 * static int step(void *ctx)
 * {
 *     struct pollfd p = {fd, POLLIN, 0};
 *     ...
 *     return poll(&p, 1, 1000) ? 0 : 1000;
 * }
 * int echo_main(int argc, char *argv[])
 * {
 *     int fd = open("/dev/ttyS1", O_RDWR), pid;
 *     ...
 *     pid = lets_spawn("echo", step, ctx);
 *     if (pid < 0) { close(fd); return -1; }
 *     ioctl(fd, LETS_IOC_GIVE, pid);   // <sys/ioctl.h>: fd is the task's now
 *     return 0;
 * }
 * @endcode
 * Every handle belongs to the task that opened it and is closed when that task ends or is killed
 * (main() runs in the task of whoever typed the command: a shell session, or nobody at start-up).
 * A handle main() opens for the step is given to the step's task with LETS_IOC_GIVE right after
 * lets_spawn(), so that `kill NAME` closes it (a DRN port is free again for a new start) and the
 * end of the shell that started it does not.
 * The board makes NAME_main a command with LETS_COMMAND() (vfs.h is the board's, not the program's).
 */
#ifndef LETS_APP_H
#define LETS_APP_H

/** A program's step: the ms until it must run again, 0 at once, -1 it ends. */
typedef int (*lets_step_t)(void *ctx);

/**
 * A program's end function: called once when its task ends (the step returned -1) or is killed,
 * as that task, before the kernel frees the task's memory (ctx with it) and closes its files.
 * It clears the program's static state (so the program can be started again), frees what the task
 * does not own and undoes what it made outside itself. It must not free @p ctx.
 */
typedef void (*lets_end_t)(void *ctx);

/**
 * @brief Runs @p step(@p ctx) as the task @p name (`top`, `kill NAME`). @p ctx, a malloc() block
 * (or NULL, or static), is the task's from now on: freed by the kernel when the task ends or is
 * killed (the step must not free it). @return The task's ID (>= 0, for LETS_IOC_GIVE and
 * lets_give()), -1 when no task slot is free (ctx is still the caller's).
 */
int lets_spawn(const char *name, lets_step_t step, void *ctx);

/** @brief lets_spawn() with an end function @p end (NULL: none). @return As lets_spawn(). */
int lets_spawn_end(const char *name, lets_step_t step, lets_end_t end, void *ctx);

/**
 * @brief The malloc() block @p block belongs to the task @p pid (a running task): freed when it
 * ends or is killed. For more of a task's memory than its ctx (allocated by main() or by later
 * commands). Memory a step allocates itself is not the task's unless given so (or freed by the
 * end function). @return 0, or -1 (not a heap block, no such task).
 */
int lets_give(void *block, int pid);

/**
 * Board code: a command for the program's `int FN(int argc, char *argv[])`, as vfs_register_app()
 * takes it: `vfs_register_app("/opt/echo", LETS_COMMAND_OF(echo_main));` after `LETS_COMMAND(echo_main)`.
 */
#define LETS_COMMAND(fn)                                                        \
	int fn(int argc, char *argv[]);                                         \
	static int fn##_command(void *args, int argc, char *argv[])             \
	{                                                                       \
		(void)args;                                                     \
		return fn(argc, argv);                                          \
	}
#define LETS_COMMAND_OF(fn) fn##_command

#endif
