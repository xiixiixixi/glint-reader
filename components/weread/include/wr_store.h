/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 卡上缓存：把章节写成原厂阅读器可读的 TXT，并生成“TXT 字节偏移 ↔ 微信读书章节与位置”的索引；
 * 另有待上传进度/时长的持久化。只用标准文件接口，主机与设备共用。
 *
 * On-card cache: chapters are written as a TXT the stock reader accepts, plus
 * an index mapping TXT byte offsets to WeRead chapters and positions. It also
 * persists pending progress/time reports. Standard file I/O only, shared by
 * host and device.
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "weread_client.h"

#ifdef __cplusplus
extern "C" {
#endif

#define WR_PATH_MAX 288
#define WR_INDEX_MAX_CHAPTERS 20000
#define WR_SUMMARY_MAX 96

typedef struct {
    uint64_t txt_offset; ///< 本章标题行在 TXT 中的字节偏移。/ Byte offset of the heading line in the TXT.
    uint64_t chapter_uid;
    uint32_t chapter_idx; ///< 微信读书的章节序号，上报时的 ci。/ WeRead chapter index, sent as ci.
    uint32_t words; ///< 章字数。/ Chapter word count.
    uint32_t native_len; ///< 章正文的 UTF-16 码元数，上报时的 co 上限。
                        ///< UTF-16 code units of the chapter body; the ceiling for co in reports.
} wr_index_entry_t;

typedef struct {
    wr_book_info_t info;
    char txt_path[WR_PATH_MAX]; ///< 书的 TXT 完整路径。/ Full path of the book TXT.
    uint32_t txt_size;
    uint32_t word_total; ///< 目录字数合计，0 表示未知。/ Summed TOC words; 0 when unknown.
    wr_index_entry_t* entries; ///< malloc 分配。/ malloc'ed.
    uint32_t count;
} wr_index_t;

/// 由 TXT 路径算出索引文件路径。/ Derive the index path from the TXT path.
void wr_index_path(const char* index_dir, const char* txt_path, char* out, size_t cap);
/// 只读索引头部：书信息和 TXT 的路径、长度。不载入章节表。
/// Read metadata, TXT path and size from the header without loading the chapter table.
bool wr_index_peek(const char* index_path, wr_book_info_t* info, char* txt_path, size_t cap, uint32_t* txt_size);
/// 只读索引头部，确认它关联指定的 TXT。/ Check the header for a matching TXT.
bool wr_index_matches_book(const char* index_path, const char* txt_path, uint32_t txt_size);
/// 清除指定路径对应的索引。/ Remove the index if it belongs to this book path.
bool wr_index_remove_book(const char* index_path, const char* txt_path);
/// 读取索引；文件不存在或损坏时清空 idx 并返回 false。
/// Load an index; a missing or damaged file clears idx and returns false.
bool wr_index_load(const char* index_path, wr_index_t* idx);
/// 关联通过才载入章节表。/ Load chapters only for a matching book.
bool wr_index_load_for_book(const char* index_path, const char* txt_path, uint32_t txt_size, wr_index_t* idx);
/// 原子写入索引（临时文件后改名）。/ Write the index atomically (temp file, then rename).
bool wr_index_save(const char* index_path, const wr_index_t* idx);
void wr_index_free(wr_index_t* idx);

typedef struct {
    uint32_t chapter_idx;
    uint64_t chapter_uid;
    uint32_t chapter_offset; ///< 章内位置，原文 UTF-16 码元。/ Position in the chapter in source UTF-16 units.
    uint32_t progress; ///< 全书百分比 0..100。/ Whole-book percentage, 0..100.
    char summary[WR_SUMMARY_MAX]; ///< 当前位置起最多 20 个码点。/ Up to 20 code points from the position.
} wr_position_t;

/// TXT 字节偏移 → 上报用的位置。txt 用于读取摘要文本。
/// TXT byte offset to a report position. txt supplies the summary text.
bool wr_index_position(const wr_index_t* idx, uint64_t file_offset, FILE* txt, wr_position_t* out);
/// 微信读书位置 → TXT 字节偏移，用于从云端进度或上次位置开始。
/// WeRead position to TXT byte offset, for resuming from cloud progress or a saved position.
uint64_t wr_index_offset_for(const wr_index_t* idx, uint64_t chapter_uid, uint32_t chapter_offset);
/// 按卡内正文精确换算，保留 Unicode 字符边界。/ Resolve a cloud anchor against the actual UTF-8 body.
bool wr_index_text_offset(const wr_index_t* idx, uint64_t uid, uint32_t units, uint64_t* out);

/* ---- 下载写入 / Download writer ---- */

typedef struct {
    FILE* txt;
    char part_path[WR_PATH_MAX + 16];
    char final_path[WR_PATH_MAX];
    char index_path[WR_PATH_MAX];
    wr_index_t index;
    size_t capacity;
    uint64_t offset;
} wr_book_writer_t;

/// 开始下载：在 books_dir 建临时文件，索引写入 index_dir。同名但不是同一本书时在文件名后加 bookId。
/// Start a download: a temporary file under books_dir, the index under index_dir.
/// A same-named file for another book gets the bookId appended to the name.
wr_err_t wr_book_writer_begin(wr_book_writer_t* writer, const char* books_dir, const char* index_dir, const wr_book_info_t* info);
/// 追加一章：标题行 + 正文。正文为空时写占位行。
/// Append one chapter: a heading line plus its body. An empty body gets a placeholder line.
wr_err_t wr_book_writer_chapter(wr_book_writer_t* writer, const wr_toc_entry_t* entry, const char* text, size_t text_len);
/// 完成：临时文件改为正式文件名并写索引。complete 为 false 时丢弃下载。
/// Finish: rename the temporary file and write the index. complete=false discards the download.
wr_err_t wr_book_writer_finish(wr_book_writer_t* writer, bool complete);
/// 放弃并清理临时文件；可重复调用。/ Abandon the download and remove the temporary file; repeatable.
void wr_book_writer_abort(wr_book_writer_t* writer);

/* ---- 待上传记录 / Pending reports ---- */

typedef struct {
    uint64_t uid;
    uint32_t offset;
    uint32_t updated;
} wr_remote_key_t;
wr_remote_key_t wr_remote_key(const wr_cloud_progress_t* cloud);
bool wr_remote_key_matches(wr_remote_key_t key, wr_remote_key_t other);

#define WR_PENDING_SLOTS 12

typedef struct {
    char book_id[WR_BOOK_ID_MAX];
    char book_title[96]; ///< 界面显示用。/ For the UI.
    char psvts[WR_PSVTS_MAX]; ///< 上报时用的章节票据，取自下载时的阅读页。/ Chapter ticket for reports, from the reader page at download.
    uint64_t chapter_uid;
    uint32_t chapter_idx;
    uint32_t chapter_offset;
    uint32_t progress;
    char summary[WR_SUMMARY_MAX];
    uint32_t seconds; ///< 尚未领取上传的阅读秒数。/ Reading seconds not yet claimed for upload.
    uint32_t inflight; ///< 已领取、正在上传的秒数。/ Seconds claimed for upload.
    uint32_t updated_s; ///< 最近一次更新的 Unix 秒。/ Unix seconds of the last update.
    wr_remote_key_t rejected_remote;
    bool in_use;
    bool position_dirty; ///< 位置已变但尚未上报。/ The position changed and is not reported yet.
} wr_pending_t;

/// 遇到较新或时间先后不明的云端进度时保留其位置。/ Preserve the remote position if it is newer or its order is uncertain.
bool wr_progress_protect_remote(const wr_pending_t* local, const wr_cloud_progress_t* cloud);

typedef struct {
    wr_pending_t slots[WR_PENDING_SLOTS]; ///< 常见队列无需堆分配。/ Small queues need no heap.
    wr_pending_t* extra;
    int extra_count;
    char path[WR_PATH_MAX];
    uint64_t confirmed_seconds;
    uint64_t unconfirmed_seconds;
    bool dirty; ///< 内存中有尚未落盘的改动。/ In-memory changes not saved yet.
} wr_pending_store_t;

/// 载入待上传表；文件不存在时为空表。/ Load pending reports; a missing file gives an empty table.
/// 用首次升级时已登录的账号认领旧表，其它账号各用独立队列。/ Isolate queues and bind a legacy file to the account present at upgrade.
bool wr_pending_account_path(const char* dir, const char* initial_tag, const char* active_tag, char path[WR_PATH_MAX]);
wr_err_t wr_pending_load(wr_pending_store_t* store, const char* path);
/// 丢弃队列或再次载入之前释放扩展记录。/ Release extra entries before discarding or reloading a queue.
void wr_pending_free(wr_pending_store_t* store);
int wr_pending_capacity(const wr_pending_store_t* store);
/// 落盘（临时文件后改名）。/ Save (temp file, then rename).
wr_err_t wr_pending_save(wr_pending_store_t* store);
/// 记一次阅读：按 bookId 找槽位，累加秒数，必要时更新位置，然后落盘。
/// Record reading: find the slot by bookId, add seconds, update the position when needed, then save.
wr_err_t wr_pending_update(
    wr_pending_store_t* store, const wr_position_t* position, const char* book_id, const char* book_title,
    const char* psvts, uint32_t add_seconds, bool position_changed, uint32_t now_s
);
wr_err_t wr_pending_update_choice(
    wr_pending_store_t* store, const wr_position_t* position, const char* book_id, const char* book_title,
    const char* psvts, uint32_t seconds, bool moved, uint32_t updated, wr_remote_key_t rejected
);
/// 把 seconds 转入 inflight（领取为“正在上传”），然后落盘；上传结果未知时不再重传。
/// Move seconds into inflight (claimed for upload) and save; an unknown outcome is never re-sent.
wr_err_t wr_pending_claim(wr_pending_store_t* store);
wr_err_t wr_pending_claim_chunk(wr_pending_store_t* store, int slot, const char* book_id, uint32_t seconds);
/// 在内存中按领取快照结算；seconds_consumed 包含已确认和不可安全重发的秒数。
/// Settle in memory against the claim; seconds_consumed includes confirmed seconds and unsafe replays.
wr_err_t wr_pending_settle(wr_pending_store_t* store, int index, const wr_pending_t* claimed,
                           uint32_t seconds_consumed, bool position_reported);
/// 在内存中累计回执，和结算后的待上传表一起保存。/ Accumulate receipts in memory, then save with the queue.
void wr_pending_record_receipts(wr_pending_store_t* store, uint64_t confirmed, uint64_t unconfirmed);
/// 第 index 槽位有效则返回它。/ Return slot index when in use.
const wr_pending_t* wr_pending_at(const wr_pending_store_t* store, int index);

#ifdef __cplusplus
}
#endif
