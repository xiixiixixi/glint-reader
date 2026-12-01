/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include "update_manifest.h"

typedef enum {
    UPDATE_IDLE, UPDATE_CHECKING, UPDATE_CURRENT, UPDATE_AVAILABLE, UPDATE_DOWNLOADING,
    UPDATE_STAGED, UPDATE_NO_WIFI, UPDATE_NETWORK_ERROR, UPDATE_VERIFY_ERROR,
    UPDATE_FLASH_ERROR, UPDATE_UNSUPPORTED, UPDATE_BUSY, UPDATE_CANCELLED, UPDATE_RESTART_BUSY
} system_update_state_t;

typedef struct {
    system_update_state_t state;
    unsigned percent;
    char available[UPDATE_VERSION_CAP];
} system_update_status_t;

const char* system_update_version(void);
void system_update_auto_check(void);
bool system_update_available(char version[UPDATE_VERSION_CAP]);
system_update_status_t system_update_status(void);
void system_update_check(void);
void system_update_download(void);
void system_update_cancel(void);
void system_update_restart(void);
void system_update_boot_ok(void);
void system_update_boot_failed(void);
