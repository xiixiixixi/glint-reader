/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书功能的对外接口：页面与原厂阅读器的钩子只用这一层。
 *
 * 线程约定：以下函数全部由界面线程（主循环）调用。后台任务只负责联网与内存运算，
 * 不碰 TF 卡——这份固件的文件系统不可重入，卡上读写一律留在界面线程。
 *
 * Public interface of the WeRead feature; the page and the stock reader hooks
 * use only this layer.
 *
 * Threading: every function below runs on the UI thread (the main loop). The
 * worker task does networking and in-memory work only and never touches the
 * TF card: this firmware's filesystem is not reentrant, so card I/O stays on
 * the UI thread.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#include "wr_parse.h"
#include "wr_store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WR_CARD_DIR "/sdcard/weread" ///< 索引、待上传表与书架缓存。/ Index files, pending reports and the shelf cache.
#define WR_BOOKS_DIR "/sdcard/books" ///< 原厂书架扫描的目录。/ The directory the stock shelf scans.
#define WR_PENDING_PATH WR_CARD_DIR "/pending.bin"
#define WR_SHELF_CACHE WR_CARD_DIR "/shelf.json"

typedef enum {
    WR_STATE_OFF, ///< 后台尚未启动。/ The worker has not started.
    WR_STATE_NO_WIFI, ///< 没有保存的 WiFi。/ No saved Wi-Fi.
    WR_STATE_CONNECTING, ///< 正在连接网络。/ Connecting.
    WR_STATE_LOGIN, ///< 等待扫码登录。/ Waiting for the QR scan.
    WR_STATE_READY, ///< 已登录可用。/ Logged in and usable.
    WR_STATE_EXPIRED, ///< 登录已过期，需要重新扫码。/ Login expired; scan again.
    WR_STATE_ERROR, ///< 网络或其它错误，见状态文字。/ Network or other error; see the status text.
} weread_state_t;

typedef enum {
    WR_JOB_NONE,
    WR_JOB_RUNNING,
    WR_JOB_DONE, ///< 至少写入了部分章节。/ At least some chapters were written.
    WR_JOB_FAILED, ///< 一章也没写入。/ No chapter was written.
} wr_job_state_t;

typedef struct {
    wr_job_state_t state;
    wr_err_t error; ///< FAILED 或带失败章节时的原因。/ Reason when failed or when chapters were skipped.
    char book_id[WR_BOOK_ID_MAX];
    char book_title[96];
    char txt_path[WR_PATH_MAX]; ///< DONE 时的书文件。/ The book file when done.
    uint32_t total; ///< 总章数。/ Total chapters.
    uint32_t fetched; ///< 后台已取回。/ Fetched by the worker.
    uint32_t written; ///< 已写入卡上。/ Written to the card.
    uint32_t failed; ///< 取回失败的章节，多为未购买。/ Chapters that failed to fetch, mostly unpurchased.
} wr_download_t;

/* ---- 页面 / Page ---- */

/// 进页：启动后台、上传离线攒下的进度并刷新书架。
/// Enter the page: start the worker, upload offline progress and refresh the shelf.
void weread_page_enter(void);
/// 离页：停止下载和扫码等待，在途上传自行完成。
/// Leave the page: stop downloads and QR polling. An in-flight upload finishes on its own.
void weread_page_exit(void);
/// TF 卡失效：停止下载并清空书架显示。/ Card lost: stop any download and clear the shelf display.
void weread_page_media_lost(void);
/// 界面线程每轮调用：把后台取回的章节落盘、应用上传结果。返回 true 表示状态变了需要重绘。
/// Call every UI loop: write fetched chapters to the card and apply upload results. True when a redraw is needed.
bool weread_page_tick(void);
/// 微信读书后台是否持有无线驱动。此时刷屏要用「批量读写」的行缓冲余量（同传书页），否则会欠载清屏重画。
/// Whether the WeRead worker holds the radio driver. Presents use the bulk-I/O scan margin meanwhile
/// (as the Transfer page does); without it the scan underruns and the panel is cleared and redrawn.
bool weread_net_is_up(void);

