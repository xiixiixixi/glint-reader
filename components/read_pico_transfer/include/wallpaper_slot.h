// SPDX-License-Identifier: Apache-2.0
// 用规范的正整数作文件名，旧壁纸 1..3 仍可直接读取。
// Canonical positive decimal filenames keep legacy wallpapers 1..3 readable.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

enum { WALL_SLOT_MAX = 999999999, WALL_SLOT_DIGITS = 9 };

static inline bool wall_slot_parse(const char *text, int *slot) {
    if (!text || !slot || *text < '1' || *text > '9') return false;
    int value = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9' || value > WALL_SLOT_MAX / 10) return false;
        value = value * 10 + (*text - '0');
    }
    *slot = value;
    return true;
}

static inline bool wall_slot_filename(const char *name, int *slot) {
    const char *dot = strchr(name, '.');
    if (!dot || dot - name > WALL_SLOT_DIGITS || strcasecmp(dot, ".bin")) return false;
    char digits[WALL_SLOT_DIGITS + 1] = {0};
    memcpy(digits, name, dot - name);
    return wall_slot_parse(digits, slot);
}
