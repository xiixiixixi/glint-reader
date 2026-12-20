// SPDX-License-Identifier: Apache-2.0
// 横屏游戏改名，中文按单字全拼输入，退格保持原文件名的 UTF-8 字符完整。
// Rename games in landscape. Compose one syllable at a time and backspace by UTF-8 code point.
#include "game_name.h"
#include "font/ttf_font.h"
#include "read_pico_search.h"
#include "ui_kit.h"
#include "ui_menu.h"
#include <stdio.h>
#include <string.h>

static const char preferred[] =
    "宝可梦红绿蓝黄皮卡丘金银水晶口袋妖怪精灵黑白火大地风天空星月光日版"
    "塞尔达传说织岛神剑勇者龙战士英雄冒险世界超级马里奥赛车魂斗罗方块"
    "俄斯猫小纸游戏新旧我的一二三四五六七八九十零上下左右"
    "王力迷城沙时之魔法球棋牌推箱子牧场物语百变奇幻爱心飞船机人经典";
static const char keys[] = "1234567890" "qwertyuiop" "asdfghjkl-" "zxcvbnm._+";
static const EpdRect back = {32, 22, 164, 86}, remove_key = {882, 22, 164, 86}, clear = {1000, 122, 184, 72};

static EpdRect key_rect(int n) {
    return (EpdRect){32 + n % 10 * 116, 284 + n / 10 * 74, 108, 66};
}
static EpdRect action_rect(int n) { return (EpdRect){32 + n * 232, 582, 224, 78}; }
static EpdRect candidate_rect(int n) { return (EpdRect){228 + n * 98, 206, 94, 69}; }
static const EpdRect cycle = {1020, 206, 164, 69};

void game_name_init(game_name_t *edit, const char *title, bool allow_delete) {
    *edit = (game_name_t){.allow_delete = allow_delete};
    snprintf(edit->value, sizeof(edit->value), "%s", title);
}

static void candidates(game_name_t *edit) {
    edit->count = read_pico_search_candidates(edit->pinyin, preferred, !ttf_font_is_builtin(),
                                              edit->page * 8, edit->candidates, 9);
}

static char letter(const game_name_t *edit, int i) {
    char c = keys[i];
    return edit->upper && c >= 'a' && c <= 'z' ? (char)(c - 'a' + 'A') : c;
}

void game_name_draw(const game_name_t *edit, uint8_t *fb) {
    ui_draw_button(fb, back, "取消", false);
    if (edit->allow_delete) ui_draw_button(fb, remove_key, "删除", false);
    const char *warning = *edit->pinyin ? edit->warning : NULL;
    ui_text_vc(fb, 542, 66, warning ? 28 : 42, warning ? warning : "修改游戏名称", EPD_DRAW_ALIGN_CENTER, false);
    const char *v = *edit->value ? edit->value : "输入新名称";
    int size = 40;
    while (size > 20 && ttf_text_width_px(size, v) > 930) size -= 2;
    while (*v && ttf_text_width_px(size, v) > 930) {
        do { v++; } while (((unsigned char)*v & 0xc0) == 0x80);
    }
    ui_text_vc(fb, 38, 156, size, v, EPD_DRAW_ALIGN_LEFT, false);
    ui_draw_button(fb, clear, "清空", false);
    ui_hairline(fb, 196, 32, 950, UI_GRAY_LIGHT);
    if (*edit->pinyin) {
        ui_text_vc(fb, 36, 240, 36, edit->pinyin, EPD_DRAW_ALIGN_LEFT, false);
        for (unsigned i = 0; i < edit->count && i < 8; i++)
            ui_text_vc(fb, candidate_rect(i).x+47, 240, 38, edit->candidates[i], EPD_DRAW_ALIGN_CENTER, false);
        if (edit->count > 8 || edit->page) ui_draw_button(fb, cycle, "换一组", false);
        if (!edit->count) ui_text_vc(fb, 600, 240, 28, "请补全拼音，或换个字", EPD_DRAW_ALIGN_CENTER, false);
    } else {
        const char *hint = edit->chinese ? "输入一个字的完整拼音，再点选汉字" : "改名不影响存档";
        ui_text_vc(fb, 608, 240, 29, edit->warning ? edit->warning : hint, EPD_DRAW_ALIGN_CENTER, false);
    }
    for (int i = 0; i < 40; i++) {
        char text[] = {letter(edit, i), 0};
        ui_draw_button(fb, key_rect(i), text, false);
    }
    const char *labels[] = {edit->chinese ? "英文" : "拼音", edit->upper ? "小写" : "大写", "空格", "退格", "保存"};
    for (int i = 0; i < 5; i++) ui_draw_button(fb, action_rect(i), labels[i], i == 4);
}

