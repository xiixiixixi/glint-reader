/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 复用系统控制台的数据线，逐块收取游戏、壁纸和字体。存储卡读回校验成功后才能回复 OK。
 * Receive games, wallpapers and fonts over the console cable. Acknowledge only verified files.
 *
 * 冻结：为网页导入增加只新增字体的命令，仍禁止任意路径、系统写入及存档删除。
 * Frozen: allow append-only font imports from the web installer. No arbitrary paths, firmware writes or save deletion.
 */
#include "usb_games.h"
#include "usb_font.h"
#include "usb_wall.h"
#include "font_catalog.h"
#include "wallpaper_slot.h"
#include "gb_store.h"
#include "read_pico_sd.h"
#include "cJSON.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "driver/usb_serial_jtag.h"
#include "ui/wallpaper.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"

enum {
    BLOCK_BYTES = 8192,
    BLOCK_MS = 6000,
    TRANSFER_MS = 120000,
    FONT_TRANSFER_MS = 15 * 60 * 1000,
    MAX_COMMAND = 256,
    TOKEN_LEN = 16,
};

typedef struct {
    const char *token;
    int64_t deadline;
    size_t offset;
} transfer_t;

static bool s_ready, s_handshake;
static read_pico_sd_info_t s_bound_card;
static int s_wall_count, s_wall_next;
static char s_cmd[MAX_COMMAND];
static size_t s_len;

static void reset_session(void) {
    s_handshake = false;
    s_bound_card.mounted = false;
    s_wall_count = s_wall_next = 0;
}

static int64_t now_ms(void) {
    return esp_timer_get_time() / 1000;
}

void usb_games_init(void) {
    // 每次只允许主机发一块，接收环可完整容纳它。标准输出仍使用原控制台的写锁。
    // Buffer one outstanding block. Leave the console write lock and output driver intact.
    usb_serial_jtag_driver_config_t config = {.rx_buffer_size = BLOCK_BYTES + 512, .tx_buffer_size = 128};
    s_ready = !usb_serial_jtag_is_driver_installed() && usb_serial_jtag_driver_install(&config) == ESP_OK;
}

static bool reply(const char *token, const char *text) {
    // 每条回复只写一次，避免日志插入行中。末尾多一个换行，避免整 64 字节的包滞留。
    // One console write per line prevents interleaved logs. A spare newline ends a full 64-byte packet.
    char short_line[96];
    size_t capacity = strlen(text) + 32;
    char *line = capacity <= sizeof(short_line) ? short_line : malloc(capacity);
    if (!line) return false;
    int n = snprintf(line, capacity, "\nGLINT1 %s %s\n\n", token, text);
    bool sent = n > 0 && (size_t)n < capacity && write(STDOUT_FILENO, line, n) == n;
    if (line != short_line) free(line);
    return sent;
}

static const char *result_text(int result) {
    switch (result) {
        case 0: return "OK";
        case GB_STORE_CARD: return "ERROR NO_CARD";
        case GB_STORE_INVALID: return "ERROR INVALID";
        case GB_STORE_FULL: return "ERROR FULL";
        case GB_STORE_TIMEOUT: return "ERROR TIMEOUT";
        case GB_STORE_VERIFY: return "ERROR VERIFY";
        case GB_STORE_UNSUPPORTED: return "ERROR UNSUPPORTED";
        case GB_STORE_MISSING:
        case GB_STORE_CONFLICT: return "ERROR CONFLICT";
        default: return "ERROR IO";
    }
}

