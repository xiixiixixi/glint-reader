/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书网页协议原语的实现。协议事实参考 CrossMux（MIT，见 LICENSE_CROSSMUX），
 * 代码为独立实现。
 *
 * WeRead web protocol primitives. Protocol facts follow CrossMux (MIT, see
 * LICENSE_CROSSMUX); the code is an independent implementation.
 */

#include "wr_proto.h"

#include <stdio.h>
#include <string.h>

#include "wr_crypto.h"

/* ---- 有界追加 / Bounded append ---- */

typedef struct {
    char* s;
    size_t cap;
    size_t n;
    bool ok;
} wr_buf_t;

static void buf_init(wr_buf_t* b, char* s, size_t cap) {
    b->s = s;
    b->cap = cap;
    b->n = 0;
    b->ok = cap > 0 && s != NULL;
    if (b->ok) s[0] = '\0';
}

static void buf_add(wr_buf_t* b, const char* data, size_t len) {
    if (!b->ok || len == 0) return;
    if (len >= b->cap - b->n) {
        b->ok = false;
        return;
    }
    memcpy(b->s + b->n, data, len);
    b->n += len;
    b->s[b->n] = '\0';
}

static void buf_str(wr_buf_t* b, const char* text) {
    if (text) buf_add(b, text, strlen(text));
}

static void buf_ch(wr_buf_t* b, char c) {
    buf_add(b, &c, 1);
}

static void buf_u64(wr_buf_t* b, uint64_t value) {
    char text[24];
    snprintf(text, sizeof(text), "%llu", (unsigned long long)value);
    buf_add(b, text, strlen(text));
}

/* ---- ID 与签名 / IDs and signing ---- */

bool wr_encode_id(const char* value, char* out, size_t out_size) {
    if (!value || !value[0] || !out || out_size < WR_ID_MAX) return false;
    size_t len = strlen(value);
    bool numeric = true;
    for (size_t i = 0; i < len; ++i) {
        if (value[i] < '0' || value[i] > '9') {
            numeric = false;
            break;
        }
    }
    if (len == 0 || (numeric && len > 32) || (!numeric && len > 56)) return false;

    char first[33];
    wr_md5_hex(value, len, first);
    wr_buf_t b;
    buf_init(&b, out, out_size);
    buf_add(&b, first, 3);
    buf_ch(&b, numeric ? '3' : '4');
    buf_ch(&b, '2');
    buf_add(&b, first + 30, 2);

    if (numeric) {
        // 每 9 位十进制转成十六进制段，段间以 'g' 分隔。
        // Each 9-digit decimal group becomes a hex chunk; chunks are joined by 'g'.
        for (size_t off = 0; off < len; off += 9) {
            if (off) buf_ch(&b, 'g');
            size_t count = len - off < 9 ? len - off : 9;
            uint64_t number = 0;
            for (size_t i = 0; i < count; ++i) number = number * 10 + (uint64_t)(value[off + i] - '0');
            char chunk[24];
            int n = snprintf(chunk, sizeof(chunk), "%llx", (unsigned long long)number);
            char length_hex[3];
            snprintf(length_hex, sizeof(length_hex), "%02x", (unsigned)n);
            buf_add(&b, length_hex, 2);
            buf_add(&b, chunk, (size_t)n);
        }
    } else {
        // 逐字节十六进制，不补零。
        // Per-byte hex without zero padding.
        char encoded[120];
        size_t used = 0;
        for (size_t i = 0; i < len; ++i) {
            used += (size_t)snprintf(encoded + used, sizeof(encoded) - used, "%x", (unsigned char)value[i]);
        }
        char length_hex[3];
        snprintf(length_hex, sizeof(length_hex), "%02x", (unsigned)used);
        buf_add(&b, length_hex, 2);
        buf_add(&b, encoded, used);
    }

    while (b.ok && b.n < 20) buf_add(&b, first, 20 - b.n);
    if (!b.ok) return false;
    char final_hash[33];
    wr_md5_hex(out, b.n, final_hash);
    buf_add(&b, final_hash, 3);
    return b.ok;
}

