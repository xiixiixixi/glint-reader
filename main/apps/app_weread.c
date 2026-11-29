/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书页：扫码登录、云书架、整本下载到卡上，再用原厂阅读器阅读。
 * 进度与时长由原厂阅读器里的钩子自动上传；本页停留期间保持联网，离页后空闲即断。
 *
 * 本页只负责显示与操作，联网、计时、落盘都在 weread 组件里：后台任务联网，
 * 界面线程（本页的 tick）把取回的章节写进卡。
 *
 * WeRead page: QR login, cloud shelf and whole-book download to the card, then
 * reading with the stock reader. Progress and time upload automatically from
 * the reader hooks; the network stays up while this page is shown and drops
 * when idle after leaving.
 *
 * This page only displays and handles input. Networking, time tracking and
 * card writes live in the weread component: the worker task does networking
 * and the UI thread (this page's tick) writes fetched chapters to the card.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "app.h"
#include "app_registry.h"
#include "esp_log.h"
#include "ttf_font.h"
#include "ui_gesture.h"
#include "ui_kit.h"
#include "ui_menu.h"
#include "ui_wifi_qr.h"
#include "weread.h"

#define TAG "weread_page"

#define SHELF_ROWS 7
#define SHELF_ROW_TOP 318
#define SHELF_ROW_STEP (UI_BTN_H + UI_GAP)
#define QR_SIDE 416
#define DL_REDRAW_MS 1500

typedef enum { VIEW_SHELF, VIEW_LOGIN, VIEW_DOWNLOAD } view_t;

// 控件编号只用于让按下与抬起落在同一个控件上。
// Control IDs only pair a press with its release on the same control.
enum {
    CTL_ROW_FIRST = 0, ///< 书架行，连续 SHELF_ROWS 个。/ Shelf rows, SHELF_ROWS in a row.
    CTL_REFRESH = 10,
    CTL_FILTER = 11,
    CTL_LOGOUT = 12,
    CTL_BACK = 20,
    CTL_PREV = 21,
    CTL_NEXT = 22,
    CTL_LOGIN_BUTTON = 30,
    CTL_DL_PRIMARY = 40,
    CTL_DL_SECONDARY = 41,
    CTL_BOOK_CANCEL = 50,
    CTL_BOOK_MAIN = 51,
    CTL_BOOK_REDOWNLOAD = 52,
    CTL_NOTICE_OK = 70,
};

static view_t s_view;
static int s_pressed;
static int s_selected; ///< 书籍操作面板对应的书架下标，-1 为关闭。/ Shelf index of the open book panel; -1 when closed.
static bool s_only_downloaded;
static bool s_login_wanted; ///< 用户想要登录：进页默认是，取消后为否，点按钮再是。
                             ///< The user wants to log in: true on entry, false after cancel, true again on the button.
static bool s_qr_ready; ///< 当前登录链接的二维码已编码。/ The QR for the current login link is encoded.
static char s_qr_url[192];
static int s_qr_seconds;
static int64_t s_qr_poll_ms;
static int64_t s_dl_draw_ms;
static wr_download_t s_dl;
static char s_notice[176]; ///< 盖在当前视图上的提示；空串表示没有。/ A notice over the current view; empty when none.
static EpdRect s_area;

static void render(app_ctx_t* ctx, uint8_t* fb);
static app_redraw_t action(app_ctx_t* ctx, int id);

/* ---- 文字与书架查询 / Text and shelf queries ---- */

// 截断必须停在 UTF-8 边界。/ Truncation must stop on a UTF-8 boundary.
static void copy_text(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n && ((unsigned char)src[n] & 0xc0) == 0x80) --n;
    }
    memcpy(dst, src, n);
    dst[n] = 0;
}

// 截断到放得下为止。/ Truncate until it fits.
static void fit_text(char* text, int px, int width) {
    while (*text && ttf_text_width_px(px, text) > width) {
        size_t n = strlen(text) - 1;
        while (n && ((unsigned char)text[n] & 0xc0) == 0x80) --n;
        text[n] = 0;
    }
}

// 画一段可能折成多行的文字，返回下一行的 y。
// Draw text that may wrap onto several lines; returns the next line's y.
static int draw_wrapped(uint8_t* fb, const char* text, int y, int px, int width, int max_lines) {
    const char* at = text;
    for (int line = 0; *at && line < max_lines; ++line) {
        char row[256];
        size_t used = 0;
        while (at[used]) {
            unsigned char first = (unsigned char)at[used];
            size_t n = first < 0x80 ? 1 : first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
            if (n > strlen(at + used)) n = 1;
            if (used + n >= sizeof(row)) break;
            memcpy(row + used, at + used, n);
            row[used + n] = 0;
            if (ttf_text_width_px(px, row) > width && used) break;
            used += n;
        }
        if (!used) break;
        row[used] = 0;
        ui_text(fb, UI_MARGIN, y, px, row, EPD_DRAW_ALIGN_LEFT, false);
        y += px + px / 2;
        at += used;
    }
    return y;
}