static int inventory(const char *token, const read_pico_sd_info_t *card) {
    int rc = GB_STORE_IO;
    gb_store_item_t *items = calloc(GB_STORE_MAX, sizeof(*items));
    cJSON *root = cJSON_CreateObject();
    char *text = NULL;
    if (!items || !root) goto done;
    // 旧版只返回游戏数组，新版同时提供目录协议能力和运行中的固件版本。
    // Preserve the old arrays and advertise supported commands plus the running version.
    const char *version = esp_app_get_description()->version;
    cJSON *features = cJSON_AddObjectToObject(root, "features");
    cJSON *walls = cJSON_AddArrayToObject(root, "wallpapers");
    if (!features || !walls || !cJSON_AddStringToObject(root, "firmware", version) ||
        !cJSON_AddNumberToObject(features, "games", 1) ||
        !cJSON_AddNumberToObject(features, "arcade", 0) ||
        !cJSON_AddNumberToObject(features, "gameLimit", GB_STORE_MAX) ||
        !cJSON_AddNumberToObject(features, "wallpaper", 1)) goto done;
    int wall_count = 0, wall_next = 0;
    if (!usb_wall_inventory(&wall_count, &wall_next) ||
        !cJSON_AddNumberToObject(features, "wallpaperLibrary", 1) ||
        !cJSON_AddNumberToObject(root, "wallpaperCount", wall_count) ||
        !cJSON_AddNumberToObject(root, "wallpaperNext", wall_next)) goto done;
    for (int slot = 1; slot <= USB_WALL_LEGACY_SLOTS; ++slot) {
        cJSON *occupied = cJSON_CreateBool(usb_wall_occupied(slot));
        if (!occupied || !cJSON_AddItemToArray(walls, occupied)) { cJSON_Delete(occupied); goto done; }
    }
    cJSON *games = cJSON_AddArrayToObject(root, "games");
    cJSON *arcade = cJSON_AddArrayToObject(root, "arcade");
    cJSON *fonts = cJSON_AddArrayToObject(root, "fonts");
    if (!games || !arcade || !fonts || !cJSON_AddNumberToObject(features, "fonts", 1) ||
        !cJSON_AddNumberToObject(features, "fontLimit", TTF_FONT_MAX)) goto done;
    int font_count = ttf_font_scan();
    // 单独标记不可读的字体清单，游戏和壁纸仍可用。/ Keep the other imports independent.
    if (font_count < 0) {
        if (!cJSON_AddTrueToObject(root, "fontListError")) goto done;
        font_count = 0;
    }
    for (int i = 0; i < font_count; ++i) {
        const ttf_font_item_t *item = ttf_font_item(i);
        const char *base = item ? strrchr(item->path, '/') : NULL;
        if (!base || !base[1]) goto done;
        cJSON *entry = cJSON_CreateString(base + 1);
        if (!entry || !cJSON_AddItemToArray(fonts, entry)) { cJSON_Delete(entry); goto done; }
    }
    int count = gb_store_list(items, GB_STORE_MAX);
    if (count < 0) { rc = count; goto done; }
    for (int i = 0; i < count; ++i) {
        cJSON *g = cJSON_CreateObject();
        if (!g || !cJSON_AddItemToArray(games, g)) { cJSON_Delete(g); goto done; }
        if (!cJSON_AddStringToObject(g, "id", items[i].id) ||
            !cJSON_AddStringToObject(g, "name", items[i].name) ||
            !cJSON_AddNumberToObject(g, "size", items[i].size)) goto done;
    }
    // 保留旧客户端的固定长度目录，所有条目均不可用。 / Older clients require 24 disabled slots.
    for (int i = 0; i < 24; ++i) {
        cJSON *entry = cJSON_CreateObject();
        if (!entry || !cJSON_AddItemToArray(arcade, entry)) { cJSON_Delete(entry); goto done; }
        if (!cJSON_AddNumberToObject(entry, "index", i) ||
            !cJSON_AddStringToObject(entry, "name", "不可用") ||
            !cJSON_AddFalseToObject(entry, "installed") || !cJSON_AddTrueToObject(entry, "error")) goto done;
    }
    read_pico_sd_info_t after;
    if (read_pico_sd_get_info(&after) != ESP_OK || !after.mounted ||
        after.presence_generation != card->presence_generation ||
        after.mount_generation != card->mount_generation) { rc = GB_STORE_CARD; goto done; }
    // 每张卡最多 64 字节标识、60 字节名称和固定字段，名称已排除引号和反斜杠。
    // Names exclude quotes and backslashes. Keep the full reply below the browser's 32 KiB limit.
    enum { LIST_BASE = 4096, LIST_ITEM = 192, LIST_FONT = 2 * TTF_FONT_PATH_MAX + 4 };
    _Static_assert(LIST_BASE + LIST_ITEM * GB_STORE_MAX + LIST_FONT * TTF_FONT_MAX + 32 < 32768,
                   "USB inventory too large");
    int capacity = LIST_BASE + LIST_ITEM * count + LIST_FONT * font_count;
    free(items);
    items = NULL;
    text = malloc(capacity);
    if (!text) goto done;
    strcpy(text, "LIST ");
    if (!cJSON_PrintPreallocated(root, text + 5, capacity - 5, false)) goto done;
    cJSON_Delete(root);
    root = NULL;
    if (reply(token, text)) {
        s_wall_count = wall_count;
        s_wall_next = wall_next;
        rc = 0;
    }
done:
    free(text);
    cJSON_Delete(root);
    free(items);
    return rc;
}