bool wr_sign_query(const char* query, char* out, size_t out_size) {
    if (!query || !out || out_size < 17) return false;
    size_t len = strlen(query);
    uint32_t a = 0x15051505u;
    uint32_t b = 0x15051505u;
    size_t i = len;
    while (i > 1) {
        uint32_t current = (uint8_t)query[i - 1];
        uint32_t previous = (uint8_t)query[i - 2];
        a = (a ^ (current << ((len - i + 1) % 30))) & 0x7fffffffu;
        b = (b ^ (previous << ((i - 1) % 30))) & 0x7fffffffu;
        i -= 2;
    }
    return snprintf(out, out_size, "%llx", (unsigned long long)(a + b)) > 0;
}

size_t wr_url_encode(const char* value, char* out, size_t out_size) {
    static const char k_hex[] = "0123456789ABCDEF";
    if (!value || !out || out_size == 0) return (size_t)-1;
    size_t n = 0;
    for (const unsigned char* p = (const unsigned char*)value; *p; ++p) {
        unsigned char c = *p;
        bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                     c == '-' || c == '_' || c == '.' || c == '~';
        size_t need = plain ? 1 : 3;
        if (need >= out_size - n) return (size_t)-1;
        if (plain) {
            out[n++] = (char)c;
        } else {
            out[n++] = '%';
            out[n++] = k_hex[c >> 4];
            out[n++] = k_hex[c & 15];
        }
    }
    out[n] = '\0';
    return n;
}

bool wr_web_app_id(const char* user_agent, char* out, size_t out_size) {
    if (!user_agent || !out || out_size < WR_APP_ID_MAX) return false;
    char prefix[13] = {0};
    size_t prefix_len = 0;
    const char* cursor = user_agent;
    while (*cursor && prefix_len < 12) {
        while (*cursor == ' ') ++cursor;
        const char* start = cursor;
        while (*cursor && *cursor != ' ') ++cursor;
        if (cursor == start) break;
        prefix[prefix_len++] = (char)('0' + (cursor - start) % 10);
    }
    uint32_t hash = 0;
    for (const unsigned char* p = (const unsigned char*)user_agent; *p; ++p) {
        hash = (131u * hash + *p) & 0x7fffffffu;
    }
    int n = snprintf(out, out_size, "wb%.*sh%u", (int)prefix_len, prefix, (unsigned)hash);
    return n > 0 && (size_t)n < out_size;
}

size_t wr_utf8_prefix(const char* s, size_t max_codepoints) {
    if (!s) return 0;
    size_t index = 0;
    size_t count = 0;
    while (s[index] && count < max_codepoints) {
        const unsigned char* p = (const unsigned char*)s + index;
        unsigned char first = p[0];
        unsigned char second = p[1];
        size_t width = 0;
        if (first <= 0x7f) {
            width = 1;
        } else if (first >= 0xc2 && first <= 0xdf && second >= 0x80 && second <= 0xbf) {
            width = 2;
        } else if (first == 0xe0 && second >= 0xa0 && second <= 0xbf) {
            width = 3;
        } else if (first >= 0xe1 && first <= 0xec && second >= 0x80 && second <= 0xbf) {
            width = 3;
        } else if (first == 0xed && second >= 0x80 && second <= 0x9f) {
            width = 3;
        } else if (first >= 0xee && first <= 0xef && second >= 0x80 && second <= 0xbf) {
            width = 3;
        } else if (first == 0xf0 && second >= 0x90 && second <= 0xbf) {
            width = 4;
        } else if (first >= 0xf1 && first <= 0xf3 && second >= 0x80 && second <= 0xbf) {
            width = 4;
        } else if (first == 0xf4 && second >= 0x80 && second <= 0x8f) {
            width = 4;
        } else {
            break;
        }
        for (size_t offset = 2; offset < width; ++offset) {
            unsigned char continuation = p[offset];
            if (continuation < 0x80 || continuation > 0xbf) return index;
        }
        index += width;
        ++count;
    }
    return index;
}

bool wr_has_usable_pclts(const char* pclts) {
    return pclts && pclts[0] && strcmp(pclts, "0") != 0;
}

bool wr_safe_token(const char* value) {
    if (!value || !value[0]) return false;
    for (const unsigned char* p = (const unsigned char*)value; *p; ++p) {
        unsigned char c = *p;
        bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
        if (!ok) return false;
    }
    return true;
}

/* ---- 请求体 / Request bodies ---- */

