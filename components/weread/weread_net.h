/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 设备侧平台层：Wi-Fi STA 连接、对时、HTTPS 传输与会话持久化。
 * 只在微信读书后台任务里调用，不访问 TF 卡；Wi-Fi 凭据沿用「传书」页保存的那一份。
 *
 * Device platform layer: Wi-Fi STA connection, time sync, HTTPS transport and
 * session persistence. Called only from the WeRead worker task and never
 * touches the TF card; it reuses the credentials saved on the Transfer page.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

#include "weread_client.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 连接「传书」页保存的 Wi-Fi 并对时；已在线直接返回。
/// 未配置 Wi-Fi 返回 ESP_ERR_NOT_FOUND，传书服务占用网络返回 ESP_ERR_INVALID_STATE，
/// 连不上或对不了时返回 ESP_ERR_TIMEOUT。
/// Connect the Wi-Fi saved on the Transfer page and sync the clock; returns at once when online.
/// ESP_ERR_NOT_FOUND without saved Wi-Fi, ESP_ERR_INVALID_STATE while the transfer
/// service owns the network, ESP_ERR_TIMEOUT when connecting or syncing fails.
esp_err_t weread_net_up(void);
/// 断开并释放 Wi-Fi；可重复调用。/ Disconnect and release Wi-Fi; repeatable.
void weread_net_down(void);
/// 网络空闲：不断开，只切到省电；下一次 weread_net_up() 会关掉省电。
/// Network idle: stay associated and switch to power save; the next weread_net_up() turns it off.
/// 切到省电；已经在省电时什么都不做。返回这次是否真的切了。/ Switch to power save; nothing if already there. True when it switched now.
bool weread_net_idle(void);
/// 另一个站点握手前释放旧的 TLS 缓冲。/ Release cached TLS buffers before connecting to another host.
void weread_net_release_http(void);
bool weread_net_is_up(void);
/// 微信读书自己的连接已取得地址。/ The WeRead station has a live IP lease.
bool weread_net_has_ip(void);

/// 取消标志的地址：后台任务置 true 后，连接等待与传输在下一个检查点以 WR_ERR_CANCEL 退出。
/// Address of the cancel flag: once the worker sets it, connection waits and transports exit with WR_ERR_CANCEL at the next checkpoint.
volatile bool* weread_net_cancel_flag(void);
/// 平台钩子：传输、时钟、随机数与会话持久化。/ Platform hooks: transport, clock, randomness and session persistence.
const wr_platform_t* weread_net_platform(void);
/// 从 NVS 读出保存的会话。/ Load the saved session from NVS.
void weread_net_session_load(wr_session_t* out);
/// 清除保存的会话（退出登录）。/ Erase the saved session (logout).
void weread_net_session_clear(void);
#ifdef __cplusplus
}
#endif
