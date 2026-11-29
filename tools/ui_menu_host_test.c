/* SPDX-License-Identifier: Apache-2.0
 * 中文：首页箭头绘制和点击边界测试。/ English: Home arrow drawing and hit bounds.
 */
#include "ui_menu.h"
#include "../main/ui/ui_kit.h"
#include <assert.h>
#include <stdio.h>

static EpdRect outlined;
static int triangles;
int epd_rotated_display_width(void) { return UI_LOCK_WIDTH; }
bool ui_rect_hit(EpdRect r, uint16_t x, uint16_t y) {
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}
void ui_draw_selected_round_rect(uint8_t* fb, EpdRect rect, int radius) {
    (void)fb;
    assert(radius == UI_BTN_RADIUS);
    outlined = rect;
}
void epd_fill_triangle(int x1, int y1, int x2, int y2, int x3, int y3, uint8_t gray, uint8_t* fb) {
    (void)fb;
    ++triangles;
    assert(x1 > x2 && x1 < x3 && y1 < y2 && y2 == y3 && gray == UI_GRAY_BLACK);
    assert(ui_rect_hit(outlined, x1, y1));
    assert(ui_rect_hit(outlined, x2, y2));
    assert(ui_rect_hit(outlined, x3, y3));
}

int main(void) {
    ui_draw_home_arrow(NULL);
    assert(triangles == 1);
    assert(outlined.x == UI_LOCK_WIDTH - UI_BAR_MARGIN - UI_BAR_H);
    assert(outlined.y == UI_BAR_TOP && outlined.width == UI_BAR_H && outlined.height == UI_BAR_H);
    assert(ui_home_arrow_hit_test(outlined.x, outlined.y));
    assert(ui_home_arrow_hit_test(outlined.x + outlined.width - 1, outlined.y + outlined.height - 1));
    assert(!ui_home_arrow_hit_test(outlined.x - 1, outlined.y));
    assert(!ui_home_arrow_hit_test(outlined.x, outlined.y - 1));
    assert(!ui_home_arrow_hit_test(outlined.x + outlined.width, outlined.y));
    assert(!ui_home_arrow_hit_test(outlined.x, outlined.y + outlined.height));
    assert(ui_key_hit_test(80, 1500) == UI_KEY_1);
    assert(ui_key_hit_test(240, 1500) == UI_KEY_2);
    assert(ui_key_hit_test(400, 1500) == UI_KEY_3);
    assert(ui_key_hit_test(80, 1216) == -1 && ui_key_hit_test(480, 1500) == -1);
    puts("navigation: direct Home arrow and touch key boundaries passed");
    return 0;
}
