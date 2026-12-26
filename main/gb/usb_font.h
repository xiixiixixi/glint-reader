/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 数据线字体导入。/ Wired font import.
 * 冻结：只新增，不切换、不覆盖、不删除已有字体。
 * Frozen: append only. Never activate, replace or remove an existing font.
 */
#pragma once

#include "gb_store.h"

/// 使用有线协议的摘要、长度和名称字段，成功时返回读回摘要。
/// Use the wired digest, size and stem. Return the read-back digest only on success.
int usb_font_install(const read_pico_sd_info_t *card, const gb_store_item_t *item,
                     uint64_t free_bytes, char digest[65], char *buffer, size_t capacity,
                     int (*receive)(void *, char *, size_t), void *ctx);
