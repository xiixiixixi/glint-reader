/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 在界面线程分块落盘，完整重读并校验后才替换字体。/ Stage on the UI thread, reread and verify before replacing the font.
 */
#include "font_download.h"
#include "font_download_net.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_vfs_fat.h"
#include "psa/crypto.h"
#include "read_pico_sd.h"
#include "ttf_font.h"

#define PART FONT_DOWNLOAD_DIR "/glint-font.part"
#define BACKUP FONT_DOWNLOAD_DIR "/glint-font.prev"
#define LICENSE_FILE FONT_DOWNLOAD_DIR "/ChillDuanSans-OFL.txt"
#define LICENSE_TEMP FONT_DOWNLOAD_DIR "/glint-ofl.tmp"
#define BLOCK (32 * 1024)
#define CHECKPOINT_BYTES (512u * 1024u)
#define MAX_STALLED_REQUESTS 3u
#define MAX_AUTO_RETRIES 128u

extern const uint8_t ofl_start[] asm("_binary_OFL_txt_start");
extern const uint8_t ofl_end[] asm("_binary_OFL_txt_end");
static const uint8_t expected_sha256[32] = {
    0x96,0x62,0x86,0xfc,0x44,0x90,0x7d,0x41,0x23,0x52,0x8e,0x1e,0xfb,0x98,0xc0,0x8e,
    0x51,0xff,0xf0,0x13,0xcd,0x08,0x31,0x40,0xfd,0xad,0x1b,0xf6,0xb5,0x93,0x55,0x5c
};

static font_download_status_t s_status;
static uint32_t s_generation;
static bool s_cached;
static uint32_t s_cached_generation;
static time_t s_cached_mtime;
static FILE* s_file;
static font_stream_t* s_stream;
static uint8_t* s_block;
static unsigned s_offset;
static unsigned s_request_offset;
static bool s_checking_part;
static int64_t s_retry_at_us;
static unsigned s_retries;
static unsigned s_stalls;
static psa_hash_operation_t s_hash = PSA_HASH_OPERATION_INIT;

static void finish(font_download_state_t state) {
    s_retry_at_us = 0;
    if (s_stream) {
        font_stream_close(s_stream);
        s_stream = NULL;
    }
    if (s_file) {
        if (fclose(s_file) != 0 && state != FONT_DL_NO_CARD) state = FONT_DL_STORAGE_ERROR;
        s_file = NULL;
    }
    if (s_status.state == FONT_DL_CHECKING) psa_hash_abort(&s_hash);
    free(s_block);
    s_block = NULL;
    s_status = (font_download_status_t){.state = state, .percent = state == FONT_DL_INSTALLED ? 100 : 0};
}

static bool ready_card(uint32_t* generation) {
    read_pico_sd_info_t info = {0};
    if (read_pico_sd_get_info(&info) != ESP_OK || !info.mounted) return false;
    *generation = info.mount_generation;
    return true;
}

