/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书 JSON 响应解析的实现。字段名有多种历史拼写，数值可能是数字或字符串，
 * 这里一律宽松处理；拿不准的结构按“有则用、无则略过”。
 *
 * WeRead JSON response parsing. Field names have several historical spellings
 * and numbers may arrive as strings, so lookups are tolerant; uncertain
 * structures are used when present and skipped otherwise.
 */

#include "wr_parse.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "cJSON.h"
#include "wr_proto.h"

static cJSON* parse_json(const char* body, size_t len) {
    if (!body || len == 0 || len > 0x7fffffffu) return NULL;
    return cJSON_ParseWithLength(body, len);
}

// 数字字段：接受数字或纯数字字符串。/ Numeric field: accepts a number or a numeric string.
static bool number_field(const cJSON* obj, const char* key, double* out) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item) return false;
    if (cJSON_IsNumber(item)) {
        *out = item->valuedouble;
        return true;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        char* end = NULL;
        double v = strtod(item->valuestring, &end);
        if (end == item->valuestring || *end != '\0') return false;
        *out = v;
        return true;
    }
    return false;
}

// 字符串字段：接受字符串或非负整数（转成文本）。/ String field: accepts a string or a non-negative integer rendered as text.
static bool text_field(const cJSON* obj, const char* key, char* out, size_t cap) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item) return false;
    if (cJSON_IsString(item) && item->valuestring) {
        wr_copy_text(out, cap, item->valuestring);
        return out[0] != '\0';
    }
    if (cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= 1e18 &&
        floor(item->valuedouble) == item->valuedouble) {
        char text[32];
        snprintf(text, sizeof(text), "%llu", (unsigned long long)item->valuedouble);
        wr_copy_text(out, cap, text);
        return true;
    }
    return false;
}

void wr_copy_text(char* dst, size_t cap, const char* src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && ((unsigned char)src[n] & 0xc0) == 0x80) --n;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool wr_is_empty_object(const char* body, size_t len) {
    int state = 0;
    for (size_t i = 0; i < len; ++i) {
        char c = body[i];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') continue;
        if (state == 0 && c == '{') state = 1;
        else if (state == 1 && c == '}') state = 2;
        else return false;
    }
    return state == 2;
}

bool wr_json_has_key(const char* body, size_t len, const char* key) {
    cJSON* json = parse_json(body, len);
    bool has = json && cJSON_IsObject(json) && cJSON_GetObjectItemCaseSensitive(json, key) != NULL;
    cJSON_Delete(json);
    return has;
}

uint32_t wr_beijing_day(uint32_t unix_seconds) {
    return (uint32_t)(((uint64_t)unix_seconds + 8 * 3600) / 86400);
}

static bool decimal_u32(const char* text, uint32_t* out) {
    if (!text || !*text) return false;
    uint64_t value = 0;
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') return false;
        value = value * 10 + (unsigned)(*text - '0');
        if (value > UINT32_MAX) return false;
    }
    *out = (uint32_t)value;
    return true;
}

static bool json_u32(const cJSON* item, uint32_t* out) {
    if (cJSON_IsNumber(item) && item->valuedouble >= 0 && item->valuedouble <= UINT32_MAX &&
        floor(item->valuedouble) == item->valuedouble) {
        *out = (uint32_t)item->valuedouble;
        return true;
    }
    return cJSON_IsString(item) && decimal_u32(item->valuestring, out);
}

