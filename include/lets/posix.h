/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file posix.h
 * @brief The POSIX calls LETS gives a program, beyond the C library's.
 *
 * A program on LETS (a command, a script, an application) uses the C library and these, as on
 * Linux: open / read / write / close / lseek / system / malloc / free, and here the calls for
 * directories, the terminal and the rest. The kernel and the vfs implement them underneath
 * (vfs/posix.c, vfs/vfs.c, kernel/task.c); a program needs none of their headers.
 *
 * XC16's headers declare few of them (no <fcntl.h>, <sys/stat.h>, <dirent.h>), so this header
 * does. On a PC and on Cortex-M the system headers have them too, under the C library's names:
 * the build's prelude (port/host/prelude.h, port/cortex-m/prelude.h) renames the kernel's to
 * k_*, as it does open() and the others.
 */

#ifndef LETS_POSIX_H
#define LETS_POSIX_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>

#if defined(__XC16__)
#define __NEED_mode_t
#define __NEED_ino_t
#define __NEED_dev_t
#define __NEED_struct_timeval
#define __NEED_suseconds_t
#define __NEED_clockid_t
#include <bits/alltypes.h>
#else
#include <sys/types.h>
#endif

/*
 * A C library that has these types and calls already (newlib on Cortex-M, without the port's prelude
 * that renames the kernel's to k_*): its struct stat, stat(), fstat(), gettimeofday() and
 * settimeofday() are used, the rest is declared here. With the prelude (every LETS Cortex-M build)
 * and on XC16, LETS declares them all.
 */
#if defined(__NEWLIB__) && !defined(LETS_PRELUDE_RENAMED)
#define LETS_LIBC_HAS_STAT 1
#include <sys/stat.h>
#include <sys/time.h>
#endif

/* open() flags; XC16 has no <fcntl.h>, so the values of its <bits/fcntl.h> */
#ifndef O_WRONLY
#define O_RDONLY 0
#define O_WRONLY 01
#define O_RDWR	 02
#endif
#ifndef O_CREAT
#define O_CREAT	 0400
#define O_EXCL	 02000
#define O_TRUNC	 01000
#define O_APPEND 0010
#endif
#ifndef O_ACCMODE
#define O_ACCMODE 03
#endif

#ifndef VFS_PROC
#define VFS_PROC 1 /**< 1: the kernel's /proc is mounted (vfs/proc.c); 0 leaves it out. */
#endif

#ifndef VFS_POLL
#define VFS_POLL 1 /**< 1: poll() can wake a task when a handle gets ready (vfs.c, task.c). */
#endif

/** mount() flag of LETS: format a device that holds no file system (tfs; `mount -f`). */
#define MS_FORMAT 0x40000000ul

/** @brief Makes @p path the working directory of the running task. @return 0 or -1. */
int chdir(const char *path);

/** @brief The working directory's path in @p buffer (@p size bytes); @p buffer, or NULL. */
char *getcwd(char *buffer, size_t size);

/** @brief Creates a directory (the mode is not kept). @return 0 or -1. */
int mkdir(const char *path, mode_t mode);

/**
 * @brief Mounts @p source (a device, or what the type takes) with the file system type
 * @p type at @p target, as Linux's mount(2); @p target is created when missing. @p flags:
 * MS_FORMAT or 0; @p data is not used. @return 0 or -1.
 */
int mount(const char *source, const char *target, const char *type, unsigned long flags,
	  const void *data);

#ifndef RB_AUTOBOOT
#define RB_AUTOBOOT 0x01234567 /**< reboot()'s cmd, as Linux's <sys/reboot.h> (not used) */
#endif
/** @brief Writes back what is held, then resets the board (the port's reset; kernel/task.c). */
int reboot(int cmd) __attribute__((noreturn));

/** @brief Unmounts the file system at @p target (no file may be open on it). @return 0 or -1. */
int umount(const char *target);

/**
 * @brief Stops the task with ID @p pid (its slot: `top`'s ID, /proc/<ID>); @p sig 0 asks
 * whether it is there, any other stops it (kernel/task.c). pid 0 is a task, not a group.
 * @return 0 or -1.
 */
int kill(pid_t pid, int sig);

#ifndef SIGTERM
#define SIGKILL 9
#define SIGTERM 15
#endif

/* -------------------------------------------------------------------------- */
/* the clocks (kernel/clock.c) */

/* newlib (Cortex-M) has CLOCK_REALTIME (1) but CLOCK_MONOTONIC only with _POSIX_MONOTONIC_CLOCK:
   each is defined here when missing, MONOTONIC never equal to REALTIME (the kernel tells them apart) */
#ifndef CLOCK_REALTIME
#define CLOCK_REALTIME 0
#endif
#ifndef CLOCK_MONOTONIC
#if CLOCK_REALTIME == 1
#define CLOCK_MONOTONIC 4 /* newlib's value */
#else
#define CLOCK_MONOTONIC 1
#endif
#endif

