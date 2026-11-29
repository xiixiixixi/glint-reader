/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书网页协议的无状态原语：ID 编码、请求签名、请求体、分片解码。
 * 纯 C、无平台依赖，主机测试与设备共用同一份。
 *
 * Stateless WeRead web protocol primitives: ID encoding, request signing,
 * request bodies and shard decoding. Portable C shared by host tests and
 * the device.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WR_HOST "https://weread.qq.com"
#define WR_USER_AGENT \
    "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) " \
    "Chrome/135.0.0.0 Safari/537.36 Edg/135.0.0.0"
#define WR_READER_TOKEN "3c5c8717f3daf09iop3423zafeqoi"

#define WR_ID_MAX 128
#define WR_APP_ID_MAX 48
#define WR_BODY_MAX 2048

/// 网页端的 ID 混淆 _e(value)。out 至少 WR_ID_MAX 字节。
/// Web ID obfuscation _e(value). out holds at least WR_ID_MAX bytes.
bool wr_encode_id(const char* value, char* out, size_t out_size);
/// 网页端的请求签名，小写十六进制。out 至少 17 字节。
/// Web request signature in lowercase hex. out holds at least 17 bytes.
bool wr_sign_query(const char* query, char* out, size_t out_size);
/// 同 encodeURIComponent：只保留 A-Za-z0-9-_.~，其余转大写百分号编码。
/// 返回不含结尾零的长度；容量不足或参数无效返回 (size_t)-1。
/// encodeURIComponent semantics: keep A-Za-z0-9-_.~, uppercase percent-escape the rest.
/// Returns the length without NUL; (size_t)-1 when the buffer is too small or inputs are invalid.
size_t wr_url_encode(const char* value, char* out, size_t out_size);
/// 由 User-Agent 推出的网页端 appId。/ Web appId derived from the User-Agent.
bool wr_web_app_id(const char* user_agent, char* out, size_t out_size);
/// 前 max_codepoints 个码点的 UTF-8 字节长度；遇到非法序列即停。
/// UTF-8 byte length of the first max_codepoints code points; stops at an invalid sequence.
size_t wr_utf8_prefix(const char* s, size_t max_codepoints);
/// pclts 缺失、为空或 "0" 时为 false。/ False when pclts is missing, empty or "0".
bool wr_has_usable_pclts(const char* pclts);
/// 令牌只允许字母数字、'-'、'_'，且非空。/ Tokens allow only alphanumerics, '-' and '_', and must be non-empty.
bool wr_safe_token(const char* value);

/// 正文请求体：POST /web/book/chapter/{e_0|e_1|e_3|t_0|t_1}。r 取 (random%10000) 的平方。
/// Content request body for POST /web/book/chapter/{e_0|e_1|e_3|t_0|t_1}; r is (random%10000) squared.
bool wr_build_content_body(
    const char* book_id, const char* chapter_uid, const char* psvts, uint32_t now, uint32_t random,
    char* out, size_t out_size
);

typedef struct {
    const char* book_id;
    const char* chapter_uid;
    const char* chapter_title; ///< 可为 NULL。/ May be NULL.
    const char* summary; ///< 当前位置的摘要，作为 sm 上报；NULL 时用 chapter_title。
                         ///< Summary of the current position sent as sm; NULL falls back to chapter_title.
    const char* psvts;
    const char* pclts; ///< NULL 或 "0" 表示无。/ NULL or "0" means absent.
    const char* user_agent; ///< NULL 用默认。/ NULL selects the default.
    const char* token; ///< NULL 用默认。/ NULL selects the default.
    uint32_t chapter_idx;
    uint32_t chapter_offset;
    uint32_t progress; ///< 0..100，全书百分比。/ Whole-book percentage, 0..100.
    uint32_t now; ///< Unix 秒。/ Unix seconds.
    uint64_t ts; ///< 毫秒时间戳，仅 report 使用。/ Milliseconds; report only.
    uint32_t rn;
    uint32_t rt; ///< 距上次上报的阅读秒数，0 时省略。/ Reading seconds since the last report; omitted when zero.
    bool report; ///< false 为进书登记，true 为上报进度与时长。
                 ///< false registers entering the reader; true reports progress and time.
} wr_read_params_t;

/// POST /web/book/read 的请求体。/ Request body for POST /web/book/read.
bool wr_build_read_body(const wr_read_params_t* p, char* out, size_t out_size);

/// 由字符交换用的尾部字节算出交换位置，返回个数（偶数），失败返回 0。
/// Swap positions from the trailing bytes; returns an even count, or 0 on failure.
size_t wr_swap_positions(size_t encoded_length, const uint8_t* tail, size_t tail_len, uint32_t out[10]);
/// base64url 解码，忽略非法字符。余 1 个字符视为失败。
/// base64url decode ignoring invalid characters; one leftover character fails.
bool wr_b64url_decode(const uint8_t* in, size_t len, uint8_t* out, size_t cap, size_t* out_len);
/// 在 HTML/JSON 文本流里找 "key":"value"，value 只含字母数字、'-'、'_'。
/// Find "key":"value" in an HTML/JSON stream; the value holds only alphanumerics, '-' and '_'.
bool wr_find_json_string(const uint8_t* data, size_t len, const char* key, char* out, size_t out_size);

/// 分片格式为 <32 位十六进制 MD5><编码正文>，校验前缀与正文是否一致。
/// A shard is <32 hex MD5><encoded body>; verify the prefix against the body.
bool wr_shard_valid(const uint8_t* shard, size_t len);
/// 前 n 个字符是否都是十六进制数字（不分大小写）。/ Whether the first n characters are hex digits, either case.
bool wr_is_hex(const char* s, size_t n);
/// 校验并合并分片，还原字符交换后 base64url 解码。
/// out 容量须不小于全部分片去掉前缀后的总字节数；解码就地完成。
/// Validate and merge shards, undo the swaps, then base64url-decode.
/// out must hold the summed shard bodies; decoding happens in place.
bool wr_decode_shards(
    const uint8_t* const shards[], const size_t lens[], size_t count, uint8_t* out, size_t cap, size_t* out_len
);

#ifdef __cplusplus
}
#endif
