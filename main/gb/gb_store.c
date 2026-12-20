// SPDX-License-Identifier: Apache-2.0
// 传书、串口及本机游戏页各自独占操作。安装先落盘，再读回校验并提交文件名。
// The transfer, USB and game screens are mutually exclusive. Verify installs before publication.
#include "gb_store.h"
#include "read_pico_sd.h"
#include "read_pico_search.h"
#include "core.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include "psa/crypto.h"

#define PART_PATH GB_STORE_DIR "/.glint-gb.part"
#define PATH_CAP (sizeof(GB_STORE_DIR) + 1 + 64 + 1 + 60 + 3)
#define GB_HEADER_BYTES 0x150

static bool get_card(read_pico_sd_info_t *card) {
    return read_pico_sd_get_info(card) == ESP_OK && card->mounted;
}

static bool same_card(const read_pico_sd_info_t *card) {
    read_pico_sd_info_t now;
    return get_card(&now) && now.mount_generation == card->mount_generation &&
           now.presence_generation == card->presence_generation;
}

static const char hex[] = "0123456789abcdef";

static bool valid_id(const char *id) {
    return id && strnlen(id, 65) == 64 && strspn(id, hex) == 64;
}

static bool valid_name(const char *name) {
    size_t len = strnlen(name, 61);
    if (!len || len > 60 || name[0] == '.' || name[0] == ' ' ||
        name[len - 1] == '.' || name[len - 1] == ' ' || strstr(name, "..") ||
        strpbrk(name, "/\\:*\"<>?|")) return false;
    // 与安装站一致，拒绝可改变显示顺序的 Unicode 控制符。
    // Match the bridge's ban on directional overrides and isolates.
    const uint8_t *bytes = (const uint8_t *)name;
    for (size_t i = 0; i < len; ++i) {
        if (bytes[i] < 32 || bytes[i] == 127) return false;
        if (i + 2 < len && bytes[i] == 0xe2 &&
            ((bytes[i + 1] == 0x80 && bytes[i + 2] >= 0xaa && bytes[i + 2] <= 0xae) ||
             (bytes[i + 1] == 0x81 && bytes[i + 2] >= 0xa6 && bytes[i + 2] <= 0xa9))) return false;
    }
    // 空查询只校验 UTF-8。/ Empty query validates UTF-8 without matching a term.
    return read_pico_search_match(name, "");
}

static bool valid_size(size_t n) {
    return n >= 32768 && n <= INK_GB_MAX && !(n & (n - 1));
}

static bool make_path(const gb_store_item_t *item, char path[PATH_CAP]) {
    if (!valid_id(item->id) || !valid_name(item->name)) return false;
    int n = snprintf(path, PATH_CAP, GB_STORE_DIR "/%s_%s.gb", item->id, item->name);
    return n > 0 && n < (int)PATH_CAP;
}

// 只操作目录中的完整长文件名，不解析 FAT 短别名、存档或临时文件。
// Resolve only actual long names, never FAT short aliases, saves or partial files.
static bool parse_filename(const char *entry, gb_store_item_t *item) {
    size_t n = strlen(entry);
    if (n < 69 || n > 128 || entry[64] != '_' || strcmp(entry + n - 3, ".gb")) return false;
    memcpy(item->id, entry, 64);
    item->id[64] = 0;
    memcpy(item->name, entry + 65, n - 68);
    item->name[n - 68] = 0;
    return true; // make_path validates both fields before any filesystem operation.
}

static int scan(const read_pico_sd_info_t *card, gb_store_item_t *items, size_t capacity,
                const char *wanted, gb_store_item_t *found, const char *new_name) {
    if (!same_card(card)) return GB_STORE_CARD;
    DIR *dir = opendir(GB_STORE_DIR);
    if (!dir) return errno == ENOENT && same_card(card) ? 0 : GB_STORE_IO;
    int count = 0;
    for (;;) {
        if (!same_card(card)) { count = GB_STORE_CARD; break; }
        errno = 0;
        struct dirent *entry = readdir(dir);
        if (!entry) {
            if (errno) count = GB_STORE_IO;
            break;
        }
        gb_store_item_t item = {0};
        char path[PATH_CAP];
        if (!parse_filename(entry->d_name, &item) || !make_path(&item, path)) continue;
        struct stat st;
        if (stat(path, &st)) { count = GB_STORE_IO; break; }
        if (!S_ISREG(st.st_mode)) continue;
        if (wanted && !strcmp(wanted, item.id)) {
            if (found->id[0]) { count = GB_STORE_CONFLICT; break; }
            item.size = st.st_size;
            *found = item;
        } else if (new_name && !strcasecmp(new_name, item.name)) {
            count = GB_STORE_CONFLICT;
            break;
        }
        if (items && valid_size(st.st_size) && (size_t)count < capacity) {
            item.size = st.st_size;
            items[count] = item;
        } else if (items) {
            continue;
        }
        ++count;
    }
    if (closedir(dir)) count = GB_STORE_IO;
    return same_card(card) ? count : GB_STORE_CARD;
}

