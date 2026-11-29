/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 用户设置读写。/ Load and save user preferences.
 */

#include "settings.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#define TAG "settings"
#define NVS_NS "read_pico"
#define NVS_KEY_FONT "font"
#define NVS_KEY_BOOK_PX "bk_px"
#define NVS_KEY_BOOK_SHAKE "bk_shake"
#define NVS_KEY_BOOK_FONT_STYLE "bk_font_style"
#define FONT_PATH_MAX 160

static char s_font[FONT_PATH_MAX];
static uint8_t s_book_px = 48;
static bool s_book_shake;
static app_book_font_style_t s_book_font_style;

static uint8_t valid_book_px(uint8_t px) {
    return px >= 36 && px <= 72 && (px - 36) % 4 == 0 ? px : 48;
}

void app_settings_init(void) {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        nvs_flash_erase();
        err = nvs_flash_init();
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "nvs init %s, use defaults", esp_err_to_name(err));
        return;
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) return;
    size_t font_len = sizeof(s_font);
    if (nvs_get_str(h, NVS_KEY_FONT, s_font, &font_len) != ESP_OK) {
        s_font[0] = '\0';
    }
    uint8_t book_px = 48, book_shake = 0;
    if (nvs_get_u8(h, NVS_KEY_BOOK_PX, &book_px) == ESP_OK) s_book_px = valid_book_px(book_px);
    if (nvs_get_u8(h, NVS_KEY_BOOK_SHAKE, &book_shake) == ESP_OK) s_book_shake = book_shake != 0;
    uint8_t book_font_style;
    if (nvs_get_u8(h, NVS_KEY_BOOK_FONT_STYLE, &book_font_style) == ESP_OK &&
        book_font_style < APP_BOOK_FONT_STYLE_COUNT) {
        s_book_font_style = (app_book_font_style_t)book_font_style;
    }
    nvs_close(h);
    ESP_LOGI(TAG, "font %s", s_font[0] ? s_font : "(builtin)");
}

const char* app_settings_font_path(void) {
    return s_font;
}

bool app_settings_set_font_path(const char* path) {
    if (path == NULL) path = "";
    if (strcmp(s_font, path) == 0) return true;
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool saved = nvs_set_str(h, NVS_KEY_FONT, path) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (saved) strlcpy(s_font, path, sizeof(s_font));
    return saved;
}

static bool nvs_put_u8(const char* key, uint8_t value) {
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK) return false;
    bool saved = nvs_set_u8(h, key, value) == ESP_OK && nvs_commit(h) == ESP_OK;
    nvs_close(h);
    return saved;
}

uint8_t app_settings_book_px(void) {
    return s_book_px;
}

void app_settings_set_book_px(uint8_t px) {
    px = valid_book_px(px);
    if (s_book_px == px) return;
    s_book_px = px;
    nvs_put_u8(NVS_KEY_BOOK_PX, px);
}

app_book_font_style_t app_settings_book_font_style(void) {
    return s_book_font_style;
}

bool app_settings_set_book_font_style(app_book_font_style_t style) {
    if ((unsigned)style >= APP_BOOK_FONT_STYLE_COUNT) return false;
    if (style == s_book_font_style) return true;
    if (!nvs_put_u8(NVS_KEY_BOOK_FONT_STYLE, (uint8_t)style)) return false;
    s_book_font_style = style;
    return true;
}

int app_book_font_weight(app_book_font_style_t style) {
    switch (style) {
        case APP_BOOK_FONT_LIGHT: return 350;
        case APP_BOOK_FONT_BOLD: return 600;
        default: return 400;
    }
}

bool app_settings_book_shake(void) {
    return s_book_shake;
}

void app_settings_set_book_shake(bool on) {
    if (s_book_shake == on) return;
    s_book_shake = on;
    nvs_put_u8(NVS_KEY_BOOK_SHAKE, on ? 1 : 0);
}
