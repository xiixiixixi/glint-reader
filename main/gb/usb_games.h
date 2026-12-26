// SPDX-License-Identifier: Apache-2.0
// 小纸的有线游戏、壁纸和字体通道，所有操作由主循环串行执行。
// The main loop serializes wired game, wallpaper and font imports with storage and sleep.
#pragma once
#include <stdbool.h>

/// 只占用串口的接收方向。/ Reserve only the receive side of the built-in serial port.
void usb_games_init(void);
/// 无数据即返回。收到操作时返回 true，主循环重置休眠计时。
/// Poll without blocking when idle. A recognized request resets the activity timer.
bool usb_games_poll(bool busy);
