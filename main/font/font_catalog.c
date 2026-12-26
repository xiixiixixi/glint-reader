// SPDX-License-Identifier: Apache-2.0
// 在界面线程枚举真实长文件名，避免短别名或截断的路径指向另一份字库。
// Enumerate exact long names on the UI thread. Never operate on short aliases or truncated paths.
#include "font_catalog.h"
#include "font_inventory.h"
#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>

_Static_assert(TTF_FONT_MAX == FONT_USER_LIMIT && TTF_FONT_NAME_MAX > FONT_FILE_BYTES,
               "Font inventory and transfer limits must match");
static ttf_font_item_t s_catalog[TTF_FONT_MAX];
static int s_count;

static int compare_items(const void* a, const void* b) {
    return strcasecmp(((const ttf_font_item_t*)a)->name, ((const ttf_font_item_t*)b)->name);
}

static bool already_listed(const char* name) {
    for (int i = 0; i < s_count; ++i) {
        const char* file = strrchr(s_catalog[i].path, '/') + 1;
        if (!strcasecmp(file, name)) return true;
    }
    return false;
}

int ttf_font_scan(void) {
    const char* const dirs[] = {FONT_CATALOG_ROOT, FONT_CATALOG_LEGACY};
    s_count = 0;
    for (size_t d = 0; d < sizeof(dirs) / sizeof(dirs[0]); ++d) {
        DIR* dir = opendir(dirs[d]);
        if (!dir) {
            if (errno == ENOENT) continue;
            goto failed;
        }
        struct dirent* ent;
        bool error = false;
        while (s_count < TTF_FONT_MAX) {
            errno = 0;
            ent = readdir(dir);
            if (!ent) { error = errno != 0; break; }
            const char* name = ent->d_name;
            if (!font_user_filename(name) || already_listed(name)) continue;
            ttf_font_item_t* item = &s_catalog[s_count];
            int n = snprintf(item->path, sizeof(item->path), "%s/%s", dirs[d], name);
            struct stat info;
            if (n <= 0 || (size_t)n >= sizeof(item->path) || stat(item->path, &info)) {
                error = true;
                break;
            }
            if (!S_ISREG(info.st_mode)) continue;
            size_t len = strlen(name) - 4;
            memcpy(item->name, name, len);
            item->name[len] = 0;
            ++s_count;
        }
        if (closedir(dir) || error) goto failed;
    }
    qsort(s_catalog, (size_t)s_count, sizeof(s_catalog[0]), compare_items);
    return s_count;
failed:
    s_count = 0;
    return -1;
}

int ttf_font_count(void) { return s_count; }

const ttf_font_item_t* ttf_font_item(int index) {
    return index >= 0 && index < s_count ? &s_catalog[index] : NULL;
}
