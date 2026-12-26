/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 可切换内置、官方字库和个人字体；仅允许确认后删除个人字体。
 * Choose a system or imported font. Only imported fonts may be deleted after confirmation.
 *
 * 冻结：切换样式整屏重绘，预览与正文采用同一字重。
 * Frozen: Changing styles redraws the full screen. Previews use the body weight.
 */

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "app.h"
#include "app_registry.h"
#include "font_download.h"
#include "read_pico_sd.h"
#include "settings.h"
#include "ttf_font.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"

#define PICKER_Y (UI_CONTENT_TOP + 14)
#define PICKER_H 108
#define DOWNLOAD_Y (PICKER_Y + PICKER_H + 18)
#define DOWNLOAD_H 124
#define FONT_CARD_H 150
#define FONT_CARD_GAP 18
#define FONT_FIRST_Y (DOWNLOAD_Y + DOWNLOAD_H + 24)

static const struct {
    app_book_font_style_t style;
    const char* name;
} k_styles[] = {
    {APP_BOOK_FONT_LIGHT, "清爽"},
    {APP_BOOK_FONT_STANDARD, "标准"},
    {APP_BOOK_FONT_BOLD, "醒目"},
};

enum { ROWS = 6, ROW_H = 118, DELETE_W = 114, MSG_Y = 1038 };
static const ttf_font_item_t k_builtin = {"内置字体", TTF_FONT_BUILTIN};
static const ttf_font_item_t k_full = {"完整字库", FONT_DOWNLOAD_PATH};
static bool s_picker;
static int s_page, s_count;
static ttf_font_item_t s_pending;
static read_pico_sd_info_t s_card;
static const char* s_message;
static bool s_activate_error;
static font_download_status_t s_status;
static int64_t s_progress_ms;

static EpdRect download_rect(app_ctx_t* ctx) {
    (void)ctx;
    return (EpdRect){UI_MARGIN, DOWNLOAD_Y, ui_content_width(), DOWNLOAD_H};
}

static bool has_active_io(void) {
    return s_status.state == FONT_DL_CONNECTING || s_status.state == FONT_DL_DOWNLOADING ||
           s_status.state == FONT_DL_CHECKING;
}

static EpdRect picker_rect(void) {
    return (EpdRect){UI_MARGIN, PICKER_Y, ui_content_width(), PICKER_H};
}

static EpdRect list_rect(int row, bool custom) {
    int width = ui_content_width() - (custom ? DELETE_W + UI_GAP : 0);
    return (EpdRect){UI_MARGIN, PICKER_Y + row * (ROW_H + 18), width, ROW_H};
}

static EpdRect delete_rect(int row) {
    return (EpdRect){UI_MARGIN + ui_content_width() - DELETE_W, list_rect(row, true).y, DELETE_W, ROW_H};
}

static int preset_count(void) {
    return s_card.mounted && s_status.state == FONT_DL_INSTALLED ? 2 : 1;
}

static int page_count(void) {
    return (preset_count() + s_count + ROWS - 1) / ROWS;
}

static const ttf_font_item_t* row_item(int row) {
    int index = s_page * ROWS + row;
    if (!index) return &k_builtin;
    if (index < preset_count()) return &k_full;
    index -= preset_count();
    return index < s_count ? ttf_font_item(index) : NULL;
}

static bool font_active(const char* path) {
    return ttf_font_ready() && !strcasecmp(ttf_font_path(), path);
}

static bool uses_font(const char* path) {
    return font_active(path) || !strcasecmp(app_settings_font_path(), path);
}

static bool same_card(void) {
    read_pico_sd_info_t card;
    return s_card.mounted && read_pico_sd_get_info(&card) == ESP_OK && card.mounted &&
           card.presence_generation == s_card.presence_generation && card.mount_generation == s_card.mount_generation;
}

static void close_picker(void) {
    s_picker = false;
    s_pending.path[0] = 0;
    s_message = NULL;
}

static void refresh_picker(void) {
    s_pending.path[0] = 0;
    s_count = s_card.mounted ? ttf_font_count() : 0;
    if (s_page >= page_count()) s_page = page_count() - 1;
}

static void open_picker(void) {
    s_picker = true;
    s_message = NULL;
    s_page = 0;
    s_card = (read_pico_sd_info_t){0};
    if (read_pico_sd_get_info(&s_card) != ESP_OK) s_card.mounted = false;
    if (s_card.mounted && ttf_font_scan() < 0) s_message = "检查存储卡";
    refresh_picker();
    for (int i = 0; i < s_count; ++i) {
        const ttf_font_item_t* item = ttf_font_item(i);
        if (item && font_active(item->path)) s_page = (i + preset_count()) / ROWS;
    }
}

