/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 大块缓冲的分配钩子，见 wr_mem.h。
 * Allocation hooks for the larger buffers; see wr_mem.h.
 */

#include "wr_mem.h"

#include <stdlib.h>

static wr_malloc_fn s_malloc = malloc;
static wr_realloc_fn s_realloc = realloc;

void* wr_malloc(size_t size) {
    return s_malloc(size);
}

void* wr_realloc(void* ptr, size_t size) {
    return s_realloc(ptr, size);
}

void wr_mem_set_hooks(wr_malloc_fn malloc_fn, wr_realloc_fn realloc_fn) {
    s_malloc = malloc_fn ? malloc_fn : malloc;
    s_realloc = realloc_fn ? realloc_fn : realloc;
}
