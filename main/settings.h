/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 保存字体和阅读设置。/ Persist font and reading preferences.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

void app_settings_init(void);
/// 旧版 0..9 保持原义，从 10 起对应卡上第 4 张及以后的文件。
/// Preserve existing IDs 0..9. IDs 10 and above address SD files starting at 4.bin.
enum { APP_WALLPAPER_DEFAULT = 2, APP_WALLPAPER_CLASSIC = 3, APP_WALLPAPER_CARD = 4, APP_WALLPAPER_COUNT = 10 };
typedef enum {
    WALL_FIXED, WALL_CYCLE, WALL_RANDOM, WALL_MODE_COUNT,
} app_wallpaper_mode_t;
static inline bool app_wallpaper_is_card(int index) {
    return (index >= APP_WALLPAPER_CARD && index < APP_WALLPAPER_CARD + 3) || index >= APP_WALLPAPER_COUNT;
}
static inline int app_wallpaper_from_slot(int slot) {
    return slot <= 3 ? APP_WALLPAPER_CARD + slot - 1 : APP_WALLPAPER_COUNT + slot - 4;
}
static inline int app_wallpaper_slot(int index) {
    return index < APP_WALLPAPER_COUNT ? index - APP_WALLPAPER_CARD + 1 : index - APP_WALLPAPER_COUNT + 4;
}
int app_settings_wallpaper(void);
app_wallpaper_mode_t app_settings_wallpaper_mode(void);
/// 只在写入成功后切换。/ Only change the active selection after a successful commit.
bool app_settings_set_wallpaper(int index, app_wallpaper_mode_t mode);
/// 空值为初始默认；builtin 为明确选用内置；其他为卡上字体路径。
/// Empty means automatic, builtin is an explicit choice, otherwise a card font path.
const char* app_settings_font_path(void);
bool app_settings_set_font_path(const char* path);
/// 阅读默认字号，36..72、步长 4，默认 48。/ Default reading size, 36..72 in steps of 4, initially 48.
uint8_t app_settings_book_px(void);
/// 无效字号恢复 48。/ Invalid sizes fall back to 48.
void app_settings_set_book_px(uint8_t px);
typedef enum {
    APP_BOOK_FONT_STANDARD = 0,
    APP_BOOK_FONT_LIGHT,
    APP_BOOK_FONT_BOLD,
    APP_BOOK_FONT_STYLE_COUNT,
} app_book_font_style_t;
app_book_font_style_t app_settings_book_font_style(void);
/// 保存正文样式，不改变每本书的字号。/ Save the body style without changing per-book text sizes.
bool app_settings_set_book_font_style(app_book_font_style_t style);
int app_book_font_weight(app_book_font_style_t style);
/// 实验性晃动翻页，默认关闭。/ Experimental shake page turn, off by default.
bool app_settings_book_shake(void);
/// 保存实验性晃动翻页开关。/ Persist the experimental shake page-turn switch.
void app_settings_set_book_shake(bool on);