static bool book_downloaded(const wr_shelf_book_t* book) {
    char path[WR_PATH_MAX];
    return weread_cached_path(book->book_id, path, sizeof(path));
}

// 当前筛选下可见的书在书架里的下标；书架、筛选或已下载表变了才重建一次。
// Shelf indexes of the books visible under the filter, rebuilt only when the
// shelf, the filter or the downloaded table changes.
static int* s_visible;
static size_t s_visible_count;
static bool s_visible_dirty;

static void visible_ensure(void) {
    if (!s_visible_dirty) return;
    s_visible_dirty = false;
    size_t count = 0;
    const wr_shelf_book_t* shelf = weread_shelf(&count);
    int* list = (int*)realloc(s_visible, (count ? count : 1) * sizeof(int));
    if (!list) {
        s_visible_count = 0;
        return;
    }
    s_visible = list;
    s_visible_count = 0;
    for (size_t i = 0; shelf && i < count; ++i) {
        if (!s_only_downloaded || book_downloaded(&shelf[i])) s_visible[s_visible_count++] = (int)i;
    }
}

// 第 slot 本可见书在书架中的下标。/ The shelf index of the slot-th visible book.
static int visible_shelf_index(size_t slot) {
    visible_ensure();
    return slot < s_visible_count ? s_visible[slot] : -1;
}

static int shelf_leaves(void) {
    visible_ensure();
    return s_visible_count ? 1 + (int)((s_visible_count - 1) / SHELF_ROWS) : 1;
}

/* ---- 控件几何与命中 / Control geometry and hit-testing ---- */

static EpdRect shelf_row_rect(int row) {
    return (EpdRect){UI_MARGIN, SHELF_ROW_TOP + row * SHELF_ROW_STEP, ui_content_width(), UI_BTN_H};
}

static EpdRect book_panel_rect(void) {
    return (EpdRect){UI_MARGIN - 12, 330, ui_content_width() + 24, 460};
}

// 书籍操作面板的第 i 个按钮；下载过的书有三个按钮，否则两个。
// The i-th button of the book panel; a downloaded book has three buttons, otherwise two.
static EpdRect book_button_rect(int i, bool downloaded) {
    EpdRect panel = book_panel_rect();
    return ui_row_rect(i, downloaded ? 3 : 2, panel.y + panel.height - 104, UI_BTN_H);
}

static bool download_button_downloaded(void) {
    size_t count = 0;
    const wr_shelf_book_t* shelf = weread_shelf(&count);
    return shelf && s_selected >= 0 && (size_t)s_selected < count && book_downloaded(&shelf[s_selected]);
}

// 提示框的矩形与按钮。/ The notice panel and its button.
static EpdRect notice_rect(void) {
    return (EpdRect){UI_MARGIN - 12, 400, ui_content_width() + 24, 320};
}

static EpdRect notice_button_rect(void) {
    EpdRect panel = notice_rect();
    return ui_row_rect(0, 1, panel.y + panel.height - 94, UI_BTN_H);
}

static int hit_control(app_ctx_t* ctx, uint16_t x, uint16_t y) {
    // 提示框在最上层。/ The notice sits on top of everything.
    if (s_notice[0]) return ui_rect_hit(notice_button_rect(), x, y) ? CTL_NOTICE_OK : -1;
    // 面板打开时只响应面板里的按钮。/ While the panel is open only its buttons respond.
    if (s_selected >= 0) {
        bool downloaded = download_button_downloaded();
        for (int i = 0; i < (downloaded ? 3 : 2); ++i) {
            if (ui_rect_hit(book_button_rect(i, downloaded), x, y)) return CTL_BOOK_CANCEL + i;
        }
        return -1;
    }
    if (s_view == VIEW_LOGIN) {
        if (ui_rect_hit(ui_bar_rect(0, 2), x, y)) return CTL_BACK;
        return ui_rect_hit(ui_bar_rect(1, 2), x, y) ? CTL_LOGIN_BUTTON : -1;
    }
    if (s_view == VIEW_DOWNLOAD) {
        if (ui_rect_hit(ui_bar_rect(0, s_dl.state == WR_JOB_DONE ? 2 : 1), x, y))
            return s_dl.state == WR_JOB_DONE ? CTL_DL_SECONDARY : CTL_DL_PRIMARY;
        if (s_dl.state == WR_JOB_DONE && ui_rect_hit(ui_bar_rect(1, 2), x, y))
            return CTL_DL_PRIMARY;
        return -1;
    }
    for (int row = 0; row < SHELF_ROWS; ++row) {
        if (visible_shelf_index((size_t)ctx->leaf * SHELF_ROWS + row) < 0) break;
        if (ui_rect_hit(shelf_row_rect(row), x, y)) return CTL_ROW_FIRST + row;
    }
    for (int i = 0; i < 3; ++i) {
        if (ui_rect_hit(ui_row_rect(i, 3, UI_CONTENT_TOP, 72), x, y)) return CTL_REFRESH + i;
    }
    for (int i = 0; i < 3; ++i) {
        if (ui_rect_hit(ui_bar_rect(i, 3), x, y)) return CTL_BACK + i;
    }
    return -1;
}

