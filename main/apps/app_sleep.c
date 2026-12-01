/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 休眠与关机入口。页面提交操作，由主循环统一收尾。
 * Standby and power-off actions. The main loop handles the transition.
 *
 * 冻结：按用户要求只保留休眠与手动关机，避免为电源键选择模式。
 * 触摸在同一按钮内抬起才提交。底栏保留返回上一页和直回首页。
 * Frozen: The simplified page offers standby and manual power-off. The
 * power key needs no mode selection. Actions require release inside the
 * original button. The footer retains Back and Home.
 */

#include "app.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"

#define STANDBY_Y (UI_CONTENT_TOP + 48)
#define POWER_OFF_Y (UI_CONTENT_TOP + 356)

static EpdRect action_rect(int y) {
    return ui_row_rect(0, 1, y, UI_BTN_H);
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    ui_clear_page(fb);
    ui_draw_brand_header(fb, "休眠与关机", NULL);

    ui_draw_button(fb, action_rect(STANDBY_Y), "立即休眠", false);
    ui_text(fb, UI_MARGIN, STANDBY_Y + UI_BTN_H + 24, UI_PX_BODY,
            "静置 5 分钟自动休眠。", EPD_DRAW_ALIGN_LEFT, false);
    ui_text(fb, UI_MARGIN, STANDBY_Y + UI_BTN_H + 76, UI_PX_BODY,
            "短按电源键休眠，再按回到原页。", EPD_DRAW_ALIGN_LEFT, false);

    ui_draw_button(fb, action_rect(POWER_OFF_Y), "关机", false);
    ui_text(fb, UI_MARGIN, POWER_OFF_Y + UI_BTN_H + 24, UI_PX_BODY,
            "长时间不用时可以关机。", EPD_DRAW_ALIGN_LEFT, false);
    ui_text(fb, UI_MARGIN, POWER_OFF_Y + UI_BTN_H + 76, UI_PX_BODY,
            "关机后，按住电源键约一秒开机。", EPD_DRAW_ALIGN_LEFT, false);

    if (ctx->failed_power != APP_POWER_NONE) {
        const char* message = ctx->failed_power == APP_POWER_OFF
            ? "关机失败，请重试。" : "暂时无法休眠，请重试。";
        ui_text(fb, UI_MARGIN, POWER_OFF_Y + UI_BTN_H + 168, UI_PX_CAPTION,
                message, EPD_DRAW_ALIGN_LEFT, false);
    }
    ui_draw_button(fb, ui_bar_rect(0, 1), "返回上一页", false);
    ui_draw_home_arrow(fb);
}

static bool same_target(EpdRect rect, const ui_gesture_event_t* event) {
    return ui_rect_hit(rect, event->x0, event->y0) && ui_rect_hit(rect, event->x, event->y);
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* event) {
    if (event->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    if (same_target(action_rect(STANDBY_Y), event)) {
        ctx->request_power = APP_POWER_STANDBY;
    } else if (same_target(action_rect(POWER_OFF_Y), event)) {
        ctx->request_power = APP_POWER_OFF;
    } else if (same_target(ui_bar_rect(0, 1), event)) {
        ctx->request_return = true;
    }
    return APP_REDRAW_NONE;
}

const app_desc_t app_sleep = {
    .title = "休眠与关机",
    .enter_full = true,
    .render = render,
    .on_gesture = on_gesture,
};