bool wr_build_content_body(
    const char* book_id, const char* chapter_uid, const char* psvts, uint32_t now, uint32_t random,
    char* out, size_t out_size
) {
    if (!out || out_size < WR_BODY_MAX || !wr_safe_token(book_id) || !wr_safe_token(chapter_uid) ||
        !wr_safe_token(psvts) || now == 0) {
        return false;
    }
    char book[WR_ID_MAX], chapter[WR_ID_MAX], pc[WR_ID_MAX], now_text[16];
    if (!wr_encode_id(book_id, book, sizeof(book)) || !wr_encode_id(chapter_uid, chapter, sizeof(chapter))) return false;
    // pc 与 ps 相同会让服务器返回 {}，遇到时把时间戳加 1。
    // A pc equal to ps yields {} from the server; bump the timestamp by one then.
    snprintf(now_text, sizeof(now_text), "%u", (unsigned)now);
    if (!wr_encode_id(now_text, pc, sizeof(pc))) return false;
    if (strcmp(pc, psvts) == 0) {
        ++now;
        snprintf(now_text, sizeof(now_text), "%u", (unsigned)now);
        if (!wr_encode_id(now_text, pc, sizeof(pc))) return false;
    }
    // r 取 0..9999 的平方。/ r is the square of a value in 0..9999.
    uint32_t r = random % 10000;
    r *= r;

    char ps[WR_ID_MAX * 3];
    if (wr_url_encode(psvts, ps, sizeof(ps)) == (size_t)-1) return false;
    char query[WR_BODY_MAX], signature[17];
    int len = snprintf(query, sizeof(query),
                       "b=%s&c=%s&ct=%u&pc=%s&prevChapter=false&ps=%s&r=%u&sc=1&st=0",
                       book, chapter, (unsigned)now, pc, ps, (unsigned)r);
    if (len <= 0 || (size_t)len >= sizeof(query) || !wr_sign_query(query, signature, sizeof(signature))) return false;
    len = snprintf(out, out_size,
                   "{\"b\":\"%s\",\"c\":\"%s\",\"r\":%u,\"ct\":%u,\"ps\":\"%s\",\"pc\":\"%s\","
                   "\"sc\":1,\"prevChapter\":\"false\",\"st\":0,\"s\":\"%s\"}",
                   book, chapter, (unsigned)r, (unsigned)now, psvts, pc, signature);
    return len > 0 && (size_t)len < out_size;
}

// JSON 字符串转义：只转义引号与反斜杠，丢弃控制字节。
// JSON string escaping: escape quotes and backslashes, drop control bytes.
static bool json_escape(const char* s, size_t len, wr_buf_t* b) {
    size_t i = 0;
    while (i < len) {
        size_t n = wr_utf8_prefix(s + i, 1);
        if (n == 0) return false;
        if (n == 1 && (s[i] == '"' || s[i] == '\\')) buf_ch(b, '\\');
        if (!(n == 1 && (unsigned char)s[i] < 0x20)) buf_add(b, s + i, n);
        i += n;
    }
    return b->ok;
}

