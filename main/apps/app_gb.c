/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * 卡内初代掌机游戏、横屏触摸和存档。/ On-card handheld games, landscape input and saves.
 * 冻结：游戏随系统提供，运行时不切换存储卡，不把暂停当作即时存档。
 * Frozen: part of the system. Never follow card changes or treat pause as a save state.
 */
#include "app_registry.h"
#include "core.h"
#include "display.h"
#include "e0470_epaper_waveform.h"
#include "esp_heap_caps.h"
#include "gb/gb_save.h"
#include "gb_store.h"
#include "game_name.h"
#include "image_rle.h"
#include "ttf_font.h"
#include "ui_kit.h"
#include "ui_menu.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    WIDTH = UI_LOCK_HEIGHT, HEIGHT = UI_LOCK_WIDTH, ROWS = 5,
    PAD_END = 490, ACTION_START = WIDTH - PAD_END, HALF_Y = HEIGHT / 2,
    FRAME_MS = 17, PANEL_MS = 150, SAVE_MS = 5000,
    A = 1, B = 2, SELECT = 4, START = 8,
    RIGHT = 16, LEFT = 32, UP = 64, DOWN = 128,
    EXTERNAL = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
};

typedef struct {
    ink_gb *core;
    uint8_t *rom, *ram;
    uint8_t image[INK_GB_PIXELS], shown[INK_GB_PIXELS];
    uint8_t xmap[WIDTH], lines[2][WIDTH / 2];
    gb_save_t save;
    int64_t next_frame, next_panel, next_save;
    uint8_t latched;
} session_t;

typedef struct {
    bool down;
    int x, y, key;
} contact_t;

static enum { LIBRARY, PLAYING, PAUSED, STOPPED, EDIT_TITLE, DELETE_TITLE } s_view;
static gb_store_item_t *s_items;
static game_name_t s_edit;
static int s_selected;
static read_pico_sd_info_t s_card;
static session_t *s_game;
static gb_save_t s_pending;
static uint8_t *s_pending_ram;
static int s_count, s_page;
static const char *s_note;
static bool s_wait_release, s_key_event, s_save_error;
static int64_t s_last_tick;
static contact_t s_contacts[2];

static const EpdRect home = {1096, 24, 96, 96};
static const EpdRect previous = {60, 564, 228, 86}, refresh = {494, 564, 228, 86};
static const EpdRect next = {928, 564, 228, 86};
static const EpdRect quit = {198, 522, 380, 94}, resume = {638, 522, 380, 94};

static EpdRect row(int i) {
    return (EpdRect){60, 128 + i * 78, WIDTH - 120, 76};
}

static void dispose(void) {
    if (!s_game) return;
    heap_caps_free(s_game->core);
    heap_caps_free(s_game->rom);
    heap_caps_free(s_game->ram);
    heap_caps_free(s_game);
    s_game = NULL;
}

static bool flush(void) {
    if (!s_game || !ink_gb_dirty(s_game->core)) return true;
    if (!gb_save_write(&s_game->save, s_game->ram)) return false;
    ink_gb_clean(s_game->core);
    return true;
}

// 统一按文件显示名排序，带三位数字的游戏与电脑目录顺序一致。
// Sort by display name so zero-padded library numbers match the desktop list.
static int compare_titles(const void *lhs, const void *rhs) {
    const gb_store_item_t *a = lhs, *b = rhs;
    int order = strcmp(a->name, b->name);
    return order ? order : strcmp(a->id, b->id);
}

