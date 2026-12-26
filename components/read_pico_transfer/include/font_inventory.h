// SPDX-License-Identifier: Apache-2.0
// 有线和无线导入共用同一份文件名和数量规则。/ Shared filename and capacity policy for both transports.
#pragma once
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include "read_pico_search.h"

#define FONT_USER_LIMIT 24
#define FONT_FILE_BYTES 120
#define FONT_SYSTEM_FILE "ChillDuanSansVF.ttf"
#ifndef FONT_CATALOG_ROOT
#define FONT_CATALOG_ROOT "/sdcard/fonts"
#endif
#ifndef FONT_CATALOG_LEGACY
#define FONT_CATALOG_LEGACY "/sdcard/assets/fonts"
#endif

static inline bool font_user_filename(const char* name) {
    size_t n = strlen(name);
    if (n <= 4 || n > FONT_FILE_BYTES || strcasecmp(name + n - 4, ".ttf") ||
        name[0] == '.' || name[0] == ' ' || name[n - 5] == ' ' ||
        !strcasecmp(name, FONT_SYSTEM_FILE) || !strcasecmp(name, "builtin.ttf") ||
        strstr(name, "..") || strpbrk(name, "/\\:*?\"<>|")) return false;
    const unsigned char* p = (const unsigned char*)name;
    for (; *p; ++p) {
        if (*p < 32 || *p == 127 || (*p == 0xc2 && p[1] < 0xa0) ||
            (*p == 0xe2 && ((p[1] == 0x80 && p[2] >= 0xaa && p[2] <= 0xae) ||
                            (p[1] == 0x81 && p[2] >= 0xa6 && p[2] <= 0xa9)))) return false;
    }
    return read_pico_search_match(name, "");
}