static EpdRect control_rect(app_ctx_t* ctx, int id) {
    if (id == CTL_NOTICE_OK) return notice_button_rect();
    if (id >= CTL_BOOK_CANCEL) return book_button_rect(id - CTL_BOOK_CANCEL, download_button_downloaded());
    if (id == CTL_LOGIN_BUTTON) return ui_bar_rect(1, 2);
    if (id == CTL_DL_PRIMARY) return s_dl.state == WR_JOB_DONE ? ui_bar_rect(1, 2) : ui_bar_rect(0, 1);
    if (id == CTL_DL_SECONDARY) return ui_bar_rect(0, 2);
    if (id == CTL_BACK && s_view == VIEW_LOGIN) return ui_bar_rect(0, 2);
    if (id >= CTL_BACK) return ui_bar_rect(id - CTL_BACK, 3);
    if (id >= CTL_REFRESH) return ui_row_rect(id - CTL_REFRESH, 3, UI_CONTENT_TOP, 72);
    return shelf_row_rect(id - CTL_ROW_FIRST);
}

/* ---- 绘制 / Drawing ---- */

static void draw_button(uint8_t* fb, EpdRect rect, const char* label, int id) {
    if (s_pressed == id) ui_draw_pressed_round_rect(fb, rect, UI_BTN_RADIUS);
    ui_draw_button(fb, rect, label, false);
}

static void draw_shelf(app_ctx_t* ctx, uint8_t* fb) {
    char status[96];
    weread_status_text(status, sizeof(status));
    fit_text(status, UI_PX_SUB, ui_content_width());
    ui_draw_header(fb, "微信读书 WeRead", status);
    const char* labels[] = {"刷新书架", s_only_downloaded ? "只看已下载" : "全部图书", "退出登录"};
    for (int i = 0; i < 3; ++i) draw_button(fb, ui_row_rect(i, 3, UI_CONTENT_TOP, 72), labels[i], CTL_REFRESH + i);

    size_t count = 0;
    const wr_shelf_book_t* shelf = weread_shelf(&count);
    visible_ensure();
    int visible = (int)s_visible_count;
    int leaves = shelf_leaves();
    char info[96];
    snprintf(info, sizeof(info), "%s%d 本 · 第 %d/%d 页 · 轻点打开，长按更多", s_only_downloaded ? "筛选出 " : "共 ", visible,
             ctx->leaf + 1, leaves);
    ui_text(fb, UI_MARGIN, 262, UI_PX_CAPTION, info, EPD_DRAW_ALIGN_LEFT, false);

    for (int row = 0; row < SHELF_ROWS; ++row) {
        int index = visible_shelf_index((size_t)ctx->leaf * SHELF_ROWS + row);
        if (index < 0) break;
        const wr_shelf_book_t* book = &shelf[index];
        EpdRect rect = shelf_row_rect(row);
        char mark[48] = "";
        if (book_downloaded(book)) copy_text(mark, sizeof(mark), "已下载");
        else if (book->progress <= 100) snprintf(mark, sizeof(mark), "%u%%", (unsigned)book->progress);
        char title[WR_TITLE_MAX];
        copy_text(title, sizeof(title), book->title);
        fit_text(title, UI_PX_BTN, rect.width - 2 * UI_PAD - ttf_text_width_px(UI_PX_CAPTION, mark) - UI_GAP);
        if (s_pressed == CTL_ROW_FIRST + row) ui_draw_pressed_round_rect(fb, rect, UI_BTN_RADIUS);
        ui_draw_round_rect(fb, rect, UI_BTN_RADIUS, UI_GRAY_BLACK);
        ui_text_vc(fb, rect.x + UI_PAD, rect.y + rect.height / 2, UI_PX_BTN, title, EPD_DRAW_ALIGN_LEFT, false);
        ui_text_vc(fb, rect.x + rect.width - UI_PAD, rect.y + rect.height / 2, UI_PX_CAPTION, mark,
                   EPD_DRAW_ALIGN_RIGHT, false);
    }
    if (!count) {
        ui_text(fb, UI_MARGIN, SHELF_ROW_TOP + 20, UI_PX_CAPTION, weread_has_session() ? "书架是空的" : "登录后显示书架",
                EPD_DRAW_ALIGN_LEFT, false);
    }
    draw_button(fb, ui_bar_rect(0, 3), "返回", CTL_BACK);
    draw_button(fb, ui_bar_rect(1, 3), "上一页", CTL_PREV);
    draw_button(fb, ui_bar_rect(2, 3), "下一页", CTL_NEXT);
}

