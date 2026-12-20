// SPDX-License-Identifier: Apache-2.0
// FAT 上交替写入，掉电时保留最近一次有效记录。/ Alternate files on FAT to preserve the last good save.
#include "gb_save.h"
#include "core.h"
#include "esp_rom_crc.h"
#include "gb_store.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    char magic[4];
    char id[64];
    uint32_t serial;
    uint32_t size;
    uint32_t crc;
} save_header_t;

typedef char save_path_t[sizeof(GB_STORE_DIR) + 70];

bool gb_same_card(const read_pico_sd_info_t *card) {
    read_pico_sd_info_t now;
    return card->mounted && read_pico_sd_get_info(&now) == ESP_OK && now.mounted &&
           now.mount_generation == card->mount_generation &&
           now.presence_generation == card->presence_generation;
}

static bool valid_save(const gb_save_t *save) {
    return save->size && save->size <= INK_GB_SRAM && !save->id[64] &&
           strspn(save->id, "0123456789abcdef") == 64 && gb_same_card(&save->card);
}

static void slot_path(save_path_t path, const gb_save_t *save, int slot) {
    snprintf(path, sizeof(save_path_t), GB_STORE_DIR "/%.64s.sa%c", save->id, '0' + slot);
}

static uint32_t header_crc(const save_header_t *h) {
    return esp_rom_crc32_le(0, (const uint8_t *)h, offsetof(save_header_t, crc));
}

// 比较两份存档时分块校验，避免在内存中复制整块存档。
// Validate in chunks when comparing slots to avoid a second full RAM buffer.
static gb_save_result_t read_slot(const gb_save_t *save, int slot, save_header_t *h, uint8_t *ram) {
    save_path_t path;
    slot_path(path, save, slot);
    if (!gb_same_card(&save->card)) return GB_SAVE_ERROR;
    FILE *fp = fopen(path, "rb");
    if (!fp) return errno == ENOENT ? GB_SAVE_EMPTY : GB_SAVE_ERROR;
    bool ok = fread(h, sizeof(*h), 1, fp) == 1 && !memcmp(h->magic, "GBS1", 4) &&
              !memcmp(h->id, save->id, 64) && h->size == save->size && h->serial;
    uint8_t chunk[512];
    uint32_t crc = ok ? header_crc(h) : 0;
    for (size_t off = 0; ok && off < save->size; off += sizeof(chunk)) {
        size_t n = save->size - off;
        if (n > sizeof(chunk)) n = sizeof(chunk);
        uint8_t *data = ram ? ram + off : chunk;
        ok = fread(data, 1, n, fp) == n;
        if (ok) crc = esp_rom_crc32_le(crc, data, n);
    }
    ok = ok && crc == h->crc && fgetc(fp) == EOF && !ferror(fp);
    return fclose(fp) == 0 && ok && gb_same_card(&save->card) ? GB_SAVE_OK : GB_SAVE_ERROR;
}

gb_save_result_t gb_save_load(gb_save_t *save, uint8_t *ram) {
    if (!valid_save(save)) return GB_SAVE_ERROR;
    save_header_t heads[2];
    gb_save_result_t a = read_slot(save, 0, &heads[0], NULL);
    gb_save_result_t b = read_slot(save, 1, &heads[1], NULL);
    if (!gb_same_card(&save->card)) return GB_SAVE_ERROR;
    if (a == GB_SAVE_EMPTY && b == GB_SAVE_EMPTY) {
        save->slot = -1;
        save->serial = 0;
        return GB_SAVE_EMPTY;
    }
    if (a != GB_SAVE_OK && b != GB_SAVE_OK) return GB_SAVE_ERROR;
    int slot = a != GB_SAVE_OK || (b == GB_SAVE_OK && heads[1].serial > heads[0].serial);
    save_header_t actual;
    if (read_slot(save, slot, &actual, ram) != GB_SAVE_OK ||
        memcmp(&actual, &heads[slot], sizeof(actual))) return GB_SAVE_ERROR;
    save->serial = actual.serial;
    save->slot = slot;
    return a == GB_SAVE_ERROR || b == GB_SAVE_ERROR ? GB_SAVE_BACKUP : GB_SAVE_OK;
}

bool gb_save_write(gb_save_t *save, const uint8_t *ram) {
    if (!valid_save(save) || save->serial == UINT32_MAX) return false;
    save_header_t h = {.magic={'G','B','S','1'}, .serial=save->serial + 1, .size=save->size};
    memcpy(h.id, save->id, sizeof(h.id));
    h.crc = esp_rom_crc32_le(header_crc(&h), ram, h.size);
    int slot = save->slot == 0 ? 1 : 0;
    save_path_t path;
    slot_path(path, save, slot);
    if (!gb_same_card(&save->card)) return false;
    FILE *fp = fopen(path, "wb");
    if (!fp) return false;
    bool ok = gb_same_card(&save->card) && fwrite(&h, sizeof(h), 1, fp) == 1 &&
              fwrite(ram, 1, h.size, fp) == h.size;
    if (fclose(fp) || !ok || !gb_same_card(&save->card)) return false;
    save_header_t actual;
    if (read_slot(save, slot, &actual, NULL) != GB_SAVE_OK ||
        memcmp(&actual, &h, sizeof(h))) return false;
    save->serial = h.serial;
    save->slot = slot;
    return true;
}
