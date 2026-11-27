/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * LETS_STORAGE(): a project's own sizes in its main.c, with the library built with none of the
 * size flags. Each table takes exactly what main.c gave it; a 0 is LETS's default.
 */
#include "../kernel/task.h"
#include "../kernel/storage.h"
#include "../vfs/vfs.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

LETS_STORAGE(5, 30, 11, 0, 40, 3000); /* tasks, nodes, handles, dirs (default), blocks, heap */

static int failures;
#define CHECK(c)                                                                     \
	do {                                                                         \
		if (!(c)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); \
			failures++;                                                  \
		}                                                                    \
	} while (0)

static uint64_t clock_us(void)
{
	return 0;
}

static int idle(void *args, uint64_t now)
{
	(void)args;
	(void)now;
	return 0;
}

static int node_read(void *args, void *buffer, unsigned int length)
{
	(void)args;
	(void)buffer;
	(void)length;
	return 0;
}

static const vfs_handler_t node = {.read_handler = node_read};

int main(void)
{
	CHECK(task_table_max == 5 && vfs_nodes_max == 30 && vfs_fds_max == 11);
	CHECK(vfs_dirs_max == VFS_DIRS_MAX && alloc_blocks_max == 40 && alloc_heap_size() == 3000);
	CHECK(sizeof(task_table) / sizeof(task_table[0]) == 5);

	task_initialize(clock_us);
	vfs_initialize();

	/* tasks: the table is full after 5 */
	int tasks = 0;
	while (tasks < 10 && task_create("t", idle, NULL) != NULL)
		tasks++;
	CHECK(tasks == 5);

	/* nodes: whatever vfs_initialize() took, the rest up to 30 */
	int used = 0;
	for (unsigned int i = 0; i < vfs_nodes_max; i++)
		used += vfs_nodes[i].handlers != NULL;
	int nodes = 0;
	char name[8];
	do
		snprintf(name, sizeof(name), "n%d", nodes);
	while (nodes < 40 && vfs_node_new(name, false, NULL, &node) >= 0 && ++nodes);
	CHECK(used + nodes == 30);

	/* handles: 11 */
	int fds = 0;
	while (fds < 20 && open("/dev/n0", O_RDONLY, 0) >= 0)
		fds++;
	CHECK(fds == 11);

	/* heap blocks: 40, from a heap of 3000 B */
	int blocks = 0;
	while (blocks < 50 && malloc(4) != NULL)
		blocks++;
	CHECK(blocks == 40);
	CHECK(malloc(3000) == NULL);

	/* directories: the default count */
	int dirs = 0;
	do
		snprintf(name, sizeof(name), "/d%d", dirs);
	while (dirs < 20 && mkdir(name, 0) == 0 && ++dirs);
	CHECK(dirs > 0 && dirs <= (int)VFS_DIRS_MAX);
	int free_dirs = 0;
	for (unsigned int i = 0; i < vfs_dirs_max; i++)
		free_dirs += vfs_dirs[i].name[0] == '\0';
	CHECK(free_dirs == 0);

	printf("storage: %s\n", failures ? "FAILED" : "ok");
	return failures ? 1 : 0;
}
