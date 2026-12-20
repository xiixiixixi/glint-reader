/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 内置主题按字节解压，存储卡壁纸按条带读取。只读，不挂载也不改设置。
 * Decode built-in themes and stream card images. Never mount media or modify settings here.
 */
#include "wallpaper.h"
#include "image_rle.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "esp_heap_caps.h"
#include "read_pico_sd.h"
#include "settings.h"
#include "wallpaper_slot.h"
#ifdef ESP_PLATFORM
#include "esp_random.h"
#endif

enum { BAND_ROWS = 4, BAND_BYTES = UI_LOCK_WIDTH * BAND_ROWS / 2 };
_Static_assert(UI_LOCK_HEIGHT % BAND_ROWS == 0, "Whole wallpaper strips required");

extern const uint8_t _binary_lock_4bpp_bin_start[];
extern const uint8_t _binary_wall_0_rle_start[], _binary_wall_0_rle_end[];
extern const uint8_t _binary_wall_1_rle_start[], _binary_wall_1_rle_end[];
extern const uint8_t _binary_wall_2_rle_start[], _binary_wall_2_rle_end[];
extern const uint8_t _binary_wall_7_rle_start[], _binary_wall_7_rle_end[];
extern const uint8_t _binary_wall_8_rle_start[], _binary_wall_8_rle_end[];
extern const uint8_t _binary_wall_9_rle_start[], _binary_wall_9_rle_end[];

static const struct {
    const uint8_t* start;
    const uint8_t* end;
} s_art[APP_WALLPAPER_COUNT] = {
    {_binary_wall_0_rle_start, _binary_wall_0_rle_end},
    {_binary_wall_1_rle_start, _binary_wall_1_rle_end},
    [2] = {_binary_wall_2_rle_start, _binary_wall_2_rle_end},
    [7] = {_binary_wall_7_rle_start, _binary_wall_7_rle_end},
    [8] = {_binary_wall_8_rle_start, _binary_wall_8_rle_end},
    [9] = {_binary_wall_9_rle_start, _binary_wall_9_rle_end},
};

static bool card_ready(read_pico_sd_info_t* info) {
    return read_pico_sd_get_info(info) == ESP_OK && info->mounted;
}

static const int presets[WALL_PRESETS] = {APP_WALLPAPER_DEFAULT, 0, 9, 3, 1, 7, 8};

bool wallpaper_card_path(int index, char path[WALL_PATH_BYTES]) {
    if (!app_wallpaper_is_card(index) || index > app_wallpaper_from_slot(WALL_SLOT_MAX)) return false;
    snprintf(path, WALL_PATH_BYTES, WALLPAPER_DIR "/%d.bin", app_wallpaper_slot(index));
    return true;
}

bool wallpaper_catalog_current(const wallpaper_catalog_t* catalog) {
    read_pico_sd_info_t info;
    return card_ready(&info) && info.mount_generation == catalog->mount && info.presence_generation == catalog->presence;
}

void wallpaper_catalog_clear(wallpaper_catalog_t* catalog) {
    free(catalog->custom);
    *catalog = (wallpaper_catalog_t){0};
}

static int compare_ids(const void* a, const void* b) {
    return *(const int*)a - *(const int*)b;
}

bool wallpaper_catalog_scan(wallpaper_catalog_t* catalog) {
    wallpaper_catalog_clear(catalog);
    read_pico_sd_info_t card;
    if (!card_ready(&card)) return true;
    catalog->mount = card.mount_generation;
    catalog->presence = card.presence_generation;
    DIR* dir = opendir(WALLPAPER_DIR);
    if (!dir) return errno == ENOENT;
    size_t capacity = 0;
    bool ok = true;
    for (;;) {
        errno = 0;
        struct dirent* entry = readdir(dir);
        if (!entry) {
            ok = !errno;
            break;
        }
        int slot;
        if (!wall_slot_filename(entry->d_name, &slot)) continue;
        char path[WALL_PATH_BYTES];
        int index = app_wallpaper_from_slot(slot);
        struct stat st;
        if (!wallpaper_card_path(index, path) || stat(path, &st) || !S_ISREG(st.st_mode) || st.st_size != WALLPAPER_BYTES) continue;
        if ((size_t)catalog->count == capacity) {
            capacity = capacity ? 2 * capacity : 16;
            int* ids = heap_caps_realloc(catalog->custom, capacity * sizeof(*ids), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!ids) {
                ok = false;
                break;
            }
            catalog->custom = ids;
        }
        catalog->custom[catalog->count++] = index;
    }
    if (closedir(dir) || !ok || !wallpaper_catalog_current(catalog)) {
        wallpaper_catalog_clear(catalog);
        return false;
    }
    if (catalog->count > 1) qsort(catalog->custom, catalog->count, sizeof(int), compare_ids);
    return true;
}

