/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书后台任务与阅读器钩子。
 *
 * 分工：后台任务只做联网与内存运算（登录、书架、取章、上传）；所有 TF 卡读写都在界面线程
 * （章节落盘、待上传表、索引、书架缓存）。这份固件的文件系统不可重入，这样分才不会和
 * 字体文件、原厂阅读器抢卡。
 *
 * 线程间只经由 s_shared 交换：持 s_mutex 做短临界区，绝不持锁碰卡。
 *
 * 计时与上报：阅读时只在内存里累计，按位置变化或 15 秒落盘；上传前把待传秒数“领取”到
 * 在途并落盘，传完再结算。于是重启后结果未知的在途秒数直接丢弃——宁可少算，不重复上报。
 *
 * 休眠：界面保存阅读进度后等待后台任务停用网络；未完成的任务醒来后继续处理。
 *
 * WeRead worker task and reader hooks.
 *
 * Split: the worker task does networking and in-memory work only (login, shelf,
 * chapters, uploads); every TF card access stays on the UI thread (writing
 * chapters, pending reports, indexes, the shelf cache). The firmware's
 * filesystem is not reentrant, so this keeps the card from being shared with
 * the font files or the stock reader.
 *
 * Threads exchange data only through s_shared: short critical sections under
 * s_mutex, and never the card while holding it.
 *
 * Time and reports: reading time accumulates in memory and is saved on
 * position changes or every 15 seconds. Before an upload the pending seconds
 * are claimed into in-flight and saved, then settled afterwards. In-flight
 * seconds with an unknown outcome after a restart are dropped: under-count
 * rather than report twice.
 *
 * Standby: the UI checkpoints reading progress and waits for the worker to
 * shut down the radio. The worker handles queued requests after wake.
 */

#include "weread.h"

#include <stdatomic.h>
#include <dirent.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include "cJSON.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include "read_pico_sd.h"
#include "read_pico_transfer.h"
#include "weread_client.h"
#include "wr_crypto.h"
#include "weread_net.h"
#include "wr_mem.h"

#define TAG "weread"

#define WR_NET_IDLE_MS 15000
#define WR_NET_OFF_MS 60000
#define WR_SLEEP_JUMP_MS 3000
#define WR_STANDBY_WAIT_MS 3000
#define WR_STANDBY_UPLOAD_GRACE_MS 1500
#define WR_STANDBY_LOGIN_GRACE_MS 350
#define WR_LOGIN_TIMEOUT_MS (240 * 1000)
#define WR_RT_CHUNK 30 ///< 每次上报的阅读秒数上限，与网页端 30 秒一报的节奏一致。
                      ///< Reading seconds per report, matching the web reader's 30-second cadence.
#define WR_PERSIST_MS 15000
#define WR_READER_LOOKUP_MS (10 * 60 * 1000)
#define WR_CLOUD_REFRESH_MS (5 * 60 * 1000)
#define WR_CLOUD_RETRY_MS (60 * 1000)
#define WR_CLOUD_POST_MIN_MS 10000
#define WR_TICK_CLAMP_MS 5000
#define WR_CACHED_MAX 64

enum {
    REQ_FLUSH = 1u,
    REQ_SHELF = 2u,
    REQ_LOGIN = 4u,
    REQ_DOWNLOAD = 8u,
    REQ_LOGOUT = 16u,
    REQ_CLOUD_TODAY = 32u,
    REQ_NETWORK_JOB = 64u,
    REQ_READER_CLOUD = 128u,
};

typedef enum {
    STANDBY_RUNNING,
    STANDBY_REQUESTED,
    STANDBY_PARKED,
    STANDBY_FAILED,
} standby_state_t;

typedef struct {
    uint32_t generation; ///< 下载批次号；迟到的旧批次章节被界面线程丢弃。
                         ///< Download batch number; the UI thread drops late chapters of an old batch.
    uint32_t index;
    wr_toc_entry_t entry;
    char* text;
    size_t len;
} wr_chapter_item_t;

typedef struct {
    bool position[WR_PENDING_SLOTS];
    bool complete;
    uint64_t confirmed;
    uint64_t unconfirmed;
} wr_flush_receipts_t;

/* ---- 共享区 / Shared state ---- */

static struct {
    uint32_t requests;
    uint32_t active_job;
    weread_network_job_t network_job;
    void* network_context;
    bool network_cancelled;
    standby_state_t standby;
    bool transfer_claim;
    bool cancel_job;
    uint32_t version; ///< 状态或进度有变化时递增，界面据此重绘。/ Bumped on state or progress changes; the page redraws then.
    weread_state_t state;
    char status[96];
    bool has_session;
    char account_tag[33];
    bool login_wanted;
    uint32_t login_generation;
    char login_url[192];
    int64_t login_deadline_ms;
    wr_pending_store_t pending; ///< 上传任务的输入快照。/ Input snapshot for the upload job.
    uint32_t flush_seq;
    uint32_t flush_done;
    wr_flush_receipts_t receipts;
    bool settle_fresh;
    char lookup_book[WR_BOOK_ID_MAX];
    uint32_t lookup_generation;
    weread_resume_state_t lookup_state;
    wr_cloud_progress_t lookup_result;
    char dl_book_id[WR_BOOK_ID_MAX];
    uint32_t dl_generation;
    bool dl_busy; ///< 后台正在执行下载任务。/ The worker is running the download job.
    bool dl_started;
    bool dl_fetch_done;
    wr_book_info_t dl_info;
    uint32_t dl_total;
    uint32_t dl_fetched;
    uint32_t dl_failed;
    wr_err_t dl_fetch_error;
    wr_shelf_book_t* shelf; ///< 所有权交给界面线程。/ Ownership passes to the UI thread.
    size_t shelf_count;
    char* shelf_body; ///< 原始响应，界面线程写缓存后释放。/ Raw response; the UI thread caches it, then frees.
    bool shelf_fresh;
    bool cloud_busy;
    weread_cloud_today_state_t cloud_state;
    uint32_t cloud_day;
    uint64_t cloud_seconds;
    int64_t cloud_last_ms;
    int64_t cloud_next_ms;
} s_shared;

static SemaphoreHandle_t s_mutex;
static TaskHandle_t s_task;
static QueueHandle_t s_chapters;
static wr_client_t s_client; ///< 仅后台任务访问。/ Worker task only.
static wr_pending_store_t s_flush_pending; ///< 仅后台任务访问。/ Worker task only.

// 后台任务没起来时没有锁，但那时也只有界面线程在跑。
// Without the worker there is no mutex, but then only the UI thread is running.
#define LOCK() \
    do { \
        if (s_mutex) xSemaphoreTake(s_mutex, portMAX_DELAY); \
    } while (0)
#define UNLOCK() \
    do { \
        if (s_mutex) xSemaphoreGive(s_mutex); \
    } while (0)

/* ---- 界面线程状态 / UI-thread state ---- */

// 单生产者/消费者。发布请求与答复用原子状态，卡上数据始终只在界面线程修改。
 // One outstanding chunk per worker. Release/acquire publishes each request and answer across cores.
enum { MAIL_IDLE, MAIL_CLAIM, MAIL_RECEIPT, MAIL_BUSY, MAIL_DONE };
static struct {
    atomic_int state;
    int index;
    uint32_t seconds;
    wr_err_t result;
    wr_err_t saved;
} s_mail;
static wr_pending_store_t s_store;
static bool s_store_loaded, s_account_loaded;
static char s_initial_account[33], s_store_account[33], s_flush_account[33];
static int s_batch_slot[WR_PENDING_SLOTS];
static bool s_batch_more;
static int s_next_batch_slot;
static int64_t s_next_retry_ms;
static int64_t s_upload_backoff_ms;
static uint32_t s_store_generation;
static uint32_t s_flush_generation;
static bool s_store_readable;
static bool s_flush_in_progress;
static bool s_flush_again;
static bool s_reader_lock_deferred;
static struct {
    bool active;
    wr_index_t index;
    int64_t last_tick_ms;
    int64_t last_persist_ms;
    int64_t last_lookup_ms;
    int pending_slot;
    int64_t retry_cloud_ms;
    uint32_t accumulate_ms;
    uint32_t unsaved_seconds;
    wr_position_t position;
    bool position_valid;
    uint64_t displayed_offset;
    uint32_t changed_at;
    wr_cloud_progress_t accepted;
    bool cloud_accepted;
    wr_remote_key_t rejected_remote;
    uint32_t mapped_generation;
    bool mapped;
    uint64_t mapped_uid;
    weread_reader_cloud_t mapped_cloud;
    bool position_dirty; ///< 位置变了但还没落盘。/ The position changed but is not saved yet.
} s_reader;
static wr_shelf_book_t* s_shelf;
static size_t s_shelf_count;
static wr_download_t s_dl;
static wr_book_writer_t s_writer;
static bool s_writer_open;
static uint32_t s_dl_generation; ///< 当前下载批次号。/ The current download batch number.
static bool s_dl_abandon; ///< 离页后把已取回的章节收尾即止。/ After leaving, finish with the chapters fetched so far.
static uint32_t s_seen_version; ///< 上次界面看到的 version。/ The version last seen by the page.
typedef struct {
    char book_id[WR_BOOK_ID_MAX];
    char path[WR_PATH_MAX];
} wr_cached_book_t;
static wr_cached_book_t* s_cached; ///< 首次扫描时从 PSRAM 分配。/ Allocated from PSRAM on the first scan.
static size_t s_cached_count;

/* ==================== 后台任务 / Worker task ==================== */

static void wake(void) {
    if (s_task) xTaskNotifyGive(s_task);
}

static bool job_cancelled(void) {
    return *weread_net_cancel_flag();
}

static void set_state_locked(weread_state_t state, const char* text) {
    s_shared.state = state;
    snprintf(s_shared.status, sizeof(s_shared.status), "%s", text);
    ++s_shared.version;
}

static void set_state(weread_state_t state, const char* text) {
    LOCK();
    set_state_locked(state, text);
    UNLOCK();
}

static void update_account(void) {
    s_shared.has_session = wr_client_has_session(&s_client);
    if (s_client.session.vid[0]) wr_md5_hex(s_client.session.vid, strlen(s_client.session.vid), s_shared.account_tag);
    else s_shared.account_tag[0] = 0;
}

static void sync_session_flag(void) {
    LOCK();
    update_account();
    UNLOCK();
}

static uint32_t cloud_day_now(void) {
    uint32_t now = weread_net_platform()->now_s();
    return now ? wr_beijing_day(now) : 0;
}

// 调用方持共享锁。/ Caller holds the shared lock.
static bool queue_cloud_today(void) {
    if (s_shared.cloud_busy || !s_shared.has_session) return false;
    s_shared.cloud_busy = true;
    s_shared.requests |= REQ_CLOUD_TODAY;
    return true;
}