static void draw_login(uint8_t* fb) {
    char status[96];
    weread_status_text(status, sizeof(status));
    fit_text(status, UI_PX_SUB, ui_content_width());
    ui_draw_header(fb, "微信读书 WeRead", status);
    weread_state_t state = weread_state();
    if (s_qr_ready) {
        EpdRect area = {(UI_LOCK_WIDTH - QR_SIDE) / 2, 190, QR_SIDE, QR_SIDE};
        ui_wifi_qr_draw(fb, area);
        int y = area.y + area.height + 36;
        ui_text(fb, UI_LOCK_WIDTH / 2, y, UI_PX_BODY, "请用微信读书 App 扫码登录", EPD_DRAW_ALIGN_CENTER, false);
        if (s_qr_seconds >= 0) {
            char line[64];
            snprintf(line, sizeof(line), "二维码 %d 秒后失效", s_qr_seconds);
            ui_text(fb, UI_LOCK_WIDTH / 2, y + 62, UI_PX_CAPTION, line, EPD_DRAW_ALIGN_CENTER, false);
        }
    } else if (state == WR_STATE_NO_WIFI) {
        ui_text(fb, UI_LOCK_WIDTH / 2, 360, UI_PX_BODY, "还没有保存 WiFi", EPD_DRAW_ALIGN_CENTER, false);
        ui_text(fb, UI_LOCK_WIDTH / 2, 430, UI_PX_CAPTION,
                "配网后可扫码登录", EPD_DRAW_ALIGN_CENTER, false);
    } else if (state == WR_STATE_EXPIRED) {
        ui_text(fb, UI_LOCK_WIDTH / 2, 360, UI_PX_BODY, "登录已过期", EPD_DRAW_ALIGN_CENTER, false);
        ui_text(fb, UI_LOCK_WIDTH / 2, 430, UI_PX_CAPTION, "点下方按钮重新扫码", EPD_DRAW_ALIGN_CENTER, false);
    } else if (s_login_wanted) {
        ui_draw_brand_icon(fb, (UI_LOCK_WIDTH - UI_BRAND_ICON_SIZE) / 2, 380 - UI_GAP - UI_BRAND_ICON_SIZE);
        ui_text(fb, UI_LOCK_WIDTH / 2, 380, UI_PX_BODY, "正在获取二维码…", EPD_DRAW_ALIGN_CENTER, false);
    } else {
        ui_text(fb, UI_LOCK_WIDTH / 2, 380, UI_PX_BODY, "未登录", EPD_DRAW_ALIGN_CENTER, false);
        ui_text(fb, UI_LOCK_WIDTH / 2, 450, UI_PX_CAPTION, "登录后可下载书架上的书并同步进度", EPD_DRAW_ALIGN_CENTER, false);
    }
    fit_text(status, UI_PX_CAPTION, ui_content_width());
    ui_text(fb, UI_MARGIN, 800, UI_PX_CAPTION, status, EPD_DRAW_ALIGN_LEFT, false);
    const char* label = s_qr_ready ? "取消登录" : state == WR_STATE_NO_WIFI ? "去配网" : "扫码登录";
    draw_button(fb, ui_bar_rect(0, 2), "返回上一页", CTL_BACK);
    draw_button(fb, ui_bar_rect(1, 2), label, CTL_LOGIN_BUTTON);
}

// 下载失败时给人看的原因。/ A human-readable reason for a failed download.
static const char* download_error_text(void) {
    switch (s_dl.error) {
        case WR_ERR_AUTH: return "登录已过期，请重新扫码";
        case WR_ERR_NET: return "网络连接失败，请检查 WiFi 后重试";
        case WR_ERR_IO: return "TF 卡不可用或空间不足";
        case WR_ERR_CANCEL: return "下载已取消";
        case WR_ERR_UNAVAIL: return "章节内容无法获取（多为未购买或受限）";
        case WR_ERR_CLOCK: return "设备时间未同步";
        default: return "服务器没有返回这本书，请稍后重试";
    }
}