/// 复用唯一网络任务运行不需要微信登录的下载。回调在后台收到联网结果，绝不访问存储卡。
/// Run a download without WeRead login on the shared network worker. The callback gets the connection result and must never touch the card.
typedef void (*weread_network_job_t)(void* context, esp_err_t connection);
bool weread_network_job_start(weread_network_job_t job, void* context);
/// 中断此任务的连接等待，已接受的回调仍会运行一次。/ Interrupt connection setup for this job; an accepted callback still runs exactly once.
void weread_network_job_cancel(void* context);
/// 在内部栈上执行闪存操作。/ Run a flash operation on an internal stack and wait for completion.
bool weread_net_run_on_flash_stack(void (*run)(void*), void* context);

weread_state_t weread_state(void);
/// 最近一次状态文字，界面直接显示。/ The latest status text for the page to show.
void weread_status_text(char* out, size_t cap);
/// 当前是否有登录会话。/ Whether a login session exists.
bool weread_has_session(void);

/* ---- 登录 / Login ---- */

/// 开始扫码登录；后台忙于其它任务或没有 WiFi 时返回 false。
/// Start a QR login; false while the worker is busy or without Wi-Fi.
bool weread_login_start(void);
void weread_login_cancel(void);
/// 等待扫码期间返回 true 并填入二维码内容。/ True while waiting for the scan, with the QR content.
bool weread_login_qr(char* url, size_t cap);
int weread_login_seconds_left(void);
/// 退出登录并清除保存的会话。/ Log out and erase the saved session.
void weread_logout(void);

/* ---- 书架 / Shelf ---- */

/// 只读快照，仅界面线程访问；后台换新表时旧指针在下一次 weread_page_tick 前仍然有效。
/// Read-only snapshot for the UI thread; it stays valid until the next weread_page_tick replaces it.
const wr_shelf_book_t* weread_shelf(size_t* count);
void weread_shelf_refresh(void);
/// 重新扫描卡上已下载的书；进页与下载完成后调用。
/// Rescan the downloaded books on the card; call on entering and after a download.
void weread_cached_rescan(void);
/// 这本书已下载时返回 true 并给出 TXT 路径。/ True with the TXT path when the book is on the card.
bool weread_cached_path(const char* book_id, char* out, size_t cap);

/* ---- 下载 / Download ---- */

/// 开始下载整本书；未登录、后台忙或卡不可用时返回 false。
/// Download the whole book; false when logged out, busy or without a card.
bool weread_download_start(const wr_shelf_book_t* book);
void weread_download_cancel(void);
/// 有下载任务（进行中或刚结束）时返回 true。/ True while a download runs or has just finished.
bool weread_download_info(wr_download_t* out);
void weread_download_clear(void);

typedef struct {
    uint64_t confirmed_seconds;
    uint64_t pending_seconds;
    uint64_t unconfirmed_seconds;
    bool pending_position;
    bool uploading;
} weread_sync_stats_t;

/// 仅界面线程调用，结算已收到的回执；无可读取的存储卡时返回 false。
/// UI thread only: reconcile completed uploads; return false if storage is unavailable.
bool weread_sync_stats(weread_sync_stats_t* out);

typedef enum {
    WR_CLOUD_TODAY_IDLE,
    WR_CLOUD_TODAY_LOADING,
    WR_CLOUD_TODAY_READY,
    WR_CLOUD_TODAY_UNAVAILABLE,
    WR_CLOUD_TODAY_LOGIN,
    WR_CLOUD_TODAY_NEEDS_KEY,
} weread_cloud_today_state_t;

