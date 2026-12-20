/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 事件循环。读取触摸、切页、刷屏、锁屏和延迟加载 SD 字体。
 *
 * Event loop for touch, navigation, display, locking and delayed SD font loading.
 *
 * 冻结：各页解释自己的手势；只有 owns_keys 页可接管三键，并须保留强刷和回首页入口。
 * 同键单指 500ms 只触发一次长按，中断取消。右下箭头按下直回首页。
 * 全屏游戏中隐藏箭头时热区交还页面，避免按确认时误退。
 * 左侧返回逐层恢复页面及其页码，不弹出页面列表。
 * Frozen: Pages interpret their own gestures. Pages owning the three keys keep full refresh and a Home exit.
 * A single-finger 500ms hold fires once; interruptions cancel it. In the simplified footer,
 * the bottom-right arrow goes straight Home on press. Back restores one page and its index at a time.
 * While a full-screen game hides Home, give its area to the page to prevent unintended exits.
 */

#include "app_loop.h"

#include <string.h>

#include "app_registry.h"
#include "continuous_du.h"
#include "display.h"
#include "e0470_epaper_waveform.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "read_pico_board.h"
#include "read_pico_pmu.h"
#include "read_pico_sd.h"
#include "settings.h"
#include "sleep.h"
#include "ttf_font.h"
#include "ui_kit.h"
#include "ui_menu.h"
#include "ui_gesture.h"
#include "weread.h"
#ifdef ESP_PLATFORM
#include "gb/usb_games.h"
#endif

#define TAG "app_loop"

// 触摸芯片报点率远高于屏幕，主循环空转一轮只等这么久。
// Touch reports far faster than the panel; idle this long per loop.
#define LOOP_TICK_MS 5
// SD 卡插上或者刚挂好时，隔一会儿再试一次存在设置里的字体。
// Retry the saved SD font shortly after a card appears or mounts.
#define FONT_RETRY_INTERVAL_MS 3000
#define MEDIA_POLL_INTERVAL_MS 500
#define PAGE_HISTORY_DEPTH 8

static int64_t s_lock_ignore_until_ms;

void app_lock_ignore_for(int64_t ms) {
    s_lock_ignore_until_ms = esp_timer_get_time() / 1000 + ms;
}

void app_present(app_ctx_t* ctx, const app_desc_t* app, app_redraw_t redraw) {
    enum EpdDrawError result = EPD_DRAW_SUCCESS;
    // 微信读书后台联网收发数据时按批量读写留行缓冲余量（同传书页）；2026-11-27 真机上没有余量就欠载清屏重画。
    // Use the bulk-I/O scan margin while the WeRead worker is online (as the Transfer page does);
    // without it the scan underruns and the panel is cleared and redrawn (seen on the device, 2026-11-27).
    display_set_bulk_io(weread_net_is_up());
    if (app->present != NULL && app->present(ctx, redraw)) return;
    switch (redraw) {
        case APP_REDRAW_NONE:
        case APP_REDRAW_DONE:
            return;
        case APP_REDRAW_AREA: {
            // 回调已经画好了 fb，这里只负责把它那一块推上屏。
            // The callback already painted fb; push that rectangle only.
            EpdRect area = app->area_hint != NULL
                ? app->area_hint(ctx)
                : ui_content_refresh_area();
            result = update_display_area_with(
                ctx->hl, &E0470_WAVEFORM, APP_DYNAMIC_REFRESH_MODE, area
            );
            break;
        }
        case APP_REDRAW_FULL:
            if (app->render != NULL) app->render(ctx, ctx->fb);
            result = APP_PAGE_FORCE_FULL
                ? update_display_full(ctx->hl)
                : update_display_mode(ctx->hl, APP_PAGE_REFRESH_MODE);
            break;
        case APP_REDRAW_PAGE:
        default:
            if (app->render != NULL) app->render(ctx, ctx->fb);
            result = update_display_mode(ctx->hl, APP_PAGE_REFRESH_MODE);
            break;
    }
    guard_draw_result(ctx->hl, result);
}

