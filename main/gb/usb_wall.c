// SPDX-License-Identifier: Apache-2.0
// 与传书页共用数字文件名、暂存名和断电备份格式，前三张兼容旧版。
// Share numbered files and recovery format with the transfer page. Keep the first three compatible.
#include "usb_wall.h"
#include "gb_store.h"
#include "wallpaper_inventory.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "usb_verify.h"
#include "ui/wallpaper.h"
#define WALL_DIR WALLPAPER_DIR
_Static_assert((int)USB_WALL_BYTES == (int)WALLPAPER_BYTES, "Mismatched lock image size");

typedef char wall_path_t[sizeof(WALL_DIR "/999999999.bin.rename-backup")];
_Static_assert((int)USB_WALL_BYTES == (int)WALL_IMAGE_BYTES, "Mismatched transfer image size");

bool usb_wall_inventory(int *count, int *next) {
    return wall_inventory(WALL_DIR, count, next);
}

// 1 已有文件，0 不存在，-1 禁止替换。/ 1 occupied, 0 absent, -1 unsafe to replace.
static int existing(const char *path) {
    struct stat st;
    if (stat(path, &st)) return errno == ENOENT ? 0 : -1;
    return S_ISREG(st.st_mode) && st.st_size == USB_WALL_BYTES ? 1 : -1;
}

bool usb_wall_occupied(int slot) {
    if (slot < 1 || slot > WALL_SLOT_MAX) return true;
    wall_path_t path;
    snprintf(path, sizeof(path), WALL_DIR "/%d.bin", slot);
    if (existing(path)) return true;
    strcat(path, ".rename-backup");
    return existing(path) != 0;
}

int usb_wall_install(const read_pico_sd_info_t *card, uint64_t free_bytes, int slot, bool overwrite, const char *expected,
                     char digest[65], char *buffer, size_t capacity, int (*receive)(void *, char *, size_t), void *ctx) {
    if (slot < 1 || slot > WALL_SLOT_MAX || !capacity || !buffer || !receive ||
        !usb_digest_valid(expected)) return GB_STORE_INVALID;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    // 第四张起只接受追加，旧版仍可明确替换原有的三个位置。
    // Additional positions are append-only. Legacy clients may explicitly replace 1..3.
    if (slot > USB_WALL_LEGACY_SLOTS && overwrite) return GB_STORE_INVALID;
    wall_path_t path, part, backup;
    snprintf(path, sizeof(path), WALL_DIR "/%d.bin", slot);
    snprintf(part, sizeof(part), WALL_DIR "/%d.bin.part", slot);
    snprintf(backup, sizeof(backup), WALL_DIR "/%d.bin.rename-backup", slot);
    int original = existing(path), saved = existing(backup);
    if (saved < 0 || original < 0) return GB_STORE_CONFLICT;
    // 新图就位后掉电，确认重试时必须读回核对同一张图，才能清理备份。无需另占一份空间。
    // Power loss after the last rename. A confirmed retry must match the final file, even on a full card.
    if (saved && original) {
        if (!overwrite) return GB_STORE_CONFLICT;
        int rc = usb_readback(card, path, USB_WALL_BYTES, expected, digest, buffer, capacity);
        if (rc) return rc;
        if (!usb_same_card(card)) return GB_STORE_CARD;
        if (unlink(backup)) return GB_STORE_IO;
        return usb_same_card(card) ? 0 : GB_STORE_CARD;
    }
    // 上次替换被中断，先恢复原图。/ Restore an interrupted replacement first.
    if (saved) {
        if (!usb_same_card(card)) return GB_STORE_CARD;
        if (rename(backup, path)) return GB_STORE_IO;
        original = 1;
    }
    if (original && !overwrite) return GB_STORE_CONFLICT;
    if (free_bytes < USB_WALL_BYTES) return GB_STORE_FULL;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (mkdir(WALL_DIR, 0755) && errno != EEXIST) return GB_STORE_IO;
    if (unlink(part) && errno != ENOENT) return GB_STORE_IO;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    int fd = open(part, O_CREAT | O_EXCL | O_WRONLY, 0600);
    if (fd < 0) return GB_STORE_IO;
    int rc = 0;
    for (size_t left = USB_WALL_BYTES; left;) {
        size_t n = left < capacity ? left : capacity;
        if (receive(ctx, buffer, n) != (int)n) { rc = GB_STORE_TIMEOUT; break; }
        if (!usb_same_card(card)) { rc = GB_STORE_CARD; break; }
        if (write(fd, buffer, n) != (ssize_t)n) { rc = GB_STORE_IO; break; }
        left -= n;
    }
    if (!rc && fsync(fd)) rc = GB_STORE_IO;
    if (close(fd)) rc = GB_STORE_IO;
    if (!rc) rc = usb_readback(card, part, USB_WALL_BYTES, expected, digest, buffer, capacity);
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (rc) goto cleanup;
    if (existing(path) != original || existing(backup)) { rc = GB_STORE_CONFLICT; goto cleanup; }
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (original && rename(path, backup)) { rc = GB_STORE_IO; goto cleanup; }
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (rename(part, path)) {
        rc = GB_STORE_IO;
        if (original && usb_same_card(card) && existing(path) == 0) rename(backup, path);
        goto cleanup;
    }
    // 在目标位置再核对一次，核对完成之前不删除原图备份。
    // Verify the final name before retiring the backup.
    rc = usb_readback(card, path, USB_WALL_BYTES, expected, digest, buffer, capacity);
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (rc) {
        if (!unlink(path) && original && usb_same_card(card)) rename(backup, path);
    } else if (original && unlink(backup)) return GB_STORE_IO;
    return usb_same_card(card) ? rc : GB_STORE_CARD;
cleanup:
    if (!usb_same_card(card)) return GB_STORE_CARD;
    if (unlink(part)) return GB_STORE_IO;
    return rc;
}
