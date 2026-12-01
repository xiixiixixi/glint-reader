/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 首页入口、云端阅读时长和本机同步状态。/ Home actions, cloud reading time and local sync status.
 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "app_registry.h"
#include "update/system_update.h"
#include "ui_battery.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "weread.h"

enum {
    CARD_TOP = UI_CONTENT_TOP + 20,
    CARD_HEIGHT = 410,
    CARD_RADIUS = 22,
    CARD_PAD = 32,
    ACTION_TOP = CARD_TOP + CARD_HEIGHT + 34,
    ACTION_HEIGHT = 98,
    STATS_CHECK_MS = 2000,
    DURATION_CAP = 40,
    STAT_LABEL_PX = 32,
    CLOUD_VALUE_PX = 52,
    SYNC_VALUE_PX = 38,
    SOFT_PAPER = 0xe0,
    RULE_GRAY = 0xc0,
};

static const struct {
    const char* label;
    const app_desc_t* (*page)(void);
} s_actions[] = {
    {"微信读书", app_weread_page},
    {"本地图书", app_book_page},
    {"传书配网", app_transfer_page},
    {"设置", app_settings_page},
};

typedef struct {
    char cloud_today[DURATION_CAP];
    char confirmed[DURATION_CAP];
    char pending[DURATION_CAP];
    char unconfirmed[DURATION_CAP];
    const char* sync_status;
    char new_version[32];
} home_snapshot_t;

static home_snapshot_t s_snapshot = {.sync_status = ""};
static int64_t s_stats_checked_ms;

static EpdRect action_rect(size_t index) {
    if (index == 0) return (EpdRect){UI_MARGIN, CARD_TOP, ui_content_width(), CARD_HEIGHT};
    return (EpdRect){UI_MARGIN, ACTION_TOP + (int)(index - 1) * ACTION_HEIGHT,
                     ui_content_width(), ACTION_HEIGHT};
}

static void draw_arrow(uint8_t* fb, int x, int y) {
    for (int i = 0; i < 2; ++i) {
        epd_draw_line(x - 12 + i, y - 12, x + i, y, UI_GRAY_BLACK, fb);
        epd_draw_line(x + i, y, x - 12 + i, y + 12, UI_GRAY_BLACK, fb);
    }
}

static void draw_book_mark(uint8_t* fb, int x, int y) {
    for (int i = 0; i < 2; ++i) {
        epd_draw_line(x, y - 15 + i, x + 20, y - 10 + i, UI_GRAY_BLACK, fb);
        epd_draw_line(x + 20, y - 10 + i, x + 40, y - 15 + i, UI_GRAY_BLACK, fb);
        epd_draw_line(x, y + 10 + i, x + 20, y + 16 + i, UI_GRAY_BLACK, fb);
        epd_draw_line(x + 20, y + 16 + i, x + 40, y + 10 + i, UI_GRAY_BLACK, fb);
    }
    epd_fill_rect((EpdRect){x, y - 15, 2, 26}, UI_GRAY_BLACK, fb);
    epd_fill_rect((EpdRect){x + 19, y - 10, 2, 27}, UI_GRAY_BLACK, fb);
    epd_fill_rect((EpdRect){x + 39, y - 15, 2, 26}, UI_GRAY_BLACK, fb);
}

static void format_duration(char value[DURATION_CAP], uint64_t seconds, const char* empty) {
    const uint64_t hours = seconds / 3600;
    if (!seconds && empty) snprintf(value, DURATION_CAP, "%s", empty);
    else if (hours >= 1000) snprintf(value, DURATION_CAP, "999+小时");
    else if (hours) snprintf(value, DURATION_CAP, "%" PRIu64 "时%02" PRIu64 "分", hours, seconds / 60 % 60);
    else if (seconds >= 60) snprintf(value, DURATION_CAP, "%" PRIu64 "分%02" PRIu64 "秒", seconds / 60, seconds % 60);
    else snprintf(value, DURATION_CAP, "%" PRIu64 "秒", seconds);
}