static bool prepare_block(void) {
    if (!s_block) s_block = heap_caps_malloc(BLOCK, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    return s_block != NULL;
}

static void begin_check(bool staged) {
    s_checking_part = staged;
    s_offset = 0;
    s_status = (font_download_status_t){.state = FONT_DL_CHECKING};
    s_file = fopen(staged ? PART : FONT_DOWNLOAD_PATH, "rb");
    if (!s_file) finish(FONT_DL_STORAGE_ERROR);
    else if (!prepare_block() || psa_crypto_init() != PSA_SUCCESS ||
             psa_hash_setup(&s_hash, PSA_ALG_SHA_256) != PSA_SUCCESS) finish(FONT_DL_BUSY);
}

void font_download_enter(void) {
    finish(FONT_DL_IDLE);
    if (!ready_card(&s_generation)) {
        s_status.state = FONT_DL_NO_CARD;
        return;
    }
    struct stat st;
    if (stat(FONT_DOWNLOAD_PATH, &st) != 0 && errno == ENOENT && access(BACKUP, F_OK) == 0) {
        if (rename(BACKUP, FONT_DOWNLOAD_PATH) != 0) {
            s_status.state = FONT_DL_STORAGE_ERROR;
            return;
        }
    }
    if (stat(FONT_DOWNLOAD_PATH, &st) != 0) {
        if (errno != ENOENT) s_status.state = FONT_DL_STORAGE_ERROR;
        s_cached = false;
        return;
    }
    if (st.st_size != FONT_DOWNLOAD_BYTES || !S_ISREG(st.st_mode)) {
        s_cached = false;
        s_status.state = FONT_DL_VERIFY_ERROR;
        return;
    }
    if (s_cached && s_cached_generation == s_generation && s_cached_mtime == st.st_mtime) {
        s_status = (font_download_status_t){FONT_DL_INSTALLED, 100};
        return;
    }
    begin_check(false);
}

static void begin_download(void) {
    if (!ready_card(&s_generation)) {
        finish(FONT_DL_NO_CARD);
        return;
    }
    if (mkdir(FONT_DOWNLOAD_DIR, 0775) != 0 && errno != EEXIST) {
        finish(FONT_DL_STORAGE_ERROR);
        return;
    }
    struct stat st;
    s_offset = 0;
    if (stat(PART, &st) == 0) {
        if (st.st_size < 0 || st.st_size > FONT_DOWNLOAD_BYTES || !S_ISREG(st.st_mode)) {
            if (unlink(PART) != 0) { finish(FONT_DL_STORAGE_ERROR); return; }
        } else s_offset = (unsigned)st.st_size;
    } else if (errno != ENOENT) { finish(FONT_DL_STORAGE_ERROR); return; }
    if (s_offset == FONT_DOWNLOAD_BYTES) { begin_check(true); return; }
    uint64_t total = 0, available = 0;
    if (esp_vfs_fat_info("/sdcard", &total, &available) != ESP_OK) { finish(FONT_DL_STORAGE_ERROR); return; }
    if (available < FONT_DOWNLOAD_BYTES - s_offset + 64u * 1024u) { finish(FONT_DL_NO_SPACE); return; }
    if (!prepare_block()) { finish(FONT_DL_BUSY); return; }
    s_request_offset = s_offset;
    s_stream = font_stream_start(s_offset);
    if (!s_stream) { finish(FONT_DL_BUSY); return; }
    s_status = (font_download_status_t){FONT_DL_CONNECTING, s_offset * 100u / FONT_DOWNLOAD_BYTES};
}

void font_download_start(void) {
    if (s_stream || s_file || s_retry_at_us || s_status.state == FONT_DL_INSTALLED) return;
    s_retries = 0;
    s_stalls = 0;
    begin_download();
}

static bool install_license(void) {
    struct stat st;
    const size_t size = (size_t)(ofl_end - ofl_start);
    if (stat(LICENSE_FILE, &st) == 0 && size <= BLOCK && st.st_size == (off_t)size) {
        FILE* old = fopen(LICENSE_FILE, "rb");
        if (old) {
            bool same = fread(s_block, 1, size, old) == size && memcmp(s_block, ofl_start, size) == 0;
            fclose(old);
            if (same) return true;
        }
    }
    FILE* f = fopen(LICENSE_TEMP, "wb");
    if (!f) return false;
    bool ok = fwrite(ofl_start, 1, size, f) == size;
    if (fclose(f) != 0 || !ok) return false;
    if (unlink(LICENSE_FILE) != 0 && errno != ENOENT) return false;
    return rename(LICENSE_TEMP, LICENSE_FILE) == 0;
}

static bool publish_staged(void) {
    if (!install_license()) return false;
    bool had_font = access(FONT_DOWNLOAD_PATH, F_OK) == 0;
    bool active = had_font && strcmp(ttf_font_path(), FONT_DOWNLOAD_PATH) == 0;
    if (active && ttf_font_open_builtin() != ESP_OK) return false;
    bool ok = true;
    if (had_font) {
        ok = (unlink(BACKUP) == 0 || errno == ENOENT) && rename(FONT_DOWNLOAD_PATH, BACKUP) == 0;
    }
    if (ok) {
        ok = rename(PART, FONT_DOWNLOAD_PATH) == 0;
        if (!ok && had_font) (void)rename(BACKUP, FONT_DOWNLOAD_PATH);
    }
    if (ok && had_font) (void)unlink(BACKUP);
    if (active) (void)ttf_font_open(FONT_DOWNLOAD_PATH);
    return ok;
}

static void check_tick(void) {
    size_t got = fread(s_block, 1, BLOCK, s_file);
    if (ferror(s_file)) { finish(FONT_DL_STORAGE_ERROR); return; }
    if (got > FONT_DOWNLOAD_BYTES - s_offset || (!got && s_offset != FONT_DOWNLOAD_BYTES)) {
        finish(FONT_DL_VERIFY_ERROR);
        if (s_checking_part) (void)unlink(PART);
        return;
    }
    if (psa_hash_update(&s_hash, s_block, got) != PSA_SUCCESS) { finish(FONT_DL_BUSY); return; }
    s_offset += got;
    s_status.percent = s_offset * 100u / FONT_DOWNLOAD_BYTES;
    if (!feof(s_file)) return;
    uint8_t digest[32];
    size_t n = 0;
    if (psa_hash_finish(&s_hash, digest, sizeof(digest), &n) != PSA_SUCCESS) { finish(FONT_DL_BUSY); return; }
    bool matches = n == sizeof(digest) && memcmp(digest, expected_sha256, n) == 0;
    if (!matches) {
        finish(FONT_DL_VERIFY_ERROR);
        if (s_checking_part) (void)unlink(PART);
        return;
    }
    int closed = fclose(s_file);
    s_file = NULL;
    if (closed != 0 || (s_checking_part && !publish_staged())) { finish(FONT_DL_STORAGE_ERROR); return; }
    struct stat st;
    s_cached = stat(FONT_DOWNLOAD_PATH, &st) == 0;
    if (s_cached) {
        s_cached_generation = s_generation;
        s_cached_mtime = st.st_mtime;
    }
    if (!s_checking_part) (void)unlink(BACKUP);
    ESP_LOGI("font_download", "verified full font, %u bytes", s_offset);
    finish(FONT_DL_INSTALLED);
}

static void download_tick(void) {
    size_t got = font_stream_read(s_stream, s_block, BLOCK);
    if (got) {
        if (!s_file) {
            s_file = fopen(PART, s_request_offset ? "r+b" : "wb");
            if (!s_file || (s_request_offset && (fseek(s_file, 0, SEEK_END) != 0 ||
                                                 ftell(s_file) != (long)s_request_offset))) {
                finish(FONT_DL_STORAGE_ERROR);
                return;
            }
        }
        if (got > FONT_DOWNLOAD_BYTES - s_offset) { finish(FONT_DL_VERIFY_ERROR); return; }
        if (fwrite(s_block, 1, got, s_file) != got) { finish(FONT_DL_STORAGE_ERROR); return; }
        const unsigned previous_offset = s_offset;
        s_offset += got;
        // 定期提交 FAT 文件长度，意外断电后仍能接着下载。/ Commit the FAT file size during long downloads.
        if (previous_offset / CHECKPOINT_BYTES != s_offset / CHECKPOINT_BYTES &&
            (fflush(s_file) != 0 || fsync(fileno(s_file)) != 0)) {
            finish(FONT_DL_STORAGE_ERROR);
            return;
        }
        s_status.percent = s_offset * 100u / FONT_DOWNLOAD_BYTES;
    }
    font_download_state_t state = font_stream_state(s_stream);
    if (state == FONT_DL_CONNECTING || state == FONT_DL_DOWNLOADING) {
        s_status.state = state;
        return;
    }
    if (state != FONT_DL_INSTALLED || !s_file || s_offset != FONT_DOWNLOAD_BYTES) {
        finish(state == FONT_DL_INSTALLED ? FONT_DL_NETWORK_ERROR : state);
        if (s_status.state != FONT_DL_NETWORK_ERROR) return;
        // 队列已排空、卡文件已关闭，下一轮按实际文件长度续传。
        // The queue is drained and the card file closed. Resume from its on-disk length.
        s_stalls = s_offset == s_request_offset ? s_stalls + 1 : 0;
        if (s_stalls >= MAX_STALLED_REQUESTS || s_retries >= MAX_AUTO_RETRIES) return;
        ++s_retries;
        s_retry_at_us = esp_timer_get_time() + (500000LL << s_stalls);
        s_status = (font_download_status_t){FONT_DL_CONNECTING, s_offset * 100u / FONT_DOWNLOAD_BYTES};
        ESP_LOGI("font_download", "resume %u, saved %u bytes", s_retries, s_offset);
        return;
    }
    font_stream_close(s_stream);
    s_stream = NULL;
    int closed = fclose(s_file);
    s_file = NULL;
    if (closed != 0) { finish(FONT_DL_STORAGE_ERROR); return; }
    begin_check(true);
}

void font_download_tick(void) {
    if (!s_stream && !s_retry_at_us && s_status.state != FONT_DL_CHECKING) return;
    uint32_t generation;
    if (!ready_card(&generation) || s_generation != generation) { font_download_media_lost(); return; }
    if (s_retry_at_us) {
        if (esp_timer_get_time() < s_retry_at_us) return;
        s_retry_at_us = 0;
        begin_download();
    } else if (s_stream) download_tick();
    else check_tick();
}

void font_download_leave(void) {
    finish(FONT_DL_IDLE);
}

void font_download_media_lost(void) {
    s_cached = false;
    finish(FONT_DL_NO_CARD);
}

font_download_status_t font_download_status(void) {
    return s_status;
}
