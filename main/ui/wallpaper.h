/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 休眠图选择及读取。/ Lock-screen image sources.
 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "ui_kit.h"

enum { WALLPAPER_BYTES = UI_LOCK_WIDTH * UI_LOCK_HEIGHT / 2 };
#ifndef WALLPAPER_DIR
#define WALLPAPER_DIR "/sdcard/wallpapers"
#endif
enum { WALL_PRESETS = 7, WALL_PATH_BYTES = sizeof(WALLPAPER_DIR) + 20 };
/// 仅缓存排序后的自定义编号，不持有文件句柄。/ Sorted custom IDs only, no open handles.
typedef struct {
    int* custom;
    int count;
    uint32_t mount;
    uint32_t presence;
} wallpaper_catalog_t;
/// 传入零初始化的目录或已扫过的目录。/ Supply a zero-initialized or previously scanned catalog.
bool wallpaper_catalog_scan(wallpaper_catalog_t* catalog);
void wallpaper_catalog_clear(wallpaper_catalog_t* catalog);
bool wallpaper_catalog_current(const wallpaper_catalog_t* catalog);
/// 通知打开的壁纸页重读目录，数据线传输与本页共用主循环。/ Notify the open picker of a USB write in the same UI loop.
void wallpaper_catalog_changed(void);
/// 浏览顺序为预设在前、自定义按编号升序。/ Presets first, followed by numeric custom IDs.
int wallpaper_at(const wallpaper_catalog_t* catalog, int position);
int wallpaper_find(const wallpaper_catalog_t* catalog, int index);
bool wallpaper_card_path(int index, char path[WALL_PATH_BYTES]);

/// 读取整张未旋转的四位灰度图，目标需容纳 WALLPAPER_BYTES 字节。
/// Load a portrait 4-bit image into a WALLPAPER_BYTES buffer.
bool wallpaper_read(int index, uint8_t* pixels);
/// 保存前核对卡上文件与预览仍然相同。/ Verify the card image still matches the preview.
bool wallpaper_matches_card(int index, const uint8_t* pixels);
/// 休眠时只占一条带的暂存空间，读不到时整屏显示内置的「翻书」。
/// Sleep uses a single scratch strip and falls back to the built-in reading cat.
void wallpaper_draw_lock(uint8_t* fb);