static void scan(void) {
    s_count = s_page = 0;
    if (!s_items) {
        s_items = heap_caps_calloc(GB_STORE_MAX, sizeof(*s_items), EXTERNAL);
        if (!s_items) { s_note = "内存不足"; return; }
    }
    if (read_pico_sd_get_info(&s_card) != ESP_OK || !s_card.mounted) {
        s_note = "请插入存储卡";
        return;
    }
    // 首页热区可直接离页。未写入的存档只在原挂载上重试。
    // Home can bypass pause. Retry an outstanding save only on the original mount.
    if (s_pending_ram) {
        bool original = gb_same_card(&s_pending.card);
        if (original && !gb_save_write(&s_pending, s_pending_ram)) {
            s_note = "上次存档未写入，请点刷新重试";
            return;
        }
        heap_caps_free(s_pending_ram);
        s_pending_ram = NULL;
        if (!original) { s_note = "卡已更换，上次存档未写入"; return; }
    }
    int count = gb_store_list(s_items, GB_STORE_MAX);
    if (count < 0 || count > GB_STORE_MAX || !gb_same_card(&s_card)) {
        s_note = "读取失败，请点刷新";
        return;
    }
    if (count > 1) qsort(s_items, count, sizeof(*s_items), compare_titles);
    s_count = count;
    s_note = NULL;
}

static void enter(app_ctx_t *ctx) {
    s_view = LIBRARY;
    s_wait_release = true;
    s_key_event = false;
    s_last_tick = ctx->now_ms;
    scan();
}

static void leave(app_ctx_t *ctx) {
    (void)ctx;
    if (s_game && !flush() && gb_same_card(&s_game->save.card)) {
        s_pending = s_game->save;
        s_pending_ram = s_game->ram;
        s_game->ram = NULL;
    }
    dispose();
    heap_caps_free(s_items);
    s_items = NULL;
}

static void lost(app_ctx_t *ctx) {
    (void)ctx;
    dispose();
    s_card.mounted = false;
    s_count = s_page = 0;
    s_view = LIBRARY;
    s_wait_release = true;
    s_note = "存储卡已移除，请点刷新";
}

static void run(int64_t now) {
    s_view = PLAYING;
    s_game->latched = 0;
    s_game->next_frame = s_game->next_panel = now;
    s_game->next_save = now + SAVE_MS;
    s_note = NULL;
}

static void launch(const gb_store_item_t *item, int64_t now) {
    if (!gb_same_card(&s_card)) { s_note = "卡已更换，请刷新"; return; }
    if (!item->size || item->size > INK_GB_MAX) { s_note = "文件大小不支持"; return; }
    s_note = "内存不足";
    session_t *g = heap_caps_calloc(1, sizeof(*g), EXTERNAL);
    if (!g) return;
    s_game = g;
    g->core = heap_caps_malloc(ink_gb_bytes(), EXTERNAL);
    g->rom = heap_caps_malloc(item->size, EXTERNAL);
    g->ram = heap_caps_malloc(INK_GB_SRAM, EXTERNAL);
    if (!g->core || !g->rom || !g->ram) { dispose(); return; }
    if (gb_store_load(item, g->rom, item->size) != (int)item->size || !gb_same_card(&s_card)) {
        s_note = "校验失败，请重新安装";
        dispose();
        return;
    }
    if (ink_gb_init(g->core, g->rom, item->size, g->ram, g->image)) {
        s_note = "此游戏无法运行";
        dispose();
        return;
    }
    for (int x = 0; x < WIDTH; ++x) g->xmap[x] = x * 160 / WIDTH;
    g->save.card = s_card;
    g->save.size = ink_gb_ram_size(g->core);
    memcpy(g->save.id, item->id, sizeof(g->save.id));
    gb_save_result_t status = g->save.size ? gb_save_load(&g->save, g->ram) : GB_SAVE_EMPTY;
    s_save_error = false;
    if (status == GB_SAVE_ERROR || !gb_same_card(&s_card)) {
        s_note = "存档读取失败，保留原文件";
        dispose();
    } else if (status == GB_SAVE_BACKUP) {
        s_view = PAUSED;
        s_note = "已从备份恢复";
    } else {
        run(now);
    }
}

static void pause_game(bool fault) {
    s_view = fault ? STOPPED : PAUSED;
    s_save_error = !flush();
    if (s_save_error) s_note = "保存失败，请点重试";
    else if (!fault) s_note = NULL;
    else if (!s_game->save.size) s_note = "本游戏不支持存档";
    else if (s_game->save.serial) s_note = "已保留游戏内存档";
    else s_note = "还没有游戏内存档";
}