// 用户选中的字体必须能打开且保存成功。保存失败时恢复原字体。
// Only commit a usable font. Restore the original face on a preference write failure.
static bool select_font(const char* path) {
    char previous[TTF_FONT_PATH_MAX];
    snprintf(previous, sizeof(previous), "%s", ttf_font_path());
    if (!font_active(path) && (ttf_font_open(path) != ESP_OK || !font_active(path))) {
        if (!font_active(previous)) (void)ttf_font_open(previous);
        s_message = "无法使用这个字体";
        return false;
    }
    if (!app_settings_set_font_path(path)) {
        if (!font_active(previous)) (void)ttf_font_open(previous);
        s_message = "字体未保存，请重试";
        return false;
    }
    s_activate_error = false;
    return true;
}

// 删除前先保存可靠的回退选择，确认页面持有文件路径副本而非易变的目录下标。
// Persist a fallback before removal. Confirmation pins a path, never a mutable catalog index.
static void confirm_remove(void) {
    const char* path = s_pending.path;
    bool in_use = uses_font(path);
    if (in_use && !select_font(TTF_FONT_BUILTIN)) {
        s_pending.path[0] = 0;
        return;
    }
    if (!same_card() || ttf_font_remove(path) != ESP_OK) {
        s_message = "删除失败，请重试";
        if (in_use && same_card()) (void)select_font(path);
    } else {
        s_message = "已删除";
    }
    refresh_picker();
}

static EpdRect style_rect(size_t index) {
    return (EpdRect){UI_MARGIN, FONT_FIRST_Y + (int)index * (FONT_CARD_H + FONT_CARD_GAP),
                     ui_content_width(), FONT_CARD_H};
}

// 字体对象由界面线程独占。验证成功后启用，保留已有的自选字体。
// Only the UI task changes the active font. Adopt the verified download and keep a custom selection.
static void apply_installed_font(void) {
    s_activate_error = false;
    // 旧版未选择时为空。明确选择内置字体须保留到下次开机。
    // Empty means no previous choice. An explicit built-in selection survives future visits.
    const char* saved = app_settings_font_path();
    if (saved[0] && strcasecmp(saved, FONT_DOWNLOAD_PATH)) return;
    s_activate_error = !select_font(FONT_DOWNLOAD_PATH);
    if (s_activate_error && !s_picker) s_message = NULL;
}

static void on_enter(app_ctx_t* ctx) {
    close_picker();
    s_activate_error = false;
    font_download_enter();
    s_status = font_download_status();
    s_progress_ms = ctx->now_ms;
    if (s_status.state == FONT_DL_INSTALLED) apply_installed_font();
}

static void on_font_exit(app_ctx_t* ctx) {
    (void)ctx;
    font_download_leave();
}

static void on_media_lost(app_ctx_t* ctx) {
    (void)ctx;
    close_picker();
    font_download_media_lost();
    s_status = font_download_status();
    s_activate_error = false;
}

