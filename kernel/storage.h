/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file storage.h
 * @brief The kernel's tables and heap, sized by the project in its main.c.
 *
 * LETS has no size of its own built in: the task table, the heap and its block
 * table, the node table, the handles and the directories are defined by the
 * project, once, at file scope in main.c:
 * @code
 * #include "kernel/alloc.h"	// or kernel/storage.h
 *
 * LETS_STORAGE(20, 60, 28, 0, 256, 11776); // tasks, nodes, handles, dirs (0: LETS's), blocks, heap B
 * @endcode
 *
 * A size given as 0 is LETS's default (TASKS_MAX_COUNT 16, VFS_NODES_MAX 24,
 * VFS_FDS_MAX 8, VFS_DIRS_MAX 6 or 8 (+1 with /proc), MAX_BLOCK_COUNT 32,
 * ALLOC_HEAP_DEFAULT 2048 B). ALLOC_INIT_HEAP(SIZE) is LETS_STORAGE(0, 0, 0, 0, 0, SIZE):
 * a project that only sets its heap keeps calling it.
 *
 * The library code reaches the tables as extern arrays (task_table[], alloc_blocks[],
 * vfs_nodes[], vfs_fds[], vfs_dirs[], alloc_heap[]) and their sizes as constants
 * (task_table_max, ...), so one build of the library serves every size. The task
 * table keeps its attribute: with LETS_WDT it is in RAM a reset leaves as it was
 * (TASK_TABLE_NOINIT), which names a task that hung.
 *
 * A size out of range (a task index must fit an int8_t, a directory id 7 bits)
 * stops the build at the macro.
 */

#ifndef LETS_STORAGE_H
#define LETS_STORAGE_H

#include "task.h"
#include "alloc.h"
#include "../vfs/vfs.h"

/** @p N, or @p DEFAULT when @p N is 0. */
#define LETS_SIZE(N, DEFAULT) ((N) > 0 ? (N) : (DEFAULT))

/**
 * @brief Defines the kernel's tables and heap. Use exactly once, at file scope in main.c.
 * @param TASKS  Task table entries (0: TASKS_MAX_COUNT), up to 127.
 * @param NODES  Node table entries: devices, RAM files, project commands (0: VFS_NODES_MAX).
 * @param FDS    Handles open at the same time (0: VFS_FDS_MAX), up to 120.
 * @param DIRS   Directories and mount points besides /, /bin, /dev (0: VFS_DIRS_MAX), up to 120.
 * @param BLOCKS Heap blocks allocated at the same time (0: MAX_BLOCK_COUNT).
 * @param HEAP   Heap bytes (0: ALLOC_HEAP_DEFAULT).
 */
#define LETS_STORAGE(TASKS, NODES, FDS, DIRS, BLOCKS, HEAP)                                        \
	typedef char lets_storage_sizes_ok[(LETS_SIZE(TASKS, TASKS_MAX_COUNT) <= 127 &&             \
					    LETS_SIZE(FDS, VFS_FDS_MAX) <= 120 &&                   \
					    LETS_SIZE(DIRS, VFS_DIRS_MAX) <= 120) ? 1 : -1];        \
	TASK_TABLE_NOINIT task_t task_table[LETS_SIZE(TASKS, TASKS_MAX_COUNT)];                     \
	const unsigned int task_table_max = LETS_SIZE(TASKS, TASKS_MAX_COUNT);                      \
	vfs_node_t vfs_nodes[LETS_SIZE(NODES, VFS_NODES_MAX)];                                      \
	const unsigned int vfs_nodes_max = LETS_SIZE(NODES, VFS_NODES_MAX);                         \
	vfs_fd_t vfs_fds[LETS_SIZE(FDS, VFS_FDS_MAX)];                                              \
	const unsigned int vfs_fds_max = LETS_SIZE(FDS, VFS_FDS_MAX);                               \
	vfs_dir_t vfs_dirs[LETS_SIZE(DIRS, VFS_DIRS_MAX)];                                          \
	const unsigned int vfs_dirs_max = LETS_SIZE(DIRS, VFS_DIRS_MAX);                            \
	block_t alloc_blocks[LETS_SIZE(BLOCKS, MAX_BLOCK_COUNT)];                                   \
	const unsigned int alloc_blocks_max = LETS_SIZE(BLOCKS, MAX_BLOCK_COUNT);                   \
	uint8_t alloc_heap[LETS_SIZE(HEAP, ALLOC_HEAP_DEFAULT)] __attribute__((aligned(ALLOC_ALIGN))); \
	const size_t alloc_heap_length = LETS_SIZE(HEAP, ALLOC_HEAP_DEFAULT)

#endif /* LETS_STORAGE_H */