// 中断边界先清页面装饰再清识别器。/ Clear decoration before resetting recognition.
static void cancel_gesture(app_ctx_t* ctx, const app_desc_t* app, ui_gesture_t* gesture) {
    if (gesture->active && app->on_gesture) {
        ui_gesture_event_t event = { .type = UI_GESTURE_CANCEL,
            .x0 = gesture->x0, .y0 = gesture->y0, .x = gesture->x, .y = gesture->y };
        const app_desc_t* requested = ctx->request_app;
        bool home_requested = ctx->request_home;
        bool return_requested = ctx->request_return;
        app_power_action_t power_requested = ctx->request_power;
        app_redraw_t redraw = app->on_gesture(ctx, &event);
        ctx->request_app = requested;
        ctx->request_home = home_requested;
        ctx->request_return = return_requested;
        ctx->request_power = power_requested;
        ui_gesture_reset(gesture);
        app_present(ctx, app, redraw);
    }
    ui_gesture_reset(gesture);
}

static void present_page(app_ctx_t* ctx, const app_desc_t* app,
                         ui_gesture_t* gesture, app_redraw_t redraw) {
    if (redraw == APP_REDRAW_PAGE || redraw == APP_REDRAW_FULL)
        cancel_gesture(ctx, app, gesture);
    app_present(ctx, app, redraw);
}

typedef struct {
    const app_desc_t* page;
    int leaf;
} page_origin_t;

// 空槽常带着抬起事件或残留坐标，不能进页面看到的快照；抬手后保留最后一次位置。
// Empty slots often carry lift events or stale coords; keep last position on lift.
static void debounce_touch(
    cst836u_touch_t* latest, const cst836u_touch_t* raw, bool released
) {
    if (raw->touched) {
        *latest = *raw;
        for (int i = 0; i < CST836U_MAX_POINTS; i++) {
            if (!latest->points[i].active) {
                memset(&latest->points[i], 0, sizeof(latest->points[i]));
            }
        }
    } else if (released) {
        latest->touched = false;
        latest->count = 0;
        for (int i = 0; i < CST836U_MAX_POINTS; i++) {
            latest->points[i].active = false;
        }
    }
    memcpy(latest->raw, raw->raw, sizeof(raw->raw));
}

static bool try_load_saved_sd_font(bool allow_probe) {
    const char* path = app_settings_font_path();
    if (ttf_font_path_is_builtin(path)) return false;
    if (ttf_font_ready() && !ttf_font_is_builtin()
        && strcmp(ttf_font_path(), path) == 0) {
        return false;
    }

    read_pico_sd_info_t info;
    esp_err_t err = read_pico_sd_get_info(&info);
    if (err == ESP_ERR_NOT_FINISHED) return false;
    if (!info.mounted) {
        if (allow_probe && err == ESP_ERR_INVALID_STATE) read_pico_sd_start_probe();
        return false;
    }
    return ttf_font_open(path) == ESP_OK && !ttf_font_is_builtin();
}

// 先停文件使用者，再换字体；此处只观察挂载，不卸载也不重新挂载。
// Stop file consumers before font fallback; observe mounting without unmounting or remounting.
static bool poll_media(app_ctx_t* ctx, const app_desc_t* current,
                       bool* mounted, bool* invalidated) {
    read_pico_sd_info_t info = {0};
    esp_err_t err = read_pico_sd_get_info(&info);
    if (err == ESP_ERR_NOT_FINISHED) return false;
    bool ready = err == ESP_OK && info.mounted;
    bool lost = *mounted && !ready;
    *mounted = ready;
    if (ready) *invalidated = false;
    if (!lost) return false;
    *invalidated = true;
    if (current->on_media_lost) current->on_media_lost(ctx);
    if (ttf_font_ready() && !ttf_font_is_builtin()) ttf_font_open_builtin();
    return true;
}

static bool page_keeps_awake(const app_desc_t* app) {
    return app->blocks_idle_sleep || (app->has_active_io && app->has_active_io());
}