int gb_store_list(gb_store_item_t *items, size_t capacity) {
    if (!items || !capacity) return GB_STORE_INVALID;
    read_pico_sd_info_t card;
    if (!get_card(&card)) return GB_STORE_CARD;
    if (capacity > GB_STORE_MAX) capacity = GB_STORE_MAX;
    return scan(&card, items, capacity, NULL, NULL, NULL);
}

// 安装检查复用传输缓冲区，启动游戏直接读入模拟器的缓冲区。
// Reuse the transfer buffer for verification, or load directly into the emulator's buffer.
static int verify_file(const read_pico_sd_info_t *card, const char *path, const gb_store_item_t *item,
                       uint8_t *buf, size_t capacity, bool load) {
    if (!same_card(card)) return GB_STORE_CARD;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return GB_STORE_IO;
    int result = GB_STORE_IO;
    uint8_t digest[32];
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS ||
        psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) goto done;
    for (size_t offset = 0; offset < item->size;) {
        if (!same_card(card)) { result = GB_STORE_CARD; goto done; }
        size_t n = item->size - offset;
        if (n > capacity) n = capacity;
        if (n > 16384) n = 16384;
        uint8_t *chunk = load ? buf + offset : buf;
        if (read(fd, chunk, n) != (ssize_t)n) goto done;
        if (!offset && ink_gb_validate(chunk, item->size)) { result = GB_STORE_UNSUPPORTED; goto done; }
        if (psa_hash_update(&hash, chunk, n) != PSA_SUCCESS) goto done;
        offset += n;
    }
    uint8_t extra;
    if (read(fd, &extra, 1) != 0) { result = GB_STORE_VERIFY; goto done; }
    size_t len = 0;
    if (psa_hash_finish(&hash, digest, sizeof(digest), &len) != PSA_SUCCESS ||
        len != sizeof(digest)) goto done;
    result = GB_STORE_VERIFY;
    for (size_t i = 0; i < sizeof(digest); ++i) {
        if (item->id[i * 2] != hex[digest[i] >> 4] ||
            item->id[i * 2 + 1] != hex[digest[i] & 15]) goto done;
    }
    result = 0;
done:
    psa_hash_abort(&hash);
    if (close(fd)) result = GB_STORE_IO;
    return same_card(card) ? result : GB_STORE_CARD;
}

int gb_store_load(const gb_store_item_t *item, uint8_t *dst, size_t capacity) {
    char path[PATH_CAP];
    if (!item || !dst || !valid_size(item->size) || capacity < item->size ||
        !make_path(item, path)) return GB_STORE_INVALID;
    read_pico_sd_info_t card;
    if (!get_card(&card)) return GB_STORE_CARD;
    int result = verify_file(&card, path, item, dst, capacity, true);
    return result ? result : (int)item->size;
}

int gb_store_install(const gb_store_item_t *item, uint64_t available, char *buf, size_t capacity,
                     int (*receive)(void *, char *, size_t), void *ctx, void (*progress)(size_t)) {
    char path[PATH_CAP];
    if (!item || !buf || !receive || capacity < GB_HEADER_BYTES ||
        !make_path(item, path)) return GB_STORE_INVALID;
    if (!valid_size(item->size)) return GB_STORE_UNSUPPORTED;
    if (available < item->size) return GB_STORE_IO;
    read_pico_sd_info_t card;
    if (!get_card(&card)) return GB_STORE_CARD;
    gb_store_item_t existing = {0};
    int count = scan(&card, NULL, 0, item->id, &existing, NULL);
    if (count < 0) return count;
    if (!existing.id[0] && count >= GB_STORE_MAX) return GB_STORE_FULL;
    if (!same_card(&card)) return GB_STORE_CARD;
    if (mkdir(GB_STORE_DIR, 0755) && errno != EEXIST) return GB_STORE_IO;
    // 只回收本服务保留的暂存名。/ Reclaim the one reserved staging name after interrupted installs.
    if (!same_card(&card)) return GB_STORE_CARD;
    if (unlink(PART_PATH) && errno != ENOENT) return GB_STORE_IO;
    if (!same_card(&card)) return GB_STORE_CARD;
    int fd = open(PART_PATH, O_WRONLY | O_CREAT | O_EXCL, 0600);
    if (fd < 0) return GB_STORE_IO;
    int result = 0;
    for (size_t offset = 0; offset < item->size;) {
        size_t n = item->size - offset;
        if (n > capacity) n = capacity;
        int got = receive(ctx, buf, n);
        if (got <= 0 || (size_t)got > n) { result = GB_STORE_TIMEOUT; break; }
        if (!same_card(&card)) { result = GB_STORE_CARD; break; }
        if (write(fd, buf, got) != got) { result = GB_STORE_IO; break; }
        offset += got;
        if (progress) progress(offset);
    }
    if (!same_card(&card)) result = GB_STORE_CARD;
    if (!result && fsync(fd)) result = GB_STORE_IO;
    if (close(fd)) result = GB_STORE_IO;
    if (!result) result = verify_file(&card, PART_PATH, item, (uint8_t *)buf, capacity, false);
    if (!result && existing.id[0]) {
        // 同一内容只装一份。重试须验证旧文件，不以同名代替校验。
        // Retries verify the existing file too. Never trust a matching name alone.
        if (existing.size != item->size || !make_path(&existing, path) ||
            verify_file(&card, path, item, (uint8_t *)buf, capacity, false))
            result = GB_STORE_CONFLICT;
    } else if (!result && same_card(&card)) {
        struct stat st;
        if (stat(path, &st) == 0 || errno != ENOENT) result = GB_STORE_CONFLICT;
        else if (!same_card(&card)) result = GB_STORE_CARD;
        else if (rename(PART_PATH, path)) result = GB_STORE_IO;
        else return same_card(&card) ? 0 : GB_STORE_CARD;
    }
    if (!same_card(&card)) return GB_STORE_CARD;
    if (unlink(PART_PATH)) return GB_STORE_IO;
    return result;
}