bool wr_build_read_body(const wr_read_params_t* p, char* out, size_t out_size) {
    if (!p || !out || out_size < WR_BODY_MAX || !wr_safe_token(p->book_id) || !wr_safe_token(p->chapter_uid) ||
        !wr_safe_token(p->psvts) || p->now == 0) {
        return false;
    }
    const char* token = p->token && p->token[0] ? p->token : WR_READER_TOKEN;
    if (!wr_safe_token(token)) return false;
    if (p->pclts && p->pclts[0] && !wr_safe_token(p->pclts)) return false;

    char app[WR_APP_ID_MAX], book[WR_ID_MAX], chapter[WR_ID_MAX], pc[WR_ID_MAX], now_text[16];
    if (!wr_web_app_id(p->user_agent ? p->user_agent : WR_USER_AGENT, app, sizeof(app)) ||
        !wr_encode_id(p->book_id, book, sizeof(book)) || !wr_encode_id(p->chapter_uid, chapter, sizeof(chapter))) {
        return false;
    }
    snprintf(now_text, sizeof(now_text), "%u", (unsigned)p->now);
    if (wr_has_usable_pclts(p->pclts)) {
        snprintf(pc, sizeof(pc), "%s", p->pclts);
    } else if (!wr_encode_id(now_text, pc, sizeof(pc))) {
        return false;
    }
    uint32_t progress = p->progress > 100 ? 100 : p->progress;

    // sm 取章名前 20 个码点并去掉控制字节；签名与请求体必须用同一份文本。
    // sm is the first 20 code points of the chapter title without control bytes;
    // signing and the body must use the same text.
    const char* title = p->summary ? p->summary : (p->chapter_title ? p->chapter_title : "");
    char sm_text[96];
    size_t title_len = wr_utf8_prefix(title, 20);
    size_t sm_len = 0;
    for (size_t i = 0; i < title_len; ++i) {
        if ((unsigned char)title[i] >= 0x20) sm_text[sm_len++] = title[i];
    }
    sm_text[sm_len] = '\0';
    char sm_json[128], sm_url[256];
    wr_buf_t jb;
    buf_init(&jb, sm_json, sizeof(sm_json));
    if (!json_escape(sm_text, sm_len, &jb)) return false;
    if (wr_url_encode(sm_text, sm_url, sizeof(sm_url)) == (size_t)-1) return false;

    char sg[65] = "";
    if (p->report) {
        char source[160];
        int n = snprintf(source, sizeof(source), "%llu%u%s", (unsigned long long)p->ts, (unsigned)p->rn, token);
        if (n <= 0 || (size_t)n >= sizeof(source)) return false;
        wr_sha256_hex(source, (size_t)n, sg);
    }

    // 签名覆盖除 s 以外的全部字段，键按字典序，值用 URL 编码。
    // The signature covers every field except s, keys in lexical order, values URL-encoded.
    char ps[WR_ID_MAX * 3];
    if (wr_url_encode(p->psvts, ps, sizeof(ps)) == (size_t)-1) return false;
    char query[WR_BODY_MAX], signature[17];
    wr_buf_t q;
    buf_init(&q, query, sizeof(query));
    buf_str(&q, "appId=");
    buf_str(&q, app);
    buf_str(&q, "&b=");
    buf_str(&q, book);
    buf_str(&q, "&c=");
    buf_str(&q, chapter);
    buf_str(&q, "&ci=");
    buf_u64(&q, p->chapter_idx);
    buf_str(&q, "&co=");
    buf_u64(&q, p->chapter_offset);
    buf_str(&q, "&ct=");
    buf_u64(&q, p->now);
    buf_str(&q, "&pc=");
    buf_str(&q, pc);
    buf_str(&q, "&pr=");
    buf_u64(&q, progress);
    buf_str(&q, "&ps=");
    buf_str(&q, ps);
    if (p->report) {
        buf_str(&q, "&rn=");
        buf_u64(&q, p->rn);
        if (p->rt) {
            buf_str(&q, "&rt=");
            buf_u64(&q, p->rt);
        }
        buf_str(&q, "&sg=");
        buf_str(&q, sg);
    }
    buf_str(&q, "&sm=");
    buf_str(&q, sm_url);
    if (p->report) {
        buf_str(&q, "&ts=");
        buf_u64(&q, p->ts);
    }
    if (!q.ok || !wr_sign_query(query, signature, sizeof(signature))) return false;

    wr_buf_t b;
    buf_init(&b, out, out_size);
    buf_str(&b, "{\"appId\":\"");
    buf_str(&b, app);
    buf_str(&b, "\",\"b\":\"");
    buf_str(&b, book);
    buf_str(&b, "\",\"c\":\"");
    buf_str(&b, chapter);
    buf_str(&b, "\",\"ci\":");
    buf_u64(&b, p->chapter_idx);
    buf_str(&b, ",\"co\":");
    buf_u64(&b, p->chapter_offset);
    buf_str(&b, ",\"sm\":\"");
    buf_str(&b, sm_json);
    buf_str(&b, "\",\"pr\":");
    buf_u64(&b, progress);
    buf_str(&b, ",\"ct\":");
    buf_u64(&b, p->now);
    buf_str(&b, ",\"ps\":\"");
    buf_str(&b, p->psvts);
    buf_str(&b, "\",\"pc\":\"");
    buf_str(&b, pc);
    buf_ch(&b, '"');
    if (p->report && p->rt) {
        buf_str(&b, ",\"rt\":");
        buf_u64(&b, p->rt);
    }
    if (p->report) {
        buf_str(&b, ",\"ts\":");
        buf_u64(&b, p->ts);
        buf_str(&b, ",\"rn\":");
        buf_u64(&b, p->rn);
        buf_str(&b, ",\"sg\":\"");
        buf_str(&b, sg);
        buf_ch(&b, '"');
    }
    buf_str(&b, ",\"s\":\"");
    buf_str(&b, signature);
    buf_str(&b, "\"}");
    return b.ok;
}

