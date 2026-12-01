/* 中文：主循环验证中的微信读书替身。/ English: WeRead stub for app-loop tests. */
#pragma once

#include <stdbool.h>
#include <stdint.h>

#define WR_UPLOAD_WAIT_MS 8000

bool weread_net_is_up(void);
void weread_sync_pump(void);
void weread_wait_upload(uint32_t ms);
bool weread_prepare_standby(void);
void weread_resume_standby(void);