static const char* sync_status(const weread_sync_stats_t* sync) {
    if (sync->uploading) return "上传中";
    if (sync->pending_position && sync->pending_seconds) return "位置和时长待传";
    if (sync->pending_position) return "进度待上传";
    if (sync->pending_seconds) return "时长待上传";
    if (sync->unconfirmed_seconds) return "回执不明";
    return "无待上传";
}

static void format_cloud_today(char value[DURATION_CAP]) {
    uint64_t seconds = 0;
    weread_cloud_today_refresh();
    switch (weread_cloud_today(&seconds)) {
        case WR_CLOUD_TODAY_READY:
            format_duration(value, seconds, NULL);
            break;
        case WR_CLOUD_TODAY_LOADING:
            snprintf(value, DURATION_CAP, "查询中");
            break;
        case WR_CLOUD_TODAY_LOGIN:
            snprintf(value, DURATION_CAP, "请先登录");
            break;
        case WR_CLOUD_TODAY_NEEDS_KEY:
            snprintf(value, DURATION_CAP, "待开通统计");
            break;
        case WR_CLOUD_TODAY_UNAVAILABLE:
            snprintf(value, DURATION_CAP, "暂不可读");
            break;
        case WR_CLOUD_TODAY_IDLE:
            snprintf(value, DURATION_CAP, "待查询");
            break;
    }
}

static bool refresh_stats(app_ctx_t* ctx) {
    home_snapshot_t next = {0};
    weread_sync_stats_t sync;
    s_stats_checked_ms = ctx->now_ms;

    if (weread_sync_stats(&sync)) {
        format_duration(next.confirmed, sync.confirmed_seconds, "暂无回执");
        format_duration(next.pending, sync.pending_seconds, NULL);
        if (sync.unconfirmed_seconds) format_duration(next.unconfirmed, sync.unconfirmed_seconds, NULL);
        next.sync_status = sync_status(&sync);
    } else {
        format_duration(next.confirmed, 0, "—");
        format_duration(next.pending, 0, "—");
        next.sync_status = "状态未知";
    }
    format_cloud_today(next.cloud_today);
    system_update_auto_check();
    system_update_available(next.new_version);

    const bool changed = strcmp(next.cloud_today, s_snapshot.cloud_today) != 0
        || strcmp(next.confirmed, s_snapshot.confirmed) != 0
        || strcmp(next.pending, s_snapshot.pending) != 0
        || strcmp(next.unconfirmed, s_snapshot.unconfirmed) != 0
        || strcmp(next.sync_status, s_snapshot.sync_status) != 0
        || strcmp(next.new_version, s_snapshot.new_version) != 0;
    s_snapshot = next;
    return changed;
}

static void draw_stat(uint8_t* fb, int x, int y, int value_y, int value_px,
                      const char* label, const char* value) {
    ui_text_vc(fb, x, y, STAT_LABEL_PX, label, EPD_DRAW_ALIGN_LEFT, false);
    ui_text_vc(fb, x, value_y, value_px, value, EPD_DRAW_ALIGN_LEFT, false);
}