/**
 * @brief CLOCK_MONOTONIC: the time since start-up (the clock the board gave task_initialize(),
 * us steps); CLOCK_REALTIME: UTC, since 1970 (since the reset until it is set). @return 0.
 */
int clock_gettime(clockid_t clock, struct timespec *t);
/** @brief Sets CLOCK_REALTIME (a step). @return 0, -1 for another clock. */
int clock_settime(clockid_t clock, const struct timespec *t);
#ifndef LETS_LIBC_HAS_STAT
/** @brief CLOCK_REALTIME in s and us; @p tz is not used. @return 0. */
int gettimeofday(struct timeval *tv, void *tz);
/** @brief Sets CLOCK_REALTIME (a step); @p tz is not used. @return 0. */
int settimeofday(const struct timeval *tv, const void *tz);
#endif
/**
 * @brief Slews CLOCK_REALTIME by @p delta (at most 500 us a second, it never runs back);
 * @p olddelta gets what was still to go in. Either may be NULL. A negative tv_sec where time_t
 * is unsigned (XC16): the 32 bits are taken as signed. @return 0.
 */
int adjtime(const struct timeval *delta, struct timeval *olddelta);

#ifndef ADJ_FREQUENCY
#define ADJ_FREQUENCY	      0x0002
#define ADJ_OFFSET_SINGLESHOT 0x8001
#define ADJ_OFFSET_SS_READ    0xa001
#define STA_UNSYNC	      0x0040
#define TIME_OK		      0
#endif

/** What adjtimex() takes and gives (Linux's struct timex: the fields LETS has). */
struct timex {
	unsigned int modes; /**< ADJ_OFFSET_SINGLESHOT (offset in), ADJ_FREQUENCY (freq in), or 0. */
	long offset;	    /**< In: a slew, us (as adjtime()). Out: the slew still to go in. */
	long freq;	    /**< The rate correction, ppm << 16 (65.536 a ppb). */
	int status;	    /**< Out: STA_UNSYNC while the time has not been set since the reset. */
};

/** @brief Linux's adjtimex(2), what LETS's clock has of it. @return TIME_OK. */
int adjtimex(struct timex *t);

/** @brief Passes on what stdout holds and makes every block device write back what it holds. */
void sync(void);

/** @brief Passes on what is held for @p fd: stdout's buffered line goes on. @return 0. */
int fsync(int fd);

/**
 * @brief 1 when @p fd (0, 1 or 2) is a terminal - a person typing (`std -t`, `shell -t`): a
 * line ends in "\r\n" there - else 0.
 */
int isatty(int fd);

/** @brief Removes a file, a RAM file or an empty directory (<stdio.h>'s). @return 0 or -1. */
int remove(const char *path);

/** @brief Renames or moves within one file system or within the node table (<stdio.h>'s). @return 0 or -1. */
int rename(const char *from, const char *to);

/* -------------------------------------------------------------------------- */
/* what a path is: stat() */

#ifndef S_IFMT
#define S_IFMT	0170000
#define S_IFDIR 0040000
#define S_IFCHR 0020000
#define S_IFBLK 0060000
#define S_IFREG 0100000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISCHR(m) (((m) & S_IFMT) == S_IFCHR)
#define S_ISBLK(m) (((m) & S_IFMT) == S_IFBLK)
#define S_ISREG(m) (((m) & S_IFMT) == S_IFREG)
#define S_IRUSR 0400
#define S_IWUSR 0200
#define S_IXUSR 0100
#endif

/**
 * What stat() tells: the type and what can be done (S_IRUSR / S_IWUSR / S_IXUSR from the node's
 * handlers; a file rw-, a directory rwx, a built-in command --x) and the size. A file of a file
 * system and a RAM file are S_IFREG (they end), a node a device: S_IFCHR, S_IFBLK for a block
 * device (vfs_blk_register()).
 */
#ifndef LETS_LIBC_HAS_STAT
struct stat {
	mode_t st_mode;
	off_t st_size;
	ino_t st_ino; /**< Which directory or node it is (two paths to one compare equal). */
	dev_t st_dev; /**< A file of a mounted file system: which one (not 0); 0 for a node. */
};

/** @brief What @p path is. @return 0, or -1 when there is nothing there. */
int stat(const char *path, struct stat *st);

/** @brief What the open handle @p fd is (0, 1, 2: the task's streams); no size. @return 0 or -1. */
int fstat(int fd, struct stat *st);
#endif