static void draw_download(uint8_t* fb) {
    EpdRect rect = download_rect(NULL);
    const char* title = "下载完整字库";
    const char* detail = "约 16 MB · 保存到存储卡";
    char progress[32];
    switch (s_status.state) {
        case FONT_DL_IDLE:
            break;
        case FONT_DL_CONNECTING:
            title = "正在连接无线网络";
            detail = "连接后自动开始下载";
            if (s_status.percent) {
                snprintf(progress, sizeof(progress), "%u%% · 已保存", s_status.percent);
                detail = progress;
            }
            break;
        case FONT_DL_DOWNLOADING:
        case FONT_DL_CHECKING:
            title = s_status.state == FONT_DL_DOWNLOADING ? "正在下载字库" : "正在校验字库";
            snprintf(progress, sizeof(progress), "%u%%", s_status.percent);
            detail = progress;
            break;
        case FONT_DL_INSTALLED:
            title = "完整字库已安装";
            detail = s_activate_error ? "启用失败，点此重试" :
                     font_active(FONT_DOWNLOAD_PATH) ? "已启用，可离线阅读" :
                     ttf_font_path_is_builtin(app_settings_font_path()) ? "可在「切换字体」中启用" : "已保留自选字体";
            break;
        case FONT_DL_NO_WIFI:
            title = "去连接无线网络";
            detail = "连好网络，返回这里下载";
            break;
        case FONT_DL_NO_CARD:
            title = "检查存储卡";
            detail = "插好卡，点此进入「重新读取」";
            break;
        case FONT_DL_NO_SPACE:
            detail = "存储卡空间不足，清理后重试";
            break;
        case FONT_DL_NETWORK_ERROR:
            detail = "网络连接失败，点此重试";
            break;
        case FONT_DL_STORAGE_ERROR:
            detail = "存储卡读写失败，点此重试";
            break;
        case FONT_DL_VERIFY_ERROR:
            detail = "文件校验失败，点此重新下载";
            break;
        case FONT_DL_BUSY:
            detail = "设备正忙，稍后点此重试";
            break;
    }
    ui_clear_rect_fast(fb, rect);
    ui_draw_choice_round_rect(fb, rect, UI_BTN_RADIUS, false);
    ui_text_vc(fb, rect.x + 28, rect.y + 38, UI_PX_LABEL, title, EPD_DRAW_ALIGN_LEFT, false);
    ui_text_vc(fb, rect.x + 28, rect.y + 91, UI_PX_CAPTION, detail, EPD_DRAW_ALIGN_LEFT, false);
}

static app_redraw_t update_download(app_ctx_t* ctx) {
    font_download_status_t next = font_download_status();
    if (s_status.state == next.state && (s_status.percent == next.percent ||
        ctx->now_ms - s_progress_ms < 2000)) return APP_REDRAW_NONE;
    s_status = next;
    s_progress_ms = ctx->now_ms;
    if (next.state == FONT_DL_INSTALLED) {
        apply_installed_font();
        return APP_REDRAW_FULL;
    }
    if (s_picker) return APP_REDRAW_NONE;
    draw_download(ctx->fb);
    return APP_REDRAW_AREA;
}

static app_redraw_t on_tick(app_ctx_t* ctx) {
    font_download_tick();
    app_redraw_t result = update_download(ctx);
    if (s_picker && s_card.mounted && s_count != ttf_font_count()) {
        refresh_picker();
        s_message = "字体列表已更新";
        return APP_REDRAW_FULL;
    }
    return result;
}

// 按实际宽度折行，保留完整的 UTF-8 字符。/ Wrap at whole UTF-8 characters, using the active face.
static const char* name_line(const char* name, int px, int limit, char* line) {
    const char* end = name;
    int width = 0;
    while (*end) {
        const char* next = end + 1;
        while ((*next & 0xc0) == 0x80) ++next;
        char glyph[5] = {0};
        if (next - end > 4) break;
        memcpy(glyph, end, next - end);
        width += ttf_text_width_px(px, glyph);
        if (width > limit && end != name) break;
        end = next;
    }
    memcpy(line, name, end - name);
    line[end - name] = 0;
    return end;
}

static void draw_name(uint8_t* fb, int x, int y, int px, int width, const char* name, enum EpdFontFlags align) {
    char line[TTF_FONT_NAME_MAX + 4];
    if (ttf_text_width_px(px, name) > width) {
        // 保留末尾的字重或编号。/ Keep a distinguishing weight or suffix visible.
        const char* tail = name + strlen(name);
        for (int i = 0; i < 3 && tail > name; ++i) {
            do { --tail; } while (tail > name && (*tail & 0xc0) == 0x80);
        }
        name_line(name, px, width - ttf_text_width_px(px, "...") - ttf_text_width_px(px, tail), line);
        size_t used = strlen(line);
        snprintf(line + used, sizeof(line) - used, "...%s", tail);
        name = line;
    }
    ui_text_vc(fb, x, y, px, name, align, false);
}

static void centered(uint8_t* fb, int y, int px, const char* label) {
    ui_text_vc(fb, UI_LOCK_WIDTH / 2, y, px, label, EPD_DRAW_ALIGN_CENTER, false);
}

static void draw_confirmation(uint8_t* fb) {
    ui_draw_brand_header(fb, "删除字体", NULL);
    centered(fb, 305, UI_PX_LABEL, "确认删除这个字体？");
    const char* name = s_pending.name;
    for (int y = 417; *name && y <= 897; y += 48) {
        char line[TTF_FONT_NAME_MAX];
        name = name_line(name, UI_PX_BTN, ui_content_width() - 32, line);
        centered(fb, y, UI_PX_BTN, line);
    }
    if (uses_font(s_pending.path)) centered(fb, 963, UI_PX_CAPTION, "删除后将使用内置字体");
    centered(fb, MSG_Y, UI_PX_CAPTION, "删除后无法恢复");
    ui_draw_button(fb, ui_bar_rect(0, 2), "取消", false);
    ui_draw_button(fb, ui_bar_rect(1, 2), "确认删除", true);
}