/* ---- 横屏显示 / Landscape display ---- */

// 屏幕原生内存按横屏排列，偶数像素在低半字节。用两行黑白点阵保留四阶灰度。
// Native panel rows are landscape, even pixels in low nibbles. Dither four shades into two binary rows.
static void blit(uint8_t *fb) {
    static const uint8_t shade[2][4] = {{0xff, 0xf0, 0x00, 0x00}, {0xff, 0xff, 0x0f, 0x00}};
    session_t *g = s_game;
    int y = 0;
    for (int sy = 0; sy < 144; ++sy) {
        const uint8_t *src = g->image + 160 * sy;
        for (int x = 0; x < WIDTH; x += 2) {
            unsigned lo = src[g->xmap[x]], hi = src[g->xmap[x+1]];
            for (int k = 0; k < 2; ++k)
                g->lines[k][x/2] = (shade[k][lo] & 15) | (shade[k][hi] & 0xf0);
        }
        for (; y < (sy + 1) * HEIGHT / 144; ++y)
            memcpy(fb + y * (WIDTH / 2), g->lines[y & 1], WIDTH / 2);
    }
    memcpy(g->shown, g->image, sizeof(g->shown));
}

static void center(uint8_t *fb, int y, int size, const char *text) {
    ui_text_vc(fb, WIDTH / 2, y, size, text, EPD_DRAW_ALIGN_CENTER, false);
}

static void draw_library(uint8_t *fb) {
    ui_draw_brand_title(fb, 60, 70, 52, "游戏");
    if (s_count) {
        char pages[32];
        snprintf(pages, sizeof(pages), "%d / %d", s_page + 1, (s_count + ROWS - 1) / ROWS);
        ui_text_vc(fb, 1040, 70, 32, pages, EPD_DRAW_ALIGN_RIGHT, false);
        if (s_note) center(fb, 70, 30, s_note);
    } else {
        center(fb, 320, 38, s_note ? s_note : "请用数据线连接电脑，导入游戏");
    }
    for (int i = 0; i < ROWS && s_page * ROWS + i < s_count; ++i) {
        const gb_store_item_t *item = &s_items[s_page * ROWS + i];
        EpdRect r = row(i);
        char title[sizeof(item->name) + 4];
        snprintf(title, sizeof(title), "%s", item->name);
        size_t n = strlen(title);
        while (n && ttf_text_width_px(38, title) > r.width - 290) {
            do { --n; } while (n && ((unsigned char)title[n] & 0xc0) == 0x80);
            strcpy(title + n, "...");
        }
        ui_text_vc(fb, r.x, r.y + 38, 38, title, EPD_DRAW_ALIGN_LEFT, false);
        ui_text_vc(fb, 990, r.y + 38, 30, "开始", EPD_DRAW_ALIGN_RIGHT, false);
        ui_text_vc(fb, 1120, r.y + 38, 30, "管理", EPD_DRAW_ALIGN_RIGHT, false);
        ui_hairline(fb, r.y + r.height, r.x, r.width, UI_GRAY_LIGHT);
    }
    if (s_page) ui_draw_button(fb, previous, "上页", false);
    ui_draw_button(fb, refresh, "刷新", false);
    if ((s_page + 1) * ROWS < s_count) ui_draw_button(fb, next, "下页", false);
}

static bool showing_controls(void) {
    return s_view == PAUSED && !s_note;
}

static bool home_arrow_visible(void) {
    return s_view != PLAYING && !showing_controls();
}

// 与安装站共用按键图。横屏像素的顺序与屏幕缓冲区相同。
// Use the actual installer diagram in native landscape order.
extern const uint8_t _binary_gb_keys_rle_start[], _binary_gb_keys_rle_end[];

