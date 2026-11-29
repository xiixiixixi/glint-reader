/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 字体页下载任务，仅由界面线程驱动。/ Font installation, driven only by the UI thread.
 */
#pragma once

#ifndef FONT_DOWNLOAD_DIR
#define FONT_DOWNLOAD_DIR "/sdcard/fonts"
#endif
#define FONT_DOWNLOAD_PATH FONT_DOWNLOAD_DIR "/ChillDuanSansVF.ttf"
#define FONT_DOWNLOAD_BYTES 16320196u

typedef enum {
    FONT_DL_IDLE, FONT_DL_CONNECTING, FONT_DL_DOWNLOADING, FONT_DL_CHECKING,
    FONT_DL_INSTALLED, FONT_DL_NO_CARD, FONT_DL_NO_SPACE, FONT_DL_NO_WIFI,
    FONT_DL_NETWORK_ERROR, FONT_DL_STORAGE_ERROR, FONT_DL_VERIFY_ERROR, FONT_DL_BUSY
} font_download_state_t;

typedef struct {
    font_download_state_t state;
    unsigned percent;
} font_download_status_t;

/// 检查当前卡上的字体，首轮校验分摊到 tick。/ Inspect the current card; tick verifies an existing font incrementally.
void font_download_enter(void);
/// 下载或续传到临时文件。/ Download or resume into a staging file.
void font_download_start(void);
/// 每轮落盘或校验一小块。/ Write or verify a bounded block on each tick.
void font_download_tick(void);
/// 关闭文件并停止接收，保留可续传的部分。/ Close files and cancel reception, keeping the resumable prefix.
void font_download_leave(void);
/// 卡失效时释放文件并使缓存过期。/ Release files and invalidate the cache after media loss.
void font_download_media_lost(void);
/// 界面线程的最新快照。/ Latest UI-thread snapshot.
font_download_status_t font_download_status(void);