static void draw_list(uint8_t* fb) {
    char sub[64];
    const int pages = page_count();
    snprintf(sub, sizeof(sub), "轻点名称即可切换    %d / %d", s_page + 1, pages);
    ui_draw_brand_header(fb, "切换字体", sub);
    for (int i = 0; i < ROWS; ++i) {
        const ttf_font_item_t* item = row_item(i);
        if (!item) break;
        bool custom = item != &k_builtin && item != &k_full;
        bool selected = font_active(item->path);
        EpdRect r = list_rect(i, custom);
        int y = r.y + r.height / 2;
        ui_draw_choice_round_rect(fb, r, UI_BTN_RADIUS, selected);
        draw_name(fb, r.x + 24, y, UI_PX_BTN, r.width - 48 - (selected ? 84 : 0),
                  item->name, EPD_DRAW_ALIGN_LEFT);
        if (selected) ui_text_vc(fb, r.x + r.width - 24, y, UI_PX_CAPTION, "当前", EPD_DRAW_ALIGN_RIGHT, false);
        if (custom) ui_draw_button(fb, delete_rect(i), "删除", false);
    }
    if (s_message) centered(fb, MSG_Y, UI_PX_CAPTION, s_message);
    else if (!s_card.mounted) centered(fb, MSG_Y, UI_PX_CAPTION, "检查存储卡");
    else if (!s_count) centered(fb, MSG_Y, UI_PX_CAPTION, "在电脑安装页点「导入字体」");
    ui_draw_button(fb, ui_bar_rect(0, pages > 1 ? 3 : 1), "返回", false);
    if (pages > 1) {
        ui_draw_button(fb, ui_bar_rect(1, 3), "上一页", false);
        ui_draw_button(fb, ui_bar_rect(2, 3), "下一页", false);
    }
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    (void)ctx;
    ui_clear_page(fb);
    if (s_picker) {
        if (s_pending.path[0]) draw_confirmation(fb);
        else draw_list(fb);
        ui_draw_home_arrow(fb);
        return;
    }
    ui_draw_brand_header(fb, "字体", "阅读样式");
    EpdRect picker = picker_rect();
    ui_draw_choice_round_rect(fb, picker, UI_BTN_RADIUS, false);
    int cy = picker.y + picker.height / 2;
    ui_text_vc(fb, picker.x + 28, cy, UI_PX_LABEL, "切换字体", EPD_DRAW_ALIGN_LEFT, false);
    const char* name = font_active(TTF_FONT_BUILTIN) ? k_builtin.name :
                       font_active(FONT_DOWNLOAD_PATH) ? k_full.name : ttf_font_display_name();
    draw_name(fb, picker.x + picker.width - 28, cy, UI_PX_SUB, picker.width - 268, name, EPD_DRAW_ALIGN_RIGHT);

    draw_download(fb);
    const app_book_font_style_t current = app_settings_book_font_style();
    for (size_t i = 0; i < sizeof(k_styles) / sizeof(k_styles[0]); ++i) {
        EpdRect rect = style_rect(i);
        const bool active = k_styles[i].style == current;
        const int left = rect.x + 28;
        const int right = rect.x + rect.width - 28;
        ui_draw_choice_round_rect(fb, rect, UI_BTN_RADIUS, active);
        ui_text_vc(fb, left, rect.y + 41, UI_PX_LABEL, k_styles[i].name, EPD_DRAW_ALIGN_LEFT, false);
        if (active)
            ui_text_vc(fb, right, rect.y + 41, UI_PX_CAPTION, "当前", EPD_DRAW_ALIGN_RIGHT, false);
        const int previous_weight = ttf_get_weight();
        ttf_set_weight(app_book_font_weight(k_styles[i].style));
        ui_text_vc(fb, left, rect.y + 102, 48, "书页翻开，故事开始。", EPD_DRAW_ALIGN_LEFT, false);
        ttf_set_weight(previous_weight);
    }
    if (s_message) centered(fb, MSG_Y, UI_PX_CAPTION, s_message);
    ui_draw_button(fb, ui_bar_rect(0, 1), "返回上一页", false);
    ui_draw_home_arrow(fb);
}

