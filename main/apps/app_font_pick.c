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

#include <unistd.h>

#include "app.h"
#include "read_pico_sd.h"
#include "settings.h"
#include "ttf_font.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"

#define FONT_CARD_H 204
#define FONT_CARD_GAP 20
#define FONT_FIRST_Y (UI_CONTENT_TOP + 28)

static const struct {
    app_book_font_style_t style;
    const char* name;
} k_styles[] = {
    {APP_BOOK_FONT_LIGHT, "清爽"},
    {APP_BOOK_FONT_STANDARD, "标准"},
    {APP_BOOK_FONT_BOLD, "醒目"},
};

static bool s_save_error;

static EpdRect style_rect(size_t index) {
    return (EpdRect){UI_MARGIN, FONT_FIRST_Y + (int)index * (FONT_CARD_H + FONT_CARD_GAP),
                     ui_content_width(), FONT_CARD_H};
}

// 已选的外部字库保持不变。首次点样式时，优先使用随固件发行的完整字库。
// Retain a chosen font; a preset can adopt the bundled full font if no font was chosen.
static bool use_bundled_font(void) {
    static const char path[] = "/sdcard/fonts/ChillDuanSansVF.ttf";
    if (!ttf_font_is_builtin() || !ttf_font_path_is_builtin(app_settings_font_path())) return false;
    read_pico_sd_info_t sd = {0};
    if (read_pico_sd_get_info(&sd) != ESP_OK || !sd.mounted || access(path, R_OK) != 0) return false;
    if (ttf_font_open(path) != ESP_OK) return false;
    app_settings_set_font_path(path);
    return true;
}

static void on_enter(app_ctx_t* ctx) {
    (void)ctx;
    s_save_error = false;
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    (void)ctx;
    ui_clear_page(fb);
    ui_draw_brand_header(fb, "字体", "阅读样式");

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
        ui_text_vc(fb, left, rect.y + 129, 48, "书页翻开，故事开始。", EPD_DRAW_ALIGN_LEFT, false);
        ttf_set_weight(previous_weight);
    }
    if (s_save_error) {
        ui_text(fb, UI_MARGIN, 916, UI_PX_CAPTION, "样式未保存，请重试", EPD_DRAW_ALIGN_LEFT, false);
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
    for (size_t i = 0; i < sizeof(k_styles) / sizeof(k_styles[0]); ++i) {
        if (!same_target(style_rect(i), event)) continue;
        const bool changed = s_save_error || k_styles[i].style != app_settings_book_font_style();
        s_save_error = !app_settings_set_book_font_style(k_styles[i].style);
        const bool font_changed = !s_save_error && use_bundled_font();
        return changed || s_save_error || font_changed ? APP_REDRAW_FULL : APP_REDRAW_NONE;
    }
    return APP_REDRAW_NONE;
}

const app_desc_t app_font_pick = {
    .title = "字体",
    .detail = "阅读样式",
    .enter_full = true,
    .render = render,
    .on_enter = on_enter,
    .on_gesture = on_gesture,
};
