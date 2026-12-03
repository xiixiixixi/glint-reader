// 用模拟时钟驱动固件的阅读计时函数。/ Drive the firmware's reader tick with a simulated clock.
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "wr_store.h"

#define LOCK() ((void)0)
#define UNLOCK() ((void)0)
#define ESP_LOGW(...) ((void)0)
#define pdMS_TO_TICKS(ms) (ms)
enum { WR_RESUME_NONE, WR_RESUME_OFFLINE, REQ_READER_CLOUD, REQ_FLUSH, REQ_NETWORK_JOB, REQ_LOGIN, REQ_CLOUD_TODAY };
typedef enum { STANDBY_RUNNING, STANDBY_REQUESTED, STANDBY_PARKED, STANDBY_FAILED } standby_state_t;
static bool s_task = true, s_store_loaded = true, s_flush_in_progress, fail_writes;
static int64_t s_upload_backoff_ms, clock_ms;
static bool s_flush_again, s_reader_lock_deferred, has_ip, cancel_flag, cancel_unsent;
static int64_t response_ms;
static wr_pending_store_t s_store;
static struct {
    bool active, position_dirty, position_valid;
    int64_t last_tick_ms, last_persist_ms, last_lookup_ms, retry_cloud_ms;
    uint32_t unsaved_seconds, accumulate_ms;
    int pending_slot;
    wr_index_t index;
} s_reader;
static struct {
    int lookup_state;
    bool has_session;
    bool network_cancelled, transfer_claim;
    int active_job;
    standby_state_t standby;
    char lookup_book[WR_BOOK_ID_MAX];
    uint32_t lookup_generation, requests;
} s_shared;
static unsigned requests, snapshot_seconds, lookups, writes;

static bool ensure_store(void) { return true; }
static bool weread_has_session(void) { return s_shared.has_session; }
int wr_pending_capacity(const wr_pending_store_t* store) { return 1; }
const wr_pending_t* wr_pending_at(const wr_pending_store_t* store, int index) {
    assert(index == 0);
    return &store->slots[index];
}
static void weread_reader_flush_now(void);
static void apply_settle(int64_t deadline) {
    if (s_flush_again && !s_flush_in_progress && clock_ms < deadline) {
        s_flush_again = false;
        weread_reader_flush_now();
    }
}
void wr_index_free(wr_index_t* index) { }
static bool persist_reader(bool moved) {
    ++writes;
    s_reader.last_persist_ms = clock_ms;
    if (fail_writes) return false;
    s_store.slots[0].seconds += s_reader.unsaved_seconds;
    s_reader.unsaved_seconds = 0;
    s_reader.position_dirty = false;
    return true;
}
static void weread_reader_flush_now(void) {
    if (!s_shared.has_session || (!s_store.slots[0].seconds && !s_store.slots[0].position_dirty)) return;
    if (s_flush_in_progress) { s_flush_again = true; return; }
    snapshot_seconds = s_store.slots[0].seconds;
    s_flush_in_progress = true;
    ++requests;
}
static void request_reader_cloud(void) { ++lookups; }
static bool weread_net_has_ip(void) { return has_ip; }
static bool* weread_net_cancel_flag(void) { return &cancel_flag; }
static bool standby_radio_off(void) { return !has_ip; }
static int64_t esp_timer_get_time(void) { return clock_ms * 1000; }
static void weread_reader_sync_refresh(void) { ++lookups; }
static void wake(void) { }
static void acknowledge(void);
static void weread_sync_pump(void) {
    if (s_shared.standby == STANDBY_REQUESTED && cancel_flag && cancel_unsent) {
        s_flush_in_progress = false;
    }
    if (s_shared.standby == STANDBY_REQUESTED && !s_flush_in_progress) {
        has_ip = false;
        s_shared.standby = STANDBY_PARKED;
    }
}
static void vTaskDelay(int ms) {
    clock_ms += ms;
    if (s_flush_in_progress && response_ms && clock_ms >= response_ms) acknowledge();
}

#include "reader_tick.inc"