/** What statvfs() tells, in bytes (f_bsize 1). */
struct statvfs {
	unsigned long f_bsize;	/**< 1: the counts are bytes. */
	unsigned long f_frsize; /**< 1. */
	unsigned long f_blocks; /**< The file system's size. */
	unsigned long f_bfree;	/**< Free. */
	unsigned long f_bavail; /**< Free, for anyone (the same). */
};

/** @brief The size and the free bytes of the file system @p path is on. @return 0, or -1 (none, or it cannot tell). */
int statvfs(const char *path, struct statvfs *buf);

/* -------------------------------------------------------------------------- */
/* poll() */

#ifndef POLLIN
#define POLLIN	 0x001
#define POLLOUT	 0x004
#define POLLERR	 0x008
#define POLLHUP	 0x010
#define POLLNVAL 0x020
#endif

/** A handle and what poll() is to watch on it. */
struct pollfd {
	int fd;
	short events;  /**< POLLIN, POLLOUT. */
	short revents; /**< What is ready (POLLNVAL: no such handle). */
};

typedef unsigned int nfds_t;

/**
 * @brief Which of @p fds are ready now: POLLIN when there is something to read, POLLOUT when a
 * write is taken. A task does not wait in it - nothing blocks on LETS: with none ready and
 * @p timeout not 0, the running task is woken (as if its sleep were over) as soon as one gets
 * ready, so it returns its sleep from its function:
 * @code
 * struct pollfd p = {fd, POLLIN, 0};
 * if (poll(&p, 1, 1000) == 0) return 1000;   // until there is something, at most 1 s
 * @endcode
 * A node tells with its poll handler (vfs_handler_t); one without, and a file, is always ready.
 * @return How many are ready.
 */
int poll(struct pollfd *fds, nfds_t n, int timeout);

/** ioctl() request of LETS: give up a file opened for writing; the file keeps what it had. */
#define LETS_IOC_ABORT 0x4C01u

/*
 * Handles belong to tasks, as a process's files on Linux: what a task opens is closed when it ends
 * or is killed (also by kill, which gives it no call to close anything). What is opened with no
 * task running (start-up, the rc before the tasks run) belongs to nobody and stays open until
 * close(). A task's streams (stdin, stdout) are held by every task that inherits them and let go
 * when it ends; closing a handle others still hold only gives up the closer's own reference.
 * A handle meant for another task (a command opening a port and starting the task that uses it)
 * must be given to it, else it is closed with the task that opened it: LETS_IOC_GIVE.
 */

/* 0x4C02 was LETS_IOC_TASK (the opener's ownership, now every handle's): not reused */

/**
 * ioctl() request of LETS: `ioctl(fd, LETS_IOC_GIVE, pid)` gives @p fd to the task @p pid
 * (lets_spawn()'s or task_pid()'s ID, a running task): it is closed when that task ends or is
 * killed, no longer with the giver. pid -1: nobody, open until close() (a handle meant to outlive
 * every task, as the console of `std`). Only the owner gives a handle (or anyone, while it belongs
 * to nobody). Give it right after starting the task, in the same call: no task runs in between.
 */
#define LETS_IOC_GIVE 0x4C03u

/**
 * @brief Device control: @p request LETS_IOC_ABORT gives up @p fd without committing it (a
 * file opened with O_TRUNC keeps its old content; a node's close handler is not called);
 * LETS_IOC_GIVE (an int pid follows) gives @p fd to another task, or to nobody (-1).
 * @return 0, or -1 (another request, no such handle, not the owner, or no such task).
 */
int ioctl(int fd, unsigned long request, ...);

/* -------------------------------------------------------------------------- */
/* directories: opendir(), readdir(), closedir() */

#ifndef DT_UNKNOWN
#define DT_UNKNOWN 0
#define DT_CHR	   2
#define DT_DIR	   4
#define DT_BLK	   6
#define DT_REG	   8
#endif

#define LETS_NAME_MAX 16 /**< A name's bytes in a directory, with its 0. */

/** One entry of a directory, from readdir(). */
struct dirent {
	char d_name[LETS_NAME_MAX];
	unsigned char d_type; /**< DT_DIR, DT_REG, DT_CHR or DT_BLK. */
	/** LETS: a node made hidden (or a file named ".x"); `ls` shows it with -a, and always in /bin. */
	unsigned char d_hidden;
};

typedef struct lets_dir DIR;

/** @brief Opens directory @p path (a heap block, freed by closedir()); NULL when it is none. */
DIR *opendir(const char *path);
/** @brief The next entry, NULL after the last; valid until the next call. */
struct dirent *readdir(DIR *dir);
/** @brief Frees @p dir. @return 0. */
int closedir(DIR *dir);
/** @brief Where readdir() is, for seekdir(): a listing can be closed and opened again there. */
long telldir(DIR *dir);
/** @brief Goes back to where telldir() said. */
void seekdir(DIR *dir, long at);

#endif /* LETS_POSIX_H */