bool wr_parse_reading_today(const char* body, size_t len, uint32_t day, uint64_t* seconds) {
    if (day < 4 || !seconds) return false;
    cJSON* root = parse_json(body, len);
    const cJSON* data = root;
    if (!cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "readTimes")) &&
        !cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "dailyReadTimes"))) {
        data = cJSON_GetObjectItemCaseSensitive(root, "data");
        if (!cJSON_IsObject(data)) data = cJSON_GetObjectItemCaseSensitive(root, "result");
        if (!cJSON_IsObject(data)) data = root;
    }
    const cJSON* buckets = cJSON_GetObjectItemCaseSensitive(data, "readTimes");
    if (!cJSON_IsObject(buckets)) buckets = cJSON_GetObjectItemCaseSensitive(data, "dailyReadTimes");
    const uint32_t monday = day - (day + 3) % 7;
    const cJSON* base = cJSON_GetObjectItemCaseSensitive(data, "baseTime");
    uint32_t base_stamp = 0;
    bool ok = cJSON_IsObject(buckets) &&
              (!base || json_u32(base, &base_stamp));
    uint32_t base_day = wr_beijing_day(base_stamp);
    if (base && (base_day < monday || base_day - monday >= 7)) ok = false;
    bool found = false;
    uint32_t total = 0;
    const cJSON* bucket;
    cJSON_ArrayForEach(bucket, buckets) {
        uint32_t stamp = 0;
        if (!ok || !decimal_u32(bucket->string, &stamp)) {
            ok = false;
            break;
        }
        uint32_t bucket_day = wr_beijing_day(stamp);
        if (bucket_day < monday || bucket_day - monday >= 7 || (found && bucket_day == day)) {
            ok = false;
            break;
        }
        uint32_t value = 0;
        if (!json_u32(bucket, &value)) {
            ok = false;
            break;
        }
        if (bucket_day == day) {
            found = true;
            total = value;
        }
    }
    cJSON_Delete(root);
    if (ok) *seconds = total;
    return ok;
}

static int error_code(const cJSON* json) {
    double value = 0;
    if (number_field(json, "errCode", &value) || number_field(json, "errcode", &value) ||
        number_field(json, "err_code", &value)) {
        return (int)value;
    }
    return 0;
}

bool wr_json_error_code(const char* body, size_t len, int* err_code) {
    cJSON* json = parse_json(body, len);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        return false;
    }
    *err_code = error_code(json);
    cJSON_Delete(json);
    return true;
}

bool wr_parse_login_uid(const char* body, size_t len, char* uid, size_t cap) {
    uid[0] = '\0';
    cJSON* json = parse_json(body, len);
    bool ok = json && cJSON_IsObject(json) && text_field(json, "uid", uid, cap);
    cJSON_Delete(json);
    return ok;
}

// succ 可能是布尔、数字或 "1"/"true"。/ succ may be a boolean, a number or "1"/"true".
static bool flag_field(const cJSON* obj, const char* key) {
    const cJSON* item = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!item) return false;
    if (cJSON_IsBool(item)) return cJSON_IsTrue(item);
    if (cJSON_IsNumber(item)) return item->valuedouble != 0;
    if (cJSON_IsString(item) && item->valuestring) {
        return strcmp(item->valuestring, "1") == 0 || strcasecmp(item->valuestring, "true") == 0;
    }
    return false;
}

bool wr_parse_read_ack(const char* body, size_t len, int* err_code, bool* confirmed) {
    *err_code = 0;
    *confirmed = false;
    cJSON* json = parse_json(body, len);
    if (!cJSON_IsObject(json)) {
        cJSON_Delete(json);
        return false;
    }
    const cJSON* sync = cJSON_GetObjectItemCaseSensitive(json, "synckey");
    bool has_sync = (cJSON_IsNumber(sync) && sync->valuedouble > 0) ||
                    (cJSON_IsString(sync) && sync->valuestring && sync->valuestring[0] && strcmp(sync->valuestring, "0"));
    *err_code = error_code(json);
    *confirmed = *err_code == 0 && (has_sync || flag_field(json, "succ") || flag_field(json, "succeed") ||
                                    flag_field(json, "success"));
    cJSON_Delete(json);
    return true;
}