static void reset_reader(void) {
    memset(&s_reader, 0, sizeof(s_reader));
    memset(&s_store, 0, sizeof(s_store));
    memset(&s_shared, 0, sizeof(s_shared));
    strcpy(s_reader.index.info.book_id, "book");
    strcpy(s_store.slots[0].book_id, "book");
    s_reader.active = s_reader.position_valid = s_shared.has_session = true;
    clock_ms = s_upload_backoff_ms = requests = lookups = writes = snapshot_seconds = 0;
    fail_writes = false;
    s_flush_in_progress = false;
    s_flush_again = s_reader_lock_deferred = has_ip = cancel_flag = cancel_unsent = false;
    response_ms = 0;
}
static void run_seconds(unsigned seconds, bool reading) {
    for (unsigned i = 0; i < seconds * 4; ++i) {
        clock_ms += 250;
        weread_reader_tick(clock_ms, reading);
    }
}
static void acknowledge(void) {
    assert(s_flush_in_progress && s_store.slots[0].seconds >= snapshot_seconds);
    s_store.slots[0].seconds -= snapshot_seconds;
    s_flush_in_progress = false;
}
int main(void) {
    reset_reader();
    run_seconds(17, true);
    persist_reader(true);
    run_seconds(12, true);
    assert(requests == 0);
    run_seconds(1, true);
    assert(requests == 1 && snapshot_seconds == 30 && lookups == 0);
    acknowledge();
    run_seconds(30, true);
    assert(requests == 2 && snapshot_seconds == 30);

    // 一笔上传滞后时，新增阅读留给下一笔。/ A slow upload leaves new reading for the next request.
    run_seconds(42, true);
    assert(requests == 2);
    acknowledge();
    run_seconds(1, true);
    assert(requests == 3 && snapshot_seconds == 43);

    reset_reader();
    run_seconds(15, true);
    run_seconds(601, false);
    clock_ms += 10000;
    weread_reader_tick(clock_ms, true);
    run_seconds(14, true);
    assert(requests == 0 && lookups == 1);
    run_seconds(1, true);
    assert(requests == 1 && snapshot_seconds == 30);

    reset_reader();
    run_seconds(30, true);
    s_flush_in_progress = false;    // 确定失败，待传秒数仍在卡上。/ Definite failure preserves all queued seconds.
    s_upload_backoff_ms = clock_ms + 60000;
    run_seconds(59, true);
    assert(requests == 1);
    run_seconds(1, true);
    assert(requests == 2 && snapshot_seconds == 90);

    reset_reader();
    s_shared.has_session = false;
    run_seconds(29, true);
    s_shared.has_session = true;
    run_seconds(1, true);
    assert(requests == 1 && snapshot_seconds == 30);

    reset_reader();
    run_seconds(17, true);
    weread_reader_close();
    assert(requests == 1 && snapshot_seconds == 17 && !s_reader.active);

    reset_reader();
    fail_writes = true;
    run_seconds(44, true);
    assert(requests == 0 && writes == 2 && s_reader.unsaved_seconds == 44);
    fail_writes = false;
    run_seconds(1, true);
    assert(requests == 1 && snapshot_seconds == 45);

    reset_reader();
    s_store.slots[0].position_dirty = true;
    run_seconds(600, false);
    assert(lookups == 1 && requests == 1 && snapshot_seconds == 0);

    // 锁屏前发送在线尾数，离线尾数在短睡后立即入队。
    // Send a connected tail before lock; enqueue an offline tail even after a short sleep.
    reset_reader();
    has_ip = true;
    run_seconds(17, true);
    response_ms = clock_ms + 400;
    assert(weread_prepare_reader_lock());
    assert(clock_ms == 17400 && requests == 1 && snapshot_seconds == 17 && !has_ip);
    weread_resume_standby();
    assert(requests == 1 && !s_flush_again);

    reset_reader();
    run_seconds(17, true);
    assert(weread_prepare_reader_lock());
    assert(clock_ms == 17000 && s_store.slots[0].seconds == 17 && requests == 0);
    clock_ms += 10000;
    weread_resume_standby();
    assert(requests == 1 && snapshot_seconds == 17 && s_reader.last_tick_ms == clock_ms);

    // 已发出的慢回执在关闭无线前结算，不因等待窗口过去再发一次。
    // A delayed receipt settles before parking and is not replayed on wake.
    reset_reader();
    has_ip = true;
    s_shared.active_job = REQ_FLUSH;
    run_seconds(30, true);
    response_ms = clock_ms + WR_STANDBY_UPLOAD_GRACE_MS + 200;
    assert(weread_prepare_reader_lock());
    assert(cancel_flag && requests == 1 && clock_ms == response_ms && !has_ip);
    weread_resume_standby();
    assert(requests == 1);

    reset_reader();
    run_seconds(17, true);
    weread_reader_close();
    has_ip = true;
    response_ms = clock_ms + 400;
    assert(weread_prepare_reader_lock());
    assert(requests == 1 && snapshot_seconds == 17 && clock_ms == response_ms);

    reset_reader();
    run_seconds(17, true);
    has_ip = cancel_unsent = true;
    s_shared.active_job = REQ_FLUSH;
    assert(weread_prepare_reader_lock());
    assert(!s_flush_in_progress && s_store.slots[0].seconds == 17);
    weread_resume_standby();
    assert(requests == 2 && snapshot_seconds == 17);

    // 慢请求超过两次等待上限：保留短按意图，界面继续工作，回执完成后自动锁屏。
    // Outlive both wait budgets: keep the short press, return to the UI, then finish locking once parked.
    reset_reader();
    run_seconds(17, true);
    has_ip = true;
    s_shared.active_job = REQ_FLUSH;
    response_ms = clock_ms + 12000;
    assert(!weread_prepare_reader_lock() && s_reader_lock_deferred);
    assert(clock_ms == 17000 + WR_STANDBY_UPLOAD_GRACE_MS + WR_STANDBY_WAIT_MS);
    assert(!weread_poll_reader_lock(false));
    while (clock_ms < response_ms) {
        vTaskDelay(20);
        weread_sync_pump();
        weread_reader_tick(clock_ms, true);
    }
    assert(weread_poll_reader_lock(false) && weread_prepare_reader_lock());
    assert(!s_reader_lock_deferred && !has_ip && requests == 1 && !s_reader.unsaved_seconds);
    weread_resume_standby();
    assert(requests == 1);

    reset_reader();
    run_seconds(17, true);
    has_ip = true;
    s_shared.active_job = REQ_FLUSH;
    assert(!weread_prepare_reader_lock() && s_reader_lock_deferred);
    assert(!weread_poll_reader_lock(true) && !s_reader_lock_deferred && s_shared.standby == STANDBY_RUNNING);

    reset_reader();
    run_seconds(3, true);
    has_ip = true;
    s_shared.active_job = REQ_READER_CLOUD;
    assert(!weread_prepare_reader_lock() && s_reader_lock_deferred && !cancel_flag);
    // 查询结束时，尚未开始的上传由后台保留，允许先关无线。
    // Finishing the lookup leaves the queued upload intact while the radio parks.
    has_ip = false;
    s_shared.standby = STANDBY_PARKED;
    assert(weread_poll_reader_lock(false) && weread_prepare_reader_lock());
    weread_resume_standby();
    assert(snapshot_seconds == 3 && requests == 1);

    puts("reader tick: 30-second uploads, standby tails, pauses, backoff and in-flight checks passed");
    return 0;
}
