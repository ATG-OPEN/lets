/* SPDX-License-Identifier: Apache-2.0 */
/* Copyright (c) 2026 ATG */

/*
 * Heap: a table of blocks over the static buffer, both from LETS_STORAGE() (or ALLOC_INIT_HEAP()).
 * malloc() and free() replace the C library's; XC16 links them from the
 * sections named below.
 */

#include "alloc.h"

#include <errno.h>

#include <stdio.h>
#include <stdbool.h>

/* the block table, alloc_blocks[] and alloc_blocks_max, is the project's: LETS_STORAGE() in its main.c */

/* -------------------------------------------------------------------------- */

/* index of the allocated block that starts at ptr, -1 if there is none */
static int alloc_find(void *ptr)
{
	if (ptr == NULL || (uint8_t *)ptr < alloc_heap) {
		return -1;
	}

	size_t offset = (uint8_t *)ptr - alloc_heap;

	if (offset >= alloc_heap_length) {
		return -1;
	}

	for (int i = 0; i < (int)alloc_blocks_max; i++) {
		if (alloc_blocks[i].size > 0 && alloc_blocks[i].offset == offset) {
			return i;
		}
	}

	return -1;
}

static void alloc_release(int i)
{
	alloc_blocks[i].size = 0;
	alloc_blocks[i].owner = ALLOC_OWNER_NONE;
	alloc_blocks[i].offset = 0;
}

/* ----------------------- C library replacements --------------------------- */

void *__attribute__((__section__(".libc.malloc"))) malloc(size_t size)
{
	errno = ENOMEM; /* set before, as POSIX allows */

	if (size == 0 || size > alloc_heap_length) {
		return NULL;
	}

	/* 2-byte alignment on 16-bit cores (odd addresses trap), 8 on a PC (ALLOC_ALIGN) */
	size = (size + ALLOC_ALIGN - 1u) & ~(size_t)(ALLOC_ALIGN - 1u);

	/* a free entry in the block table */
	int slot = -1;

	for (int i = 0; i < (int)alloc_blocks_max; i++) {
		if (alloc_blocks[i].size == 0) {
			slot = i;
			break;
		}
	}

	if (slot < 0) {
		return NULL;
	}

	/*
	 * First fit: try the lowest offset; when it overlaps a block, jump to
	 * the end of that block and try again.
	 */
	size_t offset = 0;

	while (offset + size <= alloc_heap_length) {
		bool conflict = false;

		for (int i = 0; i < (int)alloc_blocks_max; i++) {
			if (alloc_blocks[i].size == 0) {
				continue;
			}

			if (offset < alloc_blocks[i].offset + alloc_blocks[i].size &&
			    alloc_blocks[i].offset < offset + size) {
				offset = alloc_blocks[i].offset + alloc_blocks[i].size;
				conflict = true;
				break;
			}
		}

		if (conflict == false) {
			alloc_blocks[slot].owner = ALLOC_OWNER_NONE;
			alloc_blocks[slot].offset = offset;
			alloc_blocks[slot].size = size;

			return (void *)&alloc_heap[offset];
		}
	}

	return NULL;
}

void __attribute__((__section__(".libc.free"))) free(void *ptr)
{
	int i = alloc_find(ptr);

	if (i < 0) {
		return;
	}

	alloc_release(i);
}

/* -------------------------------------------------------------------------- */

size_t alloc_free_size(void)
{
	size_t used = 0;

	for (int i = 0; i < (int)alloc_blocks_max; i++) {
		used += alloc_blocks[i].size;
	}

	return alloc_heap_length - used;
}

size_t alloc_heap_size(void)
{
	return alloc_heap_length;
}

size_t alloc_get_owner_size(int owner)
{
	size_t total = 0;

	for (int i = 0; i < (int)alloc_blocks_max; i++) {
		if (alloc_blocks[i].size > 0 && alloc_blocks[i].owner == owner) {
			total += alloc_blocks[i].size;
		}
	}

	return total;
}

int alloc_free_owner(int owner)
{
	if (owner == ALLOC_OWNER_NONE) {
		return 0;
	}

	int count = 0;

	for (int i = 0; i < (int)alloc_blocks_max; i++) {
		if (alloc_blocks[i].size > 0 && alloc_blocks[i].owner == owner) {
			alloc_release(i);
			count++;
		}
	}

	return count;
}

int alloc_change_owner(void *ptr, int newowner)
{
	int i = alloc_find(ptr);

	if (i < 0) {
		return -1;
	}

	alloc_blocks[i].owner = newowner;

	return 0;
}

/* -------------------------------------------------------------------------- */

void alloc_stats(size_t *in_use, unsigned int *blocks_used, size_t *largest_free)
{
	size_t used = 0;
	unsigned count = 0;

	for (int i = 0; i < (int)alloc_blocks_max; i++) {
		if (alloc_blocks[i].size > 0) {
			used += alloc_blocks[i].size;
			count++;
		}
	}

	/*
	 * Largest free gap: visit the blocks in order of their offset (each
	 * time the next one at or after `offset`) and measure the gaps.
	 */
	size_t largest = 0;
	size_t offset = 0;

	while (offset < alloc_heap_length) {
		int next = -1;

		for (int i = 0; i < (int)alloc_blocks_max; i++) {
			if (alloc_blocks[i].size == 0 || alloc_blocks[i].offset < offset) {
				continue;
			}

			if (next < 0 || alloc_blocks[i].offset < alloc_blocks[next].offset) {
				next = i;
			}
		}

		size_t end = (next < 0) ? alloc_heap_length : alloc_blocks[next].offset;

		if (end - offset > largest) {
			largest = end - offset;
		}

		if (next < 0) {
			break;
		}

		offset = alloc_blocks[next].offset + alloc_blocks[next].size;
	}

	*in_use = used;
	*blocks_used = count;
	*largest_free = largest;
}

void alloc_info(void)
{
	size_t used, largest;
	unsigned int count;

	alloc_stats(&used, &count, &largest);
	printf("heap %u B used %u B free %u B\n", (unsigned)alloc_heap_length, (unsigned)used,
	       (unsigned)(alloc_heap_length - used));
	printf("blocks %u/%u largest free %u B\n", count, alloc_blocks_max,
	       (unsigned)largest);
}
