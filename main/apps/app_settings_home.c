/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 设备设置入口。/ Device settings shortcuts.
 */

#include <stddef.h>

#include "app_registry.h"
#include "ui_battery.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"

static const struct {
    const char* label;
    const app_desc_t* (*page)(void);
} s_items[] = {
    {"字体", app_font_pick_page},
    {"休眠壁纸", app_wallpaper_page},
    {"休眠与关机", app_sleep_page},
    {"存储卡", app_storage_page},
    {"系统更新", app_update_page},
    {"设备信息", app_device_info_page},
    {"设备自检", app_selftest_page},
};

static EpdRect tool_rect(size_t index) {
    return ui_grid_rect(0, 1, (int)index, UI_CONTENT_TOP + 24, 104);
}

static void on_enter(app_ctx_t* ctx) {
    ui_battery_refresh(ctx->now_ms);
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    ui_clear_page(fb);
    ui_draw_brand_title(fb, UI_MARGIN, UI_HEADER_RULE_Y / 2, UI_PX_TITLE, "设置");
    ui_hairline(fb, UI_HEADER_RULE_Y, UI_MARGIN, ui_content_width(), UI_GRAY_BLACK);
    ui_battery_draw(fb, ui_battery_header_area(ctx));
    for (size_t i = 0; i < sizeof(s_items) / sizeof(s_items[0]); ++i) {
        ui_draw_button(fb, tool_rect(i), s_items[i].label, false);
    }
    ui_draw_button(fb, ui_bar_rect(0, 1), "返回上一页", false);
    ui_draw_home_arrow(fb);
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* event) {
    if (event->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    const EpdRect back = ui_bar_rect(0, 1);
    if (ui_rect_hit(back, event->x0, event->y0) && ui_rect_hit(back, event->x, event->y)) {
        ctx->request_return = true;
        return APP_REDRAW_NONE;
    }
    for (size_t i = 0; i < sizeof(s_items) / sizeof(s_items[0]); ++i) {
        const EpdRect rect = tool_rect(i);
        if (ui_rect_hit(rect, event->x0, event->y0) && ui_rect_hit(rect, event->x, event->y)) {
            ctx->request_app = s_items[i].page();
            break;
        }
    }
    return APP_REDRAW_NONE;
}

const app_desc_t app_settings_home = {
    .title = "设置",
    .detail = "字体、休眠和设备工具",
    .enter_full = true,
    .on_enter = on_enter,
    .render = render,
    .on_gesture = on_gesture,
    .on_tick = ui_battery_header_tick,
    .area_hint = ui_battery_header_area,
};