// 休眠保留当前页；关机或联网专用页先停止页面资源。
// Standby keeps the current page. Shutdown and network service pages release page resources first.
static void perform_power_action(
    app_ctx_t* ctx, const app_desc_t* current, ui_gesture_t* gesture,
    int* held_key, bool* media_mounted, bool* media_invalidated,
    int64_t* last_media_poll_ms, app_power_action_t action
) {
    *held_key = -1;
    cancel_gesture(ctx, current, gesture);
    const bool power_off = action == APP_POWER_OFF;
    const bool release_page = power_off || page_keeps_awake(current);
    const int leaf = ctx->leaf;
    if (release_page && current->on_exit != NULL) current->on_exit(ctx);
    if (power_off) weread_wait_upload(WR_UPLOAD_WAIT_MS);
    bool ready = power_off ? weread_prepare_standby() : weread_prepare_reader_lock();
    bool woke = false;
    if (ready) woke = enter_lock_and_sleep(ctx->hl, &s_lock_ignore_until_ms, power_off);
    else ESP_LOGW(TAG, "power action postponed: background work still busy");
    ctx->failed_power = woke ? APP_POWER_NONE : action;
    ctx->now_ms = esp_timer_get_time() / 1000;
    if (release_page && current->on_enter != NULL) current->on_enter(ctx);
    ctx->leaf = leaf;
    if (ready) weread_resume_standby();
    poll_media(ctx, current, media_mounted, media_invalidated);
    *last_media_poll_ms = ctx->now_ms;
    ctx->consumed = true;
    ctx->pressed = false;
    ctx->released = false;
    // 锁屏图还在面板上，整屏更新恢复当前页。/ Replace the visible lock face with one full redraw of the active page.
    app_present(ctx, current, ready ? APP_REDRAW_FULL : APP_REDRAW_PAGE);
    if (woke) ESP_LOGI(TAG, "standby: %s visible in %lld ms", current->title,
                       esp_timer_get_time() / 1000 - ctx->now_ms);
}

