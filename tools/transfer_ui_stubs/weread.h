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
