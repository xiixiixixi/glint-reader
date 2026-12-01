/* SPDX-License-Identifier: Apache-2.0
 * 系统更新页。/ Device firmware updates.
 */
#include <stdio.h>
#include <string.h>

#include "app_registry.h"
#include "system_update.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"

static system_update_status_t s_shown;
static int64_t s_painted;

static EpdRect primary(void) { return ui_row_rect(0, 1, UI_CONTENT_TOP + 326, UI_BTN_H); }
static EpdRect secondary(void) { return ui_row_rect(0, 1, UI_CONTENT_TOP + 438, UI_BTN_H); }

static bool downloading(void) { return system_update_status().state == UPDATE_DOWNLOADING; }

static bool prepared(void) {
    return s_shown.state == UPDATE_STAGED || s_shown.state == UPDATE_RESTART_BUSY;
}

static const char* detail(void) {
    switch (s_shown.state) {
        case UPDATE_IDLE: return "连接无线网络后检查新版本。";
        case UPDATE_CHECKING: return "正在检查新版本…";
        case UPDATE_CURRENT: return "已是最新版本。";
        case UPDATE_AVAILABLE: return "有新版本可安装。";
        case UPDATE_DOWNLOADING: return "正在下载并校验系统。";
        case UPDATE_STAGED: return "校验完成，重启即可使用新版。";
        case UPDATE_NO_WIFI: return "请先到「传书配网」连接网络。";
        case UPDATE_NETWORK_ERROR: return "未能连接更新服务，请稍后重试。";
        case UPDATE_VERIFY_ERROR: return "更新文件校验失败，可重新下载。";
        case UPDATE_FLASH_ERROR: return "写入失败，可重新下载。";
        case UPDATE_UNSUPPORTED: return "请用微光网页安装器升级一次。";
        case UPDATE_BUSY: return "设备正忙，请稍后重试。";
        case UPDATE_CANCELLED: return "已取消下载。";
        case UPDATE_RESTART_BUSY: return "暂时无法重启，请稍后重试。";
    }
    return "";
}

static void paint_status(uint8_t* fb) {
    const int y = UI_CONTENT_TOP;
    char line[72];
    snprintf(line, sizeof(line), "当前版本  %.31s", system_update_version());
    ui_text(fb, UI_MARGIN, y + 22, UI_PX_BODY, line, EPD_DRAW_ALIGN_LEFT, false);
    if (s_shown.available[0]) {
        snprintf(line, sizeof(line), "新版本  %s", s_shown.available);
        ui_text(fb, UI_MARGIN, y + 92, UI_PX_BODY, line, EPD_DRAW_ALIGN_LEFT, false);
    }
    ui_text(fb, UI_MARGIN, y + 191, UI_PX_LABEL_SM, detail(), EPD_DRAW_ALIGN_LEFT, false);
    if (s_shown.state == UPDATE_DOWNLOADING) {
        snprintf(line, sizeof(line), "%u%%", s_shown.percent);
        ui_text(fb, UI_MARGIN, y + 243, UI_PX_VALUE, line, EPD_DRAW_ALIGN_LEFT, false);
    }
    const char* action = "检查更新";
    if (prepared()) action = "重启使用新版";
    else if (s_shown.state == UPDATE_DOWNLOADING) action = "取消下载";
    else if (s_shown.state == UPDATE_CHECKING) action = "正在检查";
    else if (s_shown.state == UPDATE_NO_WIFI) action = "去连接无线网络";
    else if (s_shown.available[0]) action = "下载更新";
    ui_draw_button(fb, primary(), action, false);
    if (s_shown.available[0] && !prepared() && s_shown.state != UPDATE_CHECKING && s_shown.state != UPDATE_DOWNLOADING)
        ui_draw_button(fb, secondary(), "重新检查", false);
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    (void)ctx;
    ui_clear_page(fb);
    ui_draw_brand_header(fb, "系统更新", NULL);
    paint_status(fb);
    ui_draw_button(fb, ui_bar_rect(0, 1), "返回上一页", false);
    ui_draw_home_arrow(fb);
}

static void on_enter(app_ctx_t* ctx) {
    s_shown = system_update_status();
    // 配网返回后立即重新检查。/ Retry the original check after returning from Wi-Fi setup.
    if (ctx->returning && s_shown.state == UPDATE_NO_WIFI) {
        system_update_check();
        s_shown = system_update_status();
    }
    s_painted = ctx->now_ms;
}

static void update_page_exit(app_ctx_t* ctx) {
    (void)ctx;
    if (downloading()) system_update_cancel();
}

static app_redraw_t tick(app_ctx_t* ctx) {
    system_update_status_t next = system_update_status();
    bool changed = s_shown.state != next.state || strcmp(s_shown.available, next.available) != 0;
    if (!changed && (s_shown.percent == next.percent || ctx->now_ms - s_painted < 1800)) return APP_REDRAW_NONE;
    s_shown = next;
    s_painted = ctx->now_ms;
    if (changed) return APP_REDRAW_PAGE;
    EpdRect progress = {UI_MARGIN, UI_CONTENT_TOP + 236, 172, 78};
    ui_clear_rect_fast(ctx->fb, progress);
    char number[16];
    snprintf(number, sizeof(number), "%u%%", next.percent);
    ui_text(ctx->fb, UI_MARGIN, UI_CONTENT_TOP + 243, UI_PX_VALUE, number, EPD_DRAW_ALIGN_LEFT, false);
    return APP_REDRAW_AREA;
}

static EpdRect progress_area(app_ctx_t* ctx) {
    (void)ctx;
    return (EpdRect){UI_MARGIN, UI_CONTENT_TOP + 236, 172, 78};
}

static bool hit(EpdRect r, const ui_gesture_event_t* e) {
    return ui_rect_hit(r, e->x0, e->y0) && ui_rect_hit(r, e->x, e->y);
}

static app_redraw_t gesture(app_ctx_t* ctx, const ui_gesture_event_t* e) {
    if (e->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    if (hit(ui_bar_rect(0, 1), e)) ctx->request_return = true;
    else if (hit(primary(), e)) {
        if (prepared()) system_update_restart();
        else if (s_shown.state == UPDATE_DOWNLOADING) system_update_cancel();
        else if (s_shown.state == UPDATE_NO_WIFI) ctx->request_app = app_transfer_page();
        else if (s_shown.state != UPDATE_CHECKING) {
            if (s_shown.available[0]) system_update_download();
            else system_update_check();
        }
    } else if (hit(secondary(), e) && s_shown.available[0] && !prepared() &&
               s_shown.state != UPDATE_CHECKING && s_shown.state != UPDATE_DOWNLOADING) {
        system_update_check();
    }
    return tick(ctx);
}

const app_desc_t app_update = {
    .title = "系统更新", .enter_full = true, .has_active_io = downloading,
    .on_enter = on_enter, .on_exit = update_page_exit, .render = render, .on_tick = tick,
    .on_gesture = gesture, .area_hint = progress_area,
};
