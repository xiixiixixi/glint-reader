/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 底栏首页箭头和三键区的绘制与命中。
 *
 * Drawing and hit tests for the Home arrow and the touch-key strip.
 */

#include "ui_menu.h"

#include "ui_kit.h"

static EpdRect home_arrow_rect(void) {
    return (EpdRect){
        .x = epd_rotated_display_width() - UI_BAR_MARGIN - UI_MENU_BTN_SIZE,
        .y = UI_BAR_TOP,
        .width = UI_MENU_BTN_SIZE,
        .height = UI_MENU_BTN_SIZE,
    };
}

void ui_draw_home_arrow(uint8_t* framebuffer) {
    EpdRect rect = home_arrow_rect();
    int cx = rect.x + rect.width / 2;
    int cy = rect.y + rect.height / 2;
    ui_draw_selected_round_rect(framebuffer, rect, UI_BTN_RADIUS);
    epd_fill_triangle(cx, cy - 11, cx - 14, cy + 10, cx + 14, cy + 10, UI_GRAY_BLACK, framebuffer);
}

bool ui_home_arrow_hit_test(uint16_t x, uint16_t y) {
    return ui_rect_hit(home_arrow_rect(), x, y);
}

// 按 UI_KEY_PITCH 均分，三个按键的中心（80/240/400）正好落在各段中点，
// 手指偏一点也还在同一段里。
// Split by UI_KEY_PITCH so the three key centers (80/240/400) sit at mid-segment;
// a slight finger miss still lands in the same segment.
int ui_key_hit_test(uint16_t x, uint16_t y) {
    if (y < UI_KEY_AREA_TOP) return -1;
    int index = (int)x / UI_KEY_PITCH;
    if (index >= UI_KEY_COUNT) return -1;
    return index;
}
