#pragma once
#include "transfer_ui_test_env.h"

#define WR_BOOKS_DIR "/sdcard/books"
#define WR_CARD_DIR "/sdcard/weread"
#define WR_PATH_MAX 288

static unsigned test_index_removals;
static bool test_index_failure;

static inline void wr_index_path(const char* dir, const char* path, char* out, size_t cap) {
    (void)path;
    snprintf(out, cap, "%s/1234.idx", dir);
}

static inline bool wr_index_remove_book(const char* index_path, const char* path) {
    (void)index_path;
    (void)path;
    test_index_removals++;
    return !test_index_failure;
}

static bool test_radio_busy;
static bool test_radio_claimed;
static int test_releases;
static inline bool weread_transfer_radio_acquire(void) {
    test_radio_claimed = true;
    return !test_radio_busy;
}
static inline void weread_transfer_radio_release(void) {
    if (test_radio_claimed) test_releases++;
    test_radio_claimed = false;
}