static bool same_target(EpdRect rect, const ui_gesture_event_t* event) {
    return ui_rect_hit(rect, event->x0, event->y0) && ui_rect_hit(rect, event->x, event->y);
}

static app_redraw_t picker_gesture(const ui_gesture_event_t* event) {
    bool tap = event->type == UI_GESTURE_TAP;
    if (!tap && event->type != UI_GESTURE_SWIPE_L && event->type != UI_GESTURE_SWIPE_R) return APP_REDRAW_NONE;
    if (s_card.mounted && !same_card()) {
        close_picker();
        s_message = "检查存储卡";
        return APP_REDRAW_FULL;
    }
    if (s_card.mounted && s_count != ttf_font_count()) {
        refresh_picker();
        s_message = "字体列表已更新";
        return APP_REDRAW_FULL;
    }
    if (s_pending.path[0]) {
        if (!tap) return APP_REDRAW_NONE;
        if (same_target(ui_bar_rect(0, 2), event)) s_pending.path[0] = 0;
        else if (same_target(ui_bar_rect(1, 2), event)) confirm_remove();
        else return APP_REDRAW_NONE;
        return APP_REDRAW_FULL;
    }
    int pages = page_count();
    if (tap && same_target(ui_bar_rect(0, pages > 1 ? 3 : 1), event)) {
        close_picker();
        return APP_REDRAW_FULL;
    }
    if (pages > 1) {
        bool prev = event->type == UI_GESTURE_SWIPE_R || (tap && same_target(ui_bar_rect(1, 3), event));
        bool next = event->type == UI_GESTURE_SWIPE_L || (tap && same_target(ui_bar_rect(2, 3), event));
        if (prev || next) {
            s_page = (s_page + (prev ? -1 : 1) + pages) % pages;
            s_message = NULL;
            return APP_REDRAW_PAGE;
        }
    }
    if (!tap) return APP_REDRAW_NONE;
    for (int i = 0; i < ROWS; ++i) {
        const ttf_font_item_t* item = row_item(i);
        if (!item) break;
        bool custom = item != &k_builtin && item != &k_full;
        if (custom && same_target(delete_rect(i), event)) {
            s_pending = *item;
            s_message = NULL;
            return APP_REDRAW_FULL;
        }
        if (!same_target(list_rect(i, custom), event)) continue;
        if (select_font(item->path)) close_picker();
        return APP_REDRAW_FULL;
    }
    return APP_REDRAW_NONE;
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* event) {
    if (s_picker) return picker_gesture(event);
    if (event->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    if (same_target(ui_bar_rect(0, 1), event)) {
        ctx->request_return = true;
        return APP_REDRAW_NONE;
    }
    if (same_target(picker_rect(), event)) {
        open_picker();
        return APP_REDRAW_FULL;
    }
    if (same_target(download_rect(ctx), event)) {
        if (has_active_io()) return APP_REDRAW_NONE;
        if (s_status.state == FONT_DL_NO_CARD) {
            ctx->request_app = app_storage_page();
            return APP_REDRAW_NONE;
        }
        if (s_status.state == FONT_DL_NO_WIFI) {
            ctx->request_app = app_transfer_page();
            return APP_REDRAW_NONE;
        }
        if (s_status.state == FONT_DL_INSTALLED) {
            if (!s_activate_error) return APP_REDRAW_NONE;
            apply_installed_font();
            return APP_REDRAW_FULL;
        }
        font_download_start();
        return update_download(ctx);
    }
    for (size_t i = 0; i < sizeof(k_styles) / sizeof(k_styles[0]); ++i) {
        if (!same_target(style_rect(i), event)) continue;
        const bool changed = s_message || k_styles[i].style != app_settings_book_font_style();
        s_message = app_settings_set_book_font_style(k_styles[i].style) ? NULL : "样式未保存，请重试";
        return changed || s_message ? APP_REDRAW_FULL : APP_REDRAW_NONE;
    }
    return APP_REDRAW_NONE;
}

const app_desc_t app_font_pick = {
    .title = "字体",
    .detail = "阅读样式",
    .enter_full = true,
    .render = render,
    .has_active_io = has_active_io,
    .on_enter = on_enter,
    .on_exit = on_font_exit,
    .on_media_lost = on_media_lost,
    .on_tick = on_tick,
    .area_hint = download_rect,
    .on_gesture = on_gesture,
};