bool wr_parse_login_info(const char* body, size_t len, wr_login_info_t* out) {
    memset(out, 0, sizeof(*out));
    cJSON* json = parse_json(body, len);
    if (!json || !cJSON_IsObject(json)) {
        cJSON_Delete(json);
        return false;
    }
    out->parsed = true;
    double value = 0;
    if (number_field(json, "errCode", &value) || number_field(json, "errcode", &value)) out->err_code = (int)value;
    out->succeed = flag_field(json, "succeed") || flag_field(json, "succ");
    // 账号 ID 有几种历史键名，取第一个存在的。
    // The account ID has several historical key names; use the first one present.
    static const char* const k_vid_keys[] = {"webLoginVid", "vid", "userVid", "user_vid"};
    for (size_t i = 0; i < sizeof(k_vid_keys) / sizeof(k_vid_keys[0]) && !out->vid[0]; ++i) {
        text_field(json, k_vid_keys[i], out->vid, sizeof(out->vid));
    }
    text_field(json, "accessToken", out->token, sizeof(out->token));
    text_field(json, "logicCode", out->logic_code, sizeof(out->logic_code));
    cJSON_Delete(json);
    return true;
}

bool wr_parse_shelf(const char* body, size_t len, wr_shelf_book_t** books, size_t* count) {
    *books = NULL;
    *count = 0;
    cJSON* json = parse_json(body, len);
    if (!json) return false;
    const cJSON* list = cJSON_GetObjectItemCaseSensitive(json, "books");
    if (!cJSON_IsArray(list)) list = cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(json, "data"), "books");
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(json);
        return false;
    }
    size_t total = (size_t)cJSON_GetArraySize(list);
    wr_shelf_book_t* out = total ? calloc(total, sizeof(*out)) : NULL;
    if (total && !out) {
        cJSON_Delete(json);
        return false;
    }
    const cJSON* progress_list = cJSON_GetObjectItemCaseSensitive(json, "bookProgress");
    size_t n = 0;
    const cJSON* item = NULL;
    cJSON_ArrayForEach(item, list) {
        if (n == total) break;
        // 条目通常直接是书对象，也可能包在 book 里。
        // An entry is usually the book object itself, or wrapped in book.
        const cJSON* book = cJSON_IsObject(item) && cJSON_GetObjectItemCaseSensitive(item, "bookId") ? item
                              : cJSON_GetObjectItemCaseSensitive(item, "book");
        if (!cJSON_IsObject(book)) continue;
        wr_shelf_book_t* b = &out[n];
        if (!text_field(book, "bookId", b->book_id, sizeof(b->book_id))) continue;
        text_field(book, "title", b->title, sizeof(b->title));
        text_field(book, "author", b->author, sizeof(b->author));
        double value = 0;
        if (number_field(book, "readUpdateTime", &value) && value >= 0) b->read_update_time = (uint32_t)value;
        b->progress = 101;
        ++n;
    }
    // bookProgress 与 books 按 bookId 对应，用来显示云端进度。
    // bookProgress matches books by bookId and supplies the cloud progress.
    if (cJSON_IsArray(progress_list)) {
        const cJSON* p = NULL;
        cJSON_ArrayForEach(p, progress_list) {
            if (!cJSON_IsObject(p)) continue;
            char id[WR_BOOK_ID_MAX];
            if (!text_field(p, "bookId", id, sizeof(id))) continue;
            for (size_t i = 0; i < n; ++i) {
                if (strcmp(out[i].book_id, id) != 0) continue;
                double value = 0;
                if (number_field(p, "progress", &value) && value >= 0 && value <= 100) out[i].progress = (uint32_t)value;
                if (number_field(p, "chapterUid", &value) && value >= 0) out[i].chapter_uid = (uint64_t)value;
                if (number_field(p, "chapterOffset", &value) && value >= 0) out[i].chapter_offset = (uint32_t)value;
                if (number_field(p, "updateTime", &value) && value >= 0) out[i].update_time = (uint32_t)value;
            }
        }
    }
    cJSON_Delete(json);
    *books = out;
    *count = n;
    return true;
}

