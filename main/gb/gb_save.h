// SPDX-License-Identifier: Apache-2.0
// 只保留原生卡带存档，不保存 CPU 快照。/ Persist cartridge RAM only, never CPU snapshots.
#pragma once

#include "read_pico_sd.h"
#include <stddef.h>

typedef struct {
    read_pico_sd_info_t card; ///< 启动时挂载的卡 / Card mounted at launch
    char id[65];              ///< 完整游戏摘要 / Full cartridge digest
    size_t size;              ///< 卡带实际存档容量 / Actual cartridge RAM size
    uint32_t serial;          ///< 已核对的写入序号 / Verified save number
    int slot;                 ///< 保留的最新副本 / Most recent valid slot
} gb_save_t;

typedef enum {
    GB_SAVE_ERROR = -1,
    GB_SAVE_EMPTY,
    GB_SAVE_OK,
    GB_SAVE_BACKUP,
} gb_save_result_t;

/// 只接受同一插拔、挂载代次。/ Reject reinserted or remounted cards.
bool gb_same_card(const read_pico_sd_info_t *card);
/// 无存档时保留内核初值，读取失败时禁止使用此缓冲。/ Keep initial RAM on EMPTY. Discard it on ERROR.
gb_save_result_t gb_save_load(gb_save_t *save, uint8_t *ram);
/// 交替写入两份，回读核对后才更新序号。/ Alternate slots and advance only after readback.
bool gb_save_write(gb_save_t *save, const uint8_t *ram);
