/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 首页及其它页面的入口。/ Home and other page entry points.
 */

#include "app_registry.h"

extern const app_desc_t app_launcher;
extern const app_desc_t app_settings_home;
extern const app_desc_t app_update;
extern const app_desc_t app_home;
extern const app_desc_t app_sleep;
extern const app_desc_t app_sd;
extern const app_desc_t app_font_pick;
extern const app_desc_t app_selftest;
extern const app_desc_t app_book;
extern const app_desc_t app_transfer;
extern const app_desc_t app_weread;

const app_desc_t* app_home_page(void) {
    return &app_launcher;
}

const app_desc_t* app_weread_page(void) {
    return &app_weread;
}

const app_desc_t* app_book_page(void) {
    return &app_book;
}

const app_desc_t* app_transfer_page(void) {
    return &app_transfer;
}

const app_desc_t* app_settings_page(void) {
    return &app_settings_home;
}

const app_desc_t* app_update_page(void) {
    return &app_update;
}

const app_desc_t* app_font_pick_page(void) {
    return &app_font_pick;
}

const app_desc_t* app_sleep_page(void) {
    return &app_sleep;
}

const app_desc_t* app_storage_page(void) {
    return &app_sd;
}

const app_desc_t* app_device_info_page(void) {
    return &app_home;
}

const app_desc_t* app_selftest_page(void) {
    return &app_selftest;
}

extern const app_desc_t app_gb;
const app_desc_t* app_gb_page(void) {
    return &app_gb;
}

extern const app_desc_t app_wallpaper;
const app_desc_t* app_wallpaper_page(void) {
    return &app_wallpaper;
}