static void draw_reading_card(uint8_t* fb, EpdRect card) {
    const int left = card.x + CARD_PAD;
    const int right = card.x + card.width - CARD_PAD;
    const int middle = card.x + card.width / 2;
    const int top = card.y;
    const int title_y = top + 55;

    ui_draw_round_rect(fb, card, CARD_RADIUS, UI_GRAY_BLACK);
    draw_book_mark(fb, left, title_y);
    ui_text_vc(fb, left + 63, title_y, 56, s_actions[0].label, EPD_DRAW_ALIGN_LEFT, false);
    ui_text_vc(fb, right - 24, title_y, UI_PX_SUB, "打开书架", EPD_DRAW_ALIGN_RIGHT, false);
    draw_arrow(fb, right, title_y);
    epd_fill_rect((EpdRect){left, top + 107, right - left, 1}, RULE_GRAY, fb);

    const int cloud_y = top + 152;
    ui_text_vc(fb, left, cloud_y, STAT_LABEL_PX, "云端今日阅读", EPD_DRAW_ALIGN_LEFT, false);
    ui_text_vc(fb, right, cloud_y, CLOUD_VALUE_PX, s_snapshot.cloud_today, EPD_DRAW_ALIGN_RIGHT, false);

    const int sync_offset = 205;
    const int sync_top = top + sync_offset;
    const int label_y = sync_top + 89;
    const int value_y = sync_top + 135;
    ui_fill_round_rect(fb, (EpdRect){card.x + 10, sync_top, card.width - 20, card.height - sync_offset - 10},
                       CARD_RADIUS - 8, SOFT_PAPER);
    ui_text_vc(fb, left, sync_top + 35, STAT_LABEL_PX, "本机阅读同步", EPD_DRAW_ALIGN_LEFT, false);
    ui_text_vc(fb, right, sync_top + 35, STAT_LABEL_PX, s_snapshot.sync_status, EPD_DRAW_ALIGN_RIGHT, false);
    epd_fill_rect((EpdRect){left, sync_top + 61, right - left, 1}, RULE_GRAY, fb);

    const int column = (right - left) / 3;
    const bool awaiting_receipt = s_snapshot.unconfirmed[0] != '\0';
    draw_stat(fb, left, label_y, value_y, SYNC_VALUE_PX, "已上传", s_snapshot.confirmed);
    draw_stat(fb, awaiting_receipt ? left + column : middle + 22, label_y, value_y,
              SYNC_VALUE_PX, "待上传", s_snapshot.pending);
    if (awaiting_receipt) {
        draw_stat(fb, left + 2 * column, label_y, value_y, SYNC_VALUE_PX, "未确认", s_snapshot.unconfirmed);
    }
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    ui_clear_page(fb);
    ui_draw_brand_header(fb, UI_BRAND_NAME, NULL);
    ui_battery_draw(fb, ui_battery_header_area(ctx));
    draw_reading_card(fb, action_rect(0));

    for (size_t i = 1; i < sizeof(s_actions) / sizeof(s_actions[0]); ++i) {
        const EpdRect rect = action_rect(i);
        const int center_y = rect.y + rect.height / 2;
        ui_text_vc(fb, rect.x + 8, center_y, UI_PX_BODY, s_actions[i].label, EPD_DRAW_ALIGN_LEFT, false);
        if (s_actions[i].page == app_settings_page && s_snapshot.new_version[0]) {
            char notice[64];
            snprintf(notice, sizeof(notice), "新版本 %s", s_snapshot.new_version);
            ui_text_vc(fb, rect.x + rect.width - CARD_PAD - 28, center_y, UI_PX_CAPTION,
                       notice, EPD_DRAW_ALIGN_RIGHT, false);
        }
        draw_arrow(fb, rect.x + rect.width - CARD_PAD, center_y);
        if (i + 1 < sizeof(s_actions) / sizeof(s_actions[0])) {
            epd_fill_rect((EpdRect){rect.x, rect.y + rect.height - 1, rect.width, 1}, RULE_GRAY, fb);
        }
    }
}

static void on_enter(app_ctx_t* ctx) {
    ui_battery_refresh(ctx->now_ms);
    refresh_stats(ctx);
}

static app_redraw_t on_tick(app_ctx_t* ctx) {
    if (ctx->now_ms - s_stats_checked_ms < STATS_CHECK_MS) return APP_REDRAW_NONE;
    bool stats_changed = refresh_stats(ctx);
    app_redraw_t battery = ui_battery_header_tick(ctx);
    return stats_changed ? APP_REDRAW_PAGE : battery;
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* event) {
    if (event->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    for (size_t i = 0; i < sizeof(s_actions) / sizeof(s_actions[0]); ++i) {
        const EpdRect rect = action_rect(i);
        if (ui_rect_hit(rect, event->x0, event->y0) && ui_rect_hit(rect, event->x, event->y)) {
            ctx->request_app = s_actions[i].page == app_settings_page && s_snapshot.new_version[0]
                && event->x0 > rect.x + rect.width / 2 && event->x > rect.x + rect.width / 2
                ? app_update_page() : s_actions[i].page();
            break;
        }
    }
    return APP_REDRAW_NONE;
}

const app_desc_t app_launcher = {
    .title = "首页",
    .detail = "微信读书与阅读时长",
    .enter_full = true,
    .on_enter = on_enter,
    .render = render,
    .on_gesture = on_gesture,
    .on_tick = on_tick,
    .area_hint = ui_battery_header_area,
};
