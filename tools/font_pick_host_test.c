/* SPDX-License-Identifier: Apache-2.0
 * 用真实字体页检查下载、重试、自选字体和字重。/ Exercise the real font page's download, retry, custom font and weight flows.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/apps/app_font_pick.c"

static font_download_status_t download;
static int starts, stops, opens;
static const char* current_path = "builtin";
static const char* saved_path = "";
static bool save_success = true;
static int weight = 400;
static app_book_font_style_t style = APP_BOOK_FONT_STANDARD;
static const app_desc_t network_page, storage_page;
static const char* expected_text;
static bool found_text;

void font_download_enter(void) {}
void font_download_leave(void) { ++stops; }
void font_download_media_lost(void) { download.state = FONT_DL_NO_CARD; }
void font_download_start(void) { ++starts; download.state = FONT_DL_CONNECTING; }
void font_download_tick(void) {}
font_download_status_t font_download_status(void) { return download; }
const app_desc_t* app_storage_page(void) { return &storage_page; }
const app_desc_t* app_transfer_page(void) { return &network_page; }
const char* app_settings_font_path(void) { return saved_path; }
bool app_settings_set_font_path(const char* path) { if (save_success) saved_path = path; return save_success; }
bool ttf_font_path_is_builtin(const char* path) { return !path[0] || !strcmp(path, "builtin"); }
const char* ttf_font_path(void) { return current_path; }
bool ttf_font_ready(void) { return true; }
int ttf_font_open(const char* path) { ++opens; current_path = path; return ESP_OK; }
int ttf_get_weight(void) { return weight; }
void ttf_set_weight(int value) { weight = value; }
int app_book_font_weight(app_book_font_style_t value) { return value == APP_BOOK_FONT_BOLD ? 700 : 400; }
app_book_font_style_t app_settings_book_font_style(void) { return style; }
bool app_settings_set_book_font_style(app_book_font_style_t value) { style = value; return true; }
int ui_content_width(void) { return 604; }
EpdRect ui_bar_rect(int col, int cols) { (void)col; (void)cols; return (EpdRect){40,1096,500,96}; }
bool ui_rect_hit(EpdRect r, uint16_t x, uint16_t y) {
    return x >= r.x && x < r.x + r.width && y >= r.y && y < r.y + r.height;
}
void ui_clear_page(uint8_t* fb) { (void)fb; }
void ui_clear_rect_fast(uint8_t* fb, EpdRect r) { (void)fb; (void)r; }
void ui_draw_brand_header(uint8_t* fb, const char* a, const char* b) { (void)fb; (void)a; (void)b; }
void ui_draw_choice_round_rect(uint8_t* fb, EpdRect r, int radius, bool on) {
    (void)fb; (void)r; (void)radius; (void)on;
}
void ui_draw_button(uint8_t* fb, EpdRect r, const char* label, bool on) {
    (void)fb; (void)r; (void)label; (void)on;
}
void ui_draw_home_arrow(uint8_t* fb) { (void)fb; }
void ui_text_vc(uint8_t* fb, int x, int y, int px, const char* str, enum EpdFontFlags align, bool inv) {
    (void)fb; (void)x; (void)y; (void)px; (void)align; (void)inv;
    if (expected_text && !strcmp(str, expected_text)) found_text = true;
}
void ui_text(uint8_t* fb, int x, int y, int px, const char* str, enum EpdFontFlags align, bool inv) {
    ui_text_vc(fb, x, y, px, str, align, inv);
}

static void expect_label(app_ctx_t* ctx, const char* text) {
    expected_text = text; found_text = false;
    app_font_pick.render(ctx, NULL);
    assert(found_text && weight == 400);
    expected_text = NULL;
}

static app_redraw_t tap(app_ctx_t* ctx, EpdRect rect) {
    ui_gesture_event_t e = {.type=UI_GESTURE_TAP, .x=rect.x+32, .x0=rect.x+32, .y=rect.y+24, .y0=rect.y+24};
    return app_font_pick.on_gesture(ctx, &e);
}

int main(void) {
    app_ctx_t ctx = {0};
    const EpdRect card = app_font_pick.area_hint(&ctx);
    assert(card.y + card.height < style_rect(0).y && style_rect(2).y + FONT_CARD_H < UI_BAR_TOP);
    app_font_pick.on_enter(&ctx);
    expect_label(&ctx, "下载完整字库");
    tap(&ctx, card);
    assert(starts == 1 && app_font_pick.has_active_io());
    tap(&ctx, card);
    assert(starts == 1);
    download = (font_download_status_t){FONT_DL_DOWNLOADING,10};
    assert(app_font_pick.on_tick(&ctx) == APP_REDRAW_AREA);
    expect_label(&ctx, "10%");
    download.percent = 11;
    assert(app_font_pick.on_tick(&ctx) == APP_REDRAW_NONE);
    ctx.now_ms += 2000;
    assert(app_font_pick.on_tick(&ctx) == APP_REDRAW_AREA);
    expect_label(&ctx, "11%");
    download.state = FONT_DL_CHECKING;
    assert(app_font_pick.on_tick(&ctx) == APP_REDRAW_AREA && app_font_pick.has_active_io());
    download.state = FONT_DL_INSTALLED; save_success = false;
    assert(app_font_pick.on_tick(&ctx) == APP_REDRAW_FULL && !app_font_pick.has_active_io());
    expect_label(&ctx, "启用失败，点此重试");
    save_success = true; tap(&ctx, card);
    assert(opens == 1 && !strcmp(saved_path,FONT_DOWNLOAD_PATH));
    expect_label(&ctx, "已启用，可离线阅读");
    tap(&ctx, style_rect(2));
    assert(style == APP_BOOK_FONT_BOLD && !strcmp(current_path,FONT_DOWNLOAD_PATH));

    current_path = saved_path = "/sdcard/fonts/custom.ttf";
    app_font_pick.on_enter(&ctx);
    expect_label(&ctx, "已保留自选字体");
    tap(&ctx, card);
    assert(starts == 1 && opens == 1 && !strcmp(saved_path,"/sdcard/fonts/custom.ttf"));

    app_font_pick.on_media_lost(&ctx);
    expect_label(&ctx, "检查存储卡");
    tap(&ctx, card);
    assert(ctx.request_app == &storage_page);
    download.state = FONT_DL_IDLE;
    app_font_pick.on_enter(&ctx);
    assert(tap(&ctx, card) == APP_REDRAW_AREA && starts == 2);
    download.state = FONT_DL_NO_WIFI;
    app_font_pick.on_tick(&ctx);
    tap(&ctx, card);
    assert(ctx.request_app == &network_page);
    app_font_pick.on_exit(&ctx);
    assert(stops == 1);
    download.state = FONT_DL_IDLE;
    app_font_pick.on_enter(&ctx); tap(&ctx, card);
    assert(starts == 3);
    tap(&ctx, ui_bar_rect(0, 1));
    assert(ctx.request_return);
    puts("font settings: download, progress, retry, activation, custom font, weights and navigation passed");
}
