/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 大块缓冲的分配钩子：纯逻辑代码不认识平台，默认用标准库；平台可以换成别的堆
 *（设备上换到 PSRAM，内部 RAM 要留给 Wi-Fi、TLS 这类只能用它的东西）。释放一律用 free()。
 *
 * Allocation hooks for the larger buffers: pure logic knows no platform and uses the C library by
 * default; a platform may swap in another heap (the device uses PSRAM, keeping internal RAM for
 * what can only live there: Wi-Fi, TLS). Freeing is always free().
 */

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void* (*wr_malloc_fn)(size_t size);
typedef void* (*wr_realloc_fn)(void* ptr, size_t size);

void* wr_malloc(size_t size);
void* wr_realloc(void* ptr, size_t size);

/// 换掉分配函数；传 NULL 表示恢复标准库。/ Swap the allocators; NULL restores the C library.
void wr_mem_set_hooks(wr_malloc_fn malloc_fn, wr_realloc_fn realloc_fn);

#ifdef __cplusplus
}
#endif