static void draw_download(uint8_t* fb) {
    bool running = s_dl.state == WR_JOB_RUNNING;
    const char* title = "微信读书 WeRead";
    const char* sub = running ? "下载到存储卡后可离线阅读" : "下载结束";
    ui_draw_brand_header(fb, title, sub);
    int y = draw_wrapped(fb, s_dl.book_title, UI_CONTENT_TOP + 8, UI_PX_BODY, ui_content_width(), 2);
    char line[128];
    if (running) {
        snprintf(line, sizeof(line), "第 %u / %u 章", (unsigned)s_dl.fetched, (unsigned)s_dl.total);
        ui_text(fb, UI_MARGIN, y + 24, UI_PX_BODY, line, EPD_DRAW_ALIGN_LEFT, false);
        EpdRect track = {UI_MARGIN, y + 104, ui_content_width(), 28};
        ui_draw_round_rect(fb, track, UI_CHIP_RADIUS, UI_GRAY_BLACK);
        uint32_t percent = s_dl.total ? s_dl.fetched * 100 / s_dl.total : 0;
        if (percent) {
            epd_fill_rect((EpdRect){track.x + 4, track.y + 4, (track.width - 8) * (int)percent / 100, track.height - 8},
                          UI_GRAY_BLACK, fb);
        }
        snprintf(line, sizeof(line), "已保存 %u 章 · 失败 %u 章", (unsigned)s_dl.written, (unsigned)s_dl.failed);
        ui_text(fb, UI_MARGIN, y + 154, UI_PX_CAPTION, line, EPD_DRAW_ALIGN_LEFT, false);
    } else if (s_dl.state == WR_JOB_DONE) {
        // 被取消或中断但存下了部分章节：如实说明。
        // Cancelled or interrupted with some chapters saved: say so.
        ui_text(fb, UI_MARGIN, y + 24, UI_PX_BODY,
                s_dl.error == WR_OK ? "下载完成，已保存到 TF 卡" : "下载中断，已保存拿到的章节", EPD_DRAW_ALIGN_LEFT, false);
        snprintf(line, sizeof(line), "成功 %u 章 · 失败 %u 章%s", (unsigned)s_dl.written, (unsigned)s_dl.failed,
                 s_dl.failed ? "（多为未购买或受限章节）" : "");
        fit_text(line, UI_PX_CAPTION, ui_content_width());
        ui_text(fb, UI_MARGIN, y + 90, UI_PX_CAPTION, line, EPD_DRAW_ALIGN_LEFT, false);
        copy_text(line, sizeof(line), "用原厂阅读器打开，进度与时长自动上传");
        fit_text(line, UI_PX_CAPTION, ui_content_width());
        ui_text(fb, UI_MARGIN, y + 134, UI_PX_CAPTION, line, EPD_DRAW_ALIGN_LEFT, false);
    } else {
        ui_text(fb, UI_MARGIN, y + 24, UI_PX_BODY, "下载失败", EPD_DRAW_ALIGN_LEFT, false);
        char reason[96];
        copy_text(reason, sizeof(reason), download_error_text());
        fit_text(reason, UI_PX_CAPTION, ui_content_width());
        ui_text(fb, UI_MARGIN, y + 90, UI_PX_CAPTION, reason, EPD_DRAW_ALIGN_LEFT, false);
    }
    if (running) {
        draw_button(fb, ui_bar_rect(0, 1), "取消下载", CTL_DL_PRIMARY);
    } else if (s_dl.state == WR_JOB_DONE) {
        draw_button(fb, ui_bar_rect(0, 2), "返回书架", CTL_DL_SECONDARY);
        draw_button(fb, ui_bar_rect(1, 2), "打开阅读", CTL_DL_PRIMARY);
    } else {
        draw_button(fb, ui_bar_rect(0, 1), "返回书架", CTL_DL_PRIMARY);
    }
}

static void draw_book_dialog(uint8_t* fb) {
    size_t count = 0;
    const wr_shelf_book_t* shelf = weread_shelf(&count);
    if (!shelf || s_selected < 0 || (size_t)s_selected >= count) {
        s_selected = -1;
        return;
    }
    const wr_shelf_book_t* book = &shelf[s_selected];
    bool downloaded = book_downloaded(book);
    EpdRect panel = book_panel_rect();
    ui_fill_round_rect(fb, panel, UI_BTN_RADIUS, UI_GRAY_WHITE);
    ui_draw_round_rect(fb, panel, UI_BTN_RADIUS, UI_GRAY_BLACK);
    char title[WR_TITLE_MAX], author[WR_AUTHOR_MAX];
    copy_text(title, sizeof(title), book->title);
    copy_text(author, sizeof(author), book->author);
    int y = draw_wrapped(fb, title, panel.y + 28, UI_PX_BODY, ui_content_width(), 2);
    if (author[0]) y = draw_wrapped(fb, author, y + 8, UI_PX_CAPTION, ui_content_width(), 1);
    char line[160];
    if (book->progress <= 100) snprintf(line, sizeof(line), "云端进度 %u%%", (unsigned)book->progress);
    else copy_text(line, sizeof(line), downloaded ? "已在 TF 卡上" : "尚未下载到设备");
    fit_text(line, UI_PX_CAPTION, ui_content_width());
    ui_text(fb, UI_MARGIN, y + 16, UI_PX_CAPTION, line, EPD_DRAW_ALIGN_LEFT, false);
    // 下载过：取消 / 打开阅读 / 重新下载；没下载过：取消 / 下载整本。
    // Downloaded: Cancel / Open / Download again; otherwise: Cancel / Download whole book.
    static const char* const k_downloaded[] = {"取消", "打开阅读", "重新下载"};
    static const char* const k_absent[] = {"取消", "下载整本"};
    const char* const* labels = downloaded ? k_downloaded : k_absent;
    for (int i = 0; i < (downloaded ? 3 : 2); ++i) {
        draw_button(fb, book_button_rect(i, downloaded), labels[i], CTL_BOOK_CANCEL + i);
    }
}