void app_loop_run(const app_loop_config_t* config) {
    const app_desc_t* current = config->first_app != NULL
        ? config->first_app
        : app_home_page();

    cst836u_info_t touch_info = { 0 };
    cst836u_get_info(config->tp, &touch_info);
    cst836u_touch_t latest = { 0 };

    app_ctx_t ctx = {
        .hl = config->hl,
        .fb = config->fb,
        .acc = config->acc,
        .tp = config->tp,
        .sensor_ready = config->sensor_ready,
        .continuous_ready = continuous_du_init(),
        .touch = &latest,
        .touch_info = &touch_info,
    };

    bool was_touched = false;
    ui_gesture_t gesture = {0};
    page_origin_t history[PAGE_HISTORY_DEPTH];
    size_t history_count = 0;
    const app_desc_t* home = app_home_page();
    int held_key = -1;
    int64_t held_since_ms = 0;
    int64_t last_lock_poll_ms = 0;
    int64_t last_input_ms = esp_timer_get_time() / 1000;
    int64_t last_font_retry_ms = 0;
    int64_t last_media_poll_ms = 0;
    bool media_mounted = ttf_font_ready() && !ttf_font_is_builtin();
    bool media_invalidated = false;
    app_lock_ignore_for(APP_LOCK_IGNORE_BOOT_MS);

    if (current->on_enter != NULL) current->on_enter(&ctx);
    poll_media(&ctx, current, &media_mounted, &media_invalidated);
    // 首帧必须整屏 GC16：fb 里还是 app_main 画的开机图，DU 盖不掉。
    // First frame must be full GC16: fb still holds the splash; DU cannot cover it.
    app_present(&ctx, current, APP_REDRAW_FULL);
    ESP_LOGI(TAG, "UI ready on %s", current->title);
    if (config->on_ready) config->on_ready();

#ifdef ESP_PLATFORM
    usb_games_init();
#endif
    while (true) {
#ifdef ESP_PLATFORM
        // 主循环独占文件操作，执行期间不切页、不休眠。网络传书与运行中的游戏保留文件所有权。
        // Serialize USB with navigation and sleep. Leave file ownership to transfer and game sessions.
        bool usb_busy = was_touched || current->holds_pmu || current == app_transfer_page() ||
                        current == app_update_page() || current == app_gb_page() ||
                        (current->has_active_io && current->has_active_io());
        if (usb_games_poll(usb_busy)) last_input_ms = esp_timer_get_time() / 1000;
#endif
        weread_sync_pump();
        cst836u_touch_t touch = { 0 };
        esp_err_t err = cst836u_read(config->tp, &touch);
        if (err != ESP_OK) {
            ESP_LOGE(TAG, "CST836U read failed: %s", esp_err_to_name(err));
            memset(&touch, 0, sizeof(touch));
        }

        const bool pressed = touch.touched && !was_touched;
        const bool released = !touch.touched && was_touched;
        debounce_touch(&latest, &touch, released);
        ctx.now_ms = esp_timer_get_time() / 1000;
        // 触摸、独占 PMU、以及声明不自动休眠的页都算活动。页面自己的轮询刷新不重置。
        // Touch, PMU-owning pages, and pages that block idle sleep count as activity. A page's own poll does not reset it.
        if (current->holds_pmu || page_keeps_awake(current)
            || (err == ESP_OK && (touch.touched || released))) {
            last_input_ms = ctx.now_ms;
        }
        ctx.pressed = pressed;
        ctx.released = released;
        ctx.consumed = false;
        ctx.request_app = NULL;
        ctx.request_home = false;
        ctx.request_return = false;
        ctx.request_power = APP_POWER_NONE;

        if (ctx.now_ms - last_media_poll_ms >= MEDIA_POLL_INTERVAL_MS) {
            last_media_poll_ms = ctx.now_ms;
            if (poll_media(&ctx, current, &media_mounted, &media_invalidated)) {
                held_key = -1;
                cancel_gesture(&ctx, current, &gesture);
                ctx.consumed = true;
                ctx.pressed = ctx.released = false;
                was_touched = touch.touched;
                app_present(&ctx, current, APP_REDRAW_FULL);
                // 本轮旧输入不再触发动作，下一轮恢复正常事件处理。
                // Discard this tick's stale input, then resume normal dispatch next tick.
                vTaskDelay(pdMS_TO_TICKS(LOOP_TICK_MS));
                continue;
            }
        }

        if (err != ESP_OK) {
            held_key = -1;
            cancel_gesture(&ctx, current, &gesture);
            ctx.consumed = true;
        }
        if (pressed && err == ESP_OK) {
            held_key = -1;
            const int key = ui_key_hit_test(touch.x, touch.y);
            const bool home_hit = ui_home_arrow_hit_test(touch.x, touch.y) &&
                (!current->owns_keys || !current->home_arrow_visible || current->home_arrow_visible());
            ctx.consumed = true;
            if (key >= 0 || home_hit) cancel_gesture(&ctx, current, &gesture);
            if (key >= 0 && current->owns_keys) {
                app_redraw_t redraw = current->on_key ? current->on_key(&ctx, key) : APP_REDRAW_NONE;
                present_page(&ctx, current, &gesture, redraw);
                if (current->on_key_long && touch.count == 1) {
                    held_key = key;
                    held_since_ms = ctx.now_ms;
                }
            } else if (key == UI_KEY_2) {
                if (current->present != NULL && current->present(&ctx, APP_REDRAW_FULL)) {
                } else if (current->render != NULL) {
                    current->render(&ctx, ctx.fb);
                    guard_draw_result(ctx.hl, update_display_full(ctx.hl));
                }
            } else if (key == UI_KEY_3 || home_hit) {
                ctx.request_home = true;
            } else if (key >= 0) {
                app_redraw_t redraw = current->on_key ? current->on_key(&ctx, key) : APP_REDRAW_NONE;
                if (redraw == APP_REDRAW_NONE)
                    ESP_LOGI(TAG, "KEY%d pressed, no action bound", key + 1);
                present_page(&ctx, current, &gesture, redraw);
            } else if (current->on_gesture) {
                ctx.consumed = false;
            } else {
                // 旧页按下先收到 consumed=true，仅 NONE 为同轮 tick 放行。
                // Legacy press sees consumed=true; only NONE clears it for this tick.
                app_redraw_t redraw = current->on_touch
                    ? current->on_touch(&ctx, &latest) : APP_REDRAW_NONE;
                app_present(&ctx, current, redraw);
                if (redraw == APP_REDRAW_NONE) ctx.consumed = false;
            }
        }
        if (err == ESP_OK) was_touched = touch.touched;
        if (current->on_gesture && err == ESP_OK) {
            ui_gesture_event_t event;
            if (ui_gesture_feed(&gesture, &ctx, &event)) {
                app_redraw_t redraw = current->on_gesture(&ctx, &event);
                present_page(&ctx, current, &gesture, redraw);
                if (redraw != APP_REDRAW_NONE) ctx.consumed = true;
            }
        }

        ctx.now_ms = esp_timer_get_time() / 1000;
        rails_idle_check(ctx.now_ms);

        // 电源键短按或空闲超时 = 锁屏。自检页要连着占用 PMU，这时不抢它的事件队列。
        // Short power-key press or idle timeout locks. A page that holds the PMU keeps its event queue.
        if (read_pico_pmu_ready() && !current->holds_pmu
            && ctx.now_ms - last_lock_poll_ms >= APP_LOCK_POLL_MS) {
            last_lock_poll_ms = ctx.now_ms;
            if (read_pico_pmu_take_key_short()) {
                if (ctx.now_ms < s_lock_ignore_until_ms) {
                    ESP_LOGI(TAG, "ignore carried-over KEY_SHORT");
                } else {
                    if (ctx.request_power == APP_POWER_NONE) ctx.request_power = APP_POWER_STANDBY;
                }
            } else if (ctx.now_ms >= s_lock_ignore_until_ms
                       && ctx.now_ms - last_input_ms >= APP_AUTO_SLEEP_MS) {
                ESP_LOGI(TAG, "idle lock");
                if (ctx.request_power == APP_POWER_NONE) ctx.request_power = APP_POWER_STANDBY;
            }
        }

        // 设置里存的字体在 SD 卡上，开机时卡可能还没挂好，这里定期重试。
        // The saved font lives on the card; retry until the mount is ready.
        if (ctx.now_ms - last_font_retry_ms >= FONT_RETRY_INTERVAL_MS) {
            last_font_retry_ms = ctx.now_ms;
            if (try_load_saved_sd_font(!media_invalidated)) {
                held_key = -1;
                cancel_gesture(&ctx, current, &gesture);
                ctx.consumed = true;
                app_present(&ctx, current, APP_REDRAW_FULL);
                ESP_LOGI(TAG, "TTF font ready");
            }
        }

        if (held_key >= 0) {
            if (ctx.request_app || ctx.request_home || ctx.request_return || ctx.request_power != APP_POWER_NONE ||
                !touch.touched ||
                touch.count != 1 || ui_key_hit_test(touch.x, touch.y) != held_key ||
                ctx.now_ms < held_since_ms) {
                held_key = -1;
            } else if (!pressed && ctx.now_ms - held_since_ms >= UI_LONG_PRESS_MS) {
                int key = held_key;
                held_key = -1;
                ctx.consumed = true;
                present_page(&ctx, current, &gesture, current->on_key_long(&ctx, key));
            }
        }
        if (!ctx.request_app && !ctx.request_home && !ctx.request_return && ctx.request_power == APP_POWER_NONE &&
            current->on_tick != NULL) {
            app_redraw_t redraw = current->on_tick(&ctx);
            if (redraw == APP_REDRAW_PAGE || redraw == APP_REDRAW_FULL) held_key = -1;
            present_page(&ctx, current, &gesture, redraw);
        }
        if (weread_poll_reader_lock(touch.touched || released || ctx.request_home || ctx.request_return ||
                                    ctx.request_app || ctx.request_power == APP_POWER_OFF)) {
            ctx.request_power = APP_POWER_STANDBY;
        }
        if (ctx.request_power != APP_POWER_NONE && !current->holds_pmu) {
            if (config->before_power_action) config->before_power_action();
            perform_power_action(
                &ctx, current, &gesture, &held_key, &media_mounted, &media_invalidated,
                &last_media_poll_ms, ctx.request_power
            );
            last_input_ms = ctx.now_ms;
        } else if (ctx.request_return || ctx.request_app || ctx.request_home) {
            const app_desc_t* next = ctx.request_app;
            const bool go_back = ctx.request_return;
            int leaf = 0;
            held_key = -1;
            cancel_gesture(&ctx, current, &gesture);
            ctx.request_app = NULL;
            ctx.request_home = false;
            ctx.request_return = false;
            ctx.consumed = true;
            if (go_back && history_count > 0) {
                page_origin_t origin = history[--history_count];
                next = origin.page;
                leaf = origin.leaf;
            } else if (go_back || !next || next == home) {
                next = home;
                history_count = 0;
            } else if (next != current) {
                if (history_count == PAGE_HISTORY_DEPTH) {
                    memmove(history, history + 1, (PAGE_HISTORY_DEPTH - 1) * sizeof(*history));
                    --history_count;
                }
                history[history_count++] = (page_origin_t){ .page = current, .leaf = ctx.leaf };
            }
            if (next != current) {
                if (current->on_exit) current->on_exit(&ctx);
                current = next;
                ctx.failed_power = APP_POWER_NONE;
                ctx.returning = go_back;
                ctx.leaf = leaf;
                if (current->on_enter) current->on_enter(&ctx);
                ctx.returning = false;
                if (go_back) ctx.leaf = leaf;
                app_present(&ctx, current, current->enter_full ? APP_REDRAW_FULL : APP_REDRAW_PAGE);
                ESP_LOGI(TAG, "page -> %s", current->title);
            }
        }
        vTaskDelay(pdMS_TO_TICKS(LOOP_TICK_MS));
    }
}
