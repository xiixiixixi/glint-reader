// SPDX-License-Identifier: Apache-2.0
// 掌机和小游戏共用的横屏名称键盘。/ Shared landscape game title keyboard.
#pragma once
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    char value[61], pinyin[7], candidates[9][4];
    unsigned page, count;
    bool chinese, upper, allow_delete;
    const char *warning;
} game_name_t;

typedef enum { GAME_NAME_EDIT, GAME_NAME_CANCEL, GAME_NAME_SAVE, GAME_NAME_DELETE } game_name_action_t;

/// 初值须为已检查过的名称。/ Seed with a validated title.
void game_name_init(game_name_t *edit, const char *title, bool allow_delete);
/// 由横屏页面绘制，调用者单独画首页键。/ The landscape page draws Home independently.
void game_name_draw(const game_name_t *edit, uint8_t *fb);
/// 只响应一次按下，保存和删除由上层执行。/ Handle a single press. The caller commits changes.
game_name_action_t game_name_tap(game_name_t *edit, int x, int y, int key);