static void erase_last(char *text) {
    size_t n = strlen(text);
    if (n) {
        do { n--; } while (n && ((unsigned char)text[n] & 0xc0) == 0x80);
        text[n] = 0;
    }
}

static void append(game_name_t *edit, const char *s) {
    size_t n = strlen(edit->value);
    if (n + strlen(s) >= sizeof(edit->value)) { edit->warning = "名称太长，请先删掉几个字"; return; }
    strcpy(edit->value+n, s);
    edit->pinyin[0] = 0;
}

game_name_action_t game_name_tap(game_name_t *e, int x, int y, int key) {
    e->warning = NULL;
    if (key == UI_KEY_1 || ui_rect_hit(back, x, y)) return GAME_NAME_CANCEL;
    if (e->allow_delete && ui_rect_hit(remove_key, x, y)) return GAME_NAME_DELETE;
    if (ui_rect_hit(clear, x, y)) e->value[0] = e->pinyin[0] = 0;
    else if (key == UI_KEY_3 || ui_rect_hit(action_rect(4), x, y)) {
        if (*e->pinyin) e->warning = "请先选字，或用退格清除拼音";
        else {
            size_t n = strlen(e->value);
            if (!n || e->value[0] == ' ' || e->value[0] == '.' || e->value[n-1] == ' ' ||
                e->value[n-1] == '.' || strstr(e->value, "..")) e->warning = "名称不能为空，首尾不要留空格或句点";
            else return GAME_NAME_SAVE;
        }
    } else if (ui_rect_hit(action_rect(3), x, y)) {
        if (*e->pinyin) {
            erase_last(e->pinyin);
            e->page = 0;
            candidates(e);
        } else erase_last(e->value);
    } else if (ui_rect_hit(action_rect(0), x, y) || ui_rect_hit(action_rect(1), x, y)) {
        if (ui_rect_hit(action_rect(0), x, y)) { e->chinese = !e->chinese; e->upper = false; }
        else { e->upper = !e->upper; e->chinese = false; }
        e->pinyin[0] = 0;
    } else if (ui_rect_hit(action_rect(2), x, y)) {
        if (!*e->pinyin) append(e, " ");
        else if (e->count) append(e, e->candidates[0]);
    } else if (y >= 206 && y < 275 && *e->pinyin) {
        if (ui_rect_hit(cycle, x, y)) {
            e->page = e->count > 8 ? e->page + 1 : 0;
            candidates(e);
        } else {
            for (unsigned i = 0; i < e->count && i < 8; i++)
                if (ui_rect_hit(candidate_rect(i), x, y)) { append(e, e->candidates[i]); break; }
        }
    } else {
        for (int i = 0; i < 40; i++) {
            if (!ui_rect_hit(key_rect(i), x, y)) continue;
            char text[] = {letter(e, i), 0};
            if (e->chinese && text[0] >= 'a' && text[0] <= 'z') {
                if (strlen(e->pinyin) + 1 < sizeof(e->pinyin)) strcat(e->pinyin, text);
                e->page = 0;
                candidates(e);
            } else if (!*e->pinyin) append(e, text);
            break;
        }
    }
    return GAME_NAME_EDIT;
}
