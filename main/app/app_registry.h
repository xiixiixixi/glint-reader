/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 首页及其它页面的入口。/ Home and other page entry points.
 */

#pragma once

#include "app.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 请「图书」页打开一本书：微信读书页用；切到该页后扫描完就直接打开，不弹“继续阅读”询问。
/// Ask the Books page to open a book (for the WeRead page): once that page is entered and
/// scanned it opens the book directly, without the resume prompt.
void app_book_open_request(const char* path);

/// 开机默认页及常用页面。/ Boot default page and common pages.
const app_desc_t* app_home_page(void);
const app_desc_t* app_gb_page(void);
const app_desc_t* app_weread_page(void);
const app_desc_t* app_book_page(void);
const app_desc_t* app_transfer_page(void);
const app_desc_t* app_settings_page(void);
const app_desc_t* app_wallpaper_page(void);
const app_desc_t* app_update_page(void);
/// 设置里的工具也可由提示和开机自检直接打开。/ Prompts and boot self-test can also open tools directly.
const app_desc_t* app_font_pick_page(void);
const app_desc_t* app_sleep_page(void);
const app_desc_t* app_storage_page(void);
const app_desc_t* app_device_info_page(void);
const app_desc_t* app_selftest_page(void);

#ifdef __cplusplus
}
#endif
