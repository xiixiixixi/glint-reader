/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 阅读字体预设。不同选择只调整正文的字重；每本书的字号单独保留。
 * Reading font presets. Change the body weight and preserve each book's size.
 *
 * 冻结：切换样式整屏重绘，预览与正文采用同一字重。
 * Frozen: Changing styles redraws the full screen. Previews use the body weight.
 */

#include <stdio.h>
#include <string.h>

#include "app.h"
#include "app_registry.h"
#include "font_download.h"
#include "settings.h"
#include "ttf_font.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"

#define DOWNLOAD_Y (UI_CONTENT_TOP + 20)
#define DOWNLOAD_H 150
#define FONT_CARD_H 178
#define FONT_CARD_GAP 18
#define FONT_FIRST_Y (DOWNLOAD_Y + DOWNLOAD_H + 24)

static const struct {
    app_book_font_style_t style;
    const char* name;
} k_styles[] = {
    {APP_BOOK_FONT_LIGHT, "清爽"},
    {APP_BOOK_FONT_STANDARD, "标准"},
    {APP_BOOK_FONT_BOLD, "醒目"},
};

static bool s_save_error;
static bool s_activate_error;
static font_download_status_t s_status;
static int64_t s_progress_ms;

static EpdRect download_rect(app_ctx_t* ctx) {
    (void)ctx;
    return (EpdRect){UI_MARGIN, DOWNLOAD_Y, ui_content_width(), DOWNLOAD_H};
}

static bool has_active_io(void) {
    return s_status.state == FONT_DL_CONNECTING || s_status.state == FONT_DL_DOWNLOADING ||
           s_status.state == FONT_DL_CHECKING;
}

static bool prefers_custom_font(void) {
    const char* path = app_settings_font_path();
    return !ttf_font_path_is_builtin(path) && strcmp(path, FONT_DOWNLOAD_PATH) != 0;
}

static EpdRect style_rect(size_t index) {
    return (EpdRect){UI_MARGIN, FONT_FIRST_Y + (int)index * (FONT_CARD_H + FONT_CARD_GAP),
                     ui_content_width(), FONT_CARD_H};
}

// 字体对象由界面线程独占。验证成功后启用，保留已有的自选字体。
// Only the UI task changes the active font. Adopt the verified download and keep a custom selection.
static void apply_installed_font(void) {
    s_activate_error = false;
    if (prefers_custom_font()) return;
    const bool active = ttf_font_ready() && strcmp(ttf_font_path(), FONT_DOWNLOAD_PATH) == 0;
    if (!active && ttf_font_open(FONT_DOWNLOAD_PATH) != ESP_OK) {
        s_activate_error = true;
        return;
    }
    s_activate_error = !app_settings_set_font_path(FONT_DOWNLOAD_PATH);
}

static void on_enter(app_ctx_t* ctx) {
    s_save_error = s_activate_error = false;
    font_download_enter();
    s_status = font_download_status();
    s_progress_ms = ctx->now_ms;
    if (s_status.state == FONT_DL_INSTALLED) apply_installed_font();
}

static void on_font_exit(app_ctx_t* ctx) {
    (void)ctx;
    font_download_leave();
}

static void on_media_lost(app_ctx_t* ctx) {
    (void)ctx;
    font_download_media_lost();
    s_status = font_download_status();
    s_activate_error = false;
}

static void draw_download(uint8_t* fb) {
    EpdRect rect = download_rect(NULL);
    const char* title = "下载完整字库";
    const char* detail = "约 16 MB · 保存到存储卡";
    char progress[32];
    switch (s_status.state) {
        case FONT_DL_IDLE:
            break;
        case FONT_DL_CONNECTING:
            title = "正在连接无线网络";
            detail = "连接后自动开始下载";
            if (s_status.percent) {
                snprintf(progress, sizeof(progress), "%u%% · 已保存", s_status.percent);
                detail = progress;
            }
            break;
        case FONT_DL_DOWNLOADING:
        case FONT_DL_CHECKING:
            title = s_status.state == FONT_DL_DOWNLOADING ? "正在下载字库" : "正在校验字库";
            snprintf(progress, sizeof(progress), "%u%%", s_status.percent);
            detail = progress;
            break;
        case FONT_DL_INSTALLED:
            title = "完整字库已安装";
            detail = s_activate_error ? "启用失败，点此重试" :
                     prefers_custom_font() ? "已保留自选字体" : "已启用，可离线阅读";
            break;
        case FONT_DL_NO_WIFI:
            title = "去连接无线网络";
            detail = "连好网络，返回这里下载";
            break;
        case FONT_DL_NO_CARD:
            title = "检查存储卡";
            detail = "插好卡，点此进入「重新读取」";
            break;
        case FONT_DL_NO_SPACE:
            detail = "存储卡空间不足，清理后重试";
            break;
        case FONT_DL_NETWORK_ERROR:
            detail = "网络连接失败，点此重试";
            break;
        case FONT_DL_STORAGE_ERROR:
            detail = "存储卡读写失败，点此重试";
            break;
        case FONT_DL_VERIFY_ERROR:
            detail = "文件校验失败，点此重新下载";
            break;
        case FONT_DL_BUSY:
            detail = "设备正忙，稍后点此重试";
            break;
    }
    ui_clear_rect_fast(fb, rect);
    ui_draw_choice_round_rect(fb, rect, UI_BTN_RADIUS, false);
    ui_text_vc(fb, rect.x + 28, rect.y + 47, UI_PX_LABEL, title, EPD_DRAW_ALIGN_LEFT, false);
    ui_text_vc(fb, rect.x + 28, rect.y + 106, UI_PX_CAPTION, detail, EPD_DRAW_ALIGN_LEFT, false);
}