/* ---- 分片解码 / Shard decoding ---- */

size_t wr_swap_positions(size_t encoded_length, const uint8_t* tail, size_t tail_len, uint32_t out[10]) {
    if (!out || encoded_length < 4) return 0;
    if (encoded_length < 11) {
        out[0] = 0;
        out[1] = 2;
        return 2;
    }
    size_t expected_tail = (encoded_length + 9) / 10;
    if (expected_tail > 4) expected_tail = 4;
    if (!tail || tail_len != expected_tail) return 0;

    // 尾部字节倒序，每个字节按位展开成 4 的幂之和，再拼成十进制串。
    // Tail bytes in reverse; each byte becomes a sum of powers of four by bit, joined as decimal digits.
    char decimal[64];
    size_t decimal_len = 0;
    for (size_t i = tail_len; i > 0; --i) {
        uint8_t value = tail[i - 1];
        uint32_t transformed = 0;
        for (uint8_t bit = 0; bit < 8; ++bit) {
            if ((value >> bit) & 1u) transformed += 1u << (2u * bit);
        }
        int written = snprintf(decimal + decimal_len, sizeof(decimal) - decimal_len, "%u", (unsigned)transformed);
        if (written <= 0 || (size_t)written >= sizeof(decimal) - decimal_len) return 0;
        decimal_len += (size_t)written;
    }

    size_t modulus = encoded_length - expected_tail - 2;
    if (modulus == 0) return 0;
    size_t step = 1;
    for (size_t v = modulus; v >= 10; v /= 10) ++step;
    size_t count = 0;
    for (size_t i = 0; count < 10 && i + step < decimal_len; i += step) {
        // 每对起点错开一位读取，共借用一位数字。
        // Each pair start reads one digit into the next field.
        uint32_t first = 0, second = 0;
        for (size_t k = 0; k < step; ++k) {
            char c1 = decimal[i + k], c2 = decimal[i + 1 + k];
            if (c1 < '0' || c1 > '9' || c2 < '0' || c2 > '9') return 0;
            first = first * 10 + (uint32_t)(c1 - '0');
            second = second * 10 + (uint32_t)(c2 - '0');
        }
        out[count++] = first % modulus;
        out[count++] = second % modulus;
    }
    return count;
}