// 定位 window.__INITIAL_STATE__={...} 的 JSON 本体，按字符串感知找配对的右花括号。
// Locate the JSON body of window.__INITIAL_STATE__={...}, matching braces with string awareness.
static bool find_state(const char* html, size_t len, const char** json, size_t* json_len) {
    static const char k_marker[] = "window.__INITIAL_STATE__";
    for (size_t i = 0; i + sizeof(k_marker) - 1 <= len; ++i) {
        if (memcmp(html + i, k_marker, sizeof(k_marker) - 1) == 0) {
            size_t j = i + sizeof(k_marker) - 1;
            while (j < len && (html[j] == ' ' || html[j] == '\t' || html[j] == '\n' || html[j] == '\r' || html[j] == '=')) ++j;
            if (j >= len || html[j] != '{') return false;
            size_t start = j;
            int depth = 0;
            bool in_string = false, escaped = false;
            for (; j < len; ++j) {
                char c = html[j];
                if (in_string) {
                    if (escaped) escaped = false;
                    else if (c == '\\') escaped = true;
                    else if (c == '"') in_string = false;
                    continue;
                }
                if (c == '"') in_string = true;
                else if (c == '{') ++depth;
                else if (c == '}' && --depth == 0) {
                    *json = html + start;
                    *json_len = j - start + 1;
                    return true;
                }
            }
            return false;
        }
    }
    return false;
}

bool wr_parse_reader_page(
    const char* html, size_t len, wr_book_info_t* info, wr_toc_entry_t* toc, size_t cap, size_t* count
) {
    memset(info, 0, sizeof(*info));
    *count = 0;
    const char* json_text = NULL;
    size_t json_len = 0;
    if (!find_state(html, len, &json_text, &json_len)) return false;
    cJSON* json = parse_json(json_text, json_len);
    if (!json) return false;
    const cJSON* reader = cJSON_GetObjectItemCaseSensitive(json, "reader");
    if (!cJSON_IsObject(reader)) {
        cJSON_Delete(json);
        return false;
    }
    const cJSON* book = cJSON_GetObjectItemCaseSensitive(reader, "bookInfo");
    text_field(reader, "bookId", info->book_id, sizeof(info->book_id));
    if (cJSON_IsObject(book)) {
        if (!info->book_id[0]) text_field(book, "bookId", info->book_id, sizeof(info->book_id));
        text_field(book, "title", info->title, sizeof(info->title));
        text_field(book, "author", info->author, sizeof(info->author));
        char format[16] = "";
        text_field(book, "format", format, sizeof(format));
        info->txt_format = strcasecmp(format, "txt") == 0;
        double value = 0;
        if (number_field(book, "totalWords", &value) && value >= 0) info->total_words = (uint32_t)value;
    }
    text_field(reader, "psvts", info->psvts, sizeof(info->psvts));
    text_field(reader, "pclts", info->pclts, sizeof(info->pclts));
    // pclts 为 0 等同于没有。/ A zero pclts is the same as none.
    if (!wr_has_usable_pclts(info->pclts)) info->pclts[0] = '\0';
    text_field(reader, "token", info->token, sizeof(info->token));

    const cJSON* chapters = cJSON_GetObjectItemCaseSensitive(reader, "chapterInfos");
    size_t n = 0;
    if (cJSON_IsArray(chapters)) {
        const cJSON* item = NULL;
        cJSON_ArrayForEach(item, chapters) {
            if (!cJSON_IsObject(item)) continue;
            if (n < cap) {
                wr_toc_entry_t* e = &toc[n];
                double value = 0;
                char uid[WR_BOOK_ID_MAX];
                if (text_field(item, "chapterUid", uid, sizeof(uid))) e->uid = strtoull(uid, NULL, 10);
                if (number_field(item, "chapterIdx", &value) && value >= 0) e->idx = (uint32_t)value;
                if (number_field(item, "wordCount", &value) && value >= 0) e->words = (uint32_t)value;
                e->paid = flag_field(item, "paid");
                text_field(item, "title", e->title, sizeof(e->title));
            }
            ++n;
        }
    }
    cJSON_Delete(json);
    *count = n;
    return info->book_id[0] != '\0';
}

