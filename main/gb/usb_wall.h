// SPDX-License-Identifier: Apache-2.0
// 休眠壁纸只收固定大小的竖屏灰度图。/ Accept only fixed-size portrait lock images.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "read_pico_sd.h"

enum { USB_WALL_BYTES = 684 * 1216 / 2, USB_WALL_LEGACY_SLOTS = 3 };

bool usb_wall_inventory(int *count, int *next);

/// 位置从 1 开始。未完成替换的原图也算占用。/ One-based, including interrupted replacements.
bool usb_wall_occupied(int slot);

/// 写入前后均核对同一张卡，返回 GB_STORE_* 状态和从文件读回的摘要。
/// Verify the same card throughout. Return a GB_STORE_* status and the digest read from storage.
int usb_wall_install(const read_pico_sd_info_t *card, uint64_t free_bytes, int slot, bool overwrite, const char *expected,
                     char digest[65], char *buffer, size_t capacity, int (*receive)(void *, char *, size_t), void *ctx);