static void draw_controls(uint8_t *fb) {
    enum { W = 820, H = 408, X = (WIDTH - W) / 2, Y = 56 };
    _Static_assert(X >= 0 && X % 2 == 0 && W % 2 == 0 && Y + H <= HEIGHT, "Invalid button map");
    image_rle_t image = {
        .next = _binary_gb_keys_rle_start,
        .bytes = (uintptr_t)_binary_gb_keys_rle_end - (uintptr_t)_binary_gb_keys_rle_start,
    };
    for (int row = 0; row < H; ++row) {
        if (!image_rle_read(&image, fb + (Y + row) * (WIDTH / 2) + X / 2, W / 2)) {
            ui_clear_page(fb);
            break;
        }
    }
    ui_draw_button(fb, quit, "退出", false);
    ui_draw_button(fb, resume, "继续", true);
}

static void render(app_ctx_t *ctx, uint8_t *fb) {
    (void)ctx;
    if (s_view == PLAYING) { blit(fb); return; }
    enum EpdRotation before = epd_get_rotation();
    epd_set_rotation(EPD_ROT_LANDSCAPE);
    ui_clear_page(fb);
    const bool controls = showing_controls();
    if (!controls) ui_draw_button(fb, home, "首页", false);
    if (controls) {
        draw_controls(fb);
    } else if (s_view == LIBRARY) {
        draw_library(fb);
    } else if (s_view == EDIT_TITLE) {
        game_name_draw(&s_edit, fb);
    } else if (s_view == DELETE_TITLE) {
        const gb_store_item_t *item = &s_items[s_selected];
        int size = 44;
        while (size > 16 && ttf_text_width_px(size, item->name) > 1080) size -= 2;
        char detail[64];
        snprintf(detail, sizeof(detail), "卡带 %.8s    %u KB", item->id, (unsigned)(item->size / 1024));
        center(fb, 106, 52, "删除这个游戏？");
        center(fb, 222, size, item->name);
        center(fb, 295, 28, detail);
        center(fb, 393, 36, "仅删除游戏，保留存档");
        ui_draw_button(fb, quit, "取消", false);
        ui_draw_button(fb, resume, "确认删除", false);
    } else {
        center(fb, 104, 54, s_view == STOPPED ? "此游戏无法运行" : "已暂停");
        center(fb, 204, 38, s_note);
        center(fb, 267, 32, "请先在游戏中存档，暂停只保留当前画面");
        ui_draw_button(fb, quit, "退出", false);
        if (s_view != STOPPED || s_save_error)
            ui_draw_button(fb, resume, s_save_error ? "重试" : "继续", true);
    }
    epd_set_rotation(before);
}

static bool present(app_ctx_t *ctx, app_redraw_t redraw) {
    if (redraw != APP_REDRAW_AREA) return false;
    EpdRect screen = {0, 0, UI_LOCK_WIDTH, UI_LOCK_HEIGHT};
    guard_draw_result(ctx->hl, update_display_area_with(ctx->hl, &E0470_FOLLOW_WAVEFORM,
                                                      APP_DYNAMIC_REFRESH_MODE, screen));
    return true;
}

/* ---- 触摸与调度 / Touch and scheduling ---- */

