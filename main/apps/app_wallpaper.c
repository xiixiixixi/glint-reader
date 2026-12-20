/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 休眠壁纸选择与全屏预览。/ Choose and preview a lock-screen wallpaper.
 * 冻结：预览不写设置。只有确认并写入成功才切换壁纸。
 * Frozen: previews never change settings. Apply only after an explicit, successful save.
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>

#include "app.h"
#include "esp_heap_caps.h"
#include "settings.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"
#include "wallpaper.h"

enum { MID_X = UI_LOCK_WIDTH / 2, PREVIEW_X = 126, PREVIEW_Y = 183, PREVIEW_W = 432, PREVIEW_H = 768 };
static const EpdRect preview_rect = {PREVIEW_X, PREVIEW_Y, PREVIEW_W, PREVIEW_H};
static const char* const names[APP_WALLPAPER_COUNT] = {
    "灯下读书", "捉流萤", "月下", "翻书", [7] = "躲猫猫", "趴窗陪读", "书上小憩",
};

static uint8_t* s_pixels;
static wallpaper_catalog_t s_catalog;
static int s_index;
static app_wallpaper_mode_t s_mode;
static bool s_ready;
static bool s_full;
static bool s_confirm_delete;
static bool s_refresh;
static const char* s_error;

void wallpaper_catalog_changed(void) {
    s_refresh = true;
}

static int position(void) {
    return wallpaper_find(&s_catalog, s_index);
}

