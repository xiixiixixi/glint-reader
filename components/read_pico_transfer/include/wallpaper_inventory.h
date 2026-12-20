// SPDX-License-Identifier: Apache-2.0
// 传书和数据线使用相同的文件编号。/ Both transports share a single numbering scheme.
#pragma once
#include "wallpaper_slot.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <sys/stat.h>

enum { WALL_IMAGE_BYTES = 684 * 1216 / 2 };

// 只统计完整图片，损坏文件及断电后留下的备份也保留编号。无需把清单载入内存。
// Count complete images only. Reserve damaged files and backup IDs without buffering a listing.
static inline bool wall_inventory(const char *root, int *count, int *next) {
    *count = 0;
    *next = 1;
    DIR *dir = opendir(root);
    if (!dir) return errno == ENOENT;
    bool ok = true;
    int highest = 0;
    while (true) {
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) { ok = errno == 0; break; }
        const char *name = entry->d_name;
        int slot;
        if (!wall_slot_filename(name, &slot)) {
            const char *dot = strchr(name, '.');
            if (!dot || dot - name > WALL_SLOT_DIGITS || strcasecmp(dot, ".bin.rename-backup")) continue;
            char digits[WALL_SLOT_DIGITS + 1] = {0};
            memcpy(digits, name, dot - name);
            if (!wall_slot_parse(digits, &slot)) continue;
        } else {
            char path[192];
            int n = snprintf(path, sizeof(path), "%s/%s", root, name);
            struct stat st;
            if (n < 0 || (size_t)n >= sizeof(path) || stat(path, &st)) { ok = false; break; }
            if (S_ISREG(st.st_mode) && st.st_size == WALL_IMAGE_BYTES) ++*count;
        }
        if (slot > highest) highest = slot;
    }
    if (closedir(dir) || !ok) return false;
    *next = highest == WALL_SLOT_MAX ? 0 : highest + 1;
    return true;
}