// 盖在当前视图上的提示框。/ A notice panel over the current view.
static void draw_notice(uint8_t* fb) {
    EpdRect panel = notice_rect();
    ui_fill_round_rect(fb, panel, UI_BTN_RADIUS, UI_GRAY_WHITE);
    ui_draw_round_rect(fb, panel, UI_BTN_RADIUS, UI_GRAY_BLACK);
    draw_wrapped(fb, s_notice, panel.y + 32, UI_PX_BODY, ui_content_width(), 3);
    draw_button(fb, notice_button_rect(), "知道了", CTL_NOTICE_OK);
}

static void render(app_ctx_t* ctx, uint8_t* fb) {
    ui_clear_page(fb);
    if (s_selected >= 0) {
        draw_shelf(ctx, fb);
        draw_book_dialog(fb);
    } else if (s_view == VIEW_LOGIN) {
        draw_login(fb);
    } else if (s_view == VIEW_DOWNLOAD) {
        draw_download(fb);
    } else {
        draw_shelf(ctx, fb);
    }
    ui_draw_home_arrow(fb);
    if (s_notice[0]) draw_notice(fb);
}

/* ---- 操作 / Actions ---- */

// 让原厂图书页打开这本书：它扫描完就直接打开，不再询问是否继续（2026-11-27 用户反馈连弹两个框）。
// Have the stock Books page open this book right after its scan, without the resume prompt
// (the user objected to two dialogs in a row, 2026-11-27).
static void open_in_reader(app_ctx_t* ctx, const char* path) {
    app_book_open_request(path);
    ctx->request_app = app_book_page();
}

static void start_download(app_ctx_t* ctx) {
    size_t count = 0;
    const wr_shelf_book_t* shelf = weread_shelf(&count);
    if (!shelf || s_selected < 0 || (size_t)s_selected >= count) return;
    if (!weread_download_start(&shelf[s_selected])) return;
    s_selected = -1;
    s_view = VIEW_DOWNLOAD;
    s_dl.state = WR_JOB_RUNNING;
    s_dl_draw_ms = ctx->now_ms - DL_REDRAW_MS;
}

static app_redraw_t action(app_ctx_t* ctx, int id) {
    int leaves = shelf_leaves();
    if (id == CTL_NOTICE_OK) {
        s_notice[0] = '\0';
        return APP_REDRAW_PAGE;
    }
    if (id >= CTL_BOOK_CANCEL) {
        if (id == CTL_BOOK_CANCEL) {
            s_selected = -1;
        } else if (id == CTL_BOOK_MAIN && download_button_downloaded()) {
            char path[WR_PATH_MAX];
            size_t count = 0;
            const wr_shelf_book_t* shelf = weread_shelf(&count);
            if (weread_cached_path(shelf[s_selected].book_id, path, sizeof(path))) {
                s_selected = -1;
                open_in_reader(ctx, path);
            }
        } else {
            start_download(ctx);
        }
        return APP_REDRAW_PAGE;
    }
    switch (id) {
        case CTL_REFRESH:
            weread_shelf_refresh();
            return APP_REDRAW_NONE;
        case CTL_FILTER:
            s_only_downloaded = !s_only_downloaded;
            s_visible_dirty = true;
            ctx->leaf = 0;
            return APP_REDRAW_PAGE;
        case CTL_LOGOUT:
            weread_logout();
            s_view = VIEW_LOGIN;
            s_qr_ready = false;
            s_qr_url[0] = '\0';
            // 主动退出后不再自动登录。/ An explicit logout stops automatic login.
            s_login_wanted = false;
            return APP_REDRAW_PAGE;
        case CTL_BACK:
            ctx->request_return = true;
            return APP_REDRAW_NONE;
        case CTL_PREV:
        case CTL_NEXT: {
            int next = ctx->leaf + (id == CTL_NEXT ? 1 : -1);
            if (next < 0 || next >= leaves) return APP_REDRAW_NONE;
            ctx->leaf = next;
            return APP_REDRAW_PAGE;
        }
        case CTL_LOGIN_BUTTON:
            if (!s_qr_ready && weread_state() == WR_STATE_NO_WIFI) {
                ctx->request_app = app_transfer_page();
                return APP_REDRAW_NONE;
            }
            s_login_wanted = !s_qr_ready;
            if (s_qr_ready) {
                // 后台最长还要几秒才退出长轮询，这里先把二维码收掉。
                // The worker may need a few seconds to leave the long poll; drop the QR right away.
                weread_login_cancel();
            } else {
                weread_login_start();
            }
            s_qr_ready = false;
            s_qr_url[0] = '\0';
            s_qr_poll_ms = ctx->now_ms;
            return APP_REDRAW_PAGE;
        case CTL_DL_PRIMARY:
            if (s_dl.state == WR_JOB_RUNNING) {
                weread_download_cancel();
                return APP_REDRAW_NONE;
            }
            if (s_dl.state == WR_JOB_DONE && s_dl.txt_path[0]) {
                weread_download_clear();
                open_in_reader(ctx, s_dl.txt_path);
                return APP_REDRAW_NONE;
            }
            s_view = VIEW_SHELF;
            ctx->leaf = 0;
            weread_download_clear();
            return APP_REDRAW_PAGE;
        case CTL_DL_SECONDARY:
            s_view = VIEW_SHELF;
            ctx->leaf = 0;
            weread_download_clear();
            return APP_REDRAW_PAGE;
        default:
            if (id >= CTL_ROW_FIRST && id < CTL_ROW_FIRST + SHELF_ROWS) {
                // 已下载的书轻点直接打开；没下载的弹出下载框。长按任何书都能打开它的操作框。
                // A tap opens a downloaded book at once and opens the download panel otherwise;
                // a long press reaches the panel for any book.
                int selected = visible_shelf_index((size_t)ctx->leaf * SHELF_ROWS + (id - CTL_ROW_FIRST));
                if (selected < 0) return APP_REDRAW_NONE;
                char path[WR_PATH_MAX];
                size_t count = 0;
                const wr_shelf_book_t* shelf = weread_shelf(&count);
                if (weread_cached_path(shelf[selected].book_id, path, sizeof(path))) {
                    open_in_reader(ctx, path);
                    return APP_REDRAW_NONE;
                }
                s_selected = selected;
                return APP_REDRAW_PAGE;
            }
            return APP_REDRAW_NONE;
    }
}

