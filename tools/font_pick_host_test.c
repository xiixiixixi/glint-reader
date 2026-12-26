/* SPDX-License-Identifier: Apache-2.0
 * 用真实字体页检查下载、重试、自选字体和字重。/ Exercise the real font page's download, retry, custom font and weight flows.
 */
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "../main/apps/app_font_pick.c"

static font_download_status_t download;
static int starts, stops, opens;
static char current_path[TTF_FONT_PATH_MAX] = TTF_FONT_BUILTIN;
static char saved_path[TTF_FONT_PATH_MAX];
static read_pico_sd_info_t card_info = {.mounted=true, .mount_generation=1, .presence_generation=1};
static ttf_font_item_t items[TTF_FONT_MAX];
static int item_count, removals;
static bool refuse_open, refuse_remove;
int read_pico_sd_get_info(read_pico_sd_info_t* out) { *out=card_info; return ESP_OK; }
int ttf_font_count(void) { return item_count; }
int ttf_font_scan(void) { return item_count; }
const ttf_font_item_t* ttf_font_item(int i) { return i >= 0 && i < item_count ? &items[i] : NULL; }
const char* ttf_font_display_name(void) {
    for (int i=0; i<item_count; i++) if (!strcmp(items[i].path,current_path)) return items[i].name;
    return current_path;
}
int ttf_text_width_px(int px, const char* text) {
    int width=0;
    for (; *text; ++text) if ((*text & 0xc0) != 0x80) width+=(*text & 0x80)?px:px/2;
    return width;
}
esp_err_t ttf_font_remove(const char* path) {
    ++removals;
    assert(strcmp(path,TTF_FONT_BUILTIN) && strcmp(path,FONT_DOWNLOAD_PATH));
    assert(strcmp(path,current_path) && strcmp(path,saved_path));
    if (refuse_remove) return ESP_ERR_INVALID_STATE;
    for (int i=0; i<item_count; i++) {
        if (strcmp(items[i].path,path)) continue;
        --item_count;
        memmove(items+i,items+i+1,(item_count-i)*sizeof(*items));
        return ESP_OK;
    }
    return ESP_ERR_INVALID_STATE;
}
static void set_item(int i, const char* name) {
    snprintf(items[i].name,sizeof(items[i].name),"%s",name);
    snprintf(items[i].path,sizeof(items[i].path),"/sdcard/fonts/%s.ttf",name);
    if (i+1>item_count) item_count=i+1;
}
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
bool app_settings_set_font_path(const char* path) { if (save_success) strcpy(saved_path,path); return save_success; }
bool ttf_font_path_is_builtin(const char* path) { return !path[0] || !strcmp(path, "builtin"); }
const char* ttf_font_path(void) { return current_path; }
bool ttf_font_ready(void) { return true; }
int ttf_font_open(const char* path) {
    ++opens;
    if (refuse_open) return ESP_ERR_INVALID_STATE;
    strcpy(current_path,path);
    return ESP_OK;
}
int ttf_get_weight(void) { return weight; }
void ttf_set_weight(int value) { weight = value; }
int app_book_font_weight(app_book_font_style_t value) { return value == APP_BOOK_FONT_BOLD ? 700 : 400; }
app_book_font_style_t app_settings_book_font_style(void) { return style; }
bool app_settings_set_book_font_style(app_book_font_style_t value) { style = value; return true; }
int ui_content_width(void) { return 604; }
EpdRect ui_bar_rect(int col, int cols) { int w=(512-(cols-1)*12)/cols; return (EpdRect){40+col*(w+12),1096,w,96}; }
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
    assert(!strcmp(current_path, "builtin") && !saved_path[0]);
    save_success = true; tap(&ctx, card);
    assert(opens == 3 && !strcmp(saved_path,FONT_DOWNLOAD_PATH));
    expect_label(&ctx, "已启用，可离线阅读");
    tap(&ctx, style_rect(2));
    assert(style == APP_BOOK_FONT_BOLD && !strcmp(current_path,FONT_DOWNLOAD_PATH));

    strcpy(current_path, "/sdcard/fonts/custom.ttf"); strcpy(saved_path, current_path);
    app_font_pick.on_enter(&ctx);
    expect_label(&ctx, "已保留自选字体");
    tap(&ctx, card);
    assert(starts == 1 && opens == 3 && !strcmp(saved_path,"/sdcard/fonts/custom.ttf"));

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
    ctx = (app_ctx_t){0};
    set_item(0,"宋体");
    set_item(1,"楷体");
    download.state = FONT_DL_INSTALLED;
    app_font_pick.on_enter(&ctx);
    tap(&ctx,picker_rect());
    expect_label(&ctx,"宋体");
    assert(tap(&ctx,list_rect(2,true)) == APP_REDRAW_FULL);
    expect_label(&ctx,"宋体");
    assert(!strcmp(current_path,items[0].path) && !strcmp(saved_path,current_path));

    tap(&ctx,picker_rect());
    save_success=false;
    tap(&ctx,list_rect(3,true));
    expect_label(&ctx,"字体未保存，请重试");
    assert(!strcmp(current_path,items[0].path) && !strcmp(saved_path,current_path));
    save_success=true;
    refuse_open=true;
    tap(&ctx,list_rect(3,true));
    expect_label(&ctx,"无法使用这个字体");
    assert(!strcmp(current_path,items[0].path) && !strcmp(saved_path,current_path));
    refuse_open=false;

    // 删除须再次确认，原删除位置不能触发确认。/ A second tap at the original spot cannot confirm.
    tap(&ctx,delete_rect(2)); expect_label(&ctx,"删除后将使用内置字体");
    tap(&ctx,delete_rect(2)); assert(!removals);
    tap(&ctx,ui_bar_rect(0,2)); assert(!removals);
    tap(&ctx,delete_rect(2)); save_success=false;
    tap(&ctx,ui_bar_rect(1,2)); assert(!removals && !strcmp(current_path,items[0].path));
    save_success=true;
    tap(&ctx,delete_rect(2)); refuse_remove=true;
    tap(&ctx,ui_bar_rect(1,2)); expect_label(&ctx,"删除失败，请重试");
    assert(removals==1 && !strcmp(current_path,items[0].path));
    refuse_remove=false;
    tap(&ctx,delete_rect(2)); tap(&ctx,ui_bar_rect(1,2));
    expect_label(&ctx,"已删除");
    assert(removals==2 && item_count==1 && !strcmp(current_path,"builtin") && !strcmp(saved_path,current_path));
    app_font_pick.on_enter(&ctx);
    assert(!strcmp(saved_path,"builtin") && !strcmp(current_path,"builtin"));
    tap(&ctx,picker_rect()); tap(&ctx,list_rect(1,false)); assert(!strcmp(saved_path,FONT_DOWNLOAD_PATH));
    tap(&ctx,picker_rect()); tap(&ctx,list_rect(0,false)); assert(!strcmp(saved_path,"builtin"));
    download.state=FONT_DL_CHECKING;
    app_font_pick.on_enter(&ctx);
    download.state=FONT_DL_INSTALLED;
    app_font_pick.on_tick(&ctx);
    assert(!strcmp(saved_path,"builtin") && !strcmp(current_path,"builtin"));

    // 待确认时重新排序或更换卡，不能删错。/ Keep the confirmed target stable across sorting or card changes.
    set_item(1,"测试黑体");
    tap(&ctx,picker_rect()); tap(&ctx,delete_rect(2));
    ttf_font_item_t temp=items[0]; items[0]=items[1]; items[1]=temp;
    tap(&ctx,ui_bar_rect(1,2));
    assert(removals==3 && item_count==1 && !strcmp(items[0].name,"测试黑体"));
    tap(&ctx,delete_rect(2)); ++card_info.mount_generation; tap(&ctx,ui_bar_rect(1,2));
    assert(removals==3 && item_count==1);
    app_font_pick.on_enter(&ctx); tap(&ctx,picker_rect()); tap(&ctx,delete_rect(2));
    app_font_pick.on_media_lost(&ctx); tap(&ctx,ui_bar_rect(1,2)); assert(removals==3);

    ctx = (app_ctx_t){0};
    download.state=FONT_DL_INSTALLED;
    app_font_pick.on_enter(&ctx);
    tap(&ctx,picker_rect());
    for (int i=1;i<6;++i) set_item(i,"这是一款名字特别长的简体中文字体用来测试名称");
    assert(app_font_pick.on_tick(&ctx)==APP_REDRAW_FULL);
    expect_label(&ctx,"字体列表已更新");
    assert(tap(&ctx,ui_bar_rect(2,3))==APP_REDRAW_PAGE);
    tap(&ctx,delete_rect(1)); tap(&ctx,ui_bar_rect(1,2));
    assert(removals==4 && item_count==5);
    tap(&ctx,delete_rect(0)); tap(&ctx,ui_bar_rect(1,2));
    assert(removals==5 && item_count==4);
    expect_label(&ctx,"内置字体");
    assert(list_rect(5,true).y + list_rect(5,true).height < UI_BAR_TOP);
    // 不可使用已拔下卡片的旧列表。/ Unmounted cards must never reuse a stale catalog.
    card_info.mounted=false;
    download.state=FONT_DL_NO_CARD;
    app_font_pick.on_enter(&ctx); tap(&ctx,picker_rect());
    assert(!row_item(1) && !row_item(2) && !s_count);
    expect_label(&ctx,"检查存储卡");
    assert(app_font_pick.on_tick(&ctx)==APP_REDRAW_NONE);
    tap(&ctx,delete_rect(2)); assert(!s_pending.path[0] && removals==5);

    // 导入到上限，滑动抵达末页，再回到第一页。/ Verify swipes at full capacity.
    card_info.mounted=true;
    download.state=FONT_DL_INSTALLED;
    for (int i=0; i<TTF_FONT_MAX; ++i) {
        char name[TTF_FONT_NAME_MAX];
        snprintf(name,sizeof(name),"Font-%02d",i);
        set_item(i,name);
    }
    app_font_pick.on_enter(&ctx); tap(&ctx,picker_rect());
    assert(page_count()==5);
    ui_gesture_event_t swipe={.type=UI_GESTURE_SWIPE_R};
    assert(app_font_pick.on_gesture(&ctx,&swipe)==APP_REDRAW_PAGE);
    expect_label(&ctx,"Font-23");
    swipe.type=UI_GESTURE_SWIPE_L;
    assert(app_font_pick.on_gesture(&ctx,&swipe)==APP_REDRAW_PAGE);
    expect_label(&ctx,"内置字体");
    tap(&ctx,delete_rect(0)); assert(!s_pending.path[0] && !strcmp(saved_path,"builtin"));
    tap(&ctx,picker_rect()); tap(&ctx,delete_rect(1));
    assert(!s_pending.path[0] && !strcmp(saved_path,FONT_DOWNLOAD_PATH) && removals==5);
    puts("font picker: custom selection, persistence, rollback, preset protection, confirmation, removal, card changes and paging passed");
    puts("font settings: download, progress, retry, activation, custom font, weights and navigation passed");
}