// 读到上传回执后提早更新；短间隔合并到首页下一次轮询。
// Advance the refresh after a confirmed upload; the next home poll combines closely spaced receipts.
static void cloud_after_upload(void) {
    const int64_t earliest = s_shared.cloud_last_ms + WR_CLOUD_POST_MIN_MS;
    if (earliest < s_shared.cloud_next_ms) s_shared.cloud_next_ms = earliest;
}

static void fail_state(wr_err_t err, const char* what) {
    if (err == WR_ERR_CANCEL) return;
    sync_session_flag();
    if (err == WR_ERR_AUTH) set_state(WR_STATE_EXPIRED, "登录已过期，请重新扫码");
    else if (err == WR_ERR_NET) set_state(WR_STATE_ERROR, "网络连接失败，稍后重试");
    else set_state(WR_STATE_ERROR, what);
}

// 联网并对时；失败时把原因写进状态。/ Bring the network up and sync the clock; failures become status text.
static esp_err_t net_ready(void) {
    set_state(WR_STATE_CONNECTING, "正在连接网络…");
    esp_err_t err = weread_net_up();
    if (err == ESP_OK) return err;
    if (err == ESP_ERR_NOT_FOUND) set_state(WR_STATE_NO_WIFI, "未保存 WiFi，请先在「传书」页配网");
    else if (err == ESP_ERR_INVALID_STATE) set_state(WR_STATE_ERROR, "传书服务正在使用网络");
    else if (err != ESP_ERR_TIMEOUT || !job_cancelled()) set_state(WR_STATE_ERROR, "网络连接失败，请检查 WiFi");
    return err;
}

static void do_logout(void) {
    wr_client_init(&s_client, weread_net_platform(), NULL);
    weread_net_session_clear();
    LOCK();
    update_account();
    s_shared.cloud_state = WR_CLOUD_TODAY_IDLE;
    s_shared.cloud_day = 0;
    s_shared.cloud_seconds = 0;
    s_shared.cloud_last_ms = 0;
    s_shared.cloud_next_ms = 0;
    UNLOCK();
    set_state(WR_STATE_LOGIN, "已退出登录，请扫码");
}

static void do_cloud_today(void) {
    uint32_t day = 0;
    uint64_t seconds = 0;
    wr_err_t err = WR_ERR_AUTH;
    if (wr_client_has_session(&s_client)) {
        err = weread_net_up() == ESP_OK ? wr_reading_today_fetch(&s_client, &day, &seconds) : WR_ERR_NET;
    }
    const uint32_t today = cloud_day_now();
    if (err == WR_OK && day != today) err = WR_ERR_CLOCK;
    weread_cloud_today_state_t state = WR_CLOUD_TODAY_UNAVAILABLE;
    if (err == WR_OK) state = WR_CLOUD_TODAY_READY;
    else if (err == WR_ERR_AUTH) state = WR_CLOUD_TODAY_LOGIN;
    else if (err == WR_ERR_NEEDS_KEY) state = WR_CLOUD_TODAY_NEEDS_KEY;
    LOCK();
    s_shared.cloud_busy = false;
    s_shared.cloud_state = state;
    s_shared.cloud_day = today;
    s_shared.cloud_seconds = err == WR_OK ? seconds : 0;
    s_shared.cloud_last_ms = esp_timer_get_time() / 1000;
    const bool needs_retry = err != WR_OK && err != WR_ERR_NEEDS_KEY && err != WR_ERR_AUTH;
    s_shared.cloud_next_ms = s_shared.cloud_last_ms + (needs_retry ? WR_CLOUD_RETRY_MS : WR_CLOUD_REFRESH_MS);
    UNLOCK();
    if (err == WR_OK) ESP_LOGI(TAG, "cloud reading today: %" PRIu64 " seconds", seconds);
    else if (err != WR_ERR_CANCEL) ESP_LOGI(TAG, "cloud reading today unavailable: %s", wr_strerror(err));
}

// 每笔时长在可能发出之前才标记在途，处理回执后再发下一笔。
 // Mark one chunk immediately before the time request; persist its receipt before sending the next.
