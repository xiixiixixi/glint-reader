/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define UPDATE_VERSION_CAP 32
#define UPDATE_SLOT_BYTES (4u * 1024u * 1024u)

typedef struct {
    char version[UPDATE_VERSION_CAP];
    uint32_t size;
    uint8_t sha256[32];
} update_release_t;

bool update_version_compare(const char* left, const char* right, int* result);
bool update_manifest_parse(const char* json, size_t bytes, update_release_t* release);
