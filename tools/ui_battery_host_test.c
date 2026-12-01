/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "esp_log.h"

#undef ESP_LOGI
#define ESP_LOGI(tag, ...) printf(__VA_ARGS__), putchar('\n')
void epd_fill_rect(EpdRect r, uint8_t color, uint8_t* fb);
#include "../main/ui/ui_battery.c"

static pmu_battery_t reading = {.percent = -1};
static int reads, bolts;
static char label[8];
static EpdRect cleared;

esp_err_t read_pico_pmu_read_battery(pmu_battery_t* out) {
    ++reads;
    *out = reading;
    return ESP_OK;
}
const char* pmu_charge_name(uint8_t state) { return state == PMU_CHARGE_CHARGING ? "charging" : "idle"; }
const char* esp_err_to_name(esp_err_t err) { return err == ESP_OK ? "OK" : "error"; }
int ui_content_right(void) { return UI_LOCK_WIDTH - UI_MARGIN; }
int ttf_text_width_px(int px, const char* text) { return (int)strlen(text) * px; }
void ui_clear_rect_fast(uint8_t* fb, EpdRect r) { (void)fb; cleared = r; }

static void assert_inside(int x, int y) {
    assert(x >= cleared.x && x < cleared.x + cleared.width);
    assert(y >= cleared.y && y < cleared.y + cleared.height);
}
void ui_text_vc(uint8_t* fb, int x, int cy, int px, const char* text, enum EpdFontFlags align, bool inv) {
    (void)fb;
    assert(!inv && align == EPD_DRAW_ALIGN_RIGHT && x == cleared.x + cleared.width);
    assert_inside(x - ttf_text_width_px(px, text), cy);
    snprintf(label, sizeof(label), "%s", text);
}
void epd_fill_rect(EpdRect r, uint8_t color, uint8_t* fb) {
    (void)fb; (void)color;
    assert_inside(r.x, r.y);
    assert_inside(r.x + r.width - 1, r.y + r.height - 1);
}
void ui_fill_round_rect(uint8_t* fb, EpdRect r, int radius, uint8_t color) {
    (void)radius;
    epd_fill_rect(r, color, fb);
}
void epd_fill_triangle(int x, int y, int x1, int y1, int x2, int y2, uint8_t color, uint8_t* fb) {
    (void)fb;
    assert(color == UI_GRAY_WHITE);
    assert_inside(x, y);
    assert_inside(x1, y1);
    assert_inside(x2, y2);
    ++bolts;
}

int main(void) {
    app_ctx_t ctx = {0};
    assert(ui_battery_header_tick(&ctx) == APP_REDRAW_NONE);
    ui_battery_draw(ctx.fb, ui_battery_header_area(&ctx));
    assert(!strcmp(label, "--%") && reads == 1 && bolts == 0);
    assert(cleared.x + cleared.width + UI_GAP <= ui_content_right() - UI_BRAND_ICON_SIZE);
    reading = (pmu_battery_t){.percent = 0, .charge_state = PMU_CHARGE_CHARGING};
    ctx.now_ms = 29999;
    assert(ui_battery_header_tick(&ctx) == APP_REDRAW_NONE && reads == 1);
    ctx.now_ms++;
    assert(ui_battery_header_tick(&ctx) == APP_REDRAW_AREA && reads == 2);
    assert(!strcmp(label, "0%") && bolts == 2);
    ctx.now_ms += 30000;
    assert(ui_battery_header_tick(&ctx) == APP_REDRAW_NONE && reads == 3);
    reading.percent = -1;
    ctx.now_ms += 30000;
    assert(ui_battery_header_tick(&ctx) == APP_REDRAW_AREA);
    assert(!strcmp(label, "--%") && bolts == 4);
    reading = (pmu_battery_t){.percent = 100, .charge_state = PMU_CHARGE_FULL_INFERRED};
    ctx.now_ms += 30000;
    assert(ui_battery_header_tick(&ctx) == APP_REDRAW_AREA);
    assert(!strcmp(label, "100%") && bolts == 4);
    puts("battery UI host tests passed");
}