int gb_store_remove(const char *id) {
    if (!valid_id(id)) return GB_STORE_INVALID;
    read_pico_sd_info_t card;
    if (!get_card(&card)) return GB_STORE_CARD;
    gb_store_item_t existing = {0};
    int count = scan(&card, NULL, 0, id, &existing, NULL);
    if (count < 0) return count;
    if (!existing.id[0]) return GB_STORE_MISSING;
    char path[PATH_CAP];
    if (!make_path(&existing, path)) return GB_STORE_INVALID;
    if (!same_card(&card)) return GB_STORE_CARD;
    if (unlink(path)) return GB_STORE_IO;
    return same_card(&card) ? 0 : GB_STORE_CARD;
}

// 名字仅存在卡带文件名中，存档始终按内容摘要关联。先确认文件未被替换。
// Saves are keyed by the content digest. Only touch the verified cartridge, never the saves.
static int edit_selected(const read_pico_sd_info_t *card, const gb_store_item_t *item, const char *name) {
    char path[PATH_CAP];
    if (!card || !card->mounted || !item || !valid_size(item->size) ||
        !make_path(item, path) || (name && !valid_name(name))) return GB_STORE_INVALID;
    gb_store_item_t current = {0};
    int result = scan(card, NULL, 0, item->id, &current, name);
    if (result < 0) return result;
    if (!current.id[0]) return GB_STORE_MISSING;
    if (current.size != item->size || strcmp(current.name, item->name)) return GB_STORE_CONFLICT;
    if (name && !strcmp(name, item->name)) return 0;
    uint8_t *buf = malloc(4096);
    if (!buf) return GB_STORE_IO;
    result = verify_file(card, path, item, buf, 4096, false);
    free(buf);
    if (result) return result;
    if (!name) {
        if (!same_card(card)) return GB_STORE_CARD;
        if (unlink(path)) return GB_STORE_IO;
    } else {
        char dest[PATH_CAP];
        strcpy(current.name, name);
        if (!make_path(&current, dest)) return GB_STORE_INVALID;
        struct stat st;
        // 大小写变化在 FAT 上仍指向原文件。scan 已排除其他同标识文件。
        // A case-only rename resolves to the source on FAT. scan already excluded duplicate IDs.
        if (strcasecmp(item->name, name)) {
            if (!stat(dest, &st)) return GB_STORE_CONFLICT;
            if (errno != ENOENT) return GB_STORE_IO;
        }
        if (!same_card(card)) return GB_STORE_CARD;
        if (rename(path, dest)) return GB_STORE_IO;
    }
    current = (gb_store_item_t){0};
    result = scan(card, NULL, 0, item->id, &current, NULL);
    if (result < 0) return result;
    if (!name) return current.id[0] ? GB_STORE_VERIFY : 0;
    return current.size == item->size && !strcmp(current.name, name) ? 0 : GB_STORE_VERIFY;
}

int gb_store_rename(const read_pico_sd_info_t *card, const gb_store_item_t *item, const char *name) {
    return name ? edit_selected(card, item, name) : GB_STORE_INVALID;
}

int gb_store_remove_selected(const read_pico_sd_info_t *card, const gb_store_item_t *item) {
    return edit_selected(card, item, NULL);
}
