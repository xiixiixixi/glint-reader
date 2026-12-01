/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 卡上缓存的实现：TXT 下载写入、章节索引、位置换算、待上传记录。
 * On-card cache: TXT download writer, chapter index, position mapping and
 * pending reports.
 */

#include "wr_store.h"
#include "wr_mem.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wr_text.h"

/* ---- 小端序列化 / Little-endian encoding ---- */

static const char k_index_magic[8] = {'W', 'R', 'I', 'D', 'X', 1, 0, 0};
// 索引头的固定布局（小端）：魔数 8、book_id 48、title 192、author 128、txt_size 4、
// word_total 4、count 4、txt_format 1 加 3 字节保留、psvts 64、txt_path 288。
// Fixed little-endian index header: magic 8, book_id 48, title 192, author 128, txt_size 4,
// word_total 4, count 4, txt_format 1 plus 3 reserved, psvts 64, txt_path 288.
#define WR_INDEX_HEADER (392 + WR_PSVTS_MAX + WR_PATH_MAX)
static const char k_pending_magic[8] = {'W', 'R', 'P', 'N', 'D', 1, 0, 0};
static const char k_receipts_magic[4] = {'W', 'R', 'U', 1};

static void put_u32(uint8_t* p, uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static void put_u64(uint8_t* p, uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = (uint8_t)(v >> (8 * i));
}

static uint32_t get_u32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t get_u64(const uint8_t* p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}

static bool write_all(FILE* f, const void* data, size_t len) {
    return len == 0 || fwrite(data, 1, len, f) == len;
}

// 临时文件写完再改名，断电只会留下可丢弃的临时文件。
// Write a temporary file, then rename, so a power cut only leaves a disposable file.
static FILE* open_temp(char* temp_path, size_t cap, const char* final_path) {
    int n = snprintf(temp_path, cap, "%s.tmp", final_path);
    if (n <= 0 || (size_t)n >= cap) return NULL;
    remove(temp_path);
    return fopen(temp_path, "wb");
}

static bool commit_temp(const char* temp_path, const char* final_path) {
    remove(final_path);
    if (rename(temp_path, final_path) != 0) {
        remove(temp_path);
        return false;
    }
    return true;
}

/* ---- 索引 / Index ---- */

void wr_index_path(const char* index_dir, const char* txt_path, char* out, size_t cap) {
    // 与原厂进度表同样的 FNV-1a：同一个 TXT 路径永远对应同一个索引文件。
    // FNV-1a, like the stock progress table: one TXT path always maps to one index file.
    uint32_t hash = UINT32_C(2166136261);
    for (const unsigned char* p = (const unsigned char*)txt_path; *p; ++p) hash = (hash ^ *p) * UINT32_C(16777619);
    snprintf(out, cap, "%s/%08x.idx", index_dir, (unsigned)hash);
}

void wr_index_free(wr_index_t* idx) {
    free(idx->entries);
    memset(idx, 0, sizeof(*idx));
}

static bool read_index_header(FILE* f, uint8_t header[WR_INDEX_HEADER]) {
    return fread(header, 1, WR_INDEX_HEADER, f) == WR_INDEX_HEADER &&
        memcmp(header, k_index_magic, sizeof(k_index_magic)) == 0 &&
        memchr(header + WR_INDEX_HEADER - WR_PATH_MAX, 0, WR_PATH_MAX) != NULL;
}

static bool index_header_matches_book(const uint8_t* header, const char* txt_path, uint32_t txt_size) {
    const uint8_t* book_id = header + sizeof(k_index_magic);
    const uint8_t* fields = book_id + WR_BOOK_ID_MAX + WR_TITLE_MAX + WR_AUTHOR_MAX;
    const char* stored_path = (const char*)(fields + 16 + WR_PSVTS_MAX);
    size_t path_len = strlen(txt_path);
    uint32_t count = get_u32(fields + 8);
    return *book_id != 0 && memchr(book_id, 0, WR_BOOK_ID_MAX) != NULL &&
        count > 0 && count <= WR_INDEX_MAX_CHAPTERS && get_u32(fields) == txt_size &&
        path_len > 0 && path_len < WR_PATH_MAX &&
        stored_path[path_len] == '\0' && memcmp(stored_path, txt_path, path_len) == 0;
}

static bool load_index(const char* index_path, const char* txt_path, uint32_t txt_size, wr_index_t* idx) {
    memset(idx, 0, sizeof(*idx));
    FILE* f = fopen(index_path, "rb");
    if (!f) return false;
    uint8_t header[WR_INDEX_HEADER];
    bool ok = read_index_header(f, header) && (!txt_path || index_header_matches_book(header, txt_path, txt_size));
    if (ok) {
        const uint8_t* p = header + 8;
        wr_copy_text(idx->info.book_id, sizeof(idx->info.book_id), (const char*)p);
        p += WR_BOOK_ID_MAX;
        wr_copy_text(idx->info.title, sizeof(idx->info.title), (const char*)p);
        p += WR_TITLE_MAX;
        wr_copy_text(idx->info.author, sizeof(idx->info.author), (const char*)p);
        p += WR_AUTHOR_MAX;
        idx->txt_size = get_u32(p);
        idx->word_total = get_u32(p + 4);
        idx->count = get_u32(p + 8);
        idx->info.txt_format = p[12] != 0;
        wr_copy_text(idx->info.psvts, sizeof(idx->info.psvts), (const char*)p + 16);
        wr_copy_text(idx->txt_path, sizeof(idx->txt_path), (const char*)p + 16 + WR_PSVTS_MAX);
        if (idx->count > WR_INDEX_MAX_CHAPTERS) ok = false;
        if (ok && idx->count) {
            idx->entries = (wr_index_entry_t*)calloc(idx->count, sizeof(*idx->entries));
            if (!idx->entries) ok = false;
        }
    }
    for (uint32_t i = 0; ok && i < idx->count; ++i) {
        uint8_t record[28];
        if (fread(record, 1, sizeof(record), f) != sizeof(record)) {
            ok = false;
            break;
        }
        wr_index_entry_t* e = &idx->entries[i];
        e->txt_offset = get_u64(record);
        e->chapter_uid = get_u64(record + 8);
        e->chapter_idx = get_u32(record + 16);
        e->words = get_u32(record + 20);
        e->native_len = get_u32(record + 24);
        // 章节偏移必须单调不减，否则二分查找失效。
        // Chapter offsets must be non-decreasing, or binary search breaks.
        if (i && e->txt_offset < idx->entries[i - 1].txt_offset) ok = false;
    }
    fclose(f);
    if (!ok) wr_index_free(idx);
    return ok;
}

bool wr_index_load(const char* index_path, wr_index_t* idx) {
    return load_index(index_path, NULL, 0, idx);
}

bool wr_index_load_for_book(const char* index_path, const char* txt_path, uint32_t txt_size, wr_index_t* idx) {
    return load_index(index_path, txt_path, txt_size, idx);
}

static bool peek_index_header(const char* index_path, uint8_t header[WR_INDEX_HEADER]) {
    FILE* f = fopen(index_path, "rb");
    if (!f) return false;
    bool ok = read_index_header(f, header);
    fclose(f);
    return ok;
}

bool wr_index_matches_book(const char* index_path, const char* txt_path, uint32_t txt_size) {
    uint8_t header[WR_INDEX_HEADER];
    return peek_index_header(index_path, header) && index_header_matches_book(header, txt_path, txt_size);
}

bool wr_index_remove_book(const char* index_path, const char* txt_path) {
    FILE* f = fopen(index_path, "rb");
    if (!f) return errno == ENOENT;
    uint8_t header[WR_INDEX_HEADER];
    const bool valid = read_index_header(f, header);
    const bool failed = ferror(f) != 0;
    fclose(f);
    if (failed) return false;
    if (!valid) return true;
    // 校对原路径，不能删除散列碰撞的别本索引。/ Check the stored path before deleting a hash collision.
    const char* stored_path = (const char*)(header + WR_INDEX_HEADER - WR_PATH_MAX);
    if (strncmp(stored_path, txt_path, WR_PATH_MAX) != 0) return true;
    return remove(index_path) == 0 || errno == ENOENT;
}

bool wr_index_peek(const char* index_path, wr_book_info_t* info, char* txt_path, size_t cap, uint32_t* txt_size) {
    memset(info, 0, sizeof(*info));
    uint8_t header[WR_INDEX_HEADER];
    if (!peek_index_header(index_path, header)) return false;
    const uint8_t* p = header + 8;
    wr_copy_text(info->book_id, sizeof(info->book_id), (const char*)p);
    p += WR_BOOK_ID_MAX;
    wr_copy_text(info->title, sizeof(info->title), (const char*)p);
    p += WR_TITLE_MAX;
    wr_copy_text(info->author, sizeof(info->author), (const char*)p);
    p += WR_AUTHOR_MAX;
    if (txt_size) *txt_size = get_u32(p);
    info->total_words = get_u32(p + 4);
    info->txt_format = p[12] != 0;
    wr_copy_text(info->psvts, sizeof(info->psvts), (const char*)p + 16);
    if (txt_path && cap) wr_copy_text(txt_path, cap, (const char*)p + 16 + WR_PSVTS_MAX);
    return true;
}

bool wr_index_save(const char* index_path, const wr_index_t* idx) {
    uint8_t header[WR_INDEX_HEADER];
    memset(header, 0, sizeof(header));
    memcpy(header, k_index_magic, 8);
    uint8_t* p = header + 8;
    memcpy(p, idx->info.book_id, strlen(idx->info.book_id));
    p += WR_BOOK_ID_MAX;
    memcpy(p, idx->info.title, strlen(idx->info.title));
    p += WR_TITLE_MAX;
    memcpy(p, idx->info.author, strlen(idx->info.author));
    p += WR_AUTHOR_MAX;
    put_u32(p, idx->txt_size);
    put_u32(p + 4, idx->word_total);
    put_u32(p + 8, idx->count);
    p[12] = idx->info.txt_format ? 1 : 0;
    memcpy(p + 16, idx->info.psvts, strlen(idx->info.psvts));
    memcpy(p + 16 + WR_PSVTS_MAX, idx->txt_path, strlen(idx->txt_path));

    char temp[WR_PATH_MAX];
    FILE* f = open_temp(temp, sizeof(temp), index_path);
    if (!f) return false;
    bool ok = write_all(f, header, sizeof(header));
    for (uint32_t i = 0; ok && i < idx->count; ++i) {
        uint8_t record[28];
        put_u64(record, idx->entries[i].txt_offset);
        put_u64(record + 8, idx->entries[i].chapter_uid);
        put_u32(record + 16, idx->entries[i].chapter_idx);
        put_u32(record + 20, idx->entries[i].words);
        put_u32(record + 24, idx->entries[i].native_len);
        ok = write_all(f, record, sizeof(record));
    }
    ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
    fclose(f);
    return ok && commit_temp(temp, index_path);
}

/* ---- 位置换算 / Position mapping ---- */

// 找到包含该字节偏移的章节。/ Find the chapter containing a byte offset.
static uint32_t index_locate(const wr_index_t* idx, uint64_t file_offset) {
    uint32_t lo = 0, hi = idx->count;
    while (lo + 1 < hi) {
        uint32_t mid = lo + (hi - lo) / 2;
        if (idx->entries[mid].txt_offset <= file_offset) lo = mid;
        else hi = mid;
    }
    return lo;
}

static uint64_t chapter_end(const wr_index_t* idx, uint32_t k) {
    uint64_t next = k + 1 < idx->count ? idx->entries[k + 1].txt_offset : idx->txt_size;
    return next > idx->entries[k].txt_offset ? next : idx->entries[k].txt_offset + 1;
}

// 每章第一行是小纸添加的标题；从正文按完整字符同时换算文件字节和微信读书位置。
// Skip the generated heading and count full UTF-8 scalars in both file bytes and UTF-16 units.
static bool chapter_anchor(FILE* txt, uint64_t start, uint64_t end, uint64_t byte_limit,
                           uint32_t unit_limit, uint64_t* byte_out, uint32_t* unit_out) {
    if (fseeko(txt, (off_t)start, SEEK_SET) != 0 || start >= end) return false;
    char buf[1024];
    uint64_t pos = start;
    uint32_t units = 0;
    size_t carry = 0;
    bool heading = true;
    while (pos < end) {
        const size_t want = end - pos < sizeof(buf) ? (size_t)(end - pos) : sizeof(buf);
        if (fread(buf + carry, 1, want - carry, txt) != want - carry) return false;
        size_t at = 0;
        if (heading) {
            const char* newline = memchr(buf, '\n', want);
            at = newline ? (size_t)(newline - buf) + 1 : want;
            heading = !newline;
        }
        while (at < want) {
            if (want - at < 4 && pos + want < end) break;
            uint32_t cp = 0;
            size_t width = wr_utf8_next(buf + at, want - at, &cp);
            unsigned add = cp > 0xffff ? 2 : 1;
            if (pos + at + width > byte_limit || add > unit_limit - units) {
                *byte_out = pos + at;
                *unit_out = units;
                return true;
            }
            units += add;
            at += width;
        }
        pos += at;
        carry = want - at;
        if (carry) memmove(buf, buf + at, carry);
    }
    *byte_out = end - 1;
    *unit_out = units;
    return !heading && (unit_limit == UINT32_MAX || units >= unit_limit);
}

bool wr_index_position(const wr_index_t* idx, uint64_t file_offset, FILE* txt, wr_position_t* out) {
    if (!idx || !idx->count || !out) return false;
    memset(out, 0, sizeof(*out));
    uint32_t k = index_locate(idx, file_offset);
    const wr_index_entry_t* e = &idx->entries[k];
    uint64_t start = e->txt_offset, end = chapter_end(idx, k), span = end - start;
    uint64_t within = file_offset > start ? file_offset - start : 0;
    if (within >= span) within = span - 1;
    out->chapter_idx = e->chapter_idx;
    out->chapter_uid = e->chapter_uid;
    out->chapter_offset = (uint32_t)((uint64_t)e->native_len * within / span);
    if (txt && within && e->native_len) {
        uint64_t boundary;
        uint32_t units;
        if (!chapter_anchor(txt, start, end, start + within, UINT32_MAX, &boundary, &units)) return false;
        out->chapter_offset = units < e->native_len ? units : e->native_len;
    }
    if (idx->word_total) {
        uint64_t before = 0;
        for (uint32_t i = 0; i < k; ++i) before += idx->entries[i].words;
        uint64_t progress = (before + (uint64_t)e->words * within / span) * 100 / idx->word_total;
        out->progress = progress > 100 ? 100 : (uint32_t)progress;
    } else if (idx->txt_size) {
        out->progress = (uint32_t)(file_offset > idx->txt_size ? 100 : file_offset * 100 / idx->txt_size);
    }

    // 摘要：从当前位置起跳过空白，取同一行里最多 20 个码点。
    // Summary: skip blanks from the position, then take up to 20 code points of the same line.
    if (txt) {
        char buffer[128];
        size_t n = 0;
        if (fseeko(txt, (off_t)file_offset, SEEK_SET) == 0) n = fread(buffer, 1, sizeof(buffer), txt);
        size_t i = 0, used = 0;
        int codepoints = 0;
        bool skipping = true;
        // 位置正好在章首时摘要不取标题行，而是正文第一句。
        // At a chapter start the summary takes the first body sentence, not the heading line.
        if (file_offset == e->txt_offset) {
            while (i < n && buffer[i] != '\n') ++i;
            if (i < n) ++i;
        }
        while (i < n) {
            uint32_t cp;
            size_t width = wr_utf8_next(buffer + i, n - i, &cp);
            bool blank = cp == ' ' || cp == '\t' || cp == 0x3000 || cp == 0xa0 || cp == 0xfeff;
            if (cp == '\n' || cp == '\r') break;
            if (blank) {
                if (!skipping) break;
            } else {
                skipping = false;
                if (used + width >= sizeof(out->summary) || codepoints == 20) break;
                memcpy(out->summary + used, buffer + i, width);
                used += width;
                ++codepoints;
            }
            i += width;
        }
        out->summary[used] = '\0';
    }
    return true;
}

uint64_t wr_index_offset_for(const wr_index_t* idx, uint64_t chapter_uid, uint32_t chapter_offset) {
    if (!idx || !idx->count) return 0;
    uint32_t k = 0;
    bool found = false;
    for (uint32_t i = 0; i < idx->count; ++i) {
        if (idx->entries[i].chapter_uid == chapter_uid) {
            k = i;
            found = true;
            break;
        }
    }
    if (!found) return 0;
    uint64_t span = chapter_end(idx, k) - idx->entries[k].txt_offset;
    uint64_t within = idx->entries[k].native_len
                          ? (uint64_t)chapter_offset * span / idx->entries[k].native_len : 0;
    if (within >= span) within = span - 1;
    return idx->entries[k].txt_offset + within;
}

bool wr_index_text_offset(const wr_index_t* idx, uint64_t uid, uint32_t units, uint64_t* out) {
    if (!idx || !out) return false;
    for (uint32_t k = 0; k < idx->count; ++k) {
        const wr_index_entry_t* entry = &idx->entries[k];
        if (entry->chapter_uid != uid) continue;
        if (units > entry->native_len) return false;
        if (!units) {
            *out = entry->txt_offset;
            return true;
        }
        FILE* txt = fopen(idx->txt_path, "rb");
        if (!txt) return false;
        uint32_t consumed;
        bool ok = chapter_anchor(txt, entry->txt_offset, chapter_end(idx, k), UINT64_MAX,
                                 units, out, &consumed);
        fclose(txt);
        return ok;
    }
    return false;
}

/* ---- 下载写入 / Download writer ---- */

// 截断到 UTF-8 边界。/ Truncate on a UTF-8 boundary.
static void truncate_utf8(char* s, size_t max_bytes) {
    size_t n = strlen(s);
    if (n <= max_bytes) return;
    n = max_bytes;
    while (n > 0 && ((unsigned char)s[n] & 0xc0) == 0x80) --n;
    s[n] = '\0';
}

// 文件名只留 FAT 允许的字符，空白折叠成一个下划线。
// Keep only characters FAT allows; runs of whitespace become one underscore.
static void sanitize_name(const char* in, char* out, size_t cap) {
    size_t n = 0;
    bool gap = false;
    for (const unsigned char* p = (const unsigned char*)in; *p && n + 4 < cap - 4; ++p) {
        unsigned char c = *p;
        bool bad = c < 0x21 || c == 0x7f || strchr("\\/:*?\"<>|", c) != NULL;
        if (bad) {
            gap = n > 0;
            continue;
        }
        if (gap) {
            out[n++] = '_';
            gap = false;
        }
        out[n++] = (char)c;
    }
    while (n && (out[n - 1] == '_' || out[n - 1] == '.' || out[n - 1] == ' ')) --n;
    out[n] = '\0';
    truncate_utf8(out, 96);
}

// 与原厂 TXT 解析器同一规则，决定一行是否被当作章节标题。
// Same rule as the stock TXT parser for treating a line as a chapter heading.
static bool stock_heading(const char* s) {
    if (strncmp(s, "Chapter", 7) == 0) {
        s += 7;
        while (*s == ' ' || *s == '\t') ++s;
        return *s >= '0' && *s <= '9';
    }
    if (strncmp(s, "第", 3) != 0) return false;
    s += 3;
    bool number = false;
    while (*s) {
        uint32_t cp;
        size_t n = wr_utf8_next(s, strlen(s), &cp);
        char token[5] = {0};
        memcpy(token, s, n);
        if ((cp >= '0' && cp <= '9') || (n == 3 && strstr("零一二三四五六七八九十百千万两", token))) {
            number = true;
            s += n;
        } else {
            return number && n == 3 && strstr("章节卷回集部篇", token) != NULL;
        }
    }
    return false;
}

// 章名行不超过 40 字节且必被原厂解析器认作章节：原样可用就保留，否则加“第N章”前缀。
// A heading is at most 40 bytes and always recognized by the stock reader:
// keep titles that already qualify, otherwise prefix "第N章".
static void make_heading(const wr_toc_entry_t* entry, uint32_t sequence, char* out, size_t cap) {
    const char* title = entry->title;
    while (*title == ' ' || *title == '\t') ++title;
    if (*title && stock_heading(title)) {
        snprintf(out, cap, "%s", title);
        truncate_utf8(out, 40);
        return;
    }
    if (*title) snprintf(out, cap, "第%u章 %s", (unsigned)(entry->idx ? entry->idx : sequence), title);
    else snprintf(out, cap, "第%u章", (unsigned)(entry->idx ? entry->idx : sequence));
    truncate_utf8(out, 40);
}

static bool book_target_available(const char* txt_path, const char* index_dir, const char* book_id) {
    struct stat st;
    if (stat(txt_path, &st) != 0) return errno == ENOENT;
    if (!S_ISREG(st.st_mode) || st.st_size < 0 || (uint64_t)st.st_size > UINT32_MAX) return false;

    char index_path[WR_PATH_MAX];
    wr_index_path(index_dir, txt_path, index_path, sizeof(index_path));
    wr_index_t existing;
    bool same = wr_index_load_for_book(index_path, txt_path, (uint32_t)st.st_size, &existing) &&
        strcmp(existing.info.book_id, book_id) == 0;
    wr_index_free(&existing);
    return same;
}

wr_err_t wr_book_writer_begin(
    wr_book_writer_t* writer, const char* books_dir, const char* index_dir, const wr_book_info_t* info
) {
    memset(writer, 0, sizeof(*writer));
    if (!info || !info->book_id[0] || !books_dir || !index_dir) return WR_ERR_ARG;
    mkdir(index_dir, 0775);

    char base[128];
    sanitize_name(info->title[0] ? info->title : info->book_id, base, sizeof(base));
    if (!base[0]) snprintf(base, sizeof(base), "book_%s", info->book_id);
    int n = snprintf(writer->final_path, sizeof(writer->final_path), "%s/%s.txt", books_dir, base);
    if (n <= 0 || (size_t)n >= sizeof(writer->final_path) - 16) return WR_ERR_ARG;

    // 文件来源不匹配时给新下载加后缀，保留原文件。
    // Add a suffix when the existing file is unrelated, preserving the original.
    for (unsigned suffix = 1; !book_target_available(writer->final_path, index_dir, info->book_id); ++suffix) {
        if (suffix > 99) return WR_ERR_IO;
        if (suffix == 1) {
            n = snprintf(writer->final_path, sizeof(writer->final_path), "%s/%s %s.txt", books_dir, base, info->book_id);
        } else {
            n = snprintf(writer->final_path, sizeof(writer->final_path), "%s/%s %s (%u).txt", books_dir, base, info->book_id, suffix);
        }
        if (n <= 0 || (size_t)n >= sizeof(writer->final_path) - 16) return WR_ERR_ARG;
    }
    snprintf(writer->part_path, sizeof(writer->part_path), "%s.part", writer->final_path);
    wr_index_path(index_dir, writer->final_path, writer->index_path, sizeof(writer->index_path));

    writer->txt = fopen(writer->part_path, "wb");
    if (!writer->txt) return WR_ERR_IO;
    writer->index.info = *info;
    snprintf(writer->index.txt_path, sizeof(writer->index.txt_path), "%s", writer->final_path);

    // 书名与作者放在首章标题之前，原厂解析器会把它们归入第 1 章。
    // Title and author precede the first heading; the stock reader folds them into chapter one.
    char line[WR_TITLE_MAX + 24];
    n = snprintf(line, sizeof(line), "《%s》\n", info->title[0] ? info->title : info->book_id);
    bool ok = n > 0 && write_all(writer->txt, line, (size_t)n);
    if (ok && info->author[0]) {
        n = snprintf(line, sizeof(line), "作者：%s\n", info->author);
        ok = n > 0 && write_all(writer->txt, line, (size_t)n);
    }
    if (ok) {
        writer->offset = (uint64_t)ftell(writer->txt);
        return WR_OK;
    }
    wr_book_writer_abort(writer);
    return WR_ERR_IO;
}

// 去掉空白与常见标点，用于比较章名与正文首行。
// Drop whitespace and common punctuation to compare the title with the body's first line.
static void normalize_title(const char* s, size_t len, char* out, size_t cap) {
    size_t used = 0, i = 0;
    static const char* const k_dropped[] = {"\xe3\x80\x80", " ", "\t", "\xef\xbc\x9a", ":", "\xe3\x80\x81", "\xe3\x80\x82",
                                             "\xef\xbc\x8c", ",", "\xe2\x80\x9c", "\xe2\x80\x9d", "\xe2\x80\x98", "\xe2\x80\x99",
                                             "\xe3\x80\x8a", "\xe3\x80\x8b", "\xe3\x80\x89", NULL};
    while (i < len && used + 4 < cap) {
        bool dropped = false;
        for (size_t k = 0; k_dropped[k]; ++k) {
            size_t n = strlen(k_dropped[k]);
            if (i + n <= len && memcmp(s + i, k_dropped[k], n) == 0) {
                i += n;
                dropped = true;
                break;
            }
        }
        if (dropped) continue;
        uint32_t cp;
        size_t n = wr_utf8_next(s + i, len - i, &cp);
        memcpy(out + used, s + i, n);
        used += n;
        i += n;
    }
    out[used] = '\0';
}

// 正文首行只是重复章名时返回它的长度（含换行），否则返回 0。
// Return the length of the body's first line (newline included) when it only repeats the title, else 0.
static size_t repeated_title(const wr_toc_entry_t* entry, const char* text, size_t text_len) {
    const char* newline = (const char*)memchr(text, '\n', text_len);
    size_t line_len = newline ? (size_t)(newline - text) : text_len;
    if (!line_len || line_len > 80) return 0;
    char want[96], have[96];
    normalize_title(entry->title, strlen(entry->title), want, sizeof(want));
    normalize_title(text, line_len, have, sizeof(have));
    if (!want[0] || strcmp(want, have) != 0) return 0;
    return newline ? line_len + 1 : line_len;
}

wr_err_t wr_book_writer_chapter(
    wr_book_writer_t* writer, const wr_toc_entry_t* entry, const char* text, size_t text_len
) {
    if (!writer->txt || !entry) return WR_ERR_ARG;
    if (writer->index.count >= WR_INDEX_MAX_CHAPTERS) return WR_ERR_UNAVAIL;
    if (writer->index.count == writer->capacity) {
        size_t capacity = writer->capacity ? writer->capacity * 2 : 64;
        wr_index_entry_t* entries = (wr_index_entry_t*)realloc(writer->index.entries, capacity * sizeof(*entries));
        if (!entries) return WR_ERR_NOMEM;
        writer->index.entries = entries;
        writer->capacity = capacity;
    }
    static const char k_placeholder[] = "（本章暂无内容）\n";
    if (!text_len || !text) {
        text = k_placeholder;
        text_len = sizeof(k_placeholder) - 1;
    }

    char heading[WR_CHAPTER_TITLE_MAX + 24];
    make_heading(entry, writer->index.count + 1, heading, sizeof(heading));
    size_t heading_len = strlen(heading);

    // 正文自带章名时去掉首行，避免标题连着出现两次。
    // Drop the body's own title line so the heading does not appear twice.
    size_t skip = repeated_title(entry, text, text_len);
    text += skip;
    text_len -= skip;

    wr_index_entry_t* e = &writer->index.entries[writer->index.count];
    e->txt_offset = writer->offset;
    e->chapter_uid = entry->uid;
    e->chapter_idx = entry->idx;
    e->words = entry->words;
    e->native_len = (uint32_t)wr_utf16_length(text, text_len);

    bool ok = write_all(writer->txt, heading, heading_len) && write_all(writer->txt, "\n", 1) &&
              write_all(writer->txt, text, text_len);
    uint64_t written = heading_len + 1 + text_len;
    if (ok && text[text_len - 1] != '\n') {
        ok = write_all(writer->txt, "\n", 1);
        ++written;
    }
    if (!ok) return WR_ERR_IO;
    writer->offset += written;
    writer->index.word_total += entry->words;
    ++writer->index.count;
    return WR_OK;
}

wr_err_t wr_book_writer_finish(wr_book_writer_t* writer, bool complete) {
    if (!writer->txt) return WR_ERR_ARG;
    long size = ftell(writer->txt);
    bool ok = size >= 0 && fflush(writer->txt) == 0 && fsync(fileno(writer->txt)) == 0;
    fclose(writer->txt);
    writer->txt = NULL;
    if (!complete || !ok || writer->index.count == 0) {
        wr_book_writer_abort(writer);
        return complete ? WR_ERR_IO : WR_ERR_UNAVAIL;
    }
    writer->index.txt_size = (uint32_t)size;
    // 全书百分比以服务器给的总字数为准；只下了一部分时只会偏低，不会虚报。
    // The whole-book percentage follows the server's total words; a partial download can only under-report.
    if (writer->index.info.total_words > writer->index.word_total) {
        writer->index.word_total = writer->index.info.total_words;
    }
    if (!commit_temp(writer->part_path, writer->final_path) ||
        !wr_index_save(writer->index_path, &writer->index)) {
        remove(writer->part_path);
        remove(writer->final_path);
        free(writer->index.entries);
        memset(&writer->index, 0, sizeof(writer->index));
        return WR_ERR_IO;
    }
    // 章节表留给调用方（下载完直接打开）；调用方用 wr_index_free 释放。
    // The chapter table stays with the caller (open right after download); free it with wr_index_free.
    return WR_OK;
}

void wr_book_writer_abort(wr_book_writer_t* writer) {
    if (writer->txt) {
        fclose(writer->txt);
        writer->txt = NULL;
    }
    if (writer->part_path[0]) remove(writer->part_path);
    free(writer->index.entries);
    memset(writer, 0, sizeof(*writer));
}

/* ---- 待上传记录 / Pending reports ---- */

static bool write_text(FILE* f, const char* s, size_t cap) {
    uint8_t len = (uint8_t)(strnlen(s, cap - 1) > 255 ? 255 : strnlen(s, cap - 1));
    return write_all(f, &len, 1) && write_all(f, s, len);
}

// 读一个“长度字节 + 内容”的字段。/ Read one length-prefixed field.
static bool read_field(FILE* f, char* out, size_t cap) {
    uint8_t len = 0;
    if (fread(&len, 1, 1, f) != 1 || len >= cap || fread(out, 1, len, f) != len) return false;
    out[len] = '\0';
    return true;
}

static uint64_t add_seconds(uint64_t total, uint64_t seconds) {
    return seconds > UINT64_MAX - total ? UINT64_MAX : total + seconds;
}

// 旧版在读完槽位后停止。附加的回执保留旧版待上传表的原有布局。
// Older firmware stops after the slots, so a receipt trailer preserves the original queue layout.
static bool load_receipts(FILE* f, wr_pending_store_t* store) {
    uint8_t tail[28];
    size_t len = fread(tail, 1, sizeof(tail), f);
    if (len == 0) return feof(f) && !ferror(f);
    if (len != sizeof(tail) || memcmp(tail, k_receipts_magic, sizeof(k_receipts_magic)) != 0) return false;
    store->confirmed_seconds = get_u64(tail + 4);
    // 关机前未结算的在途时长只记为结果未知，保持原有的不重传规则。
    // Unsettled seconds at shutdown count as unknown and still aren't re-sent.
    store->unconfirmed_seconds = add_seconds(get_u64(tail + 12), get_u64(tail + 20));
    return true;
}

static bool pending_previous_path(char* out, size_t cap, const char* path) {
    int len = snprintf(out, cap, "%s.prev", path);
    return len > 0 && (size_t)len < cap;
}

// FAT 不覆盖同名文件。换名期间保留上一份，若中断可在下次载入。
// FAT won't replace an existing file. Keep the previous file recoverable during replacement.
static bool commit_pending(const char* temp, const char* path) {
    char previous[WR_PATH_MAX];
    if (!pending_previous_path(previous, sizeof(previous), path)) return false;
    if (rename(temp, path) == 0) {
        remove(previous);
        return true;
    }
    if (errno != EEXIST) return false;
    if (remove(previous) != 0 && errno != ENOENT) return false;
    if (rename(path, previous) != 0) return false;
    if (rename(temp, path) != 0) {
        rename(previous, path);
        return false;
    }
    remove(previous);
    return true;
}

enum { WR_PENDING_MAX = 4096 };

void wr_pending_free(wr_pending_store_t* store) {
    free(store->extra);
    store->extra = NULL;
    store->extra_count = 0;
}

int wr_pending_capacity(const wr_pending_store_t* store) {
    return WR_PENDING_SLOTS + store->extra_count;
}

static wr_pending_t* mutable_slot(wr_pending_store_t* store, int i) {
    return i < WR_PENDING_SLOTS ? &store->slots[i] : &store->extra[i - WR_PENDING_SLOTS];
}

bool wr_pending_account_path(const char* dir, const char* initial_tag, const char* active_tag, char path[WR_PATH_MAX]) {
    if (!dir || !initial_tag || !active_tag || !path) return false;
    if ((*initial_tag && (strlen(initial_tag) != 32 || !wr_is_hex(initial_tag, 32))) ||
        (*active_tag && (strlen(active_tag) != 32 || !wr_is_hex(active_tag, 32)))) return false;
    char owner[WR_PATH_MAX], name[34] = {0};
    if (snprintf(owner, sizeof(owner), "%s/pending.owner", dir) >= (int)sizeof(owner)) return false;
    FILE* f = fopen(owner, "rb");
    if (!f && errno == ENOENT) {
        const char* first = *initial_tag ? initial_tag : "-";
        char tmp[WR_PATH_MAX];
        f = open_temp(tmp, sizeof(tmp), owner);
        if (!f) return false;
        bool ok = write_all(f, first, strlen(first)) && fflush(f) == 0 && fsync(fileno(f)) == 0;
        if (fclose(f) != 0) ok = false;
        if (!ok || rename(tmp, owner) != 0) {
            remove(tmp);
            return false;
        }
        snprintf(name, sizeof(name), "%s", first);
    } else if (f) {
        size_t n = fread(name, 1, sizeof(name), f);
        bool ok = !ferror(f) && n < sizeof(name) && (n == 32 || (n == 1 && name[0] == '-'));
        fclose(f);
        if (!ok) return false;
    } else return false;
    int len = *active_tag && !strcmp(name, active_tag)
        ? snprintf(path, WR_PATH_MAX, "%s/pending.bin", dir)
        : snprintf(path, WR_PATH_MAX, "%s/pending-%s.bin", dir, *active_tag ? active_tag : "guest");
    return len > 0 && len < WR_PATH_MAX;
}

wr_err_t wr_pending_load(wr_pending_store_t* store, const char* path) {
    memset(store, 0, sizeof(*store));
    snprintf(store->path, sizeof(store->path), "%s", path ? path : "");
    FILE* f = fopen(store->path, "rb");
    if (!f && errno == ENOENT) {
        char previous[WR_PATH_MAX];
        if (!pending_previous_path(previous, sizeof(previous), store->path)) return WR_ERR_IO;
        f = fopen(previous, "rb");
    }
    if (!f) return errno == ENOENT ? WR_OK : WR_ERR_IO;
    uint8_t header[12];
    bool ok = fread(header, 1, sizeof(header), f) == sizeof(header) && memcmp(header, k_pending_magic, 8) == 0;
    uint32_t count = ok ? get_u32(header + 8) : 0;
    ok = ok && count >= WR_PENDING_SLOTS && count <= WR_PENDING_MAX;
    if (ok && count > WR_PENDING_SLOTS) {
        size_t bytes = (count - WR_PENDING_SLOTS) * sizeof(*store->extra);
        store->extra = wr_malloc(bytes);
        if (!store->extra) {
            fclose(f);
            return WR_ERR_NOMEM;
        }
        memset(store->extra, 0, bytes);
        store->extra_count = (int)count - WR_PENDING_SLOTS;
    }
    for (int i = 0; ok && i < (int)count; ++i) {
        wr_pending_t* slot = mutable_slot(store, i);
        uint8_t flags[4], numbers[28];
        ok = fread(flags, 1, sizeof(flags), f) == sizeof(flags) &&
             fread(numbers, 1, sizeof(numbers), f) == sizeof(numbers);
        if (!ok) break;
        slot->in_use = flags[0] != 0;
        slot->position_dirty = flags[1] != 0;
        slot->chapter_uid = get_u64(numbers);
        slot->chapter_idx = get_u32(numbers + 8);
        slot->chapter_offset = get_u32(numbers + 12);
        slot->progress = get_u32(numbers + 16);
        slot->seconds = get_u32(numbers + 20);
        slot->updated_s = get_u32(numbers + 24);
        // 四个变长文本：book_id、book_title、summary、psvts。
        // Four variable-length texts: book_id, book_title, summary, psvts.
        ok = read_field(f, slot->book_id, sizeof(slot->book_id)) &&
             read_field(f, slot->book_title, sizeof(slot->book_title)) &&
             read_field(f, slot->summary, sizeof(slot->summary)) &&
             read_field(f, slot->psvts, sizeof(slot->psvts));
    }
    if (!ok) memset(store->slots, 0, sizeof(store->slots));
    bool receipts_ok = ok && load_receipts(f, store);
    // 旧表没有选择记录。只有用户手动保留本页时才附加。/ Older queues have no optional choice records.
    uint8_t record[24];
    size_t n;
    while (receipts_ok && (n = fread(record, 1, sizeof(record), f)) != 0) {
        if (n != sizeof(record) || memcmp(record, "WRC1", 4) || get_u32(record + 4) >= count) {
            receipts_ok = false;
            break;
        }
        wr_pending_t* slot = mutable_slot(store, (int)get_u32(record + 4));
        slot->rejected_remote = (wr_remote_key_t){get_u64(record + 8), get_u32(record + 16), get_u32(record + 20)};
    }
    receipts_ok = receipts_ok && !ferror(f);
    fclose(f);
    if (!receipts_ok) wr_pending_free(store);
    return receipts_ok ? WR_OK : WR_ERR_IO;
}

wr_err_t wr_pending_save(wr_pending_store_t* store) {
    char temp[WR_PATH_MAX];
    FILE* f = open_temp(temp, sizeof(temp), store->path);
    if (!f) return WR_ERR_IO;
    uint8_t header[12];
    memcpy(header, k_pending_magic, 8);
    put_u32(header + 8, (uint32_t)wr_pending_capacity(store));
    bool ok = write_all(f, header, sizeof(header));
    uint64_t inflight = 0;
    for (int i = 0; ok && i < wr_pending_capacity(store); ++i) {
        const wr_pending_t* slot = mutable_slot(store, i);
        inflight += slot->inflight;
        uint8_t flags[4] = {slot->in_use ? 1 : 0, slot->position_dirty ? 1 : 0, 0, 0};
        uint8_t numbers[28];
        put_u64(numbers, slot->chapter_uid);
        put_u32(numbers + 8, slot->chapter_idx);
        put_u32(numbers + 12, slot->chapter_offset);
        put_u32(numbers + 16, slot->progress);
        put_u32(numbers + 20, slot->seconds);
        put_u32(numbers + 24, slot->updated_s);
        ok = write_all(f, flags, sizeof(flags)) && write_all(f, numbers, sizeof(numbers)) &&
             write_text(f, slot->book_id, sizeof(slot->book_id)) &&
             write_text(f, slot->book_title, sizeof(slot->book_title)) &&
             write_text(f, slot->summary, sizeof(slot->summary)) &&
             write_text(f, slot->psvts, sizeof(slot->psvts));
    }
    uint8_t tail[28];
    memcpy(tail, k_receipts_magic, sizeof(k_receipts_magic));
    put_u64(tail + 4, store->confirmed_seconds);
    put_u64(tail + 12, store->unconfirmed_seconds);
    put_u64(tail + 20, inflight);
    ok = ok && write_all(f, tail, sizeof(tail));
    for (int i = 0; ok && i < wr_pending_capacity(store); ++i) {
        wr_remote_key_t key = mutable_slot(store, i)->rejected_remote;
        if (!key.uid) continue;
        uint8_t record[24] = {'W', 'R', 'C', '1'};
        put_u32(record + 4, (uint32_t)i);
        put_u64(record + 8, key.uid);
        put_u32(record + 16, key.offset);
        put_u32(record + 20, key.updated);
        ok = write_all(f, record, sizeof(record));
    }
    ok = ok && fflush(f) == 0 && fsync(fileno(f)) == 0;
    if (fclose(f) != 0) ok = false;
    if (!ok || !commit_pending(temp, store->path)) {
        remove(temp);
        return WR_ERR_IO;
    }
    store->dirty = false;
    return WR_OK;
}

const wr_pending_t* wr_pending_at(const wr_pending_store_t* store, int index) {
    if (index < 0 || index >= wr_pending_capacity(store)) return NULL;
    const wr_pending_t* slot = index < WR_PENDING_SLOTS ? &store->slots[index] : &store->extra[index - WR_PENDING_SLOTS];
    return slot->in_use ? slot : NULL;
}

wr_err_t wr_pending_update(
    wr_pending_store_t* store, const wr_position_t* position, const char* book_id, const char* book_title,
    const char* psvts, uint32_t add_seconds, bool position_changed, uint32_t now_s
) {
    return wr_pending_update_choice(store, position, book_id, book_title, psvts, add_seconds, position_changed,
                                    now_s, (wr_remote_key_t){0});
}

wr_err_t wr_pending_update_choice(
    wr_pending_store_t* store, const wr_position_t* position, const char* book_id, const char* book_title,
    const char* psvts, uint32_t add_seconds, bool position_changed, uint32_t now_s, wr_remote_key_t rejected
) {
    if (!store || !position || !book_id) return WR_ERR_ARG;
    wr_pending_t* slot = NULL;
    wr_pending_t* settled = NULL;
    for (int i = 0; i < wr_pending_capacity(store); ++i) {
        wr_pending_t* item = mutable_slot(store, i);
        if (item->in_use && !strcmp(item->book_id, book_id)) {
            slot = item;
            break;
        }
        if (!item->seconds && !item->inflight && !item->position_dirty &&
            (!settled || (!item->in_use && settled->in_use) ||
             (item->in_use == settled->in_use && item->updated_s < settled->updated_s))) settled = item;
    }
    if (!slot) {
        if (settled) slot = settled;
        else {
            if (wr_pending_capacity(store) >= WR_PENDING_MAX) return WR_ERR_UNAVAIL;
            size_t bytes = (size_t)(store->extra_count + 1) * sizeof(*store->extra);
            wr_pending_t* extra = wr_realloc(store->extra, bytes);
            if (!extra) return WR_ERR_NOMEM;
            store->extra = extra;
            slot = &store->extra[store->extra_count++];
        }
        memset(slot, 0, sizeof(*slot));
    }
    snprintf(slot->book_id, sizeof(slot->book_id), "%s", book_id);
    snprintf(slot->book_title, sizeof(slot->book_title), "%s", book_title ? book_title : "");
    if (psvts && psvts[0]) snprintf(slot->psvts, sizeof(slot->psvts), "%s", psvts);
    if (position_changed || !slot->in_use) {
        slot->chapter_uid = position->chapter_uid;
        slot->chapter_idx = position->chapter_idx;
        slot->chapter_offset = position->chapter_offset;
        slot->progress = position->progress;
        snprintf(slot->summary, sizeof(slot->summary), "%s", position->summary);
        slot->position_dirty |= position_changed;
        slot->updated_s = now_s;
        slot->rejected_remote = rejected;
    }
    uint64_t seconds = (uint64_t)slot->seconds + add_seconds;
    slot->seconds = seconds > UINT32_MAX ? UINT32_MAX : (uint32_t)seconds;
    slot->in_use = true;
    store->dirty = true;
    return wr_pending_save(store);
}

wr_err_t wr_pending_claim(wr_pending_store_t* store) {
    for (int i = 0; i < wr_pending_capacity(store); ++i) {
        wr_pending_t* slot = mutable_slot(store, i);
        slot->inflight = slot->in_use ? slot->seconds : 0;
        slot->seconds = 0;
    }
    store->dirty = true;
    wr_err_t err = wr_pending_save(store);
    if (err != WR_OK) {
        for (int i = 0; i < wr_pending_capacity(store); ++i) {
            wr_pending_t* slot = mutable_slot(store, i);
            slot->seconds = slot->inflight;
            slot->inflight = 0;
        }
    }
    return err;
}

wr_remote_key_t wr_remote_key(const wr_cloud_progress_t* cloud) {
    if (!cloud->has_chapter_offset) return (wr_remote_key_t){0};
    char* end;
    uint64_t uid = strtoull(cloud->chapter_uid, &end, 10);
    if (*end || !uid) return (wr_remote_key_t){0};
    return (wr_remote_key_t){uid, cloud->chapter_offset, cloud->update_time};
}

bool wr_remote_key_matches(wr_remote_key_t key, wr_remote_key_t other) {
    return key.uid && key.uid == other.uid && key.offset == other.offset && key.updated == other.updated;
}

bool wr_progress_protect_remote(const wr_pending_t* local, const wr_cloud_progress_t* cloud) {
    if (!cloud->chapter_uid[0] && !cloud->percent_x100) return false;
    if (wr_remote_key_matches(local->rejected_remote, wr_remote_key(cloud))) return false;
    char uid[24];
    snprintf(uid, sizeof(uid), "%llu", (unsigned long long)local->chapter_uid);
    if (cloud->has_chapter_offset && !strcmp(uid, cloud->chapter_uid) &&
        local->chapter_offset == cloud->chapter_offset) return false;
    return !local->position_dirty || local->updated_s < 1600000000 || cloud->update_time < 1600000000 ||
           cloud->update_time >= local->updated_s;
}

wr_err_t wr_pending_claim_chunk(wr_pending_store_t* store, int index, const char* book_id, uint32_t seconds) {
    if (!store || !book_id || !seconds || index < 0 || index >= wr_pending_capacity(store)) return WR_ERR_ARG;
    wr_pending_t* slot = mutable_slot(store, index);
    if (!slot->in_use || strcmp(book_id, slot->book_id) || slot->inflight || slot->seconds < seconds) return WR_ERR_ARG;
    slot->seconds -= seconds;
    slot->inflight = seconds;
    store->dirty = true;
    wr_err_t err = wr_pending_save(store);
    if (err != WR_OK) {
        slot->seconds += seconds;
        slot->inflight = 0;
    }
    return err;
}

wr_err_t wr_pending_settle(wr_pending_store_t* store, int index, const wr_pending_t* claimed,
                           uint32_t seconds_consumed, bool position_reported) {
    if (!claimed || !claimed->in_use || index < 0 || index >= wr_pending_capacity(store)) return WR_ERR_ARG;
    wr_pending_t* slot = mutable_slot(store, index);
    if (!slot->in_use || strcmp(slot->book_id, claimed->book_id)) return WR_ERR_ARG;
    // 退回明确未生效的秒数。飞行期间已有新的位置时，旧回执不清掉它。
    // Restore seconds known not to have applied. An old acknowledgment cannot clear a newer position.
    uint32_t retry = slot->inflight > seconds_consumed ? slot->inflight - seconds_consumed : 0;
    slot->seconds = retry > UINT32_MAX - slot->seconds ? UINT32_MAX : slot->seconds + retry;
    slot->inflight = 0;
    if (position_reported && slot->updated_s == claimed->updated_s && slot->chapter_uid == claimed->chapter_uid &&
        slot->chapter_offset == claimed->chapter_offset &&
        ((!slot->rejected_remote.uid && !claimed->rejected_remote.uid) ||
         wr_remote_key_matches(slot->rejected_remote, claimed->rejected_remote))) {
        slot->position_dirty = false;
        slot->rejected_remote = (wr_remote_key_t){0};
    }
    store->dirty = true;
    return WR_OK;
}

void wr_pending_record_receipts(wr_pending_store_t* store, uint64_t confirmed, uint64_t unconfirmed) {
    if (!confirmed && !unconfirmed) return;
    store->confirmed_seconds = add_seconds(store->confirmed_seconds, confirmed);
    store->unconfirmed_seconds = add_seconds(store->unconfirmed_seconds, unconfirmed);
    store->dirty = true;
}
