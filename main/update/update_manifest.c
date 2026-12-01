/* SPDX-License-Identifier: Apache-2.0 */
#include "update_manifest.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

static bool version_parts(const char* text, uint32_t parts[3]) {
    if (!text || *text++ != 'v') return false;
    for (size_t i = 0; i < 3; ++i) {
        const char* start = text;
        uint32_t n = 0;
        while (*text >= '0' && *text <= '9') {
            unsigned digit = (unsigned)(*text++ - '0');
            if (n > (UINT32_MAX - digit) / 10) return false;
            n = n * 10 + digit;
        }
        if (text == start || (text - start > 1 && *start == '0')) return false;
        parts[i] = n;
        if (i != 2 && *text++ != '.') return false;
    }
    return *text == '\0';
}

bool update_version_compare(const char* left, const char* right, int* result) {
    uint32_t a[3], b[3];
    if (!result || !version_parts(left, a) || !version_parts(right, b)) return false;
    *result = 0;
    for (size_t i = 0; i < 3; ++i) {
        if (a[i] != b[i]) {
            *result = a[i] > b[i] ? 1 : -1;
            break;
        }
    }
    return true;
}

static int lower_hex(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

bool update_manifest_parse(const char* json, size_t bytes, update_release_t* release) {
    if (!json || !release || !bytes || bytes > 2048 || memchr(json, 0, bytes)) return false;
    const char* end = NULL;
    cJSON* root = cJSON_ParseWithLengthOpts(json, bytes, &end, false);
    while (end && end < json + bytes && (*end == ' ' || *end == '\n' || *end == '\r' || *end == '\t')) ++end;
    const char* board = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "board"));
    const char* version = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "version"));
    const char* hash = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(root, "sha256"));
    const cJSON* size = cJSON_GetObjectItemCaseSensitive(root, "size");
    update_release_t value = {0};
    uint32_t parts[3];
    bool valid = cJSON_IsObject(root) && end == json + bytes && board && strcmp(board, "read-pico-esp32s3") == 0 &&
                 version && strlen(version) < sizeof(value.version) && version_parts(version, parts) &&
                 cJSON_IsNumber(size) && size->valuedouble >= 288 && size->valuedouble <= UPDATE_SLOT_BYTES &&
                 size->valuedouble == size->valueint && hash && strlen(hash) == 64;
    if (valid) {
        for (size_t i = 0; i < sizeof(value.sha256); ++i) {
            int high = lower_hex(hash[2 * i]), low = lower_hex(hash[2 * i + 1]);
            if (high < 0 || low < 0) { valid = false; break; }
            value.sha256[i] = (uint8_t)((high << 4) | low);
        }
        if (valid) {
            strcpy(value.version, version);
            value.size = (uint32_t)size->valueint;
            *release = value;
        }
    }
    cJSON_Delete(root);
    return valid;
}
