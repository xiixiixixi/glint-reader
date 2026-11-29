/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书客户端流程：扫码登录、会话续期、书架、阅读页、取章节正文、上报进度与时长。
 * 不直接依赖网络栈，传输、时钟、随机数由平台注入；主机命令行与设备共用同一份。
 *
 * WeRead client flows: QR login, session renewal, shelf, reader page, chapter
 * content, progress and time reports. No network stack dependency: transport,
 * clock and randomness are injected by the platform, so the host CLI and the
 * device share this code.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "wr_parse.h"
#include "wr_proto.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WR_SET_COOKIE_SLOTS 8
#define WR_LOGIN_POLL_MS 8000 ///< 登录长轮询的单次超时；也是取消登录的最长等待。
                              ///< Timeout of one login long-poll; also the longest wait to cancel a login.

typedef enum {
    WR_OK = 0,
    WR_ERR_NET = -1, ///< 连接、超时或 TLS 失败。/ Connection, timeout or TLS failure.
    WR_ERR_AUTH = -2, ///< 未登录或会话过期，需要续期或重新登录。/ Not logged in or expired; renew or log in again.
    WR_ERR_PROTO = -3, ///< 响应与约定不符。/ The response does not match the protocol.
    WR_ERR_STATUS = -4, ///< HTTP 状态码不是 200。/ HTTP status other than 200.
    WR_ERR_UNAVAIL = -5, ///< 章节不可用，或重试后仍为空。/ Chapter unavailable, or still empty after retries.
    WR_ERR_NOMEM = -6,
    WR_ERR_ARG = -7,
    WR_ERR_CANCEL = -8,
    WR_ERR_PENDING = -9, ///< 登录仍在等待扫码。/ Login is still waiting for the scan.
    WR_ERR_CLOCK = -10, ///< 时间尚未同步。/ The clock is not synced yet.
    WR_ERR_IO = -11, ///< 存储读写失败。/ Storage read or write failure.
    WR_ERR_UNCERTAIN = -12, ///< 时长请求可能已生效，不能重发。/ A time report may have applied and must not be replayed.
    WR_ERR_NEEDS_KEY = -13, ///< 微信读书账号尚无可用技能授权。/ The WeRead account has no usable Skills authorization.
} wr_err_t;

/// 一次 HTTP 请求与响应。响应 data 由传输层 malloc（比 len 多一个结尾零），调用方 free。
/// One HTTP exchange. The transport mallocs data (one NUL past len); the caller frees it.
typedef struct {
    const char* method; ///< "GET" 或 "POST"。/ "GET" or "POST".
    const char* url; ///< 完整 URL。/ Full URL.
    const char* referer; ///< NULL 用网页首页。/ NULL selects the site root.
    const char* body; ///< NULL 表示无请求体。/ NULL means no body.
    size_t body_len;
    const char* cookie; ///< NULL 表示不带。/ NULL omits the header.
    const char* auth; ///< Bearer 令牌；设置后不带微信读书专用的 Origin/Referer/Cookie。
                      ///< Bearer token; when set, the WeRead-only Origin/Referer/Cookie headers are omitted.
    const char* x_vid; ///< 微信读书技能授权查询专用账号头。/ Account header for the WeRead Skills key lookup.
    const char* x_skey; ///< 微信读书技能授权查询专用会话头。/ Session header for the WeRead Skills key lookup.
    int timeout_ms; ///< 0 用传输层默认值。/ 0 selects the transport default.
    bool no_replay; ///< 一旦可能发出请求体就禁止重发。/ Do not replay after the body might have been sent.
    bool no_redirect; ///< 含敏感信息的请求禁止重定向和调试转储。/ Do not redirect or dump a sensitive exchange.
    bool no_retry; ///< 可选请求单次尝试，以免占用前台联网队列。/ Try an optional request once to avoid delaying foreground jobs.
    int status; ///< HTTP 状态码；未连上为 0。/ HTTP status; 0 when never connected.
    char* data;
    size_t len;
    char set_cookies[WR_SET_COOKIE_SLOTS][WR_COOKIE_MAX + 32]; ///< "name=value"，空串结束。
                                                                ///< "name=value" entries, ending with an empty slot.
} wr_http_t;

typedef struct wr_session {
    char vid[WR_COOKIE_MAX]; ///< 账号 ID。/ Account ID.
    char skey[WR_COOKIE_MAX]; ///< 会话密钥。/ Session key.
    char rt[WR_COOKIE_MAX]; ///< 续期票据。/ Renewal ticket.
    char fp[24]; ///< 设备指纹，十进制。/ Device fingerprint in decimal.
} wr_session_t;