bool wr_parse_txt_content(const char* body, size_t len, char* out, size_t cap, size_t* out_len) {
    *out_len = 0;
    cJSON* json = parse_json(body, len);
    if (!json) return false;
    const cJSON* content = cJSON_GetObjectItemCaseSensitive(json, "content");
    bool ok = cJSON_IsString(content) && content->valuestring && content->valuestring[0];
    if (ok) {
        size_t n = strlen(content->valuestring);
        if (n >= cap) ok = false;
        else {
            memcpy(out, content->valuestring, n + 1);
            *out_len = n;
        }
    }
    cJSON_Delete(json);
    return ok;
}

// 在响应里找带 progress、且 bookId 为空或等于这本书的对象。
// Find the object carrying "progress" whose bookId is absent or this book's.
static const cJSON* progress_object(const cJSON* node, const char* book_id) {
    for (const cJSON* item = node; item; item = item->next) {
        if (cJSON_IsObject(item)) {
            const cJSON* progress = cJSON_GetObjectItemCaseSensitive(item, "progress");
            const cJSON* id = cJSON_GetObjectItemCaseSensitive(item, "bookId");
            if (cJSON_IsNumber(progress) && progress->valuedouble >= 0 && progress->valuedouble <= 100 &&
                (!cJSON_IsString(id) || (id->valuestring && strcmp(id->valuestring, book_id) == 0)))
                return item;
            if (cJSON_IsString(id) && strcmp(id->valuestring, book_id)) continue;
            const cJSON* found = progress_object(item->child, book_id);
            if (found) return found;
        } else if (cJSON_IsArray(item)) {
            const cJSON* found = progress_object(item->child, book_id);
            if (found) return found;
        }
    }
    return NULL;
}

bool wr_parse_cloud_progress(const char* body, size_t len, const char* book_id, wr_cloud_progress_t* out) {
    memset(out, 0, sizeof(*out));
    if (!body || !len || !book_id) return false;
    cJSON* json = cJSON_ParseWithLength(body, len);
    if (!json) return false;
    const cJSON* item = progress_object(json, book_id);
    // 服务器可以明确返回空更新或标为从未阅读的书。坏响应不能当作允许覆盖云位置。
    // Only recognized empty-progress responses mean a fresh book; malformed data must not authorize an upload.
    const cJSON* rows = cJSON_GetObjectItemCaseSensitive(json, "updated");
    const cJSON* book = cJSON_GetObjectItemCaseSensitive(json, "book");
    const cJSON* id = cJSON_GetObjectItemCaseSensitive(json, "bookId");
    double started;
    bool empty = (cJSON_IsArray(rows) && cJSON_GetArraySize(rows) == 0) ||
                 (cJSON_IsString(id) && !strcmp(id->valuestring, book_id) &&
                  number_field(book, "isStartReading", &started) && started == 0);
    bool ok = item != NULL || (empty && !cJSON_GetObjectItemCaseSensitive(json, "errCode"));
    if (item) {
        double percent = cJSON_GetObjectItemCaseSensitive(item, "progress")->valuedouble;
        out->percent_x100 = (uint32_t)(percent * 100 + 0.5);
        text_field(item, "chapterUid", out->chapter_uid, sizeof(out->chapter_uid));
        double offset;
        if (number_field(item, "chapterOffset", &offset) && offset >= 0 && offset <= UINT32_MAX) {
            out->chapter_offset = (uint32_t)offset;
            out->has_chapter_offset = out->chapter_offset == offset;
        }
        double idx;
        if (number_field(item, "chapterIdx", &idx) && idx >= 0 && idx <= UINT32_MAX && floor(idx) == idx) {
            out->chapter_idx = (uint32_t)idx;
            out->has_chapter_idx = true;
        }
        double stamp;
        if (number_field(item, "updateTime", &stamp) && stamp >= 0) {
            if (stamp >= 1000000000000.0) stamp /= 1000.0;
            if (stamp <= UINT32_MAX) out->update_time = (uint32_t)stamp;
        }
    }
    cJSON_Delete(json);
    return ok;
}