/// 仅界面线程调用。按需异步刷新；可以定期调用，内部限制频率。
/// UI thread only. Queue an asynchronous refresh when due; periodic callers are rate-limited.
void weread_cloud_today_refresh(void);
/// 读取缓存状态；只有 READY 表示有今天的云端读数。/ Read the cached state; only READY supplies today's cloud total.
weread_cloud_today_state_t weread_cloud_today(uint64_t* seconds);

/* ---- 阅读器钩子 / Reader hooks ---- */

typedef enum {
    WR_RESUME_NONE, WR_RESUME_LOADING, WR_RESUME_SAME, WR_RESUME_AVAILABLE,
    WR_RESUME_OFFLINE, WR_RESUME_UNMAPPED, WR_RESUME_LOCAL_NEWER,
} weread_resume_state_t;

typedef struct {
    uint32_t txt_offset;
    uint32_t percent_x100;
    uint32_t chapter_idx;
    uint32_t update_time;
} weread_reader_cloud_t;

/// 云位置只作提示；选择后才移页。/ Only the reader applies a suggested position.
weread_resume_state_t weread_reader_cloud(weread_reader_cloud_t* out);
void weread_reader_sync_refresh(void);
void weread_reader_accept_cloud(void);
void weread_reader_keep_local(void);
/// UI 线程为后台上报保存单笔发送标记与回执。/ UI thread journals each outgoing time report and receipt.
void weread_sync_pump(void);

/// 打开一本书时调用。是微信读书下载的书则开始计时并触发上传，返回 true。
/// Called when a book opens. A WeRead download starts time tracking and an upload; returns true.
bool weread_reader_open(const char* txt_path, uint32_t txt_size);
/// 阅读器每轮调用；reading 表示正文正在显示。
/// Called every reader loop; reading means the body text is shown.
void weread_reader_tick(int64_t now_ms, bool reading);
/// 阅读位置变化：chapter_offset 是原厂解析器的章起点文件偏移，byte_off 是章内偏移。
/// Position changed: chapter_offset is the stock parser's chapter start, byte_off the offset inside it.
void weread_reader_position(uint32_t chapter_offset, uint32_t byte_off);
/// 离开阅读器：落盘并上传，不等上传完成。/ Leaving the reader: save and start the upload without waiting for it.
void weread_reader_close(void);
/// 关机前等在途上传的最长时间。/ How long to wait for an in-flight upload before powering down.
#define WR_UPLOAD_WAIT_MS 8000
/// 锁屏或关机前由主循环调用：等在途上传，最多 ms 毫秒。
/// Called by the main loop before locking or powering down: wait for the in-flight upload, at most ms.
void weread_wait_upload(uint32_t ms);
/// 传书页在启动热点、联网或扫描前轮询，直到后台彻底让出驱动（不阻塞界面）。
/// Poll before starting transfer, joining or scanning; succeeds once the worker releases the entire radio.
bool weread_transfer_radio_acquire(void);
/// 传书页停止驱动后释放请求，也可撤回尚未取得的所有权。/ Release after transfer teardown, or withdraw an unfinished claim.
void weread_transfer_radio_release(void);
/// 保存进度并停用网络，成功才可休眠。/ Checkpoint reading and stop the radio before standby.
bool weread_prepare_standby(void);
/// 普通锁屏前给已联网的待传记录一次短暂的发送机会，再停用网络。
/// Offer pending records a short upload window on a live connection before parking for a normal lock.
bool weread_prepare_reader_lock(void);
/// 慢回执结清后继续锁屏；显式用户操作可撤回本次锁屏。
/// Finish a deferred lock once the radio parks; fresh user input withdraws the lock.
bool weread_poll_reader_lock(bool user_input);
/// 休眠结束后恢复后台任务。/ Release the worker after waking.
void weread_resume_standby(void);
/// 当前打开的是微信读书的书。/ The open book is a WeRead download.
bool weread_reader_active(void);

#ifdef __cplusplus
}
#endif
