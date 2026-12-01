/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书接口的 JSON 响应解析：登录、书架、阅读页初始状态、TXT 章节明文。
 * 基于 cJSON，纯 C，主机测试与设备共用同一份。
 *
 * JSON response parsing for WeRead endpoints: login, shelf, reader page state
 * and TXT chapter content. Built on cJSON; portable C shared by host tests
 * and the device.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define WR_BOOK_ID_MAX 48
#define WR_TITLE_MAX 192
#define WR_AUTHOR_MAX 128
#define WR_CHAPTER_TITLE_MAX 160
#define WR_TOKEN_MAX 64
#define WR_COOKIE_MAX 384
#define WR_PSVTS_MAX 64

/// 解析 JSON 对象并取 errCode（兼容 errcode）；不是对象时返回 false。
/// Parse a JSON object and read errCode (also errcode); false when it is not an object.
bool wr_json_error_code(const char* body, size_t len, int* err_code);

typedef struct {
    bool parsed; ///< 响应是 JSON 对象。/ The response is a JSON object.
    bool succeed; ///< 已确认登录。/ Login confirmed.
    char vid[WR_COOKIE_MAX]; ///< 网页账号 ID。/ Web account ID.
    char token[WR_COOKIE_MAX]; ///< 登录票据。/ Login token.
    char logic_code[64]; ///< 未确认时的原因码。/ Reason code while unconfirmed.
    int err_code;
} wr_login_info_t;

/// 取扫码登录会话 ID：GET /api/auth/getLoginUid。
/// Read the QR login session ID: GET /api/auth/getLoginUid.
bool wr_parse_login_uid(const char* body, size_t len, char* uid, size_t cap);

/// 轮询扫码结果：GET /api/auth/getLoginInfo。
/// Poll the QR scan result: GET /api/auth/getLoginInfo.
bool wr_parse_login_info(const char* body, size_t len, wr_login_info_t* out);

/// 解析阅读回执，只有成功标记或有效同步键才算确认。/ Read an acknowledgment from a success flag or a valid sync key.
bool wr_parse_read_ack(const char* body, size_t len, int* err_code, bool* confirmed);

/// 云端进度（getProgress 的响应）。/ Cloud progress, from a getProgress response.
typedef struct {
    uint32_t percent_x100; ///< 全书百分比 × 100。/ Whole-book percent × 100.
    char chapter_uid[40];
    uint32_t chapter_offset;
    uint32_t update_time;
    bool has_chapter_offset;
    bool has_chapter_idx;
    uint32_t chapter_idx;
} wr_cloud_progress_t;

/// 从 getProgress 的响应里找出这本书的云端进度；没找到返回 false。
/// Find the book's cloud progress in a getProgress response; false when it is not there.
bool wr_parse_cloud_progress(const char* body, size_t len, const char* book_id, wr_cloud_progress_t* out);

/// 按北京时间把 Unix 秒换算到自然日。/ Convert Unix seconds to a Beijing calendar day.
uint32_t wr_beijing_day(uint32_t unix_seconds);
/// 按北京时间从本周统计中取一天的秒数。/ Extract one Beijing day's seconds from weekly statistics.
bool wr_parse_reading_today(const char* body, size_t len, uint32_t day, uint64_t* seconds);

typedef struct {
    char book_id[WR_BOOK_ID_MAX];
    char title[WR_TITLE_MAX];
    char author[WR_AUTHOR_MAX];
    uint32_t read_update_time; ///< 最近阅读的 Unix 秒。/ Unix seconds of the last read.
    /// 以下来自响应里的 bookProgress，缺失时 progress 大于 100。
    /// The fields below come from bookProgress in the response; progress exceeds 100 when absent.
    uint32_t progress; ///< 全书百分比 0..100。/ Whole-book percentage, 0..100.
    uint64_t chapter_uid;
    uint32_t chapter_offset;
    uint32_t update_time;
} wr_shelf_book_t;

/// 解析 GET /web/shelf/sync。数组由 malloc 分配，调用方 free。
/// Parse GET /web/shelf/sync. The array is malloc'ed; the caller frees it.
bool wr_parse_shelf(const char* body, size_t len, wr_shelf_book_t** books, size_t* count);

/// JSON 对象是否含有指定键。/ Whether a JSON object has the given key.
bool wr_json_has_key(const char* body, size_t len, const char* key);

typedef struct {
    uint64_t uid;
    uint32_t idx;
    uint32_t words;
    bool paid; ///< 需要购买或未解锁。/ Requires purchase or is locked.
    char title[WR_CHAPTER_TITLE_MAX];
} wr_toc_entry_t;

typedef struct {
    char book_id[WR_BOOK_ID_MAX];
    char title[WR_TITLE_MAX];
    char author[WR_AUTHOR_MAX];
    bool txt_format; ///< 网文 TXT，否则为出版书 XHTML。/ Web-novel TXT; otherwise published-book XHTML.
    uint32_t total_words;
    char psvts[WR_PSVTS_MAX];
    char pclts[WR_PSVTS_MAX]; ///< 空串表示无。/ Empty when absent.
    char token[WR_TOKEN_MAX]; ///< 空串表示用默认票据。/ Empty selects the default token.
} wr_book_info_t;

/// 解析阅读页 HTML 里的 window.__INITIAL_STATE__：书信息、票据与目录。
/// toc 容量 cap，*count 为实际章数（可能大于 cap，此时只填前 cap 章）。
/// Parse window.__INITIAL_STATE__ from the reader page: book info, tickets and TOC.
/// toc holds cap entries; *count is the real chapter count and may exceed cap.
bool wr_parse_reader_page(
    const char* html, size_t len, wr_book_info_t* info, wr_toc_entry_t* toc, size_t cap, size_t* count
);

/// 取 TXT 章节明文：e_0 返回的 JSON 里的 content。复制到 out（容量 cap），返回 false 表示无明文。
/// Read TXT chapter content from the e_0 JSON. Copies to out (cap bytes); false when absent.
bool wr_parse_txt_content(const char* body, size_t len, char* out, size_t cap, size_t* out_len);

/// 响应是否只有空对象 {}。/ Whether the response is just the empty object {}.
bool wr_is_empty_object(const char* body, size_t len);

/// 把字符串复制并截断到 UTF-8 边界。/ Copy a string, truncating on a UTF-8 boundary.
void wr_copy_text(char* dst, size_t cap, const char* src);

#ifdef __cplusplus
}
#endif
