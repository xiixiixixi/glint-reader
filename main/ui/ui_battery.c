/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 */
#include "ui_battery.h"

#include <stdio.h>

#include "esp_log.h"
#include "read_pico_pmu.h"
#include "ttf_font.h"
#include "ui_kit.h"

enum { SAMPLE_INTERVAL_MS = 30000 };

static pmu_battery_t s_sample = {.percent = -1};
static int64_t s_next_sample_ms;
static bool s_sampled;

bool ui_battery_refresh(int64_t now_ms) {
    if (s_sampled && now_ms < s_next_sample_ms) return false;
    s_next_sample_ms = now_ms + SAMPLE_INTERVAL_MS;
    pmu_battery_t next;
    esp_err_t result = read_pico_pmu_read_battery(&next);
    bool changed = next.percent != s_sample.percent || next.charge_state != s_sample.charge_state;
    if (!s_sampled || changed) {
        ESP_LOGI("battery", "percent=%d charge=%s mv=%u read=%s", next.percent,
                 pmu_charge_name(next.charge_state), (unsigned)next.millivolts, esp_err_to_name(result));
    }
    s_sample = next;
    s_sampled = true;
    return changed;
}

void ui_battery_draw(uint8_t* fb, EpdRect area) {
    char label[16] = "--%";
    if (s_sample.percent >= 0) snprintf(label, sizeof(label), "%d%%", s_sample.percent);
    const int cy = area.y + area.height / 2;
    const int right = area.x + area.width;
    const int icon_width = 32, label_gap = 8;
    int px = UI_PX_CAPTION;
    while (px > 18 && ttf_text_width_px(px, label) + icon_width + label_gap > area.width) --px;
    const int x = right - ttf_text_width_px(px, label) - label_gap - icon_width;
    ui_clear_rect_fast(fb, area);
    ui_text_vc(fb, right, cy, px, label, EPD_DRAW_ALIGN_RIGHT, false);
    ui_fill_round_rect(fb, (EpdRect){x, cy - 9, 28, 18}, 3, UI_GRAY_BLACK);
    epd_fill_rect((EpdRect){x + 28, cy - 4, 4, 8}, UI_GRAY_BLACK, fb);
    if (s_sample.charge_state == PMU_CHARGE_CHARGING) {
        epd_fill_triangle(x + 17, cy - 7, x + 9, cy + 1, x + 16, cy + 1, UI_GRAY_WHITE, fb);
        epd_fill_triangle(x + 19, cy - 1, x + 12, cy + 7, x + 13, cy - 1, UI_GRAY_WHITE, fb);
    } else {
        epd_fill_rect((EpdRect){x + 2, cy - 7, 24, 14}, UI_GRAY_WHITE, fb);
        if (s_sample.percent > 0) {
            epd_fill_rect((EpdRect){x + 4, cy - 5, (s_sample.percent * 20 + 99) / 100, 10},
                          UI_GRAY_BLACK, fb);
        }
    }
}

EpdRect ui_battery_header_area(app_ctx_t* ctx) {
    (void)ctx;
    return (EpdRect){ui_content_right() - UI_BRAND_ICON_SIZE - UI_GAP - UI_BATTERY_WIDTH,
                     UI_HEADER_TITLE_Y + (UI_BRAND_ICON_SIZE - UI_BATTERY_HEIGHT) / 2,
                     UI_BATTERY_WIDTH, UI_BATTERY_HEIGHT};
}

app_redraw_t ui_battery_header_tick(app_ctx_t* ctx) {
    if (!ui_battery_refresh(ctx->now_ms)) return APP_REDRAW_NONE;
    ui_battery_draw(ctx->fb, ui_battery_header_area(ctx));
    return APP_REDRAW_AREA;
}
