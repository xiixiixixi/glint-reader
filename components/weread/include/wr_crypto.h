/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书协议用的 MD5 与 SHA-256。纯 C、无平台依赖，主机测试与设备共用同一份。
 * MD5 and SHA-256 for the WeRead protocol. Portable C shared by host tests and the device.
 */

#pragma once

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t state[4];
    uint64_t bits;
    uint8_t buf[64];
    size_t len;
} wr_md5_t;

typedef struct {
    uint32_t state[8];
    uint64_t bits;
    uint8_t buf[64];
    size_t len;
} wr_sha256_t;

void wr_md5_init(wr_md5_t* ctx);
void wr_md5_update(wr_md5_t* ctx, const void* data, size_t len);
void wr_md5_final(wr_md5_t* ctx, uint8_t digest[16]);

void wr_sha256_init(wr_sha256_t* ctx);
void wr_sha256_update(wr_sha256_t* ctx, const void* data, size_t len);
void wr_sha256_final(wr_sha256_t* ctx, uint8_t digest[32]);

/// 小写十六进制，out 需 2*len+1 字节。/ Lowercase hex; out needs 2*len+1 bytes.
void wr_hex(const uint8_t* data, size_t len, char* out);
void wr_md5_hex(const void* data, size_t len, char out[33]);
void wr_sha256_hex(const void* data, size_t len, char out[65]);

#ifdef __cplusplus
}
#endif
