/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file rc.h
 * @brief `rc FILE`: FILE's lines as startup lines, each through system() ('#' lines and empty
 * ones skipped; at most RC_LINE_MAX - 1 bytes a line: a longer one is not run, "rc: FILE line N too long"). For the
 * parts of a board's startup that live in another file system (`rc /cfg/NAME`) and for optional
 * files: a missing FILE prints "rc: no FILE" and returns -1, and the startup goes on.
 *
 * @code
 * vfs_register_app("rc", rc_command);      // /bin/rc
 * @endcode
 */

#ifndef LETS_OPT_RC_H
#define LETS_OPT_RC_H

#ifndef RC_LINE_MAX
#define RC_LINE_MAX 128 /**< A line with its 0: system()'s POSIX_SYSTEM_SIZE. */
#endif

/** @brief The command: @return the lines run, -1 no FILE (or a usage error). */
int rc_command(void *args, int argc, char *argv[]);

#endif /* LETS_OPT_RC_H */