/* ---- 输入与生命周期 / Input and lifecycle ---- */

static void on_enter(app_ctx_t* ctx) {
    ctx->leaf = 0;
    s_pressed = -1;
    s_selected = -1;
    s_qr_ready = false;
    s_qr_url[0] = '\0';
    s_qr_seconds = -1;
    s_qr_poll_ms = ctx->now_ms;
    s_login_wanted = true;
    s_dl.state = WR_JOB_NONE;
    s_notice[0] = '\0';
    s_visible_dirty = true;
    weread_page_enter();
    // 登录状态在 weread_page_enter 里才从设备读出来，所以放在它之后再记日志。
    // The saved login is only loaded inside weread_page_enter, so log the state after it.
    ESP_LOGI(TAG, "enter logged_in=%d", weread_has_session() ? 1 : 0);
    s_view = weread_has_session() ? VIEW_SHELF : VIEW_LOGIN;
    // 没登录就直接开始扫码。/ Start the QR login right away when logged out.
    if (s_view == VIEW_LOGIN) weread_login_start();
}

static void weread_on_exit(app_ctx_t* ctx) {
    (void)ctx;
    weread_page_exit();
    ui_wifi_qr_clear();
    s_pressed = -1;
    s_selected = -1;
    s_qr_ready = false;
    free(s_visible);
    s_visible = NULL;
    s_visible_count = 0;
    s_visible_dirty = true;
}

static void on_media_lost(app_ctx_t* ctx) {
    weread_page_media_lost();
    s_pressed = -1;
    s_selected = -1;
    if (s_view == VIEW_DOWNLOAD) s_view = VIEW_SHELF;
    ctx->leaf = 0;
}

