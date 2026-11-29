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
/// 空路径表示固件内建字体；非空为 SD 上的 TTF。/ Empty path is the built-in font; non-empty is a TTF on the SD card.
const char* app_settings_font_path(void);
void app_settings_set_font_path(const char* path);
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
