// SPDX-License-Identifier: Apache-2.0
// 只列出可以管理的卡上字体，不包括预置字库。/ List only user-managed fonts on the card.
#pragma once

#define TTF_FONT_MAX 24
#define TTF_FONT_NAME_MAX 121
#define TTF_FONT_PATH_MAX 160

typedef struct {
    char name[TTF_FONT_NAME_MAX];
    char path[TTF_FONT_PATH_MAX];
} ttf_font_item_t;

/// 重新枚举卡上字体；后续指针只在下次扫描前有效。/ Item pointers expire on the next scan.
/// 读取异常时清空结果并返回 -1。/ Discard partial results and return -1 on a read error.
int ttf_font_scan(void);
int ttf_font_count(void);
const ttf_font_item_t* ttf_font_item(int index);