static void load_preview(void) {
    s_confirm_delete = false;
    if (!s_pixels) s_pixels = heap_caps_malloc(WALLPAPER_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    s_ready = position() >= 0 && wallpaper_read(s_index, s_pixels);
    s_error = NULL;
    if (!s_ready) s_full = false;
}

static void reload(void) {
    s_refresh = false;
    bool ok = wallpaper_catalog_scan(&s_catalog);
    load_preview();
    if (!ok) s_error = "请重新读取";
}

static app_redraw_t on_tick(app_ctx_t* ctx) {
    if (!s_refresh || s_confirm_delete || (ctx->touch && ctx->touch->touched)) return APP_REDRAW_NONE;
    reload();
    return APP_REDRAW_PAGE;
}

static void on_enter(app_ctx_t* ctx) {
    (void)ctx;
    s_index = app_settings_wallpaper();
    s_mode = app_settings_wallpaper_mode();
    s_full = false;
    reload();
}

static void wallpaper_exit(app_ctx_t* ctx) {
    (void)ctx;
    free(s_pixels);
    s_pixels = NULL;
    wallpaper_catalog_clear(&s_catalog);
    s_ready = s_full = s_confirm_delete = false;
}

static void on_media_lost(app_ctx_t* ctx) {
    (void)ctx;
    wallpaper_catalog_clear(&s_catalog);
    s_confirm_delete = false;
    if (app_wallpaper_is_card(s_index)) {
        s_ready = s_full = false;
        s_error = "存储卡已拔出";
    }
}

static void draw_chevron(uint8_t* fb, int center, int direction) {
    const int y = PREVIEW_Y + PREVIEW_H / 2;
    for (int i = -2; i <= 2; ++i) {
        int a = center + i - direction * 10;
        int b = center + i + direction * 10;
        epd_draw_line(a, y - 20, b, y, UI_GRAY_BLACK, fb);
        epd_draw_line(a, y + 20, b, y, UI_GRAY_BLACK, fb);
    }
}

// 每行只暂存 216 字节。输入和输出的左像素均放在低四位。
// One 216-byte row of scratch space. Left pixels occupy the low nibble in both formats.
static void draw_preview(uint8_t* fb) {
    uint8_t row[PREVIEW_W / 2];
    for (int y = 0; y < PREVIEW_H; ++y) {
        int sy = (2 * y + 1) * UI_LOCK_HEIGHT / (2 * PREVIEW_H);
        const uint8_t* source = s_pixels + sy * UI_LOCK_WIDTH / 2;
        for (int x = 0; x < PREVIEW_W; x += 2) {
            int a = (2 * x + 1) * UI_LOCK_WIDTH / (2 * PREVIEW_W);
            int b = (2 * x + 3) * UI_LOCK_WIDTH / (2 * PREVIEW_W);
            int left = (source[a / 2] >> ((a & 1) * 4)) & 15;
            int right = (source[b / 2] >> ((b & 1) * 4)) & 15;
            row[x / 2] = (uint8_t)(left | (right << 4));
        }
        epd_draw_rotated_image((EpdRect){PREVIEW_X, PREVIEW_Y + y, PREVIEW_W, 1}, row, fb);
    }
}

static void text(uint8_t* fb, int cy, int size, const char* message) {
    ui_text_vc(fb, MID_X, cy, size, message, EPD_DRAW_ALIGN_CENTER, false);
}

static void draw_missing(uint8_t* fb) {
    if (!s_pixels) {
        text(fb, 565, 36, "预览内存不足");
    } else if (app_wallpaper_is_card(s_index)) {
        text(fb, 465, 38, "请重新读取");
        text(fb, 565, 28, "需要插入存储卡");
        text(fb, 643, 28, "在微光安装站点「导入壁纸」");
        text(fb, 699, 28, "竖图 684 × 1216 像素");
    } else {
        text(fb, 565, 36, "内置图片不可用");
    }
}

static EpdRect mode_rect(int i) {
    const int width = (UI_LOCK_WIDTH - 2 * UI_MARGIN - 2 * UI_GAP) / 3;
    return (EpdRect){UI_MARGIN + i * (width + UI_GAP), 968, width, 68};
}

static int columns(void) {
    return s_ready && app_wallpaper_is_card(s_index) ? 3 : 2;
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    (void)ctx;
    if (s_full && s_ready) {
        ui_draw_full_image(fb, s_pixels);
        return;
    }
    ui_clear_page(fb);
    bool custom = app_wallpaper_is_card(s_index);
    char sub[80], title[48];
    if (custom) snprintf(title, sizeof(title), "我的壁纸 %d", app_wallpaper_slot(s_index));
    else snprintf(title, sizeof(title), "%s", names[s_index]);
    int pos = position(), count = WALL_PRESETS + s_catalog.count;
    if (pos < 0 || count > 99999) snprintf(sub, sizeof(sub), "%s", title);
    else snprintf(sub, sizeof(sub), "%s    %d / %d", title, pos + 1, count);
    ui_draw_brand_header(fb, "休眠壁纸", sub);
    ui_draw_round_rect(fb, (EpdRect){124,181,436,772}, 2, UI_GRAY_BLACK);
    ui_draw_round_rect(fb, (EpdRect){125,182,434,770}, 2, UI_GRAY_BLACK);
    if (s_ready) draw_preview(fb);
    else draw_missing(fb);
    if (s_confirm_delete) {
        text(fb, 996, 36, "确认删除这张壁纸？");
        text(fb, 1055, 26, "删除后无法恢复");
        // 与发起删除的中间按钮错开，防止连点误删。/ Keep confirmation clear of the initial delete target.
        ui_draw_button(fb, ui_bar_rect(0, 3), "取消", false);
        ui_draw_button(fb, ui_bar_rect(2, 3), "确认删除", true);
    } else {
        draw_chevron(fb, 63, -1);
        draw_chevron(fb, 621, 1);
        static const char* const modes[] = {"固定", "轮播", "随机"};
        for (int i = 0; i < WALL_MODE_COUNT; ++i) {
            ui_draw_button(fb, mode_rect(i), modes[i], (int)s_mode == i);
        }
        bool selected = app_settings_wallpaper() == s_index && app_settings_wallpaper_mode() == s_mode;
        const char* status = selected ? "正在使用" : "轻点图片查看全屏";
        if (s_mode != WALL_FIXED) status = custom && s_ready ? "每次休眠更换我的壁纸" : "每次休眠更换内置壁纸";
        else if (!s_ready) status = selected && s_pixels ? "暂时使用翻书" : "请重新读取";
        text(fb, 1065, 26, s_error ? s_error : status);
        int cols = columns();
        ui_draw_button(fb, ui_bar_rect(0, cols), "返回", false);
        if (cols == 3) ui_draw_button(fb, ui_bar_rect(1, 3), "删除", false);
        static const char* const actions[] = {"设为壁纸", "开启轮播", "开启随机"};
        const char* action = !s_ready ? "重新读取" : selected ? "已使用" : actions[s_mode];
        ui_draw_button(fb, ui_bar_rect(cols - 1, cols), action, s_ready && !selected);
    }
    ui_draw_home_arrow(fb);
}

static app_redraw_t step(int direction) {
    int count = WALL_PRESETS + s_catalog.count;
    int pos = position();
    if (pos < 0) pos = direction > 0 ? WALL_PRESETS - 1 : WALL_PRESETS;
    s_index = wallpaper_at(&s_catalog, (pos + count + direction) % count);
    load_preview();
    return APP_REDRAW_PAGE;
}

static bool same_preview(void) {
    return !s_refresh && s_ready && wallpaper_catalog_current(&s_catalog) && wallpaper_matches_card(s_index, s_pixels)
        && wallpaper_catalog_current(&s_catalog);
}

static void changed_preview(void) {
    reload();
    s_error = "图片已变化，请重新确认";
}

static void delete_preview(void) {
    s_confirm_delete = false;
    char path[WALL_PATH_BYTES];
    int pos = position();
    if (pos < WALL_PRESETS || !wallpaper_card_path(s_index, path) || !same_preview()) {
        changed_preview();
        return;
    }
    // 删除目标会触发传书页恢复同名备份，须先完成上次替换。
    // The transfer page would restore an interrupted replacement if its target disappeared.
    char backup[WALL_PATH_BYTES + sizeof(".rename-backup")];
    snprintf(backup, sizeof(backup), "%s.rename-backup", path);
    struct stat st;
    if (!stat(backup, &st) || errno != ENOENT) {
        s_error = "导入未完成，请重试";
        return;
    }
    // 删除前先保存可用的替代图，保存失败则不删。/ Persist a replacement first, leaving the file alone on a save failure.
    int next = APP_WALLPAPER_DEFAULT;
    if (s_catalog.count > 1) next = s_catalog.custom[(pos - WALL_PRESETS + 1) % s_catalog.count];
    bool active = app_settings_wallpaper() == s_index;
    app_wallpaper_mode_t mode = app_settings_wallpaper_mode();
    if (active && !app_settings_set_wallpaper(next, mode)) {
        s_error = "未能保存，请重试";
        return;
    }
    if (!wallpaper_catalog_current(&s_catalog) || unlink(path)) {
        bool restored = !active || app_settings_set_wallpaper(s_index, mode);
        reload();
        s_error = restored ? "删除失败，请重试" : "未能保存，请重试";
        return;
    }
    s_index = next;
    reload();
    if (s_ready) s_error = "已删除";
}

static bool tapped(EpdRect rect, const ui_gesture_event_t* ev) {
    return ui_rect_hit(rect, ev->x0, ev->y0) && ui_rect_hit(rect, ev->x, ev->y);
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* ev) {
    if (s_confirm_delete) {
        if (ev->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
        if (tapped(ui_bar_rect(0, 3), ev)) s_confirm_delete = false;
        else if (tapped(ui_bar_rect(2, 3), ev)) delete_preview();
        else return APP_REDRAW_NONE;
        return APP_REDRAW_PAGE;
    }
    if (s_full || (ev->y0 >= UI_CONTENT_TOP && ev->y0 < UI_BAR_TOP)) {
        if (ev->type == UI_GESTURE_SWIPE_L) return step(1);
        if (ev->type == UI_GESTURE_SWIPE_R) return step(-1);
    }
    if (ev->type != UI_GESTURE_TAP) return APP_REDRAW_NONE;
    if (s_full) {
        s_full = false;
        return APP_REDRAW_FULL;
    }
    for (int i = 0; i < WALL_MODE_COUNT; ++i) {
        if (!tapped(mode_rect(i), ev)) continue;
        if (s_mode == WALL_FIXED && i != WALL_FIXED && s_catalog.count && !app_wallpaper_is_card(s_index)) {
            s_index = s_catalog.custom[0];
            load_preview();
        }
        s_mode = (app_wallpaper_mode_t)i;
        s_error = NULL;
        return APP_REDRAW_PAGE;
    }
    int cols = columns();
    if (tapped(ui_bar_rect(0, cols), ev)) {
        ctx->request_return = true;
        return APP_REDRAW_NONE;
    }
    if (cols == 3 && tapped(ui_bar_rect(1, 3), ev)) {
        s_confirm_delete = true;
        return APP_REDRAW_PAGE;
    }
    if (tapped(ui_bar_rect(cols - 1, cols), ev)) {
        if (!s_ready) {
            reload();
        } else if (app_wallpaper_is_card(s_index) && !same_preview()) {
            changed_preview();
        } else if (!app_settings_set_wallpaper(s_index, s_mode)) {
            s_error = "未能保存，请重试";
        } else {
            s_error = NULL;
        }
        return APP_REDRAW_PAGE;
    }
    if (tapped((EpdRect){0, PREVIEW_Y, PREVIEW_X, PREVIEW_H}, ev)) return step(-1);
    if (tapped((EpdRect){PREVIEW_X + PREVIEW_W, PREVIEW_Y, PREVIEW_X, PREVIEW_H}, ev)) return step(1);
    if (s_ready && tapped(preview_rect, ev)) {
        s_full = true;
        return APP_REDRAW_FULL;
    }
    return APP_REDRAW_NONE;
}

static app_redraw_t on_key(app_ctx_t* ctx, int key) {
    (void)ctx;
    if (key != UI_KEY_1) return APP_REDRAW_NONE;
    if (s_confirm_delete) {
        s_confirm_delete = false;
        return APP_REDRAW_PAGE;
    }
    return step(-1);
}

const app_desc_t app_wallpaper = {
    .title = "休眠壁纸",
    .detail = "预览和更换休眠壁纸",
    .enter_full = true,
    .on_enter = on_enter,
    .on_exit = wallpaper_exit,
    .on_media_lost = on_media_lost,
    .on_tick = on_tick,
    .render = render,
    .on_gesture = on_gesture,
    .on_key = on_key,
};