int wallpaper_at(const wallpaper_catalog_t* catalog, int position) {
    if (position < 0 || position >= WALL_PRESETS + catalog->count) return -1;
    return position < WALL_PRESETS ? presets[position] : catalog->custom[position - WALL_PRESETS];
}

int wallpaper_find(const wallpaper_catalog_t* catalog, int index) {
    for (int i = 0; i < WALL_PRESETS; ++i) if (presets[i] == index) return i;
    if (!catalog->count) return -1;
    int* found = bsearch(&index, catalog->custom, catalog->count, sizeof(int), compare_ids);
    return found ? WALL_PRESETS + (int)(found - catalog->custom) : -1;
}

// 预览、比对、锁屏三选一，只有锁屏直接写显示缓冲。/ Preview, compare or paint directly into the lock framebuffer.
static bool stream(int index, uint8_t* preview, const uint8_t* compare, uint8_t* fb) {
    if (index < 0 || index > app_wallpaper_from_slot(WALL_SLOT_MAX)) return false;
    if (index == APP_WALLPAPER_CLASSIC) {
        if (preview) memcpy(preview, _binary_lock_4bpp_bin_start, WALLPAPER_BYTES);
        else ui_draw_full_image(fb, _binary_lock_4bpp_bin_start);
        return true;
    }

    image_rle_t r = {0};
    FILE* file = NULL;
    read_pico_sd_info_t card = {0};
    if (!app_wallpaper_is_card(index)) {
        if (!s_art[index].start) return false;
        r.next = s_art[index].start;
        r.bytes = (uintptr_t)s_art[index].end - (uintptr_t)r.next;
    } else {
        if (!card_ready(&card)) return false;
        char path[WALL_PATH_BYTES];
        if (!wallpaper_card_path(index, path)) return false;
        file = fopen(path, "rb");
        if (!file) return false;
    }

    bool ok = true;
    uint8_t band[BAND_BYTES];
    for (int y = 0; y < UI_LOCK_HEIGHT; y += BAND_ROWS) {
        size_t off = (size_t)y * UI_LOCK_WIDTH / 2;
        uint8_t* out = preview ? preview + off : band;
        ok = file ? fread(out, 1, BAND_BYTES, file) == BAND_BYTES : image_rle_read(&r, out, BAND_BYTES);
        if (ok && compare) ok = memcmp(out, compare + off, BAND_BYTES) == 0;
        if (!ok) break;
        if (fb) epd_draw_rotated_image((EpdRect){0, y, UI_LOCK_WIDTH, BAND_ROWS}, out, fb);
    }
    if (!file) return ok && !r.bytes && !r.pending;
    ok = ok && fgetc(file) == EOF && !ferror(file);
    if (fclose(file) != 0) return false;
    read_pico_sd_info_t after = {0};
    return ok && card_ready(&after) && card.mount_generation == after.mount_generation
        && card.presence_generation == after.presence_generation;
}

bool wallpaper_read(int index, uint8_t* pixels) {
    return pixels && stream(index, pixels, NULL, NULL);
}

bool wallpaper_matches_card(int index, const uint8_t* pixels) {
    return app_wallpaper_is_card(index) && pixels && stream(index, NULL, pixels, NULL);
}

// 浅睡保留游标，不在每次锁屏时写闪存。/ Light sleep preserves the cursor without writing flash on every lock.
static int lock_image(int start, app_wallpaper_mode_t mode) {
    static int previous = -1, origin = -1;
    static app_wallpaper_mode_t last_mode;
    if (start != origin || mode != last_mode) previous = -1;
    origin = start;
    last_mode = mode;
    if (mode == WALL_FIXED) return start;

    wallpaper_catalog_t catalog = {0};
    if (app_wallpaper_is_card(start)) wallpaper_catalog_scan(&catalog);
    int first = catalog.count ? WALL_PRESETS : 0;
    int n = catalog.count ? catalog.count : WALL_PRESETS;
    int last = wallpaper_find(&catalog, previous) - first;
    int pick = wallpaper_find(&catalog, start) - first;
    if (mode == WALL_RANDOM && n > 1) {
#ifdef ESP_PLATFORM
        uint32_t random_value = esp_random();
#else
        uint32_t random_value = (uint32_t)rand();
#endif
        pick = random_value % (n - (last >= 0));
        if (last >= 0 && pick >= last) ++pick;
    } else if (last >= 0) {
        pick = (last + 1) % n;
    } else if (pick < 0) {
        pick = 0;
    }
    previous = wallpaper_at(&catalog, first + pick);
    wallpaper_catalog_clear(&catalog);
    return previous;
}

void wallpaper_draw_lock(uint8_t* fb) {
    int index = lock_image(app_settings_wallpaper(), app_settings_wallpaper_mode());
    if (!stream(index, NULL, NULL, fb)) {
        ui_draw_full_image(fb, _binary_lock_4bpp_bin_start);
    }
}