static app_redraw_t edit_action(int key, int x, int y) {
    const gb_store_item_t *item = &s_items[s_selected];
    bool deleting = s_view == DELETE_TITLE;
    if (deleting) {
        if (key == UI_KEY_1 || ui_rect_hit(quit, x, y)) {
            s_view = EDIT_TITLE;
            return APP_REDRAW_PAGE;
        }
        if (key >= 0 || !ui_rect_hit(resume, x, y)) return APP_REDRAW_NONE;
    } else {
        game_name_action_t action = game_name_tap(&s_edit, x, y, key);
        if (action == GAME_NAME_EDIT) return APP_REDRAW_PAGE;
        if (action == GAME_NAME_CANCEL || action == GAME_NAME_DELETE) {
            s_view = action == GAME_NAME_CANCEL ? LIBRARY : DELETE_TITLE;
            return APP_REDRAW_PAGE;
        }
    }
    int result = deleting ? gb_store_remove_selected(&s_card, item) :
                           gb_store_rename(&s_card, item, s_edit.value);
    if (result == GB_STORE_CARD || !gb_same_card(&s_card)) {
        lost(NULL);
    } else if (result) {
        s_view = EDIT_TITLE;
        s_edit.warning = result == GB_STORE_CONFLICT ? "名称重复或文件已变更，请检查" :
                         deleting ? "删除失败，请刷新后重试" : "改名失败，请刷新后重试";
    } else {
        int page = s_page;
        char id[sizeof(item->id)];
        strcpy(id, item->id);
        s_view = LIBRARY;
        scan();
        if (s_count) s_page = page * ROWS < s_count ? page : (s_count - 1) / ROWS;
        for (int i = 0; !deleting && i < s_count; ++i)
            if (!strcmp(s_items[i].id, id)) { s_page = i / ROWS; break; }
        if (!s_note) s_note = deleting ? "已删除，存档保留" : "名称已保存";
    }
    return APP_REDRAW_FULL;
}

static app_redraw_t menu_action(app_ctx_t *ctx, int key, int x, int y) {
    if (s_view == EDIT_TITLE || s_view == DELETE_TITLE) return edit_action(key, x, y);
    if (s_view == LIBRARY) {
        if (key == UI_KEY_1) { ctx->request_home = true; return APP_REDRAW_NONE; }
        if (key == UI_KEY_2 || ui_rect_hit(refresh, x, y)) {
            scan();
            return APP_REDRAW_FULL;
        }
        if (s_page && ui_rect_hit(previous, x, y)) --s_page;
        else if ((s_page + 1) * ROWS < s_count && ui_rect_hit(next, x, y)) ++s_page;
        else {
            for (int i = 0; i < ROWS && s_page * ROWS + i < s_count; ++i) {
                if (ui_rect_hit(row(i), x, y) || (key == UI_KEY_3 && i == 0)) {
                    s_selected = s_page * ROWS + i;
                    if (key < 0 && x >= 1034) {
                        game_name_init(&s_edit, s_items[s_selected].name, true);
                        s_view = EDIT_TITLE;
                    } else {
                        launch(&s_items[s_selected], ctx->now_ms);
                    }
                    return APP_REDRAW_PAGE;
                }
            }
            return APP_REDRAW_NONE;
        }
        s_note = NULL;
        return APP_REDRAW_PAGE;
    }
    if (key == UI_KEY_1 || ui_rect_hit(quit, x, y)) {
        if (flush()) {
            dispose();
            s_note = NULL;
            s_view = LIBRARY;
        } else {
            s_save_error = true;
            s_note = "保存失败，请点重试";
        }
    } else if (key == UI_KEY_2 || key == UI_KEY_3 || ui_rect_hit(resume, x, y)) {
        if (s_save_error) pause_game(s_view == STOPPED);
        else if (s_view == PAUSED) run(ctx->now_ms);
        else return APP_REDRAW_FULL;
    } else {
        return APP_REDRAW_NONE;
    }
    return APP_REDRAW_FULL;
}

static int direction(const contact_t *p, int x, int y) {
    int dx = x - p->x, dy = y - p->y;
    if (abs(dx) < 36 && abs(dy) < 36) {
        dx = x - PAD_END / 2;
        dy = y - HALF_Y;
        if (abs(dx) < 48 && abs(dy) < 48) return 0;
    }
    int mask = 0;
    if (abs(dx) * 2 > abs(dy)) mask |= dx > 0 ? RIGHT : LEFT;
    if (abs(dy) * 2 > abs(dx)) mask |= dy > 0 ? DOWN : UP;
    return mask;
}

static app_redraw_t on_key(app_ctx_t *ctx, int key) {
    (void)ctx;
    s_key_event = key >= UI_KEY_1 && key <= UI_KEY_3;
    return APP_REDRAW_NONE;
}