static int b64_value(uint8_t c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

bool wr_b64url_decode(const uint8_t* in, size_t len, uint8_t* out, size_t cap, size_t* out_len) {
    if ((!in && len) || !out || !out_len) return false;
    uint8_t quartet[4];
    size_t ql = 0, n = 0;
    for (size_t i = 0; i < len; ++i) {
        int value = b64_value(in[i]);
        if (value < 0) continue;
        quartet[ql++] = (uint8_t)value;
        if (ql == 4) {
            if (n + 3 > cap) return false;
            out[n++] = (uint8_t)((quartet[0] << 2) | (quartet[1] >> 4));
            out[n++] = (uint8_t)((quartet[1] << 4) | (quartet[2] >> 2));
            out[n++] = (uint8_t)((quartet[2] << 6) | quartet[3]);
            ql = 0;
        }
    }
    if (ql == 1) return false;
    if (ql == 2) {
        if (n + 1 > cap) return false;
        out[n++] = (uint8_t)((quartet[0] << 2) | (quartet[1] >> 4));
    } else if (ql == 3) {
        if (n + 2 > cap) return false;
        out[n++] = (uint8_t)((quartet[0] << 2) | (quartet[1] >> 4));
        out[n++] = (uint8_t)((quartet[1] << 4) | (quartet[2] >> 2));
    }
    *out_len = n;
    return true;
}

static bool is_space(uint8_t c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\v' || c == '\f' || c == '\r';
}

bool wr_find_json_string(const uint8_t* data, size_t len, const char* key, char* out, size_t out_size) {
    if ((!data && len) || !key || !key[0] || !out || out_size < 2) return false;
    out[0] = '\0';
    enum { SEARCH_KEY, EXPECT_COLON, EXPECT_QUOTE, READ_VALUE, COMPLETE, INVALID } state = SEARCH_KEY;
    size_t key_len = strlen(key);
    size_t key_offset = 0; // SEARCH_KEY 下 1 表示刚读到开引号。
                            // Under SEARCH_KEY, 1 means the opening quote was just read.
    size_t value_len = 0;
    for (size_t i = 0; i < len && state != COMPLETE && state != INVALID; ++i) {
        uint8_t value = data[i];
        switch (state) {
            case SEARCH_KEY:
                if (key_offset == 0) {
                    if (value == '"') key_offset = 1;
                } else {
                    size_t key_index = key_offset - 1;
                    uint8_t expected = key_index < key_len ? (uint8_t)key[key_index] : (uint8_t)'"';
                    if (value == expected) {
                        ++key_offset;
                        if (key_offset == key_len + 2) state = EXPECT_COLON;
                    } else {
                        key_offset = value == '"' ? 1 : 0;
                    }
                }
                break;
            case EXPECT_COLON:
                if (is_space(value)) break;
                if (value == ':') {
                    state = EXPECT_QUOTE;
                } else {
                    state = SEARCH_KEY;
                    key_offset = value == '"' ? 1 : 0;
                }
                break;
            case EXPECT_QUOTE:
                if (is_space(value)) break;
                if (value == '"') {
                    value_len = 0;
                    state = READ_VALUE;
                } else {
                    state = SEARCH_KEY;
                    key_offset = value == '"' ? 1 : 0;
                }
                break;
            case READ_VALUE:
                if (value == '"') {
                    if (value_len == 0) {
                        state = INVALID;
                    } else {
                        out[value_len] = '\0';
                        state = COMPLETE;
                    }
                } else if ((value >= 'A' && value <= 'Z') || (value >= 'a' && value <= 'z') ||
                           (value >= '0' && value <= '9') || value == '-' || value == '_') {
                    if (value_len + 1 < out_size) out[value_len++] = (char)value;
                    else state = INVALID;
                } else {
                    state = INVALID;
                }
                break;
            default:
                break;
        }
    }
    if (state == INVALID) out[0] = '\0';
    return state == COMPLETE;
}

static int hex_value(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool wr_is_hex(const char* s, size_t n) {
    if (!s) return false;
    for (size_t i = 0; i < n; ++i) {
        if (hex_value(s[i]) < 0) return false;
    }
    return true;
}

bool wr_shard_valid(const uint8_t* shard, size_t len) {
    if (!shard || len <= 32) return false;
    char actual[33];
    wr_md5_hex(shard + 32, len - 32, actual);
    for (size_t i = 0; i < 32; ++i) {
        int expected = hex_value((char)shard[i]);
        if (expected < 0 || expected != hex_value(actual[i])) return false;
    }
    return true;
}

bool wr_decode_shards(
    const uint8_t* const shards[], const size_t lens[], size_t count, uint8_t* out, size_t cap, size_t* out_len
) {
    if (!shards || !lens || !out || !out_len || count == 0) return false;
    size_t total = 0;
    for (size_t i = 0; i < count; ++i) {
        if (!shards[i] || lens[i] <= 32 || !wr_shard_valid(shards[i], lens[i])) return false;
        total += lens[i] - 32;
    }
    // 拼接后丢弃首字符，所以只需 total-1 字节。
    // The first character of the join is dropped, so total-1 bytes suffice.
    if (total < 2 || total - 1 > cap) return false;
    size_t n = 0;
    bool skip_first = true;
    for (size_t i = 0; i < count; ++i) {
        const uint8_t* body = shards[i] + 32;
        size_t len = lens[i] - 32;
        size_t offset = skip_first ? 1 : 0;
        skip_first = false;
        memcpy(out + n, body + offset, len - offset);
        n += len - offset;
    }

    // 先交换的字符后换回去：从最后一对起逆序还原。
    // Undo swaps from the last pair backwards, since later swaps happened on top.
    size_t tail_len = (n + 9) / 10;
    if (tail_len > 4) tail_len = 4;
    uint32_t positions[10];
    size_t pair_count = wr_swap_positions(n, out + n - tail_len, tail_len, positions);
    if (pair_count == 0 || (pair_count & 1u)) return false;
    for (size_t pair = pair_count; pair >= 2; pair -= 2) {
        for (int delta = 1; delta >= 0; --delta) {
            size_t left = positions[pair - 1] + (size_t)delta;
            size_t right = positions[pair - 2] + (size_t)delta;
            if (left >= n || right >= n) continue;
            uint8_t tmp = out[left];
            out[left] = out[right];
            out[right] = tmp;
        }
        if (pair == 2) break;
    }
    return wr_b64url_decode(out, n, out, cap, out_len);
}
