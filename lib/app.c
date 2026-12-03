/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/* lets_spawn() (include/lets-app.h): a program's step as a task, its end function, its memory. */
#include "../include/lets-app.h"
#include "../kernel/task.h"
#include "../kernel/alloc.h"

#include <stdlib.h>

typedef struct {
	lets_step_t step;
	lets_end_t end; /* NULL: none, or called already */
	void *ctx;
} spawn_t;

/* the block is the task's (task_create()): the kernel frees it when the task ends */
static int run(void *arg, uint64_t system_time)
{
	spawn_t *s = arg;

	(void)system_time;
	return s->step(s->ctx);
}

/* the kernel (task_end_hook): task @p slot ended or was killed; its program's end, once */
static void lets_spawn_ended(int slot)
{
	task_t *t = &task_table[slot];

	if (t->entry != run || t->arg == NULL) {
		return;
	}

	spawn_t *s = t->arg;
	lets_end_t end = s->end;

	s->end = NULL;
	if (end != NULL) {
		end(s->ctx);
	}
}

int lets_spawn_end(const char *name, lets_step_t step, lets_end_t end, void *ctx)
{
	spawn_t *s = malloc(sizeof(*s));

	if (s == NULL) {
		return -1;
	}
	task_end_hook = lets_spawn_ended;
	s->step = step;
	s->end = end;
	s->ctx = ctx;

	task_t *t = task_create(name, run, s);

	if (t == NULL) {
		free(s);
		return -1;
	}

	int pid = task_pid(t);

	alloc_change_owner(ctx, pid); /* the task's memory: freed when it ends or is killed */
	return pid;
}

int lets_spawn(const char *name, lets_step_t step, void *ctx)
{
	return lets_spawn_end(name, step, NULL, ctx);
}

int lets_give(void *block, int pid)
{
	if (block == NULL || pid < 0 || pid >= (int)task_table_max || task_table[pid].state == TASK_UNUSED ||
	    task_table[pid].state == TASK_STOPPING) {
		return -1;
	}

	return alloc_change_owner(block, pid);
}