static int receive(void *ctx, char *buf, size_t size) {
    transfer_t *t = ctx;
    int64_t deadline = now_ms() + BLOCK_MS;
    if (deadline > t->deadline) deadline = t->deadline;
    if (now_ms() >= deadline) return -1;
    char ack[32];
    snprintf(ack, sizeof(ack), "SEND %zu", t->offset);
    if (!reply(t->token, ack)) return -1;
    size_t done = 0;
    while (done < size) {
        if (now_ms() >= deadline) return -1;
        int n = usb_serial_jtag_read_bytes(buf + done, size - done, pdMS_TO_TICKS(100));
        if (n < 0 || (!n && !usb_serial_jtag_is_connected())) return -1;
        done += n;
    }
    t->offset += done;
    return (int)done;
}

static int digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool number(const char *p, size_t *value) {
    if (!*p || strlen(p) > 8 || (p[0] == '0' && p[1])) return false;
    *value = 0;
    while (*p) {
        if (*p < '0' || *p > '9') return false;
        *value = *value * 10 + (*p++ - '0');
    }
    return true;
}

// 游戏和字体共用摘要、长度和文件名格式。字体成功后还返回读回摘要。
// Both commands carry a digest, size and UTF-8 stem. Only FONT returns a read-back digest.
static int put(const char *token, char *args, char *font_ack) {
    char *size = strchr(args, ' ');
    if (!size || size - args != 64) return GB_STORE_INVALID;
    *size++ = 0;
    char *name = strchr(size, ' ');
    if (!name) return GB_STORE_INVALID;
    *name++ = 0;
    gb_store_item_t item = {0};
    strcpy(item.id, args);
    size_t len = strlen(name);
    if (!number(size, &item.size) || !len || (len & 1) || len > 120) return GB_STORE_INVALID;
    for (size_t i = 0; i < len; i += 2) {
        int hi = digit(name[i]), lo = digit(name[i + 1]);
        if (hi < 0 || lo < 0 || !(hi || lo)) return GB_STORE_INVALID;
        item.name[i / 2] = (char)(hi * 16 + lo);
    }
    uint64_t capacity, free_bytes;
    if (esp_vfs_fat_info("/sdcard", &capacity, &free_bytes) != ESP_OK) return GB_STORE_IO;
    if (!font_ack && item.size > free_bytes) return GB_STORE_FULL;
    char *buffer = malloc(BLOCK_BYTES);
    if (!buffer) return GB_STORE_IO;
    transfer_t transfer = {.token = token, .deadline = now_ms() + (font_ack ? FONT_TRANSFER_MS : TRANSFER_MS)};
    int result;
    if (font_ack) {
        memcpy(font_ack, "OK ", 3);
        result = usb_font_install(&s_bound_card, &item, free_bytes, font_ack + 3, buffer, BLOCK_BYTES,
                                  receive, &transfer);
    } else {
        result = gb_store_install(&item, free_bytes, buffer, BLOCK_BYTES, receive, &transfer, NULL);
    }
    free(buffer);
    // 中断后只接受重新握手，禁止将余下的二进制内容视作命令。
    // After an interrupted block require a fresh handshake before accepting new commands.
    if (result == GB_STORE_TIMEOUT) reset_session();
    return result;
}

