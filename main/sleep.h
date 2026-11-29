/*
 * SPDX-FileCopyrightText: 2026 mindreset
 * SPDX-License-Identifier: Apache-2.0
 *
 * 休眠并恢复，或手动关机。/ Standby and resume, or explicit shutdown.
 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cst836u.h"
#include "epd_highlevel.h"
#include "esp_err.h"
#include "sc7a20h.h"

#ifdef __cplusplus
extern "C" {
#endif

/// 登记常开 3V3 上的触摸与加速度计，睡前由本模块送进最低功耗态。
/// Register the always-on touch and accelerometer so sleep paths can park them.
void app_sleep_bind(cst836u_handle_t tp, sc7a20h_handle_t acc);
/// 成功唤醒返回 true；休眠或关机失败时返回 false。/ Return true after wake, false if standby or shutdown failed.
bool enter_lock_and_sleep(EpdiyHighlevelState* hl, int64_t* ignore_until_ms, bool power_off);
/// 停外设、落盘并关机，成功时不返回。/ Park peripherals, sync and turn off power. Does not return on success.
esp_err_t app_enter_host_power_off(void);

#ifdef __cplusplus
}
#endif