static wr_err_t journal_chunk(int step, int index, uint32_t seconds, wr_err_t result) {
    s_mail.index = index;
    s_mail.seconds = seconds;
    s_mail.result = result;
    atomic_store(&s_mail.state, step);
    const int64_t deadline = esp_timer_get_time() / 1000 + 5000;
    while (atomic_load(&s_mail.state) != MAIL_DONE) {
        if (step == MAIL_CLAIM && esp_timer_get_time() / 1000 >= deadline) {
            int waiting = MAIL_CLAIM;
            if (atomic_compare_exchange_strong(&s_mail.state, &waiting, MAIL_IDLE)) return WR_ERR_CANCEL;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    wr_err_t saved = s_mail.saved;
    atomic_store(&s_mail.state, MAIL_IDLE);
    return saved;
}

static void do_reader_cloud(void) {
    char id[WR_BOOK_ID_MAX];
    LOCK();
    const uint32_t gen = s_shared.lookup_generation;
    snprintf(id, sizeof(id), "%s", s_shared.lookup_book);
    UNLOCK();
    if (!*id) return;
    wr_cloud_progress_t cloud = {0};
    wr_err_t err = wr_client_has_session(&s_client) && net_ready() == ESP_OK
                       ? wr_progress_fetch(&s_client, id, &cloud) : WR_ERR_NET;
    LOCK();
    bool current = gen == s_shared.lookup_generation;
    if (current) {
        s_shared.lookup_result = cloud;
        s_shared.lookup_state = err == WR_OK ? WR_RESUME_AVAILABLE :
                                err == WR_ERR_UNAVAIL ? WR_RESUME_NONE : WR_RESUME_OFFLINE;
    }
    UNLOCK();
    if (current && err == WR_OK) {
        ESP_LOGI(TAG, "reader cloud lookup: ok, progress %u.%02u%%, offset %s",
                 (unsigned)(cloud.percent_x100 / 100), (unsigned)(cloud.percent_x100 % 100),
                 cloud.has_chapter_offset ? "available" : "absent");
    } else if (current) ESP_LOGW(TAG, "reader cloud lookup: %s", wr_strerror(err));
}

static wr_err_t verify_position(const wr_pending_t* slot, const char* uid) {
    wr_cloud_progress_t cloud;
    wr_err_t err = wr_progress_fetch(&s_client, slot->book_id, &cloud);
    if (err != WR_OK) {
        ESP_LOGW(TAG, "cloud progress %s: unreadable", slot->book_title);
        return err;
    }
    ESP_LOGI(TAG, "cloud progress %s: %u.%02u%%, chapter %s offset %u; reported chapter %llu offset %u, %u%%",
             slot->book_title, (unsigned)(cloud.percent_x100 / 100), (unsigned)(cloud.percent_x100 % 100),
             cloud.chapter_uid, (unsigned)cloud.chapter_offset, (unsigned long long)slot->chapter_uid,
             (unsigned)slot->chapter_offset, (unsigned)slot->progress);
    if (cloud.has_chapter_offset && !strcmp(cloud.chapter_uid, uid) && cloud.chapter_offset == slot->chapter_offset) {
        return WR_OK;
    }
    return WR_ERR_PROTO;
}

// 用当前章节的新票据先登记、再上报。只有云端位置读回一致时，才结清位置。
// Enter and report with fresh chapter tickets. Clear a pending position only after matching readback.
static wr_err_t upload_slot(const wr_pending_t* slot, wr_flush_receipts_t* receipts, int i) {
    char uid[24];
    snprintf(uid, sizeof(uid), "%llu", (unsigned long long)slot->chapter_uid);
    wr_cloud_progress_t cloud = {0};
    wr_err_t err = wr_progress_fetch(&s_client, slot->book_id, &cloud);
    if (err != WR_OK && err != WR_ERR_UNAVAIL) return err;
    bool use_cloud = err == WR_OK && wr_progress_protect_remote(slot, &cloud);
    wr_book_t book = {0};
    snprintf(book.info.book_id, sizeof(book.info.book_id), "%s", slot->book_id);
    uint32_t chapter_idx = slot->chapter_idx;
    if (use_cloud) {
        if (!cloud.has_chapter_offset || !wr_safe_token(cloud.chapter_uid)) return WR_ERR_PROTO;
        if (strcmp(cloud.chapter_uid, uid) && !cloud.has_chapter_idx) {
            err = wr_book_load(&s_client, slot->book_id, &book);
            if (err != WR_OK) return err;
            bool found = false;
            for (size_t n = 0; n < book.chapter_count; ++n) {
                char candidate[24];
                snprintf(candidate, sizeof(candidate), "%llu", (unsigned long long)book.chapters[n].uid);
                if (strcmp(candidate, cloud.chapter_uid)) continue;
                chapter_idx = book.chapters[n].idx;
                found = true;
                break;
            }
            wr_book_free(&book);
            if (!found) return WR_ERR_PROTO;
            snprintf(book.info.book_id, sizeof(book.info.book_id), "%s", slot->book_id);
        } else if (cloud.has_chapter_idx) chapter_idx = cloud.chapter_idx;
    }
    const char* target_uid = use_cloud ? cloud.chapter_uid : uid;
    if (use_cloud && !slot->seconds) {
        receipts->position[i] = true;
        return WR_OK;
    }
    err = wr_book_refresh(&s_client, &book, target_uid);
    if (err != WR_OK) return err;
    wr_read_params_t params = {
        .book_id = slot->book_id, .chapter_uid = target_uid,
        .summary = use_cloud ? "" : slot->summary, .psvts = book.info.psvts,
        .pclts = book.info.pclts, .token = book.info.token,
        .chapter_idx = chapter_idx, .chapter_offset = use_cloud ? cloud.chapter_offset : slot->chapter_offset,
        .progress = use_cloud ? cloud.percent_x100 / 100 : slot->progress,
    };
    err = wr_read_report(&s_client, &params);
    if (err != WR_OK) return err;
    uint32_t remaining = slot->seconds;
    params.report = true;
    do {
        const uint32_t rt = remaining > WR_RT_CHUNK ? WR_RT_CHUNK : remaining;
        if (job_cancelled()) return WR_ERR_CANCEL;
        if (rt && journal_chunk(MAIL_CLAIM, i, rt, WR_OK) != WR_OK) return WR_ERR_IO;
        params.rt = rt;
        err = wr_read_report(&s_client, &params);
        if (rt && journal_chunk(MAIL_RECEIPT, i, rt, err) != WR_OK) return WR_ERR_IO;
        if (err == WR_OK) receipts->confirmed += rt;
        if (err == WR_ERR_UNCERTAIN) receipts->unconfirmed += rt;
        if (err != WR_OK) break;
        remaining -= rt;
        if (remaining) vTaskDelay(1);
    } while (remaining);
    if (slot->position_dirty && !job_cancelled()) {
        wr_err_t verified = use_cloud ? WR_OK : verify_position(slot, uid);
        receipts->position[i] = verified == WR_OK;
        if (verified != WR_OK && (err == WR_OK || err == WR_ERR_UNCERTAIN)) err = verified;
    }
    return err;
}

static void do_flush(void) {
    uint32_t seq;
    LOCK();
    s_flush_pending = s_shared.pending;
    bool same_account = s_flush_account[0] && !strcmp(s_flush_account, s_shared.account_tag);
    seq = s_shared.flush_seq;
    UNLOCK();
    wr_flush_receipts_t receipts = {0};
    wr_err_t final = WR_OK;
    ESP_LOGI(TAG, "flush %u start", (unsigned)seq);
    if (!same_account || !wr_client_has_session(&s_client)) {
        final = WR_ERR_AUTH;
        set_state(WR_STATE_LOGIN, "未登录，进度将在登录后上传");
    } else if (net_ready() == ESP_OK) {
        set_state(WR_STATE_READY, "正在上传进度…");
        for (int i = 0; i < WR_PENDING_SLOTS; ++i) {
            const wr_pending_t* slot = &s_flush_pending.slots[i];
            if (!slot->in_use || (!slot->seconds && !slot->position_dirty)) continue;
            wr_err_t err = upload_slot(slot, &receipts, i);
            if (err == WR_OK) continue;
            // 保留需要用户处理的错误；单次时长回执不明仅写日志。
            // Keep actionable errors visible even if a later time receipt is ambiguous.
            if (final == WR_OK || err != WR_ERR_UNCERTAIN) final = err;
            // 需要重新登录或网络断了就停，剩下的留给下次。
            // Stop on a login or network failure; the rest waits for the next round.
            if (err == WR_ERR_NET || err == WR_ERR_AUTH || err == WR_ERR_CANCEL || err == WR_ERR_IO) break;
        }
        if (final == WR_OK) set_state(WR_STATE_READY, "进度已上传");
        else if (final == WR_ERR_UNCERTAIN) set_state(WR_STATE_READY, "");
        else if (final != WR_ERR_CANCEL) fail_state(final, "上传失败，稍后重试");
    } else {
        final = job_cancelled() ? WR_ERR_CANCEL : WR_ERR_NET;
    }
    LOCK();
    receipts.complete = final == WR_OK;
    s_shared.receipts = receipts;
    s_shared.settle_fresh = true;
    s_shared.flush_done = seq;
    ++s_shared.version;
    if (receipts.confirmed) cloud_after_upload();
    UNLOCK();
    ESP_LOGI(TAG, "flush %u done: %s", (unsigned)seq, wr_strerror(final));
}

static void do_shelf(void) {
    if (!wr_client_has_session(&s_client)) {
        set_state(WR_STATE_LOGIN, "未登录，请扫码登录");
        return;
    }
    if (net_ready() != ESP_OK) return;
    char* body = NULL;
    size_t len = 0;
    wr_err_t err = wr_shelf_fetch(&s_client, &body, &len);
    if (err != WR_OK) {
        fail_state(err, "书架同步失败");
        return;
    }
    wr_shelf_book_t* books = NULL;
    size_t count = 0;
    if (!wr_parse_shelf(body, len, &books, &count)) {
        free(body);
        free(books);
        set_state(WR_STATE_ERROR, "书架数据无法解析");
        return;
    }
    LOCK();
    // 上一份还没被界面线程取走就直接丢弃。
    // A handoff the UI thread has not taken yet is simply dropped.
    free(s_shared.shelf);
    free(s_shared.shelf_body);
    s_shared.shelf = books;
    s_shared.shelf_count = count;
    s_shared.shelf_body = body;
    s_shared.shelf_fresh = true;
    UNLOCK();
    set_state(WR_STATE_READY, "书架已同步");
}

static bool login_wanted(uint32_t generation) {
    LOCK();
    const bool wanted = s_shared.login_wanted && s_shared.login_generation == generation;
    UNLOCK();
    return wanted;
}

static void run_login(wr_client_t* login, uint32_t generation) {
    char qr[192];
    wr_err_t err = wr_login_begin(login, qr, sizeof(qr));
    if (err == WR_ERR_NET) {
        // 网络没起来就先联网；失败原因已经写进状态，这里不再覆盖。
        // Bring the network up first; the reason is already in the status, so do not overwrite it.
        if (!login_wanted(generation) || net_ready() != ESP_OK || !login_wanted(generation)) return;
        err = wr_login_begin(login, qr, sizeof(qr));
    }
    if (err != WR_OK) {
        if (login_wanted(generation)) fail_state(err, "无法发起登录，请重试");
        return;
    }
    LOCK();
    if (!s_shared.login_wanted || s_shared.login_generation != generation) {
        UNLOCK();
        return;
    }
    snprintf(s_shared.login_url, sizeof(s_shared.login_url), "%s", qr);
    s_shared.login_deadline_ms = esp_timer_get_time() / 1000 + WR_LOGIN_TIMEOUT_MS;
    set_state_locked(WR_STATE_LOGIN, "请用微信读书 App 扫码登录");
    UNLOCK();
    for (;;) {
        if (job_cancelled() || !login_wanted(generation)) {
            err = WR_ERR_CANCEL;
            break;
        }
        int64_t now = esp_timer_get_time() / 1000;
        LOCK();
        int64_t deadline = s_shared.login_deadline_ms;
        UNLOCK();
        if (now >= deadline) {
            err = WR_ERR_AUTH;
            break;
        }
        err = wr_login_poll(login);
        if (err == WR_OK) break;
        if (err != WR_ERR_PENDING) break;
    }
    LOCK();
    if (!s_shared.login_wanted || s_shared.login_generation != generation) {
        UNLOCK();
        return;
    }
    s_shared.login_url[0] = '\0';
    if (err == WR_OK) {
        s_client.session = login->session;
        s_client.auth_failures = login->auth_failures;
        update_account();
        s_shared.login_wanted = false;
        s_shared.requests &= ~(uint32_t)REQ_LOGIN;
        s_shared.requests |= REQ_SHELF;
        s_shared.cloud_state = WR_CLOUD_TODAY_IDLE;
        s_shared.cloud_day = 0;
        s_shared.cloud_seconds = 0;
        s_shared.cloud_last_ms = 0;
        s_shared.cloud_next_ms = 0;
    }
    UNLOCK();
    if (err == WR_OK) {
        if (s_client.platform->session_changed) s_client.platform->session_changed(&s_client.session);
        wake();
        return;
    }
    if (err == WR_ERR_CANCEL) {
        sync_session_flag();
        LOCK();
        weread_state_t state = s_shared.has_session ? WR_STATE_READY : WR_STATE_LOGIN;
        UNLOCK();
        set_state(state, s_shared.has_session ? "已取消登录" : "未登录，请扫码登录");
    } else if (err == WR_ERR_AUTH) {
        set_state(WR_STATE_EXPIRED, "二维码已过期，请重新登录");
    } else {
        fail_state(err, "登录失败，请重试");
    }
}

static void do_login(void) {
    LOCK();
    const bool wanted = s_shared.login_wanted;
    const uint32_t generation = s_shared.login_generation;
    UNLOCK();
    if (!wanted) return;
    // 等扫码期间只在外部内存保存临时会话，取消的旧轮次不能写入账号。
    // Keep provisional credentials in external memory until the current scan succeeds.
    wr_client_t* login = wr_malloc(sizeof(*login));
    if (login) {
        wr_platform_t platform = *s_client.platform;
        platform.session_changed = NULL;
        wr_client_init(login, &platform, &s_client.session);
        run_login(login, generation);
        free(login);
    } else {
        set_state(WR_STATE_ERROR, "无法发起登录，请重试");
    }
    LOCK();
    if (generation == s_shared.login_generation && !(job_cancelled() && (s_shared.requests & REQ_LOGIN))) {
        s_shared.login_wanted = false;
    }
    UNLOCK();
}

static void do_download(void) {
    char book_id[WR_BOOK_ID_MAX];
    uint32_t generation;
    LOCK();
    snprintf(book_id, sizeof(book_id), "%s", s_shared.dl_book_id);
    generation = s_shared.dl_generation;
    s_shared.dl_busy = true;
    UNLOCK();
    if (!wr_client_has_session(&s_client)) {
        LOCK();
        s_shared.dl_fetch_done = true;
        s_shared.dl_fetch_error = WR_ERR_AUTH;
        s_shared.dl_busy = false;
        ++s_shared.version;
        UNLOCK();
        set_state(WR_STATE_LOGIN, "未登录，请先扫码登录");
        return;
    }
    wr_book_t book;
    wr_err_t err = net_ready() == ESP_OK ? wr_book_load(&s_client, book_id, &book) : WR_ERR_NET;
    if (err != WR_OK) {
        LOCK();
        s_shared.dl_fetch_done = true;
        s_shared.dl_fetch_error = err;
        s_shared.dl_busy = false;
        ++s_shared.version;
        UNLOCK();
        fail_state(err, "读取目录失败，请重试");
        return;
    }
    LOCK();
    s_shared.dl_info = book.info;
    s_shared.dl_total = (uint32_t)book.chapter_count;
    s_shared.dl_started = true;
    ++s_shared.version;
    UNLOCK();
    ESP_LOGI(TAG, "download %s: %u chapters", book_id, (unsigned)book.chapter_count);

    wr_err_t final = WR_OK;
    for (size_t i = 0; i < book.chapter_count; ++i) {
        char* text = NULL;
        size_t text_len = 0;
        err = wr_chapter_load(&s_client, &book, i, &text, &text_len);
        if (err == WR_OK) {
            // 交给界面线程落盘；它不来取且用户已取消时放弃。批次号必须带上：界面线程只收当前批次的章节。
            // Hand the chapter to the UI thread; give up if nobody drains and the user cancelled.
            // The batch number must be set: the UI thread only accepts chapters of the current batch.
            wr_chapter_item_t item = {
                .generation = generation, .index = (uint32_t)i, .entry = book.chapters[i], .text = text, .len = text_len};
            bool queued = false;
            while (!queued) {
                queued = xQueueSend(s_chapters, &item, pdMS_TO_TICKS(500)) == pdTRUE;
                if (queued || !job_cancelled()) continue;
                free(text);
                final = WR_ERR_CANCEL;
                break;
            }
            if (final == WR_ERR_CANCEL) break;
        } else if (err == WR_ERR_CANCEL || err == WR_ERR_AUTH || err == WR_ERR_NET) {
            final = err;
            break;
        } else {
            // 单章拿不到（多为未购买）不算失败，记数后继续。
            // One unavailable chapter (usually unpurchased) is counted and skipped.
            ESP_LOGW(TAG, "chapter %u unavailable: %s", (unsigned)i + 1, wr_strerror(err));
            LOCK();
            ++s_shared.dl_failed;
            UNLOCK();
        }
        LOCK();
        s_shared.dl_fetched = (uint32_t)i + 1;
        ++s_shared.version;
        UNLOCK();
        vTaskDelay(1);
    }
    LOCK();
    s_shared.dl_fetch_done = true;
    s_shared.dl_fetch_error = final;
    ++s_shared.version;
    UNLOCK();
    uint32_t total = (uint32_t)book.chapter_count;
    wr_book_free(&book);
    LOCK();
    s_shared.dl_busy = false;
    ++s_shared.version;
    uint32_t unavailable = s_shared.dl_failed;
    UNLOCK();
    if (final != WR_OK && final != WR_ERR_CANCEL) fail_state(final, "下载中断，请重试");
    ESP_LOGI(TAG, "download %s finished: %s (%u of %u chapters unavailable)", book_id, wr_strerror(final),
             (unsigned)unavailable, (unsigned)total);
}

static void do_network_job(void) {
    LOCK();
    weread_network_job_t run = s_shared.network_job;
    void* context = s_shared.network_context;
    bool cancelled = s_shared.network_cancelled;
    UNLOCK();
    if (run) {
        if (!cancelled) weread_net_release_http();
        esp_err_t err = cancelled ? ESP_ERR_INVALID_STATE : weread_net_up();
        run(context, err);
    }
    LOCK();
    s_shared.network_job = NULL;
    s_shared.network_context = NULL;
    UNLOCK();
}

static bool standby_radio_off(void) {
    wifi_mode_t mode;
    return esp_wifi_get_mode(&mode) == ESP_ERR_WIFI_NOT_INIT;
}

// 只在后台完成本项操作后断网；休眠确认后等待界面显式唤醒任务。
// Disconnect only when the worker finishes its current job; stay parked until the UI resumes us.
static void worker_park_if_requested(void) {
    for (;;) {
        LOCK();
        const standby_state_t state = s_shared.standby;
        UNLOCK();
        if (state == STANDBY_RUNNING) return;
        if (state != STANDBY_REQUESTED) {
            ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
            continue;
        }

        if (weread_net_is_up()) weread_net_down();
        const bool radio_off = !weread_net_is_up() && standby_radio_off();
        LOCK();
        if (s_shared.standby == STANDBY_REQUESTED) {
            s_shared.standby = radio_off ? STANDBY_PARKED : STANDBY_FAILED;
        }
        UNLOCK();
    }
}

// 顺序沿用原调度；休眠请求到达后，尚未开始的工作原样放回。
// Keep the previous order, and leave untouched work queued when standby is requested.
static uint32_t worker_run_requests(uint32_t requests, bool cancel) {
    static const struct {
        uint32_t bit;
        void (*run)(void);
    } jobs[] = {
        {REQ_LOGOUT, do_logout},
        {REQ_READER_CLOUD, do_reader_cloud},
        {REQ_FLUSH, do_flush},
        {REQ_SHELF, do_shelf},
        {REQ_LOGIN, do_login},
        {REQ_DOWNLOAD, do_download},
        {REQ_CLOUD_TODAY, do_cloud_today},
        {REQ_NETWORK_JOB, do_network_job},
    };
    uint32_t completed = 0;
    for (size_t i = 0; i < sizeof(jobs) / sizeof(jobs[0]); ++i) {
        const uint32_t bit = jobs[i].bit;
        // 取消下载或登录时，上传与云端时长留给下轮。/ Defer reports and cloud time while cancelling a request.
        if (!(requests & bit) || (cancel && (bit == REQ_FLUSH || bit == REQ_CLOUD_TODAY))) continue;
        LOCK();
        const bool running = s_shared.standby == STANDBY_RUNNING;
        if (running) s_shared.active_job = bit;
        UNLOCK();
        if (!running) break;

        jobs[i].run();
        completed |= bit;
        LOCK();
        if (bit == REQ_LOGIN && s_shared.standby == STANDBY_RUNNING && !s_shared.cancel_job) {
            *weread_net_cancel_flag() = false;
        }
        s_shared.active_job = 0;
        UNLOCK();
    }
    return requests & ~completed;
}

static void worker_main(void* arg) {
    (void)arg;
    int64_t last_now = esp_timer_get_time() / 1000;
    int64_t last_activity = last_now;
    TickType_t last_ticks = xTaskGetTickCount();
    bool have_last = false;
    for (;;) {
        worker_park_if_requested();
        bool up = weread_net_is_up();
        uint32_t requests;
        bool cancel;
        LOCK();
        requests = s_shared.requests;
        s_shared.requests = 0;
        cancel = s_shared.cancel_job;
        UNLOCK();
        // 等待新请求；联网或手头有活时定期醒来，检查空闲与浅睡。
        // Wait for requests; wake periodically while online or busy to check idleness and light sleep.
        ulTaskNotifyTake(pdTRUE, (up || requests) ? pdMS_TO_TICKS(250) : portMAX_DELAY);

        int64_t now = esp_timer_get_time() / 1000;
        TickType_t ticks = xTaskGetTickCount();
        up = weread_net_is_up();
        if (up && have_last) {
            // 计时器走了很久而系统节拍没走多少：设备浅睡过。立刻拆掉 Wi-Fi。
            // The timer ran far ahead of the OS tick: the device light-slept. Tear Wi-Fi down at once.
            int64_t timer_delta = now - last_now;
            int64_t tick_delta = (int64_t)(ticks - last_ticks) * portTICK_PERIOD_MS;
            if (timer_delta > tick_delta + WR_SLEEP_JUMP_MS) {
                ESP_LOGW(TAG, "time jump %lld ms after sleep; network down", (long long)(timer_delta - tick_delta));
                weread_net_down();
                up = false;
            }
        }
        last_now = now;
        last_ticks = ticks;
        have_last = true;

        LOCK();
        requests |= s_shared.requests;
        s_shared.requests = 0;
        cancel = cancel || s_shared.cancel_job;
        UNLOCK();
        *weread_net_cancel_flag() = cancel;
        const uint32_t deferred = worker_run_requests(requests, cancel);
        if (requests) {
            last_activity = esp_timer_get_time() / 1000;
            // 后台任务的栈在 PSRAM 上，溢出只能事后发现：余量不足 4 KB 时提前给出警告。
            // The worker's stack is in PSRAM and an overflow is only found after the fact, so
            // warn when less than 4 KB is left.
            unsigned free_words = (unsigned)uxTaskGetStackHighWaterMark(NULL);
            if (free_words < 1024) ESP_LOGW(TAG, "worker stack low: %u words free", free_words);
        }
        sync_session_flag();
        LOCK();
        s_shared.requests |= deferred;
        s_shared.cancel_job = false;
        bool more = s_shared.requests != 0;
        UNLOCK();
        *weread_net_cancel_flag() = false;

        // 各页面共用任务间的短暂连接，连续空闲一分钟后释放无线；后续请求自行重连。
        // Share the link briefly between jobs on any page. After a minute idle, release it until the next request.
        if (weread_net_is_up() && !more) {
            const int64_t idle_ms = esp_timer_get_time() / 1000 - last_activity;
            if (idle_ms >= WR_NET_OFF_MS) {
                weread_net_down();
                if (standby_radio_off()) ESP_LOGI(TAG, "network idle, radio off");
                last_activity = esp_timer_get_time() / 1000;
            } else if (idle_ms >= WR_NET_IDLE_MS && weread_net_idle()) {
                ESP_LOGI(TAG, "network idle, power save");
            }
        }
    }
}

/* ==================== 界面线程：启动与基础 / UI thread: startup ==================== */

static void* psram_malloc(size_t size) {
    void* p = heap_caps_malloc(size ? size : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : malloc(size);
}

static void* psram_realloc(void* ptr, size_t size) {
    void* p = heap_caps_realloc(ptr, size ? size : 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return p ? p : realloc(ptr, size);
}

static void ensure_started(void) {
    if (s_task) return;
    // cJSON 的节点都很小，默认落在内部 RAM；一本书的目录有上万个节点，改到 PSRAM。
    // cJSON nodes are tiny and would land in internal RAM; a book's TOC has tens of thousands, so use PSRAM.
    cJSON_Hooks hooks = {.malloc_fn = psram_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);
    // 章节和解密暂存使用 PSRAM，内部内存留给 HTTPS。/ Use PSRAM for chapters and decryption scratch to leave internal memory for HTTPS.
    wr_mem_set_hooks(psram_malloc, psram_realloc);
    s_mutex = xSemaphoreCreateMutex();
    s_chapters = xQueueCreate(8, sizeof(wr_chapter_item_t));
    if (!s_mutex || !s_chapters) return;
    wr_session_t session;
    weread_net_session_load(&session);
    wr_client_init(&s_client, weread_net_platform(), &session);
    update_account();
    if (!s_account_loaded) snprintf(s_initial_account, sizeof(s_initial_account), "%s", s_shared.account_tag);
    s_account_loaded = true;
    s_shared.state = WR_STATE_OFF;
    // 栈放 PSRAM，不占内部 RAM；TLS 握手在调用者栈上，给足 32 KB。
    // 固定在核 1：界面线程在核 0 且优先级更低，握手与解析会把刷屏挤到欠载（与原厂阅读器的预排版任务同样放核 1）。
    // The stack lives in PSRAM to spare internal RAM; TLS handshakes run on it, so allow 32 KB.
    // Pinned to core 1: the lower-priority UI thread owns core 0, and handshakes or parsing there
    // starve the display (the stock reader pins its prep task the same way).
    if (xTaskCreatePinnedToCoreWithCaps(worker_main, "weread", 32 * 1024, NULL, 3, &s_task, 1,
                                        MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT) != pdPASS) {
        s_task = NULL;
        return;
    }
}

bool weread_network_job_start(weread_network_job_t job, void* context) {
    ensure_started();
    if (!s_task || !job || !context) return false;
    LOCK();
    bool available = !s_shared.network_job && s_shared.standby == STANDBY_RUNNING;
    if (available) {
        s_shared.network_job = job;
        s_shared.network_context = context;
        s_shared.network_cancelled = false;
        s_shared.requests |= REQ_NETWORK_JOB;
    }
    UNLOCK();
    if (available) wake();
    return available;
}

void weread_network_job_cancel(void* context) {
    LOCK();
    if (s_shared.network_job && s_shared.network_context == context) {
        s_shared.network_cancelled = true;
        if (s_shared.active_job == REQ_NETWORK_JOB) *weread_net_cancel_flag() = true;
    }
    UNLOCK();
}

static void request(uint32_t bits) {
    if (!s_task) return;
    LOCK();
    s_shared.requests |= bits;
    UNLOCK();
    wake();
}

/* ---- 待上传表 / Pending reports ---- */

static bool ensure_store(void) {
    read_pico_sd_info_t info = {0};
    if (read_pico_sd_get_info(&info) == ESP_ERR_NOT_FINISHED || !info.mounted) return false;
    if (!s_account_loaded) return false;
    char account[33];
    LOCK();
    memcpy(account, s_shared.account_tag, sizeof(account));
    UNLOCK();
    if (s_store_generation != info.mount_generation || !s_store_loaded || strcmp(account, s_store_account)) {
        bool same_card = s_store_generation == info.mount_generation;
        if (same_card && s_store_loaded && s_store.dirty && wr_pending_save(&s_store) != WR_OK) return false;
        s_store_generation = info.mount_generation;
        snprintf(s_store_account, sizeof(s_store_account), "%s", account);
        wr_pending_free(&s_store);
        char path[WR_PATH_MAX];
        mkdir(WR_CARD_DIR, 0775);
        s_store_loaded = wr_pending_account_path(WR_CARD_DIR, s_initial_account, account, path) &&
                         wr_pending_load(&s_store, path) == WR_OK;
        s_store_readable = s_store_loaded;
        if (s_store_loaded && s_store.unconfirmed_seconds) {
            ESP_LOGI(TAG, "restored sync totals: %" PRIu64 " seconds confirmed, %" PRIu64 " seconds unconfirmed",
                     s_store.confirmed_seconds, s_store.unconfirmed_seconds);
        }
    }
    return s_store_loaded;
}

// 把后台送回的上传结果记到表里并落盘。
// Fold the worker's upload results into the table and save.
static void weread_reader_flush_now(void);

void weread_sync_pump(void) {
    int step = atomic_load(&s_mail.state);
    if (step != MAIL_CLAIM && step != MAIL_RECEIPT) return;
    if (!atomic_compare_exchange_strong(&s_mail.state, &step, MAIL_BUSY)) return;
    wr_err_t err = WR_ERR_IO;
    if (ensure_store() && s_store_generation == s_flush_generation && !strcmp(s_store_account, s_flush_account)) {
        const int i = s_mail.index;
        const wr_pending_t* claimed = &s_shared.pending.slots[i];
        if (step == MAIL_CLAIM) {
            err = wr_pending_claim_chunk(&s_store, s_batch_slot[i], claimed->book_id, s_mail.seconds);
        } else {
            uint32_t ok = s_mail.result == WR_OK ? s_mail.seconds : 0;
            uint32_t uncertain = s_mail.result == WR_ERR_UNCERTAIN ? s_mail.seconds : 0;
            err = wr_pending_settle(&s_store, s_batch_slot[i], claimed, ok + uncertain, false);
            if (err == WR_OK) {
                wr_pending_record_receipts(&s_store, ok, uncertain);
                err = wr_pending_save(&s_store);
            }
        }
        s_store_readable = err == WR_OK;
    }
    s_mail.saved = err;
    atomic_store(&s_mail.state, MAIL_DONE);
}

static void apply_settle(int64_t followup_deadline_ms) {
    weread_sync_pump();
    wr_flush_receipts_t receipts;
    bool fresh;
    LOCK();
    fresh = s_shared.settle_fresh;
    s_shared.settle_fresh = false;
    if (fresh) receipts = s_shared.receipts;
    uint32_t done = s_shared.flush_done;
    UNLOCK();
    if (fresh && ensure_store() && s_store_generation == s_flush_generation && !strcmp(s_store_account, s_flush_account)) {
        s_upload_backoff_ms = receipts.complete ? 0 : esp_timer_get_time() / 1000 + WR_CLOUD_RETRY_MS;
        for (int i = 0; i < WR_PENDING_SLOTS; ++i) {
            const wr_pending_t* claimed = &s_shared.pending.slots[i];
            if (claimed->in_use && receipts.position[i]) {
                wr_pending_settle(&s_store, s_batch_slot[i], claimed, 0, true);
            }
        }
        if (receipts.complete && s_batch_more) s_flush_again = true;
        if (s_store.dirty) s_store_readable = wr_pending_save(&s_store) == WR_OK;
        if (s_store_readable && (receipts.confirmed || receipts.unconfirmed)) {
            ESP_LOGI(TAG, "saved sync totals: %" PRIu64 " seconds confirmed, %" PRIu64 " seconds unconfirmed",
                     s_store.confirmed_seconds, s_store.unconfirmed_seconds);
        }
    }
    LOCK();
    s_flush_in_progress = s_shared.flush_seq != done;
    UNLOCK();
    if (!s_flush_in_progress && s_flush_again && esp_timer_get_time() / 1000 < followup_deadline_ms) {
        s_flush_again = false;
        weread_reader_flush_now();
    }
}

// 表里是否还有没传完的进度或时长。/ Whether the table still holds unreported progress or time.
static bool pending_work(bool keep_reader_tail) {
    if (!ensure_store()) return false;
    for (int i = 0; i < wr_pending_capacity(&s_store); ++i) {
        const wr_pending_t* slot = wr_pending_at(&s_store, i);
        if (!slot) continue;
        if (slot->position_dirty || slot->inflight) return true;
        if (slot->seconds && (!keep_reader_tail || slot->seconds >= WR_RT_CHUNK ||
            strcmp(slot->book_id, s_reader.index.info.book_id))) return true;
    }
    return false;
}

// 发起一轮上传：先把待传秒数领取到在途并落盘，再通知后台。
// Start an upload round: claim the pending seconds into in-flight and save, then notify the worker.
static void weread_reader_flush_now(void) {
    if (!s_task || !weread_has_session() || !pending_work(false) || !s_store_account[0]) return;
    LOCK();
    const bool standing_by = s_shared.standby != STANDBY_RUNNING;
    UNLOCK();
    if (s_flush_in_progress || standing_by) {
        s_flush_again = true;
        return;
    }
    // 只发布快照。真正发时长前才把单笔记作在途。/ Publish a snapshot; only the actual outgoing chunk is claimed.
    if (s_store.dirty && wr_pending_save(&s_store) != WR_OK) return;
    s_next_retry_ms = esp_timer_get_time() / 1000 + WR_CLOUD_RETRY_MS;
    s_flush_generation = s_store_generation;
    memcpy(s_flush_account, s_store_account, sizeof(s_flush_account));
    // 系统只在内存中复制一批，超出批量的条目仍留在原队列。/ Only copy a batch, keeping all overflow records on the card.
    s_batch_more = false;
    int used = 0;
    memset(s_shared.pending.slots, 0, sizeof(s_shared.pending.slots));
    const int capacity = wr_pending_capacity(&s_store);
    for (int n = 0; n < capacity; ++n) {
        const int i = (s_next_batch_slot + n) % capacity;
        const wr_pending_t* slot = wr_pending_at(&s_store, i);
        if (!slot || (!slot->seconds && !slot->position_dirty)) continue;
        if (used == WR_PENDING_SLOTS) {
            s_next_batch_slot = i;
            s_batch_more = true;
            break;
        }
        s_batch_slot[used] = i;
        s_shared.pending.slots[used++] = *slot;
    }
    LOCK();
    ++s_shared.flush_seq;
    UNLOCK();
    s_flush_in_progress = true;
    request(REQ_FLUSH);
}

// 未校时的记录不能与手机的时间比较。/ Unsynced device time cannot order positions across devices.
static uint32_t stamp_s(void) {
    time_t now = time(NULL);
    return now >= 1600000000 ? (uint32_t)now : 0;
}

// 把内存里的阅读时长与位置写进待上传表并落盘。
// Write the in-memory reading time and position into the pending table and save.
static bool persist_reader(bool position_changed) {
    if (!s_reader.position_valid) return false;
    s_reader.last_persist_ms = esp_timer_get_time() / 1000;
    if (!ensure_store()) return false;
    wr_err_t err = wr_pending_update_choice(&s_store, &s_reader.position, s_reader.index.info.book_id,
                                         s_reader.index.info.title, s_reader.index.info.psvts,
                                         s_reader.unsaved_seconds, position_changed, s_reader.changed_at, s_reader.rejected_remote);
    s_store_readable = err == WR_OK;
    // 写盘失败时本次增量已在内存队列，满表时尚未写入。/ Failed writes retain the delta in memory; a full table did not take it.
    if (err != WR_OK && err != WR_ERR_IO) return false;
    s_reader.unsaved_seconds = 0;
    if (position_changed) s_reader.position_dirty = false;
    return err == WR_OK;
}

static void request_reader_cloud(void) {
    s_reader.retry_cloud_ms = esp_timer_get_time() / 1000 + WR_CLOUD_REFRESH_MS;
    LOCK();
    if (s_shared.lookup_state != WR_RESUME_LOADING) {
        ++s_shared.lookup_generation;
        snprintf(s_shared.lookup_book, sizeof(s_shared.lookup_book), "%s", s_reader.index.info.book_id);
        s_shared.lookup_state = WR_RESUME_LOADING;
        s_shared.requests |= REQ_READER_CLOUD;
    }
    UNLOCK();
    wake();
}

void weread_reader_sync_refresh(void) {
    if (!s_task || !s_reader.active) return;
    if (s_reader.unsaved_seconds || s_reader.position_dirty) persist_reader(s_reader.position_dirty);
    request_reader_cloud();
    weread_reader_flush_now();
}

weread_resume_state_t weread_reader_cloud(weread_reader_cloud_t* out) {
    if (out) *out = (weread_reader_cloud_t){0};
    if (!s_reader.active) return WR_RESUME_NONE;
    LOCK();
    const uint32_t generation = s_shared.lookup_generation;
    weread_resume_state_t state = s_shared.lookup_state;
    wr_cloud_progress_t cloud = s_shared.lookup_result;
    UNLOCK();
    if (state != WR_RESUME_AVAILABLE) return state;
    if (!cloud.chapter_uid[0] && !cloud.percent_x100) return WR_RESUME_NONE;
    if (!cloud.has_chapter_offset || !cloud.chapter_uid[0]) return WR_RESUME_UNMAPPED;
    if (s_reader.mapped_generation != generation) {
        s_reader.mapped_generation = generation;
        s_reader.mapped = false;
        char* end = NULL;
        uint64_t uid = strtoull(cloud.chapter_uid, &end, 10), offset;
        if (!*end && uid && wr_index_text_offset(&s_reader.index, uid, cloud.chapter_offset, &offset)) {
            uint32_t idx = 0;
            while (idx < s_reader.index.count && s_reader.index.entries[idx].chapter_uid != uid) ++idx;
            if (idx < s_reader.index.count && offset <= UINT32_MAX) {
                s_reader.mapped = true;
                s_reader.mapped_uid = uid;
                s_reader.mapped_cloud = (weread_reader_cloud_t){
                    .txt_offset = (uint32_t)offset, .chapter_idx = s_reader.index.entries[idx].chapter_idx,
                    .percent_x100 = cloud.percent_x100, .update_time = cloud.update_time,
                };
            }
        }
    }
    if (!s_reader.mapped) return WR_RESUME_UNMAPPED;
    if (out) *out = s_reader.mapped_cloud;
    if (s_reader.position_valid && s_reader.position.chapter_uid == s_reader.mapped_uid &&
        s_reader.position.chapter_offset == cloud.chapter_offset) return WR_RESUME_SAME;
    if (wr_remote_key_matches(s_reader.rejected_remote, wr_remote_key(&cloud))) return WR_RESUME_LOCAL_NEWER;
    if (s_reader.changed_at >= 1600000000 && cloud.update_time >= 1600000000 && s_reader.changed_at > cloud.update_time)
        return WR_RESUME_LOCAL_NEWER;
    return WR_RESUME_AVAILABLE;
}

void weread_reader_accept_cloud(void) {
    if (!s_reader.active) return;
    LOCK();
    if (s_shared.lookup_state == WR_RESUME_AVAILABLE) {
        s_reader.accepted = s_shared.lookup_result;
        s_reader.cloud_accepted = true;
    }
    UNLOCK();
}

void weread_reader_keep_local(void) {
    if (!s_reader.active || !s_reader.position_valid) return;
    LOCK();
    s_reader.rejected_remote = wr_remote_key(&s_shared.lookup_result);
    UNLOCK();
    s_reader.changed_at = stamp_s();
    s_reader.position_dirty = true;
    persist_reader(true);
    weread_reader_flush_now();
}

static const wr_pending_t* reader_pending_slot(void) {
    if (!s_store_loaded) return NULL;
    const char* book_id = s_reader.index.info.book_id;
    const wr_pending_t* cached = wr_pending_at(&s_store, s_reader.pending_slot);
    if (cached && !strcmp(cached->book_id, book_id)) return cached;
    for (int i = 0; i < wr_pending_capacity(&s_store); ++i) {
        const wr_pending_t* slot = wr_pending_at(&s_store, i);
        if (slot && !strcmp(slot->book_id, book_id)) {
            s_reader.pending_slot = i;
            return slot;
        }
    }
    return NULL;
}

bool weread_reader_open(const char* txt_path, uint32_t txt_size) {
    weread_reader_close();
    if (!txt_path || !txt_path[0]) return false;
    char index_path[WR_PATH_MAX];
    wr_index_path(WR_CARD_DIR, txt_path, index_path, sizeof(index_path));
    wr_index_t index;
    if (!wr_index_load_for_book(index_path, txt_path, txt_size, &index)) return false;
    ensure_started();
    if (!s_task) {
        wr_index_free(&index);
        return false;
    }
    memset(&s_reader, 0, sizeof(s_reader));
    s_reader.active = true;
    s_reader.index = index;
    const wr_pending_t* slot = ensure_store() ? reader_pending_slot() : NULL;
    if (slot) {
        s_reader.changed_at = slot->updated_s;
        s_reader.rejected_remote = slot->rejected_remote;
    }
    weread_reader_sync_refresh();
    s_reader.position_valid = false;
    s_reader.position_dirty = false;
    s_reader.unsaved_seconds = 0;
    s_reader.accumulate_ms = 0;
    int64_t now = esp_timer_get_time() / 1000;
    s_reader.last_tick_ms = now;
    s_reader.last_persist_ms = now;
    s_reader.last_lookup_ms = now;
    return true;
}

// 已落卡与尚未落卡的秒数一起计，不会因翻页保存而重新计时。
// Count persisted and unsaved seconds together so a page turn cannot restart the interval.
static bool reader_upload_due(int64_t now_ms) {
    if (s_flush_in_progress || now_ms < s_upload_backoff_ms || !s_reader.position_valid || !weread_has_session())
        return false;
    const wr_pending_t* slot = reader_pending_slot();
    return (uint64_t)s_reader.unsaved_seconds + (slot ? slot->seconds : 0) >= WR_RT_CHUNK;
}

void weread_reader_tick(int64_t now_ms, bool reading) {
    if (!s_task) return;
    if (s_reader_lock_deferred) {
        s_reader.last_tick_ms = now_ms;
        return;
    }
    apply_settle(INT64_MAX);
    if (!s_reader.active) return;
    // 只把连续的短间隔计入阅读；卡顿或休眠造成的长间隔不算。
    // Only continuous short intervals count as reading; long gaps from stalls or sleep do not.
    int64_t delta = now_ms - s_reader.last_tick_ms;
    s_reader.last_tick_ms = now_ms;
    bool upload = false;
    if (reading && delta > 0 && delta < WR_TICK_CLAMP_MS) {
        s_reader.accumulate_ms += (uint32_t)delta;
        if (s_reader.accumulate_ms >= 1000) {
            s_reader.unsaved_seconds += s_reader.accumulate_ms / 1000;
            s_reader.accumulate_ms %= 1000;
            upload = reader_upload_due(now_ms);
        }
    } else {
        s_reader.accumulate_ms = 0;
    }
    if ((s_reader.unsaved_seconds || s_reader.position_dirty) &&
        (upload || now_ms - s_reader.last_persist_ms >= WR_PERSIST_MS)) {
        if (!persist_reader(s_reader.position_dirty) && upload) {
            s_upload_backoff_ms = now_ms + WR_PERSIST_MS;
            upload = false;
        }
    }
    bool recheck_cloud = now_ms - s_reader.last_lookup_ms >= WR_READER_LOOKUP_MS;
    if (recheck_cloud) {
        s_reader.last_lookup_ms = now_ms;
    } else if (reading && now_ms >= s_reader.retry_cloud_ms) {
        s_reader.retry_cloud_ms = now_ms + WR_CLOUD_REFRESH_MS;
        LOCK();
        recheck_cloud = s_shared.lookup_state == WR_RESUME_OFFLINE && s_shared.has_session;
        UNLOCK();
    }
    if (recheck_cloud) request_reader_cloud();
    // 慢速核对也重试积压的位置，和同一时刻的时长上传合并。
    // The slower lookup retries queued positions too, sharing any upload due on this tick.
    if (upload || (recheck_cloud && !s_flush_in_progress && now_ms >= s_upload_backoff_ms && pending_work(true)))
        weread_reader_flush_now();
}

void weread_reader_position(uint32_t chapter_offset, uint32_t byte_off) {
    if (!s_reader.active || !s_reader.index.count) return;
    // 新页立即落卡；同一页重复保存沿用已有位置。/ Persist actual page moves, retaining the precise anchor on repeated saves.
    const uint64_t file_offset = (uint64_t)chapter_offset + byte_off;
    if (s_reader.position_valid && s_reader.displayed_offset == file_offset && !s_reader.cloud_accepted) return;
    wr_position_t position;
    FILE* txt = fopen(s_reader.index.txt_path, "rb");
    bool ok = wr_index_position(&s_reader.index, file_offset, txt, &position);
    if (txt) fclose(txt);
    if (!ok) return;
    bool changed = s_reader.position_valid;
    s_reader.displayed_offset = file_offset;
    s_reader.position = position;
    s_reader.position_valid = true;
    if (s_reader.cloud_accepted) {
        s_reader.position.chapter_uid = strtoull(s_reader.accepted.chapter_uid, NULL, 10);
        s_reader.position.chapter_idx = s_reader.mapped_cloud.chapter_idx;
        s_reader.position.chapter_offset = s_reader.accepted.chapter_offset;
        s_reader.position.progress = s_reader.accepted.percent_x100 / 100;
        s_reader.position.summary[0] = 0;
        s_reader.changed_at = s_reader.accepted.update_time;
        s_reader.cloud_accepted = false;
        s_reader.rejected_remote = (wr_remote_key_t){0};
        s_reader.position_dirty = true;
        persist_reader(true);
    } else if (changed) {
        s_reader.changed_at = stamp_s();
        s_reader.position_dirty = true;
        persist_reader(true);
    }
}

void weread_reader_close(void) {
    if (!s_reader.active) return;
    if (s_reader.unsaved_seconds || s_reader.position_dirty) persist_reader(s_reader.position_dirty);
    s_reader.active = false;
    LOCK();
    ++s_shared.lookup_generation;
    s_shared.lookup_book[0] = 0;
    s_shared.lookup_state = WR_RESUME_NONE;
    s_shared.requests &= ~(uint32_t)REQ_READER_CLOUD;
    UNLOCK();
    wr_index_free(&s_reader.index);
    if (!s_task) return;
    weread_reader_flush_now();
}

// 等待期间继续结算每笔回执，等待超时本身不改变上传结果。
// Keep servicing receipts while waiting; the wait deadline does not settle any seconds.
void weread_wait_upload(uint32_t ms) {
    if (!s_task) return;
    int64_t deadline = esp_timer_get_time() / 1000 + ms;
    for (;;) {
        apply_settle(deadline);
        if (!s_flush_in_progress || esp_timer_get_time() / 1000 >= deadline) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
}

void weread_resume_standby(void) {
    if (!s_task) return;
    s_reader_lock_deferred = false;
    int64_t now = esp_timer_get_time() / 1000;
    bool recheck = s_reader.active && now - s_reader.last_tick_ms >= WR_CLOUD_REFRESH_MS;
    if (s_reader.active) s_reader.last_tick_ms = now;
    LOCK();
    if (!s_shared.transfer_claim) s_shared.standby = STANDBY_RUNNING;
    UNLOCK();
    wake();
    apply_settle(INT64_MAX);
    if (recheck) weread_reader_sync_refresh();
}

bool weread_transfer_radio_acquire(void) {
    LOCK();
    if (!s_shared.transfer_claim && s_shared.standby != STANDBY_RUNNING) {
        UNLOCK();
        return false;
    }
    s_shared.transfer_claim = true;
    if (!s_task) {
        bool ready = standby_radio_off();
        s_shared.standby = ready ? STANDBY_PARKED : STANDBY_REQUESTED;
        UNLOCK();
        return ready;
    }
    const bool notify = s_shared.standby == STANDBY_RUNNING || s_shared.standby == STANDBY_FAILED;
    if (notify) {
        s_shared.standby = STANDBY_REQUESTED;
        if (s_shared.active_job == REQ_LOGIN) {
            s_shared.requests |= REQ_LOGIN;
            *weread_net_cancel_flag() = true;
        }
    }
    const bool ready = s_shared.standby == STANDBY_PARKED;
    UNLOCK();
    if (notify) wake();
    return ready;
}

void weread_transfer_radio_release(void) {
    LOCK();
    bool claimed = s_shared.transfer_claim;
    s_shared.transfer_claim = false;
    if (claimed && !s_task) s_shared.standby = STANDBY_RUNNING;
    UNLOCK();
    if (claimed && s_task) weread_resume_standby();
}

static bool prepare_standby(bool send_before_lock) {
    if (!s_task) return standby_radio_off();

    // 先存阅读尾数；已有可用连接时给这一批一点时间，离线时留到唤醒。
    // Save the reading tail first. Give a connected reader a short send window, deferring offline work to wake.
    bool saved = true;
    if (s_reader.active && (s_reader.unsaved_seconds || s_reader.position_dirty)) saved = persist_reader(s_reader.position_dirty);
    if (send_before_lock && saved && weread_net_has_ip() && esp_timer_get_time() / 1000 >= s_upload_backoff_ms) {
        if (s_reader.active || !s_flush_in_progress) weread_reader_flush_now();
        weread_wait_upload(WR_STANDBY_UPLOAD_GRACE_MS);
    }
    LOCK();
    s_shared.standby = STANDBY_REQUESTED;
    // 未发出的请求可在醒后继续。已经送出的时长仍等其回执落盘。
    // Stop before the next request; an already-dispatched time request still journals its receipt.
    const bool finishing_reader_job = send_before_lock &&
        (s_shared.active_job == REQ_FLUSH || s_shared.active_job == REQ_READER_CLOUD ||
         (s_shared.active_job == REQ_CLOUD_TODAY && s_flush_in_progress));
    if (send_before_lock && s_shared.active_job == REQ_FLUSH) *weread_net_cancel_flag() = true;
    // 已取消的字体请求可能还在 DNS 内等待；保留这次电源键请求，等驱动确认关闭。
    // A cancelled font job may still be resolving DNS. Keep this power request until radio shutdown is acknowledged.
    const int wait_ms = s_shared.active_job == REQ_NETWORK_JOB && s_shared.network_cancelled ? 30000 : WR_STANDBY_WAIT_MS;
    UNLOCK();
    if ((send_before_lock || s_reader.active) && weread_has_session() && pending_work(false)) s_flush_again = true;
    wake();

    const int64_t start = esp_timer_get_time() / 1000;
    bool interrupted_login = false;
    for (;;) {
        weread_sync_pump();
        const int64_t elapsed = esp_timer_get_time() / 1000 - start;
        LOCK();
        const standby_state_t state = s_shared.standby;
        // 二维码轮询可能持续数分钟；只中断这一类工作，并在唤醒时重新生成二维码。
        // QR polling may last minutes. Interrupt only that job and obtain a fresh code on wake.
        if (!interrupted_login && state == STANDBY_REQUESTED && s_shared.active_job == REQ_LOGIN &&
            elapsed >= WR_STANDBY_LOGIN_GRACE_MS && elapsed < WR_STANDBY_WAIT_MS) {
            s_shared.requests |= REQ_LOGIN;
            *weread_net_cancel_flag() = true;
            interrupted_login = true;
        }
        UNLOCK();
        if (state == STANDBY_PARKED) {
            apply_settle(start);
            return true;
        }
        if (state == STANDBY_REQUESTED && finishing_reader_job && elapsed >= wait_ms) {
            // 已送出的请求仍可能有回执；放回事件循环，待无线关闭后完成原来的锁屏。
            // Keep the lock intent while a dispatched request completes; poll for radio teardown from the UI.
            s_reader_lock_deferred = true;
            return false;
        }
        if (state == STANDBY_FAILED || elapsed >= wait_ms) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    ESP_LOGW(TAG, "standby postponed: worker is busy");
    weread_resume_standby();
    return false;
}

bool weread_prepare_standby(void) {
    return prepare_standby(false);
}

bool weread_prepare_reader_lock(void) {
    if (s_reader_lock_deferred) {
        LOCK();
        const bool parked = s_shared.standby == STANDBY_PARKED;
        UNLOCK();
        if (parked) {
            s_reader_lock_deferred = false;
            apply_settle(0);
        }
        return parked;
    }
    return prepare_standby(true);
}

bool weread_poll_reader_lock(bool user_input) {
    if (!s_reader_lock_deferred) return false;
    LOCK();
    const standby_state_t state = s_shared.standby;
    UNLOCK();
    if (user_input || state == STANDBY_FAILED) {
        weread_resume_standby();
        return false;
    }
    return state == STANDBY_PARKED;
}

bool weread_reader_active(void) {
    return s_reader.active;
}

bool weread_sync_stats(weread_sync_stats_t* out) {
    if (!out) return false;
    *out = (weread_sync_stats_t){0};
    if (s_task) apply_settle(INT64_MAX);
    if (!ensure_store() || !s_store_readable) return false;

    out->confirmed_seconds = s_store.confirmed_seconds;
    out->unconfirmed_seconds = s_store.unconfirmed_seconds;
    out->uploading = s_flush_in_progress && s_store_generation == s_flush_generation && !strcmp(s_store_account, s_flush_account);
    for (int i = 0; i < wr_pending_capacity(&s_store); ++i) {
        const wr_pending_t* slot = wr_pending_at(&s_store, i);
        if (!slot) continue;
        out->pending_seconds += (uint64_t)slot->seconds + slot->inflight;
        out->pending_position |= slot->position_dirty;
    }
    if (s_reader.active && s_reader.position_valid) {
        out->pending_seconds += s_reader.unsaved_seconds;
        out->pending_position |= s_reader.position_dirty;
    }
    return true;
}

void weread_cloud_today_refresh(void) {
    static bool attempted_start;
    if (!attempted_start) {
        attempted_start = true;
        ensure_started();
    }
    if (!s_task) return;
    const int64_t now = esp_timer_get_time() / 1000;
    if (now >= s_next_retry_ms) {
        s_next_retry_ms = now + WR_CLOUD_RETRY_MS;
        apply_settle(INT64_MAX);
        if (weread_has_session() && !s_flush_in_progress) weread_reader_flush_now();
    }
    const uint32_t today = cloud_day_now();
    LOCK();
    const bool due = now >= s_shared.cloud_next_ms || (today && today != s_shared.cloud_day);
    const bool requested = due && queue_cloud_today();
    UNLOCK();
    if (requested) wake();
}

weread_cloud_today_state_t weread_cloud_today(uint64_t* seconds) {
    if (seconds) *seconds = 0;
    if (!s_task) return WR_CLOUD_TODAY_UNAVAILABLE;
    const uint32_t today = cloud_day_now();
    LOCK();
    weread_cloud_today_state_t state = WR_CLOUD_TODAY_IDLE;
    if (!s_shared.has_session) {
        state = WR_CLOUD_TODAY_LOGIN;
    } else if (today == s_shared.cloud_day && s_shared.cloud_state == WR_CLOUD_TODAY_READY) {
        state = WR_CLOUD_TODAY_READY;
        if (seconds) *seconds = s_shared.cloud_seconds;
    } else if (s_shared.cloud_busy) {
        state = WR_CLOUD_TODAY_LOADING;
    } else if (today == s_shared.cloud_day) {
        state = s_shared.cloud_state;
    }
    UNLOCK();
    return state;
}

/* ==================== 界面线程：状态与登录 / UI thread: state and login ==================== */

weread_state_t weread_state(void) {
    LOCK();
    weread_state_t state = s_shared.state;
    UNLOCK();
    return state;
}

void weread_status_text(char* out, size_t cap) {
    LOCK();
    snprintf(out, cap, "%s", s_shared.status);
    UNLOCK();
}

bool weread_has_session(void) {
    if (!s_task) return false;
    LOCK();
    bool has = s_shared.has_session;
    UNLOCK();
    return has;
}

bool weread_login_start(void) {
    ensure_started();
    if (!s_task) return false;
    LOCK();
    bool busy = s_shared.login_wanted;
    if (!busy) {
        s_shared.login_wanted = true;
        ++s_shared.login_generation;
        s_shared.requests |= REQ_LOGIN;
    }
    UNLOCK();
    if (busy) return false;
    wake();
    return true;
}

void weread_login_cancel(void) {
    LOCK();
    if (s_shared.active_job == REQ_LOGIN && s_shared.login_url[0]) *weread_net_cancel_flag() = true;
    if (s_shared.login_wanted && !s_shared.has_session) set_state_locked(WR_STATE_LOGIN, "未登录，请扫码登录");
    s_shared.login_wanted = false;
    s_shared.login_url[0] = '\0';
    s_shared.requests &= ~(uint32_t)REQ_LOGIN;
    UNLOCK();
    wake();
}

bool weread_login_qr(char* url, size_t cap) {
    LOCK();
    bool waiting = s_shared.login_url[0] != '\0';
    if (waiting) snprintf(url, cap, "%s", s_shared.login_url);
    else url[0] = '\0';
    UNLOCK();
    return waiting;
}

int weread_login_seconds_left(void) {
    LOCK();
    int left = (int)((s_shared.login_deadline_ms - esp_timer_get_time() / 1000) / 1000);
    UNLOCK();
    return left < 0 ? 0 : left;
}

void weread_logout(void) {
    if (!s_task) return;
    request(REQ_LOGOUT);
}

/* ==================== 界面线程：书架与下载 / UI thread: shelf and download ==================== */

const wr_shelf_book_t* weread_shelf(size_t* count) {
    *count = s_shelf_count;
    return s_shelf;
}

void weread_shelf_refresh(void) {
    if (s_task) request(REQ_SHELF);
}

void weread_cached_rescan(void) {
    s_cached_count = 0;
    if (!s_cached) {
        s_cached = (wr_cached_book_t*)heap_caps_calloc(WR_CACHED_MAX, sizeof(*s_cached), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!s_cached) s_cached = (wr_cached_book_t*)calloc(WR_CACHED_MAX, sizeof(*s_cached));
    }
    if (!s_cached) return;
    DIR* dir = opendir(WR_CARD_DIR);
    if (!dir) return;
    struct dirent* entry;
    while (s_cached_count < WR_CACHED_MAX && (entry = readdir(dir)) != NULL) {
        const char* dot = strrchr(entry->d_name, '.');
        if (!dot || strcmp(dot, ".idx") != 0) continue;
        char path[WR_PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s", WR_CARD_DIR, entry->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        // 只读索引头部，不必载入整张章节表。
        // Read only the index header; the chapter table is not needed.
        char* id = s_cached[s_cached_count].book_id;
        char* file = s_cached[s_cached_count].path;
        wr_book_info_t info;
        uint32_t txt_size;
        if (!wr_index_peek(path, &info, file, WR_PATH_MAX, &txt_size) || !info.book_id[0] || !file[0]) continue;
        snprintf(id, WR_BOOK_ID_MAX, "%s", info.book_id);
        struct stat st;
        // 书文件已不在（被书架删除）时索引一并清掉。
        // When the book file is gone (deleted on the shelf), drop the index too.
        if (stat(file, &st) != 0 || !S_ISREG(st.st_mode)) remove(path);
        else if (st.st_size >= 0 && (uint64_t)st.st_size == txt_size) ++s_cached_count;
    }
    closedir(dir);
}

bool weread_cached_path(const char* book_id, char* out, size_t cap) {
    if (!book_id) return false;
    for (size_t i = 0; i < s_cached_count; ++i) {
        if (strcmp(s_cached[i].book_id, book_id) == 0) {
            snprintf(out, cap, "%s", s_cached[i].path);
            return true;
        }
    }
    return false;
}

static void take_shelf_handoff(void) {
    wr_shelf_book_t* books = NULL;
    char* body = NULL;
    size_t count = 0;
    LOCK();
    if (s_shared.shelf_fresh) {
        books = s_shared.shelf;
        body = s_shared.shelf_body;
        count = s_shared.shelf_count;
        s_shared.shelf = NULL;
        s_shared.shelf_body = NULL;
        s_shared.shelf_fresh = false;
    }
    UNLOCK();
    if (books) {
        free(s_shelf);
        s_shelf = books;
        s_shelf_count = count;
    }
    if (body) {
        FILE* f = fopen(WR_SHELF_CACHE, "wb");
        if (f) {
            fwrite(body, 1, strlen(body), f);
            fclose(f);
        }
        free(body);
    }
}

bool weread_download_start(const wr_shelf_book_t* book) {
    if (!s_task || !book || s_dl.state == WR_JOB_RUNNING) return false;
    LOCK();
    bool ready = s_shared.has_session && (s_shared.requests & REQ_DOWNLOAD) == 0 && !s_shared.dl_fetch_done &&
                 !s_shared.dl_busy;
    if (ready) {
        // 上一批若还没收尾（已取完但界面线程没来得及写完），不允许开新的一批。
        ready = !s_writer_open && s_dl.state != WR_JOB_RUNNING;
    }
    if (ready) {
        snprintf(s_shared.dl_book_id, sizeof(s_shared.dl_book_id), "%s", book->book_id);
        s_shared.dl_started = false;
        s_shared.dl_fetch_done = false;
        s_shared.dl_total = s_shared.dl_fetched = s_shared.dl_failed = 0;
        s_shared.requests |= REQ_DOWNLOAD;
    }
    UNLOCK();
    if (!ready) return false;
    memset(&s_dl, 0, sizeof(s_dl));
    s_dl.state = WR_JOB_RUNNING;
    snprintf(s_dl.book_id, sizeof(s_dl.book_id), "%s", book->book_id);
    wr_copy_text(s_dl.book_title, sizeof(s_dl.book_title), book->title);
    ++s_dl_generation;
    LOCK();
    s_shared.dl_generation = s_dl_generation;
    UNLOCK();
    wake();
    return true;
}

void weread_download_cancel(void) {
    if (!s_task || s_dl.state != WR_JOB_RUNNING) return;
    LOCK();
    s_shared.cancel_job = true;
    UNLOCK();
    *weread_net_cancel_flag() = true;
    wake();
}

bool weread_download_info(wr_download_t* out) {
    if (s_dl.state == WR_JOB_NONE) return false;
    *out = s_dl;
    return true;
}

void weread_download_clear(void) {
    if (s_dl.state != WR_JOB_RUNNING) memset(&s_dl, 0, sizeof(s_dl));
}

static bool download_tick(void) {
    bool changed = false;
    bool started, done;
    wr_book_info_t info;
    wr_err_t fetch_error;
    if (s_dl.state != WR_JOB_RUNNING) return false;
    LOCK();
    started = s_shared.dl_started;
    done = s_shared.dl_fetch_done || s_dl_abandon;
    info = s_shared.dl_info;
    fetch_error = s_shared.dl_fetch_error;
    s_dl.total = s_shared.dl_total;
    s_dl.fetched = s_shared.dl_fetched;
    s_dl.failed = s_shared.dl_failed;
    UNLOCK();

    if (started && !s_writer_open) {
        mkdir(WR_CARD_DIR, 0775);
        mkdir(WR_BOOKS_DIR, 0775);
        if (wr_book_writer_begin(&s_writer, WR_BOOKS_DIR, WR_CARD_DIR, &info) == WR_OK) s_writer_open = true;
        else {
            ESP_LOGW(TAG, "download: cannot start writing \"%s\" (%s)", info.title, strerror(errno));
            s_dl.error = WR_ERR_IO;
            s_dl_abandon = true;
            weread_download_cancel();
        }
    }
    // 每轮最多落盘一章，章节都不大，不拖慢界面响应。
    // Write at most one chapter per loop; chapters are small, so the UI stays responsive.
    wr_chapter_item_t item;
    if (xQueueReceive(s_chapters, &item, 0) == pdTRUE) {
        changed = true;
        // 上一批迟到或本批已放弃：直接丢弃。
        // Late from the previous batch, or this batch is abandoned: drop it.
        if (item.generation != s_dl_generation || s_dl_abandon || !s_writer_open || s_dl.error != WR_OK) {
            if (s_writer_open && s_dl.error == WR_OK && item.generation == s_dl_generation) {
                s_dl.error = WR_ERR_IO;
            }
        } else {
            wr_err_t written = wr_book_writer_chapter(&s_writer, &item.entry, item.text, item.len);
            if (written == WR_OK) {
                ++s_dl.written;
            } else {
                ESP_LOGW(TAG, "download: writing chapter %u failed (%s)", (unsigned)item.entry.idx + 1, wr_strerror(written));
                s_dl.error = WR_ERR_IO;
                weread_download_cancel();
            }
        }
        free(item.text);
    }
    // 后台取完了（或本批已放弃）且队列里没有待写的章节，才把文件收尾。
    // Finish the file once the worker is done (or this batch is abandoned) and nothing is left to write.
    if (s_dl.state == WR_JOB_RUNNING && (s_dl_abandon || done) && uxQueueMessagesWaiting(s_chapters) == 0) {
        bool complete = s_writer_open && s_dl.written > 0 && s_dl.error == WR_OK;
        wr_err_t err = WR_OK;
        if (s_writer_open) {
            err = wr_book_writer_finish(&s_writer, complete);
            // 成功后章节表还留着，路径要从那里取，取完再释放。
            // On success the chapter table is still there; read the path from it, then free it.
            if (err == WR_OK) snprintf(s_dl.txt_path, sizeof(s_dl.txt_path), "%s", s_writer.index.txt_path);
            s_writer_open = false;
            wr_index_free(&s_writer.index);
        } else if (s_dl.error == WR_OK) {
            err = WR_ERR_IO;
        }
        if (err == WR_OK && complete) {
            s_dl.error = fetch_error;
            s_dl.state = WR_JOB_DONE;
            ESP_LOGI(TAG, "download saved: %s (%u chapters, %u unavailable)", s_dl.txt_path, (unsigned)s_dl.written,
                     (unsigned)s_dl.failed);
            weread_cached_rescan();
        } else {
            s_dl.state = WR_JOB_FAILED;
            if (s_dl.error == WR_OK) {
                // 章节都取不到多半是未购买或受限，不是存储问题。
                // When no chapter can be fetched it is usually unpurchased or restricted content, not storage.
                s_dl.error = fetch_error != WR_OK ? fetch_error
                              : s_dl.written == 0 && s_dl.failed > 0 ? WR_ERR_UNAVAIL
                                                                     : WR_ERR_IO;
            }
            ESP_LOGW(TAG, "download failed: %s (%u written, %u unavailable, %s)", wr_strerror(s_dl.error),
                     (unsigned)s_dl.written, (unsigned)s_dl.failed, wr_strerror(err));
        }
        // 本批收尾完毕，允许开始下一批。
        // This batch is closed, so the next one may start.
        LOCK();
        s_shared.dl_fetch_done = false;
        UNLOCK();
        s_dl_abandon = false;
        changed = true;
    }
    return changed;
}

// 离页时停掉下载：最多等后台 2 秒，然后把已取回的章节写完收尾。
// Stop a download when leaving: wait up to 2 seconds for the worker, then write what was fetched.
static void download_stop(void) {
    if (s_dl.state != WR_JOB_RUNNING) return;
    s_dl_abandon = true;
    weread_download_cancel();
    int64_t started = esp_timer_get_time() / 1000;
    for (;;) {
        LOCK();
        bool done = s_shared.dl_fetch_done;
        UNLOCK();
        if (done || esp_timer_get_time() / 1000 - started >= 2000) break;
        vTaskDelay(pdMS_TO_TICKS(20));
    }
    // 后台若还卡在请求里，迟到的章节会因放弃标记被丢弃；它没停完之前不能开新的下载。
    // If the worker is still inside a request, late chapters are dropped by the abandon flag,
    // and no new download starts until it has stopped.
    wr_chapter_item_t item;
    while (xQueueReceive(s_chapters, &item, 0) == pdTRUE) free(item.text);
    download_tick();
}

/* ==================== 界面线程：页面生命周期 / UI thread: page lifecycle ==================== */

void weread_page_enter(void) {
    ensure_started();
    mkdir(WR_CARD_DIR, 0775);
    ensure_store();
    weread_cached_rescan();
    LOCK();
    bool has_session = s_shared.has_session;
    UNLOCK();
    if (!s_shelf && !s_shelf_count) {
        // 先用卡上的缓存顶上，联网后再换新表。
        // Show the card cache first; the network replaces it later.
        FILE* f = fopen(WR_SHELF_CACHE, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long size = ftell(f);
            fseek(f, 0, SEEK_SET);
            char* body = size > 0 && size < 4 * 1024 * 1024 ? (char*)malloc((size_t)size + 1) : NULL;
            if (body) {
                size_t got = fread(body, 1, (size_t)size, f);
                body[got] = '\0';
                wr_shelf_book_t* books = NULL;
                size_t count = 0;
                if (wr_parse_shelf(body, got, &books, &count)) {
                    s_shelf = books;
                    s_shelf_count = count;
                } else {
                    free(books);
                }
                free(body);
            }
            fclose(f);
        }
    }
    if (!s_task) {
        set_state(WR_STATE_ERROR, "后台任务无法启动，请重启设备");
    } else if (!has_session) {
        char ssid[33], password[65];
        if (read_pico_transfer_load_wifi(ssid, password) != ESP_OK) set_state(WR_STATE_NO_WIFI, "未保存 WiFi，请先在「传书」页配网");
        else set_state(WR_STATE_LOGIN, "未登录，请扫码登录");
        memset(password, 0, sizeof(password));
    } else {
        weread_reader_flush_now();
        request(REQ_SHELF);
    }
}

void weread_page_exit(void) {
    if (s_dl.state == WR_JOB_RUNNING) download_stop();
    weread_login_cancel();
}

void weread_page_media_lost(void) {
    if (s_dl.state == WR_JOB_RUNNING) {
        ESP_LOGW(TAG, "download aborted: card lost");
        weread_download_cancel();
        // 卡已失效：释放还没写出的章节，由后台停手。
        // The card is gone: drop unwritten chapters and let the worker stop.
        wr_chapter_item_t item;
        while (xQueueReceive(s_chapters, &item, 0) == pdTRUE) free(item.text);
        if (s_writer_open) wr_book_writer_abort(&s_writer);
        s_writer_open = false;
        s_dl.state = WR_JOB_FAILED;
        s_dl.error = WR_ERR_IO;
    }
    free(s_shelf);
    s_shelf = NULL;
    s_shelf_count = 0;
    s_cached_count = 0;
    s_store_generation = 0;
}

bool weread_page_tick(void) {
    if (!s_task) return false;
    apply_settle(INT64_MAX);
    take_shelf_handoff();
    bool changed = download_tick();
    LOCK();
    bool state_changed = s_shared.version != s_seen_version;
    s_seen_version = s_shared.version;
    UNLOCK();
    return changed || state_changed;
}
