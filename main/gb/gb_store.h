// SPDX-License-Identifier: Apache-2.0
// 以完整 SHA-256 标识卡带，存档由游戏页面独立管理。
// Identify cartridges by their full SHA-256. Save files belong to the game page.
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#include "read_pico_sd.h"

#define GB_STORE_MAX 100
#ifndef GB_STORE_DIR
#define GB_STORE_DIR "/sdcard/gb"
#endif

typedef struct {
    char id[65];
    char name[61];
    size_t size;
} gb_store_item_t;

// 成功返回数量或实际读取的字节数。/ Return count or verified byte length, negative on error.
int gb_store_list(gb_store_item_t *items, size_t capacity);
int gb_store_load(const gb_store_item_t *item, uint8_t *dst, size_t capacity);

// 写入调用方须持有传书操作锁。/ Mutations require transfer admission.
enum {
    GB_STORE_CARD = -1, GB_STORE_INVALID = -2, GB_STORE_IO = -3,
    GB_STORE_FULL = -4, GB_STORE_TIMEOUT = -5, GB_STORE_VERIFY = -6,
    GB_STORE_UNSUPPORTED = -7, GB_STORE_MISSING = -8, GB_STORE_CONFLICT = -9,
};
int gb_store_install(const gb_store_item_t *item, uint64_t available, char *buf, size_t capacity,
                     int (*receive)(void *, char *, size_t), void *ctx, void (*progress)(size_t));
int gb_store_remove(const char *id);

// 游戏列表页绑定原挂载及完整条目，避免误改、误删另一张卡或已被替换的文件。
// On-device management binds the original mount and the exact item shown.
int gb_store_rename(const read_pico_sd_info_t *card, const gb_store_item_t *item, const char *name);
int gb_store_remove_selected(const read_pico_sd_info_t *card, const gb_store_item_t *item);