typedef struct {
    /// 返回 WR_OK 表示 HTTP 往返完成（无论状态码），WR_ERR_NET / WR_ERR_CANCEL 表示未完成。
    /// WR_OK means the exchange completed (any status); WR_ERR_NET / WR_ERR_CANCEL mean it did not.
    int (*http)(wr_http_t* request);
    /// Unix 秒；未同步返回 0。/ Unix seconds; 0 while unsynced.
    uint32_t (*now_s)(void);
    uint32_t (*random)(void);
    /// 会话 Cookie 变化时回调，可为 NULL（设备在这里写 NVS）。
    /// Called when session cookies change; may be NULL (the device saves NVS here).
    void (*session_changed)(const wr_session_t* session);
    /// 日志回调，可为 NULL。/ Log callback; may be NULL.
    void (*log)(const char* fmt, ...);
    /// 置 true 后在下一个检查点中止并返回 WR_ERR_CANCEL，可为 NULL。
    /// Setting true aborts at the next checkpoint with WR_ERR_CANCEL; may be NULL.
    volatile bool* cancel;
} wr_platform_t;

typedef struct {
    wr_book_info_t info;
    wr_toc_entry_t* chapters; ///< malloc 分配。/ malloc'ed.
    size_t chapter_count;
} wr_book_t;

typedef struct {
    const wr_platform_t* platform;
    wr_session_t session;
    char login_uid[64]; ///< 扫码登录会话 ID。/ QR login session ID.
    int auth_failures; ///< 连续鉴权失败次数，用于限制自动续期。/ Consecutive auth failures, bounding automatic renewal.
} wr_client_t;

void wr_client_init(wr_client_t* client, const wr_platform_t* platform, const wr_session_t* session);
/// 已有账号与会话密钥。/ Both an account ID and a session key exist.
bool wr_client_has_session(const wr_client_t* client);
/// 会话 Cookie 请求头的文本形式，不含设备指纹。/ Cookie header text for the session, without the fingerprint.
void wr_client_cookie_header(const wr_client_t* client, char* out, size_t cap);
const char* wr_strerror(wr_err_t err);

/// 取登录会话并生成二维码内容 https://weread.qq.com/web/confirm?uid=…。
/// Start a QR login; qr_url receives https://weread.qq.com/web/confirm?uid=….
wr_err_t wr_login_begin(wr_client_t* client, char* qr_url, size_t cap);
/// 轮询一次扫码结果：WR_OK 已登录，WR_ERR_PENDING 仍在等待。
/// Poll the scan once: WR_OK when logged in, WR_ERR_PENDING while waiting.
wr_err_t wr_login_poll(wr_client_t* client);
/// POST /web/login/renewal，刷新会话 Cookie。/ POST /web/login/renewal to refresh session cookies.
wr_err_t wr_session_renew(wr_client_t* client);

/// 拉书架的原始响应；body 由 malloc 分配，调用方 free。
/// Fetch the raw shelf response; body is malloc'ed and the caller frees it.
wr_err_t wr_shelf_fetch(wr_client_t* client, char** body, size_t* len);
/// 同步并解析书架。数组 malloc 分配，调用方 free。/ Sync and parse the shelf. The array is malloc'ed; the caller frees it.
wr_err_t wr_shelf_sync(wr_client_t* client, wr_shelf_book_t** books, size_t* count);

/// 阅读页 URL：/web/reader/{e(book)}k{e(chapter)}；chapter_uid 为 NULL 时不含章节。
/// Reader page URL: /web/reader/{e(book)}k{e(chapter)}; the chapter part is omitted when NULL.
void wr_reader_url(const char* book_id, const char* chapter_uid, char* out, size_t cap);

/// 拉阅读页，得到书信息、目录与票据。book 的章节由 malloc 分配，用 wr_book_free 释放。
/// Fetch the reader page for book info, TOC and tickets. Chapters are malloc'ed; free with wr_book_free.
wr_err_t wr_book_load(wr_client_t* client, const char* book_id, wr_book_t* book);
/// 重新拉某一章的阅读页，只更新票据。/ Refetch one chapter's reader page to refresh the tickets only.
wr_err_t wr_book_refresh(wr_client_t* client, wr_book_t* book, const char* chapter_uid);
/// 读回云端进度。/ Read the cloud progress back.
wr_err_t wr_progress_fetch(wr_client_t* client, const char* book_id, wr_cloud_progress_t* out);
/// 只读微信读书云端今天的阅读与收听总秒数。/ Read today's account-wide reading and listening seconds.
wr_err_t wr_reading_today_fetch(wr_client_t* client, uint32_t* day, uint64_t* seconds);
/// 预留目录容量，供分批填充章节时使用。/ Reserve TOC capacity for filling chapters in batches.
bool wr_book_reserve(wr_book_t* book, size_t count);
void wr_book_free(wr_book_t* book);

/// 取第 index 章的纯文本（UTF-8，换行分段）。text 由 malloc 分配，调用方 free。
/// Load chapter index as plain text (UTF-8, newline-separated). text is malloc'ed; the caller frees it.
wr_err_t wr_chapter_load(wr_client_t* client, wr_book_t* book, size_t index, char** text, size_t* text_len);

/// 上报进度与时长；report=false 为进书登记。/ Report progress and reading time; report=false registers entering.
wr_err_t wr_read_report(wr_client_t* client, const wr_read_params_t* params);

/// 供 CLI 调试：把本章所有响应落盘到目录。/ Debug aid for the CLI: dump this chapter's responses to a directory.
void wr_client_set_dump_dir(const char* dir);

#ifdef __cplusplus
}
#endif
