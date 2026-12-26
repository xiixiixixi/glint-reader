/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 有线传输共用读回校验。/ Read-back verification for wired transfers.
 * 冻结：只校验原挂载和原卡，不能依据接收缓冲直接返回成功。
 * Frozen: verify the original mount and card. Never accept the receive buffer alone.
 */
#pragma once

#include "gb_store.h"
#include "psa/crypto.h"
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static const char usb_digest_hex[] = "0123456789abcdef";

static inline bool usb_same_card(const read_pico_sd_info_t *card) {
    read_pico_sd_info_t now;
    return read_pico_sd_get_info(&now) == ESP_OK && now.mounted &&
        now.mount_generation == card->mount_generation && now.presence_generation == card->presence_generation;
}

static inline bool usb_digest_valid(const char *digest) {
    return digest && strlen(digest) == 64 && strspn(digest, usb_digest_hex) == 64;
}

// 哈希总是从已关闭再重新打开的文件计算。/ Hash only the file reopened from the card.
static inline int usb_readback(const read_pico_sd_info_t *card, const char *path, size_t length,
                               const char *expected, char digest[65], char *buffer, size_t capacity) {
    if (!length || !capacity) return GB_STORE_INVALID;
    if (!usb_same_card(card)) return GB_STORE_CARD;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return GB_STORE_IO;
    int rc = GB_STORE_IO;
    unsigned char bytes[32];
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    if (psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS)
        goto done;
    for (size_t left = length; left;) {
        size_t n = left < capacity ? left : capacity;
        if (!usb_same_card(card) || read(fd, buffer, n) != (ssize_t)n) goto done;
        if (psa_hash_update(&hash, (const uint8_t *)buffer, n) != PSA_SUCCESS) goto done;
        left -= n;
    }
    if (read(fd, buffer, 1) != 0) goto done;
    size_t count = 0;
    if (psa_hash_finish(&hash, bytes, sizeof(bytes), &count) != PSA_SUCCESS || count != sizeof(bytes))
        goto done;
    for (size_t i = 0; i < sizeof(bytes); ++i) {
        digest[2*i] = usb_digest_hex[bytes[i] >> 4];
        digest[2*i+1] = usb_digest_hex[bytes[i] & 15];
    }
    digest[64] = 0;
    rc = strcmp(digest, expected) ? GB_STORE_VERIFY : 0;
done:
    psa_hash_abort(&hash);
    if (close(fd)) rc = GB_STORE_IO;
    return usb_same_card(card) ? rc : GB_STORE_CARD;
}