// WALL <slot> <allow overwrite 0/1> <sha256>. 长度由屏幕决定，命令不能指定路径或大小。
// Image dimensions are fixed. The sender cannot supply a path or byte count.
static int wall(const char *token, char *args, char response[68]) {
    char *flag = strchr(args, ' ');
    int slot;
    if (!flag) return GB_STORE_INVALID;
    *flag++ = 0;
    if (!wall_slot_parse(args, &slot) ||
        strlen(flag) != 66 || (*flag != '0' && *flag != '1') || flag[1] != ' ') return GB_STORE_INVALID;
    // 设备上删除旧图后，即使下一编号没变，也须先刷新网页清单再写。
    // Reject stale appends even if a deletion left the next ID unchanged.
    if (slot > USB_WALL_LEGACY_SLOTS && *flag == '1') return GB_STORE_INVALID;
    if (*flag == '0' && (slot > USB_WALL_LEGACY_SLOTS || slot == s_wall_next)) {
        int count, next;
        if (!usb_wall_inventory(&count, &next)) return GB_STORE_IO;
        if (count != s_wall_count || next != s_wall_next || slot != next) return GB_STORE_CONFLICT;
    }
    uint64_t capacity, free_bytes;
    if (esp_vfs_fat_info("/sdcard", &capacity, &free_bytes) != ESP_OK) return GB_STORE_IO;
    char *buffer = malloc(BLOCK_BYTES);
    if (!buffer) return GB_STORE_IO;
    transfer_t transfer = {.token = token, .deadline = now_ms() + TRANSFER_MS};
    memcpy(response, "OK ", 3);
    int result = usb_wall_install(&s_bound_card, free_bytes, slot, *flag == '1', flag + 2,
                                  response + 3, buffer, BLOCK_BYTES, receive, &transfer);
    free(buffer);
    if (!result) wallpaper_catalog_changed();
    if (result == GB_STORE_TIMEOUT) reset_session();
    return result;
}

static bool dispatch(bool busy) {
    if (s_len < 25 || strncmp(s_cmd, "GLINT1 ", 7) || s_cmd[23] != ' ') return false;
    char *token = s_cmd + 7;
    for (int i = 0; i < TOKEN_LEN; ++i) if (digit(token[i]) < 0) return false;
    token[TOKEN_LEN] = 0;
    char *cmd = s_cmd + 24;
    if (!strcmp(cmd, "HELLO")) {
        reset_session();
        s_handshake = reply(token, "READY");
        return s_handshake;
    }
    if (!s_handshake) return false;
    if (busy) { reply(token, "ERROR BUSY"); return false; }
    read_pico_sd_info_t card;
    // 第一次成功列目录后绑定该卡。即使新卡有同名游戏也不能沿用旧清单操作。
    // Bind the first successful inventory to this mount, even when another card has identical titles.
    bool listing = !strcmp(cmd, "LIST");
    if (read_pico_sd_get_info(&card) != ESP_OK || !card.mounted ||
        (!s_bound_card.mounted && !listing) ||
        (s_bound_card.mounted && (card.mount_generation != s_bound_card.mount_generation ||
                                card.presence_generation != s_bound_card.presence_generation))) {
        reset_session();
        reply(token, "ERROR NO_CARD");
        return false;
    }
    int result;
    if (listing) {
        result = inventory(token, &card);
        if (result == 0) {
            s_bound_card = card;
            return true;
        }
    } else if (!strncmp(cmd, "PUT ", 4)) result = put(token, cmd + 4, NULL);
    else if (!strncmp(cmd, "WALL ", 5) || !strncmp(cmd, "FONT ", 5)) {
        char response[68];
        result = cmd[0] == 'F' ? put(token, cmd + 5, response) : wall(token, cmd + 5, response);
        if (!result) { reply(token, response); return true; }
    } else if (!strncmp(cmd, "REMOVE ", 7)) result = gb_store_remove(cmd + 7);
    else result = GB_STORE_INVALID;
    if (result == GB_STORE_CARD) reset_session();
    reply(token, result_text(result));
    return true;
}

bool usb_games_poll(bool busy) {
    if (!s_ready) return false;
    if (!usb_serial_jtag_is_connected()) { reset_session(); s_len = 0; return false; }
    // 无数据即返回。头部只收单行 ASCII，串口噪音或超长命令整行丢弃。
    // Poll once when idle. Drop an entire noisy or oversized header through its newline.
    for (int i = 0; i < MAX_COMMAND + 2; ++i) {
        unsigned char c;
        if (usb_serial_jtag_read_bytes(&c, 1, 0) != 1) break;
        if (c == '\n') {
            bool handled = false;
            if (s_len && s_len < MAX_COMMAND) {
                s_cmd[s_len] = 0;
                handled = dispatch(busy);
            }
            s_len = 0;
            if (handled) return true;
        } else if (s_len < MAX_COMMAND) {
            if (c < 32 || c > 126) s_len = MAX_COMMAND;
            else s_cmd[s_len++] = c;
        }
    }
    return false;
}