static app_redraw_t update_download(app_ctx_t* ctx) {
    font_download_status_t next = font_download_status();
    if (s_status.state == next.state && (s_status.percent == next.percent ||
        ctx->now_ms - s_progress_ms < 2000)) return APP_REDRAW_NONE;
    s_status = next;
    s_progress_ms = ctx->now_ms;
    if (next.state == FONT_DL_INSTALLED) {
        apply_installed_font();
        return APP_REDRAW_FULL;
    }
    draw_download(ctx->fb);
    return APP_REDRAW_AREA;
}

static app_redraw_t on_tick(app_ctx_t* ctx) {
    font_download_tick();
    return update_download(ctx);
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    (void)ctx;
    ui_clear_page(fb);
    ui_draw_brand_header(fb, "字体", "阅读样式");

    draw_download(fb);
    const app_book_font_style_t current = app_settings_book_font_style();
    for (size_t i = 0; i < sizeof(k_styles) / sizeof(k_styles[0]); ++i) {
        EpdRect rect = style_rect(i);
        const bool active = k_styles[i].style == current;
        const int left = rect.x + 28;
        const int right = rect.x + rect.width - 28;
        ui_draw_choice_round_rect(fb, rect, UI_BTN_RADIUS, active);
        ui_text_vc(fb, left, rect.y + 49, UI_PX_LABEL, k_styles[i].name, EPD_DRAW_ALIGN_LEFT, false);
        if (active)
            ui_text_vc(fb, right, rect.y + 49, UI_PX_CAPTION, "当前", EPD_DRAW_ALIGN_RIGHT, false);
        const int previous_weight = ttf_get_weight();
        ttf_set_weight(app_book_font_weight(k_styles[i].style));
        ui_text_vc(fb, left, rect.y + 116, 48, "书页翻开，故事开始。", EPD_DRAW_ALIGN_LEFT, false);
        ttf_set_weight(previous_weight);
    }
    if (s_save_error) {
        ui_text(fb, UI_MARGIN, 1000, UI_PX_CAPTION, "样式未保存，请重试", EPD_DRAW_ALIGN_LEFT, false);
    }
    ui_draw_button(fb, ui_bar_rect(0, 1), "返回上一页", false);
    ui_draw_home_arrow(fb);
}

static bool same_target(EpdRect rect, const ui_gesture_event_t* event) {
    return ui_rect_hit(rect, event->x0, event->y0) && ui_rect_hit(rect, event->x, event->y);
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* event) {
    if (event->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    if (same_target(ui_bar_rect(0, 1), event)) {
        ctx->request_return = true;
        return APP_REDRAW_NONE;
    }
    if (same_target(download_rect(ctx), event)) {
        if (has_active_io()) return APP_REDRAW_NONE;
        if (s_status.state == FONT_DL_NO_CARD) {
            ctx->request_app = app_storage_page();
            return APP_REDRAW_NONE;
        }
        if (s_status.state == FONT_DL_NO_WIFI) {
            ctx->request_app = app_transfer_page();
            return APP_REDRAW_NONE;
        }
        if (s_status.state == FONT_DL_INSTALLED) {
            if (!s_activate_error) return APP_REDRAW_NONE;
            apply_installed_font();
            return APP_REDRAW_FULL;
        }
        font_download_start();
        return update_download(ctx);
    }
    for (size_t i = 0; i < sizeof(k_styles) / sizeof(k_styles[0]); ++i) {
        if (!same_target(style_rect(i), event)) continue;
        const bool changed = s_save_error || k_styles[i].style != app_settings_book_font_style();
        s_save_error = !app_settings_set_book_font_style(k_styles[i].style);
        return changed || s_save_error ? APP_REDRAW_FULL : APP_REDRAW_NONE;
    }
    return APP_REDRAW_NONE;
}

const app_desc_t app_font_pick = {
    .title = "字体",
    .detail = "阅读样式",
    .enter_full = true,
    .render = render,
    .has_active_io = has_active_io,
    .on_enter = on_enter,
    .on_exit = on_font_exit,
    .on_media_lost = on_media_lost,
    .on_tick = on_tick,
    .area_hint = download_rect,
    .on_gesture = on_gesture,
};
