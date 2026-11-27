/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/**
 * @file alloc.h
 * @brief Fixed heap with per-task ownership.
 *
 * The kernel provides malloc() and free() itself, from one static buffer.
 * A block can have an owner (a task): when the task stops, the scheduler frees
 * all blocks it owns. malloc() gives a block no owner, as what a command makes
 * usually outlives it; a task owns the argument it was given and what it got
 * from task_alloc().
 *
 * The heap and the block table are the project's, defined once in its main.c by
 * LETS_STORAGE() (kernel/storage.h) with the kernel's other tables:
 * @code
 * LETS_STORAGE(0, 0, 0, 0, 0, 4096);    // in main.c: a 4 KiB heap, the other sizes LETS's
 * @endcode
 *
 * Allocation is first fit over at most alloc_blocks_max blocks; sizes are
 * rounded up to ALLOC_ALIGN (2 bytes on the MCU, where odd word addresses
 * trap; 8 in a host build).
 */

#ifndef ALLOC_H
#define ALLOC_H

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>

/**
 * Block alignment: 2 bytes on a 16-bit core (odd addresses trap); on a PC
 * (host build) 8, so blocks can hold pointers and 64-bit values.
 */
#if defined(__XC16__)
#define ALLOC_ALIGN 2u
#else
#define ALLOC_ALIGN 8u
#endif

/**
 * @brief The kernel's storage with LETS's sizes and a heap of @p SIZE bytes: the same as
 * LETS_STORAGE(0, 0, 0, 0, 0, SIZE) (kernel/storage.h). Use exactly once, in main.c.
 */
#define ALLOC_INIT_HEAP(SIZE) LETS_STORAGE(0, 0, 0, 0, 0, (SIZE))

extern uint8_t alloc_heap[];	       /**< The heap, from LETS_STORAGE(). */
extern const size_t alloc_heap_length; /**< Its size in bytes. */

#ifndef ALLOC_HEAP_DEFAULT
#define ALLOC_HEAP_DEFAULT 2048u /**< Heap bytes when LETS_STORAGE() is given 0. */
#endif
#ifndef MAX_BLOCK_COUNT
#define MAX_BLOCK_COUNT	 32u  /**< Default most blocks allocated at the same time (LETS_STORAGE()). */
#endif
#define ALLOC_OWNER_NONE (-1) /**< Owner of a block no task owns. */

/** One allocated block. */
typedef struct {
	int owner;     /**< Task index, or ALLOC_OWNER_NONE. */
	size_t offset; /**< Start, in bytes from the start of the heap. */
	size_t size;   /**< Size in bytes; 0 marks an unused entry. */
} block_t;

extern block_t alloc_blocks[];		   /**< The block table, from LETS_STORAGE(). */
extern const unsigned int alloc_blocks_max; /**< Its entries. */

/** @brief Returns the free bytes (the sum of all gaps). */
size_t alloc_free_size(void);

/** @brief Returns the heap size given to LETS_STORAGE(). */
size_t alloc_heap_size(void);

/** @brief Returns the bytes owned by task @p owner. */
size_t alloc_get_owner_size(int owner);

/**
 * @brief Frees every block owned by task @p owner.
 * @return The number of blocks freed.
 */
int alloc_free_owner(int owner);

/**
 * @brief Gives the block that starts at @p ptr to task @p newowner.
 * @return 0, or -1 when @p ptr is not the start of an allocated block.
 */
int alloc_change_owner(void *ptr, int newowner);

/** @brief The bytes in use, the blocks in use and the largest free gap (/proc/mem). */
void alloc_stats(size_t *in_use, unsigned int *blocks_used, size_t *largest_free);

/** @brief Prints a summary: used, free, block count, largest free gap. */
void alloc_info(void);

#include "storage.h" /* LETS_STORAGE(), which ALLOC_INIT_HEAP() is */

#endif /* ALLOC_H */
