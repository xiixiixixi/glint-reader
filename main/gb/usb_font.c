/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 只向字体目录新增读回一致、通过结构校验的字体。
 * Add only verified and structurally validated files to the font directory.
 *
 * 冻结：不得使用网页指定的路径，不得覆盖已有文件或更换当前字体。
 * Frozen: never accept paths from the browser, overwrite files or activate fonts.
 */
#include "usb_font.h"
#include "usb_verify.h"
#include "font_catalog.h"
#include "font_inventory.h"
#include "transfer_font.h"
#include "esp_vfs_fat.h"

#include <errno.h>
#include <strings.h>
#include <sys/stat.h>

#define FONT_PART FONT_CATALOG_ROOT "/.glint-usb-font.part"

// 缺失主文件的传书备份仍占用原名。/ Preserve interrupted wireless uploads and their names.
static int check_destination(const char *path) {
    struct stat st;
    if (!stat(path, &st)) return GB_STORE_CONFLICT;
    if (errno != ENOENT) return GB_STORE_IO;
    char backup[TTF_FONT_PATH_MAX + sizeof(".rename-backup")];
    snprintf(backup, sizeof(backup), "%s.rename-backup", path);
    if (!stat(backup, &st)) return GB_STORE_CONFLICT;
    return errno == ENOENT ? 0 : GB_STORE_IO;
}

static bool catalog_has(const char *name) {
    int count = ttf_font_count();
    for (int i = 0; i < count; ++i) {
        const ttf_font_item_t *entry = ttf_font_item(i);
        const char *base = entry ? strrchr(entry->path, '/') : NULL;
        if (base && !strcasecmp(base + 1, name)) return true;
    }
    return false;
}

int usb_font_install(const read_pico_sd_info_t *card, const gb_store_item_t *item,
                     uint64_t free_bytes, char digest[65], char *buffer, size_t capacity,
                     int (*receive)(void *, char *, size_t), void *ctx) {
    if (!card || !item || !digest || !buffer || !capacity || !receive ||
        !usb_digest_valid(item->id) || item->size < 12 || item->size > TRANSFER_FONT_MAX ||
        strnlen(item->name, sizeof(item->name)) == sizeof(item->name)) return GB_STORE_INVALID;
    char path[TTF_FONT_PATH_MAX];
    int n = snprintf(path, sizeof(path), FONT_CATALOG_ROOT "/%s.ttf", item->name);
    if (n < 0 || (size_t)n >= sizeof(path)) return GB_STORE_INVALID;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    const char *name = path + sizeof(FONT_CATALOG_ROOT);
    if (!font_user_filename(name)) return GB_STORE_INVALID;
    if (ttf_font_scan() < 0) return GB_STORE_IO;
    if (catalog_has(name)) return GB_STORE_CONFLICT;
    if (ttf_font_count() >= TTF_FONT_MAX) return GB_STORE_FULL;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (mkdir(FONT_CATALOG_ROOT, 0755) && errno != EEXIST) return GB_STORE_IO;
    int rc = check_destination(path);
    if (rc) return rc;

    // 只回收本通道的临时文件，避免断电留下的大字体永久占满卡。
    // Only reclaim our own interrupted transfer, even if it filled the card.
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (!unlink(FONT_PART)) {
        uint64_t total;
        if (esp_vfs_fat_info("/sdcard", &total, &free_bytes) != ESP_OK) return GB_STORE_IO;
    } else if (errno != ENOENT) return GB_STORE_IO;
    if (free_bytes < item->size) return GB_STORE_FULL;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    int fd = open(FONT_PART, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return GB_STORE_IO;
    for (size_t left = item->size; left;) {
        size_t chunk = left < capacity ? left : capacity;
        if (receive(ctx, buffer, chunk) != (int)chunk) { rc = GB_STORE_TIMEOUT; break; }
        if (!usb_same_card(card)) { rc = GB_STORE_CARD; break; }
        if (write(fd, buffer, chunk) != (ssize_t)chunk) { rc = GB_STORE_IO; break; }
        left -= chunk;
    }
    if (!rc && fsync(fd)) rc = GB_STORE_IO;
    if (close(fd) && !rc) rc = GB_STORE_IO;
    if (!rc) rc = usb_readback(card, FONT_PART, item->size, item->id, digest, buffer, capacity);
    if (!rc && !valid_ttf(FONT_PART)) rc = GB_STORE_UNSUPPORTED;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (!rc) rc = check_destination(path);
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (!rc && rename(FONT_PART, path)) rc = GB_STORE_IO;
    if (rc) {
        if (usb_same_card(card)) unlink(FONT_PART);
        return rc;
    }
    // 已验证的文件改名后必须能在设备字体页找到。/ Require visibility in the device font picker.
    if (!usb_same_card(card)) return GB_STORE_CARD;
    bool listed = ttf_font_scan() >= 0 && catalog_has(name);
    return !usb_same_card(card) ? GB_STORE_CARD : listed ? 0 : GB_STORE_VERIFY;
}