static app_redraw_t advance(app_ctx_t *ctx, uint8_t mask) {
    session_t *g = s_game;
    int64_t now = ctx->now_ms;
    if (now >= g->next_save) {
        g->next_save = now + SAVE_MS;
        if (ink_gb_dirty(g->core) && !flush()) {
            s_save_error = s_wait_release = true;
            s_view = PAUSED;
            s_note = "保存失败，请点重试";
            return APP_REDRAW_FULL;
        }
    }
    g->latched |= mask;
    // 每轮最多执行两帧，慢刷后不追赶积压的帧。短按至少送达一次。
    // Run at most two frames per tick, drop backlog after slow scans, and latch short taps.
    for (int i = 0; i < 2 && now >= g->next_frame; ++i) {
        if (ink_gb_step(g->core, mask | g->latched)) {
            pause_game(true);
            s_wait_release = true;
            return APP_REDRAW_FULL;
        }
        g->latched = 0;
        g->next_frame += FRAME_MS;
    }
    if (g->next_frame <= now) g->next_frame = now + FRAME_MS;
    if (now < g->next_panel) return APP_REDRAW_NONE;
    g->next_panel = now + PANEL_MS;
    if (!memcmp(g->image, g->shown, sizeof(g->shown))) return APP_REDRAW_NONE;
    blit(ctx->fb);
    return APP_REDRAW_AREA;
}

static app_redraw_t tick(app_ctx_t *ctx) {
    bool interrupted = ctx->consumed && !(s_key_event && ctx->pressed);
    s_key_event = false;
    if (interrupted || ctx->now_ms - s_last_tick > 1500) s_wait_release = true;
    s_last_tick = ctx->now_ms;
    if (s_wait_release) {
        memset(s_contacts, 0, sizeof(s_contacts));
        if (s_game) s_game->latched = 0;
        s_wait_release = ctx->touch->touched || interrupted;
        return APP_REDRAW_NONE;
    }
    bool active[2] = {false, false};
    uint8_t mask = 0;
    for (int j = 0; j < CST836U_MAX_POINTS; ++j) {
        const cst836u_point_t *p = &ctx->touch->points[j];
        if (!p->active || p->id >= 2 || active[p->id] || (!p->x && !p->y)) continue;
        int key = ui_key_hit_test(p->x, p->y);
        int x = p->y, y = HEIGHT - 1 - p->x;
        if (key < 0 && (x >= WIDTH || y < 0 ||
                        (home_arrow_visible() && ui_home_arrow_hit_test(p->x, p->y)))) continue;
        active[p->id] = true;
        contact_t *c = &s_contacts[p->id];
        bool first = !c->down;
        if (first) *c = (contact_t){true, x, y, key};
        if (s_view != PLAYING) {
            if (!first) continue;
            s_wait_release = true;
            return menu_action(ctx, key, x, y);
        }
        if (key != c->key) continue;
        if (key == UI_KEY_2 && first) {
            s_wait_release = true;
            pause_game(false);
            return APP_REDRAW_FULL;
        }
        if (key == UI_KEY_1) mask |= B;
        else if (key == UI_KEY_3) mask |= A;
        else if (c->x < PAD_END) mask |= direction(c, x, y);
        else if (c->x < ACTION_START) mask |= c->y < HALF_Y ? START : SELECT;
        else mask |= c->y < HALF_Y ? A : B;
    }
    for (int i = 0; i < 2; ++i)
        if (!active[i]) s_contacts[i].down = false;
    return s_view == PLAYING ? advance(ctx, mask) : APP_REDRAW_NONE;
}

const app_desc_t app_gb = {
    .title = "游戏", .detail = "横屏游戏与存档", .owns_keys = true, .enter_full = true,
    .on_enter = enter, .on_exit = leave, .on_media_lost = lost, .render = render,
    .present = present, .on_key = on_key, .on_tick = tick,
    .home_arrow_visible = home_arrow_visible,
};