static app_redraw_t on_tick(app_ctx_t* ctx) {
    if (ctx->consumed) return APP_REDRAW_NONE;
    bool changed = weread_page_tick();
    // 书架或已下载表可能变了。/ The shelf or the downloaded table may have changed.
    if (changed) s_visible_dirty = true;

    // 下载进行中不空闲休眠：长书要下十几分钟。/ No idle sleep while a download runs: a long book takes many minutes.
    weread_download_info(&s_dl);
    if (s_dl.state == WR_JOB_RUNNING) app_lock_ignore_for(15000);

    // 登录在页面打开期间失效（例如过夜后会话作废且续不上）：自动回到扫码登录。
    // The login expired while the page was open (for example overnight, when renewal fails):
    // go back to the QR login by itself.
    if (s_view == VIEW_SHELF && !weread_has_session() && s_dl.state != WR_JOB_RUNNING) {
        s_view = VIEW_LOGIN;
        s_qr_ready = false;
        s_qr_url[0] = '\0';
        s_login_wanted = true;
        return APP_REDRAW_PAGE;
    }

    // 登录视图：二维码就绪或倒计时每 10 秒刷新一次。
    // Login view: refresh when the QR appears and every 10 seconds of countdown.
    if (s_view == VIEW_LOGIN) {
        char url[192];
        if (weread_login_qr(url, sizeof(url))) {
            if (!s_qr_ready || strcmp(url, s_qr_url) != 0) {
                copy_text(s_qr_url, sizeof(s_qr_url), url);
                s_qr_ready = ui_wifi_qr_prepare_text(s_qr_url);
                s_qr_seconds = weread_login_seconds_left();
                return APP_REDRAW_PAGE;
            }
            int left = weread_login_seconds_left();
            if (left / 10 != s_qr_seconds / 10) {
                s_qr_seconds = left;
                return APP_REDRAW_PAGE;
            }
        } else {
            if (s_qr_ready) {
                s_qr_ready = false;
                s_qr_url[0] = '\0';
                return APP_REDRAW_PAGE;
            }
            // 想登录却没有二维码（后台刚退出上一轮、二维码过期）：隔两秒再发起；
            // 没保存 WiFi 或网络出错时停下等用户处理。
            // Wanting to log in without a QR (the worker is leaving the last round, or the QR expired):
            // start again every two seconds; stop for missing Wi-Fi or network errors and wait for the user.
            if (s_login_wanted && !weread_has_session() && ctx->now_ms - s_qr_poll_ms >= 2000 &&
                (weread_state() == WR_STATE_LOGIN || weread_state() == WR_STATE_EXPIRED ||
                 weread_state() == WR_STATE_OFF)) {
                s_qr_poll_ms = ctx->now_ms;
                weread_login_start();
            }
        }
        if (weread_has_session()) {
            s_view = VIEW_SHELF;
            s_qr_ready = false;
            ui_wifi_qr_clear();
            ctx->leaf = 0;
            return APP_REDRAW_PAGE;
        }
    }

    // 下载视图：进行中每 1.5 秒局部刷新进度，结束时整页重画。
    // Download view: partial progress refresh every 1.5 seconds while running, a full redraw when it ends.
    if (s_view == VIEW_DOWNLOAD) {
        wr_job_state_t before = s_dl.state;
        if (weread_download_info(&s_dl)) {
            if (s_dl.state == WR_JOB_RUNNING) {
                if (!changed || ctx->now_ms - s_dl_draw_ms < DL_REDRAW_MS) return APP_REDRAW_NONE;
                s_dl_draw_ms = ctx->now_ms;
                render(ctx, ctx->fb);
                s_area = (EpdRect){UI_MARGIN, UI_CONTENT_TOP, ui_content_width(), 520};
                return APP_REDRAW_AREA;
            }
            if (before != s_dl.state) return APP_REDRAW_PAGE;
        }
    }
    return changed ? APP_REDRAW_PAGE : APP_REDRAW_NONE;
}

static app_redraw_t on_gesture(app_ctx_t* ctx, const ui_gesture_event_t* ev) {
    int old = s_pressed;
    int origin = hit_control(ctx, ev->x0, ev->y0);
    s_pressed = ev->type == UI_GESTURE_PRESS ? origin : -1;
    if (ev->type == UI_GESTURE_TAP && origin >= 0 && origin == hit_control(ctx, ev->x, ev->y)) {
        s_pressed = -1;
        return action(ctx, origin);
    }
    // 长按一本书：打开它的操作框（取消 / 打开阅读 / 重新下载），与原厂书架的长按一致。
    // A long press on a book opens its panel (cancel / open / download again), like the stock shelf.
    if (ev->type == UI_GESTURE_LONG_PRESS && !s_notice[0] && s_selected < 0 && s_view == VIEW_SHELF &&
        origin >= CTL_ROW_FIRST && origin < CTL_ROW_FIRST + SHELF_ROWS) {
        s_selected = visible_shelf_index((size_t)ctx->leaf * SHELF_ROWS + (origin - CTL_ROW_FIRST));
        if (s_selected < 0) return APP_REDRAW_NONE;
        return APP_REDRAW_PAGE;
    }
    // 书架上下滑动翻页。/ Swipe up or down to page the shelf.
    if (!s_notice[0] && s_selected < 0 && s_view == VIEW_SHELF &&
        (ev->type == UI_GESTURE_SWIPE_U || ev->type == UI_GESTURE_SWIPE_D)) {
        int next = ctx->leaf + (ev->type == UI_GESTURE_SWIPE_U ? 1 : -1);
        if (next >= 0 && next < shelf_leaves()) {
            ctx->leaf = next;
            return APP_REDRAW_PAGE;
        }
    }
    if (s_pressed == old) return APP_REDRAW_NONE;
    render(ctx, ctx->fb);
    s_area = origin >= 0 ? control_rect(ctx, origin)
            : old >= 0 ? control_rect(ctx, old) : ui_content_refresh_area();
    return APP_REDRAW_AREA;
}

static EpdRect area_hint(app_ctx_t* ctx) {
    (void)ctx;
    return s_area;
}

const app_desc_t app_weread = {
    .title = "微信读书 WeRead",
    .detail = "扫码登录，书架下载阅读，同步进度与时长",
    .enter_full = true,
    // 停留期间保持联网，不能被空闲锁屏掐断。/ Networking stays up here, so idle lock must not cut it off.
    .blocks_idle_sleep = true,
    .on_enter = on_enter,
    .on_exit = weread_on_exit,
    .on_media_lost = on_media_lost,
    .render = render,
    .on_tick = on_tick,
    .on_gesture = on_gesture,
    .area_hint = area_hint,
};
