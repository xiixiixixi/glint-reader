/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 */
#pragma once

#include "app.h"

enum { UI_BATTERY_WIDTH = 122, UI_BATTERY_HEIGHT = 36 };

// 清醒页面共用一个读数；绘制只读缓存。 / Awake pages share a sample; drawing only reads the cache.
bool ui_battery_refresh(int64_t now_ms);
void ui_battery_draw(uint8_t* fb, EpdRect area);
EpdRect ui_battery_header_area(app_ctx_t* ctx);
app_redraw_t ui_battery_header_tick(app_ctx_t* ctx);
