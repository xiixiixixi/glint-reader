/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 协议核心的主机单元测试：只在电脑上编译运行，不进固件。
 * Host unit tests for the protocol core. Built and run on a computer only.
 *
 * 在主机上运行 make test。所有样本均为合成数据。
 * Run make test on the host. All fixtures are synthetic.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/stat.h>
#include <unistd.h>

#include "cJSON.h"
#include "weread_client.h"
#include "wr_crypto.h"
#include "wr_mem.h"
#include "wr_parse.h"
#include "wr_proto.h"
#include "wr_store.h"
#include "wr_text.h"

#include "test_vectors.h"

static int s_total, s_failed;

#define CHECK(cond) \
    do { \
        ++s_total; \
        if (!(cond)) { \
            ++s_failed; \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        } \
    } while (0)

#define CHECK_STR(actual, expected) \
    do { \
        ++s_total; \
        if (strcmp((actual), (expected)) != 0) { \
            ++s_failed; \
            fprintf(stderr, "FAIL %s:%d:\n  actual   %s\n  expected %s\n", __FILE__, __LINE__, (actual), (expected)); \
        } \
    } while (0)

static void lcg_bytes(uint8_t* out, size_t len) {
    uint32_t x = 12345;
    for (size_t i = 0; i < len; ++i) {
        x = x * 1103515245u + 12345u;
        out[i] = (uint8_t)(x >> 16);
    }
}

/* ---- 哈希 / Hashes ---- */

static void test_hash(void) {
    uint8_t buf[65536];
    lcg_bytes(buf, sizeof(buf));
    for (size_t i = 0; i < sizeof(k_hash_vectors) / sizeof(k_hash_vectors[0]); ++i) {
        const wr_hash_vector_t* v = &k_hash_vectors[i];
        char md5[33], sha[65];
        wr_md5_hex(buf, v->len, md5);
        wr_sha256_hex(buf, v->len, sha);
        CHECK_STR(md5, v->md5);
        CHECK_STR(sha, v->sha256);
    }
    // 分块喂入与一次喂入结果相同。/ Feeding in pieces matches a single pass.
    wr_md5_t m;
    wr_sha256_t s;
    uint8_t d1[16], d2[32];
    char a[33], b[65], a2[33], b2[65];
    wr_md5_init(&m);
    wr_sha256_init(&s);
    for (size_t off = 0; off < 1000; off += 37) {
        size_t n = 1000 - off < 37 ? 1000 - off : 37;
        wr_md5_update(&m, buf + off, n);
        wr_sha256_update(&s, buf + off, n);
    }
    wr_md5_final(&m, d1);
    wr_sha256_final(&s, d2);
    wr_hex(d1, 16, a);
    wr_hex(d2, 32, b);
    wr_md5_hex(buf, 1000, a2);
    wr_sha256_hex(buf, 1000, b2);
    CHECK_STR(a, a2);
    CHECK_STR(b, b2);
}

/* ---- ID、签名、编码 / IDs, signing, encoding ---- */

static void test_ids(void) {
    static const struct { const char* in; const char* out; } vectors[] = {
        {"31415926", "e993277071df5e76e99867f"},
        {"2", "c81322c012c81e728d9d180"},
        {"119", "07e323f027707e1cd7dc674"},
        {"0", "cfc32da010cfcd208495488"},
        {"FAKE_DOC_ID", "70542891646414b455f444f435f4944d5a"},
        {"246824682468", "f2b324f07eb63eeag031d4a6e"},
        {"abc", "900427206616263900156d7"},
        {"a", "0cc426102610cc175b9c64e"},
        {"123456789012345678", "9ef32160775bcd15g06bc614e136"},
        {"99999999999999999999999999999999", "60e32b2083b9ac9ffg083b9ac9ffg083b9ac9ffg051869ffc6"},
        {"MP_WXS_abc", "6f542c8144d505f5758535f616263229"},
    };
    char out[WR_ID_MAX];
    for (size_t i = 0; i < sizeof(vectors) / sizeof(vectors[0]); ++i) {
        CHECK(wr_encode_id(vectors[i].in, out, sizeof(out)));
        CHECK_STR(out, vectors[i].out);
    }
    CHECK(!wr_encode_id("", out, sizeof(out)));
    CHECK(!wr_encode_id("111111111111111111111111111111111", out, sizeof(out)));
    CHECK(!wr_encode_id("31415926", out, 8));

    static const struct { const char* in; const char* out; } signs[] = {
        {"", "2a0a2a0a"},
        {"a", "2a0a2a0a"},
        {"ab", "2a0a2b88"},
        {"abc", "2a0a2a50"},
        {"abcd", "2a0a2dbc"},
        {"b=e993277071df5e76e99867f&c=8f132430178f14e45fce0f7&ct=1609459200&pc=0a3329307997d700g010146&prevChapter=false&ps=fixture-ticket-a&r=15129&sc=1&st=0", "78808fd0"},
        {"appId=synthetic&co=42&pr=5", "a5930586"},
        {"sm=%E6%A0%B7%E4%BE%8B", "2c18db4a"},
    };
    char sig[17];
    for (size_t i = 0; i < sizeof(signs) / sizeof(signs[0]); ++i) {
        CHECK(wr_sign_query(signs[i].in, sig, sizeof(sig)));
        CHECK_STR(sig, signs[i].out);
    }

    char app[WR_APP_ID_MAX];
    CHECK(wr_web_app_id(WR_USER_AGENT, app, sizeof(app)));
    CHECK_STR(app, "wb115321887466h529830856");

    char enc[64];
    CHECK(wr_url_encode("A-z_~.9 !~*'()中", enc, sizeof(enc)) == 35);
    CHECK_STR(enc, "A-z_~.9%20%21~%2A%27%28%29%E4%B8%AD");
    CHECK(wr_url_encode("中", enc, 7) == (size_t)-1);
    CHECK(wr_utf8_prefix("中文abc", 2) == 6);
    CHECK(wr_utf8_prefix("中文abc", 0) == 0);
    CHECK(wr_utf8_prefix("中文abc", 9) == 9);
    CHECK(wr_utf8_prefix("\xff\xfe", 2) == 0);
    CHECK(wr_has_usable_pclts("x") && !wr_has_usable_pclts("0") && !wr_has_usable_pclts("") &&
          !wr_has_usable_pclts(NULL));
    CHECK(wr_safe_token("a-b_9") && !wr_safe_token("a b") && !wr_safe_token("") && !wr_safe_token(NULL));
}

/* ---- 请求体 / Request bodies ---- */

// 从请求体的字段独立重算签名，核对 s。/ Recompute the signature from body fields and compare with s.
static bool verify_read_signature(const char* body) {
    cJSON* json = cJSON_Parse(body);
    if (!json) return false;
    static const char* const k_keys[] = {"appId", "b",  "c",  "ci", "co", "ct", "pc", "pr",
                                         "ps",     "rn", "rt", "sg", "sm", "ts"};
    char query[2048];
    size_t n = 0;
    bool ok = true;
    for (size_t i = 0; i < sizeof(k_keys) / sizeof(k_keys[0]) && ok; ++i) {
        const cJSON* item = cJSON_GetObjectItemCaseSensitive(json, k_keys[i]);
        if (!item) continue;
        char value[512], encoded[1536];
        if (cJSON_IsString(item)) snprintf(value, sizeof(value), "%s", item->valuestring);
        else snprintf(value, sizeof(value), "%.0f", item->valuedouble);
        size_t e = wr_url_encode(value, encoded, sizeof(encoded));
        if (e == (size_t)-1) {
            ok = false;
            break;
        }
        n += (size_t)snprintf(query + n, sizeof(query) - n, "%s%s=%s", n ? "&" : "", k_keys[i], encoded);
    }
    char sig[17];
    cJSON* s_item = cJSON_GetObjectItemCaseSensitive(json, "s");
    ok = ok && wr_sign_query(query, sig, sizeof(sig)) && cJSON_IsString(s_item) && strcmp(sig, s_item->valuestring) == 0;
    if (!ok) fprintf(stderr, "  verify query=%s\n  sig=%s body_s=%s\n", query, sig,
                     cJSON_IsString(s_item) ? s_item->valuestring : "(none)");
    cJSON_Delete(json);
    return ok;
}

static void test_bodies(void) {
    char body[WR_BODY_MAX];
    // Fixed request bodies for synthetic inputs, independently calculated with Python's hashlib.
    CHECK(wr_build_content_body("31415926", "7", "fixture-ticket-a", 1609459200, 123, body, sizeof(body)));
    CHECK_STR(body,
              "{\"b\":\"e993277071df5e76e99867f\",\"c\":\"8f132430178f14e45fce0f7\",\"r\":15129,"
              "\"ct\":1609459200,\"ps\":\"fixture-ticket-a\",\"pc\":\"0a3329307997d700g010146\","
              "\"sc\":1,\"prevChapter\":\"false\",\"st\":0,\"s\":\"78808fd0\"}");
    CHECK(!wr_build_content_body("", "7", "fixture-ticket-a", 1609459200, 1, body, sizeof(body)));
    CHECK(!wr_build_content_body("31415926", "7", "fixture-ticket-a", 0, 1, body, sizeof(body)));

    wr_read_params_t p = {
        .book_id = "31415926", .chapter_uid = "10", .chapter_title = "第十章 样例",
        .psvts = "fixture-ticket-a", .token = "sample-reader-key", .user_agent = "Glint Fixture",
        .chapter_idx = 10, .chapter_offset = 128, .progress = 3, .now = 1609459200,
        .ts = 1609459200000ull, .rn = 321, .rt = 30, .report = true,
    };
    CHECK(wr_build_read_body(&p, body, sizeof(body)));
    CHECK_STR(body,
              "{\"appId\":\"wb57h1113937015\",\"b\":\"e993277071df5e76e99867f\","
              "\"c\":\"d3d322001ad3d9446802347\",\"ci\":10,\"co\":128,\"sm\":\"第十章 样例\",\"pr\":3,"
              "\"ct\":1609459200,\"ps\":\"fixture-ticket-a\",\"pc\":\"0a3329307997d700g010146\","
              "\"rt\":30,\"ts\":1609459200000,\"rn\":321,"
              "\"sg\":\"27d03bde8023f01c609ca11df68a7285d3816b09f009d6cb54272d2eabcb2a49\","
              "\"s\":\"ab6e9fd2\"}");
    CHECK(verify_read_signature(body));

    p.psvts = "fixture-ticket-b";
    p.pclts = "fixture-clock-b";
    p.chapter_title = "题";
    p.chapter_idx = 1;
    p.chapter_offset = 0;
    p.progress = 0;
    p.ts = 1609459201234ull;
    p.rn = 999;
    p.rt = 5;
    CHECK(wr_build_read_body(&p, body, sizeof(body)));
    CHECK_STR(body,
              "{\"appId\":\"wb57h1113937015\",\"b\":\"e993277071df5e76e99867f\","
              "\"c\":\"d3d322001ad3d9446802347\",\"ci\":1,\"co\":0,\"sm\":\"题\",\"pr\":0,\"ct\":1609459200,"
              "\"ps\":\"fixture-ticket-b\",\"pc\":\"fixture-clock-b\",\"rt\":5,\"ts\":1609459201234,"
              "\"rn\":999,"
              "\"sg\":\"76b6ef3f52e5f3e70e5d8f3239c4ee4d00b8c2d717f72ce4c7a385b80e69935e\","
              "\"s\":\"5fa9fe92\"}");
    CHECK(verify_read_signature(body));
    // 进书登记不带 ts/rn/sg/rt。/ Entering a reader carries no ts/rn/sg/rt.
    p.report = false;
    p.pclts = "0";
    p.chapter_title = "说\"引号\"与\\反斜杠\"\n\r\t";
    CHECK(wr_build_read_body(&p, body, sizeof(body)));
    CHECK(verify_read_signature(body));
    CHECK(strstr(body, "\"ts\":") == NULL && strstr(body, "\"rt\":") == NULL);
    CHECK(strstr(body, "\\\"引号\\\"") != NULL && strstr(body, "\\\\反斜杠") != NULL);
    CHECK(strstr(body, "\n") == NULL && strstr(body, "\r") == NULL);
    CHECK(strstr(body, "\"pc\":\"0\"") == NULL);

    // 只同步位置：保留签名字段，但不加时长。/ A position-only sync is signed and adds no reading time.
    p.report = true;
    p.rt = 0;
    CHECK(wr_build_read_body(&p, body, sizeof(body)) && verify_read_signature(body));
    CHECK(strstr(body, "\"rt\":") == NULL && strstr(body, "\"sg\":") != NULL);

    // 超过 20 个码点的章名截到 20 个。/ Titles longer than 20 code points are cut at 20.
    static const char long_title[] = "一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十";
    p.report = true;
    p.chapter_title = long_title;
    CHECK(wr_build_read_body(&p, body, sizeof(body)));
    CHECK(strstr(body, "\"sm\":\"一二三四五六七八九十一二三四五六七八九十\"") != NULL);
    CHECK(verify_read_signature(body));
    CHECK(!wr_build_read_body(&p, body, 40));
}

/* ---- 分片 / Shards ---- */

static void b64url_encode(const uint8_t* in, size_t len, char* out) {
    static const char k_alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    size_t n = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        int have = 1;
        if (i + 1 < len) {
            v |= (uint32_t)in[i + 1] << 8;
            have = 2;
        }
        if (i + 2 < len) {
            v |= in[i + 2];
            have = 3;
        }
        out[n++] = k_alphabet[(v >> 18) & 63];
        out[n++] = k_alphabet[(v >> 12) & 63];
        if (have > 1) out[n++] = k_alphabet[(v >> 6) & 63];
        if (have > 2) out[n++] = k_alphabet[v & 63];
    }
    out[n] = '\0';
}

// 正向执行一次编码：base64url、字符交换、加首字符、按分片加 MD5 前缀。
// Run the encoding forward: base64url, swaps, leading character, MD5-prefixed shards.
static size_t encode_shards(const char* plain, size_t plain_len, size_t parts, uint8_t** shards, size_t* lens) {
    size_t cap = (plain_len + 2) / 3 * 4 + 2;
    char* encoded = (char*)malloc(cap);
    b64url_encode((const uint8_t*)plain, plain_len, encoded);
    size_t n = strlen(encoded);
    if (n >= 11) {
        size_t tail_len = (n + 9) / 10 > 4 ? 4 : (n + 9) / 10;
        uint32_t pos[10];
        size_t count = wr_swap_positions(n, (const uint8_t*)encoded + n - tail_len, tail_len, pos);
        if (count == 0) {
            free(encoded);
            return 0;
        }
        for (size_t pair = 2; pair <= count; pair += 2) {
            for (int delta = 0; delta <= 1; ++delta) {
                size_t a = pos[pair - 1] + (size_t)delta, b = pos[pair - 2] + (size_t)delta;
                if (a < n && b < n) {
                    char t = encoded[a];
                    encoded[a] = encoded[b];
                    encoded[b] = t;
                }
            }
        }
    } else if (n >= 4) {
        // 不足 11 字节时固定交换 (0,2) 与 (1,3)。
        // Below 11 bytes the swaps are always (0,2) and (1,3).
        char t = encoded[0];
        encoded[0] = encoded[2];
        encoded[2] = t;
        t = encoded[1];
        encoded[1] = encoded[3];
        encoded[3] = t;
    }
    char* joined = (char*)malloc(n + 2);
    joined[0] = 'X';
    memcpy(joined + 1, encoded, n + 1);
    free(encoded);
    size_t total = n + 1;
    if (parts > total) parts = total;
    for (size_t i = 0; i < parts; ++i) {
        size_t start = i * total / parts, end = (i + 1) * total / parts;
        lens[i] = end - start + 32;
        shards[i] = (uint8_t*)malloc(lens[i] + 1);
        char md5[33];
        wr_md5_hex(joined + start, end - start, md5);
        for (size_t k = 0; k < 32; ++k) shards[i][k] = (uint8_t)(md5[k] >= 'a' ? md5[k] - 32 : md5[k]);
        memcpy(shards[i] + 32, joined + start, end - start);
    }
    free(joined);
    return parts;
}

static void test_shards(void) {
    static const uint8_t tail[] = {'T', 'e', 's', 't'};
    uint32_t pos[10];
    // 用固定的测试字符和长度验证交换位置。
    // Known positions for an artificial encoded length and tail.
    CHECK(wr_swap_positions(8192, tail, sizeof(tail), pos) == 6);
    CHECK(pos[0] == 5392 && pos[1] == 3925 && pos[2] == 5381 && pos[3] == 3815 && pos[4] == 5137 && pos[5] == 1374);
    CHECK(wr_swap_positions(10, NULL, 0, pos) == 2 && pos[0] == 0 && pos[1] == 2);
    CHECK(wr_swap_positions(3, NULL, 0, pos) == 0);
    CHECK(wr_swap_positions(20, tail, 4, pos) == 0);

    uint8_t decoded[64];
    size_t decoded_len = 0;
    CHECK(wr_b64url_decode((const uint8_t*)"PD94bWw", 7, decoded, sizeof(decoded), &decoded_len) && decoded_len == 5);
    CHECK(memcmp(decoded, "<?xml", 5) == 0);
    // '-''_' 是 base64url 字符，'*' 被忽略。/ '-' and '_' are base64url symbols; '*' is ignored.
    CHECK(wr_b64url_decode((const uint8_t*)"PD9-4bWw", 8, decoded, sizeof(decoded), &decoded_len) && decoded_len == 6);
    CHECK(wr_b64url_decode((const uint8_t*)"PD9-4bWw_*A", 12, decoded, sizeof(decoded), &decoded_len) && decoded_len == 7);
    CHECK(!wr_b64url_decode((const uint8_t*)"PD9-4bW*w_", 10, decoded, sizeof(decoded), &decoded_len));
    CHECK(wr_b64url_decode((const uint8_t*)"PD94", 4, decoded, 4, &decoded_len) && decoded_len == 3);
    CHECK(!wr_b64url_decode((const uint8_t*)"PD94", 4, decoded, 2, &decoded_len));

    // 编码后不足 4 个字符时没有交换位置可算，真实章节远大于此。
    // Fewer than four encoded characters leave no swap positions; real chapters are far larger.
    char plain[9000];
    for (size_t len = 3; len <= 8000; len = len < 40 ? len + 1 : len + 197) {
        for (size_t i = 0; i < len; ++i) plain[i] = (char)('a' + (i * 7 + len) % 26);
        for (size_t parts = 2; parts <= 3; ++parts) {
            uint8_t* shards[3] = {0};
            size_t lens[3] = {0};
            CHECK(encode_shards(plain, len, parts, shards, lens) == parts);
            size_t total = lens[0] + lens[1] + lens[2] - 32 * parts;
            uint8_t* out = (uint8_t*)malloc(total + 1);
            size_t out_len = 0;
            bool ok = wr_decode_shards((const uint8_t* const*)shards, lens, parts, out, total, &out_len);
            if (!ok || out_len != len || memcmp(out, plain, len) != 0) {
                ++s_failed;
                fprintf(stderr, "FAIL shard round-trip len=%zu parts=%zu ok=%d out_len=%zu\n", len, parts, ok, out_len);
            }
            ++s_total;
            // 破坏一个字节后校验必须失败。/ Corrupting one byte must fail validation.
            shards[0][lens[0] - 1] ^= 1;
            CHECK(!wr_decode_shards((const uint8_t* const*)shards, lens, parts, out, total, &out_len));
            free(out);
            for (size_t k = 0; k < parts; ++k) free(shards[k]);
        }
    }
}

static void test_find_json_string(void) {
    static const char text[] =
        "x{\"a\":\"psvts\"}\"psvts\": \"abc123-XYZ_9\", \"pclts\":0, \"token\":\"\",\"pclts\":\"\""
        " \"u\":\"\\\"psvts\\\":\\\"nope\\\"\" \"empty\":\"\"";
    char out[WR_TOKEN_MAX];
    CHECK(wr_find_json_string((const uint8_t*)text, sizeof(text) - 1, "psvts", out, sizeof(out)));
    CHECK_STR(out, "abc123-XYZ_9");
    CHECK(!wr_find_json_string((const uint8_t*)text, sizeof(text) - 1, "pclts", out, sizeof(out)));
    CHECK(!wr_find_json_string((const uint8_t*)text, sizeof(text) - 1, "token", out, sizeof(out)));
    CHECK(!wr_find_json_string((const uint8_t*)text, sizeof(text) - 1, "missing", out, sizeof(out)));
    // 跨块喂入：把同一段数据按任意位置切开，结果不变。
    // Feeding across chunk boundaries gives the same result wherever the split falls.
    static const char page[] = "<script>window.__INITIAL_STATE__={\"reader\":{\"psvts\":\"fixture-ticket-a\"}};</script>";
    CHECK(wr_find_json_string((const uint8_t*)page, sizeof(page) - 1, "psvts", out, sizeof(out)));
    CHECK_STR(out, "fixture-ticket-a");
    CHECK(wr_find_json_string((const uint8_t*)page, sizeof(page) - 1, "psvts", out, 12) == false);
}

/* ---- 文本 / Text ---- */

static void test_text(void) {
    static const char xhtml[] =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?><!DOCTYPE html><html xmlns=\"x\"><head><title>书名</title>"
        "<style>p{}</style></head><body>\n  <h2 id=\"t\">标题一</h2>\n\n  <p class=\"zw\">第一段<em>强调</em>文字&amp;符号&lt;t&gt;"
        "&#20013;&#x6587;&nbsp;&hellip;&unknown; 结束</p>\n  <ul><li>条目一</li><li>条目<b>二</b></li></ul>\n"
        "  <p>行一<br/>行二</p>\n  <p><img src=\"a.png\"/>图后</p>\n  <p><ruby>汉<rt>hàn</rt></ruby>字<script>bad()"
        "</script></p>\n  <div class=\"qqreader-footnote\">注1内容</div>\n  <!-- 注释 -->\n</body></html>";
    static const char expected[] =
        "标题一\n"
        "　　第一段强调文字&符号<t>中文…&unknown; 结束\n"
        "　　· 条目一\n"
        "　　· 条目二\n"
        "　　行一\n"
        "行二\n"
        "　　［图片］图后\n"
        "　　汉字\n"
        "　　注1内容\n";
    char out[2048];
    size_t n = wr_xhtml_to_text(xhtml, sizeof(xhtml) - 1, out, sizeof(out));
    CHECK(n == sizeof(expected) - 1);
    CHECK_STR(out, expected);
    CHECK(wr_xhtml_to_text(xhtml, sizeof(xhtml) - 1, out, 20) == 0);
    CHECK(wr_utf16_length("\xf0\x9f\x98\x80" "a\xc3\xa9", 6) == 4);
    CHECK(wr_utf16_length("中文", 6) == 2);

    static const char raw[] = "\xef\xbb\xbf" "第一行\r\n\r\n　　第二行  \n\n第三行\r第四行\n   \n";
    static const char normalized[] = "第一行\n　　第二行\n第三行\n第四行\n";
    char text[128];
    CHECK(wr_txt_normalize(raw, sizeof(raw) - 1, text, sizeof(text)) == sizeof(normalized) - 1);
    CHECK_STR(text, normalized);
    CHECK(wr_txt_normalize(raw, sizeof(raw) - 1, text, 8) == 0);
}

/* ---- JSON 解析 / JSON parsing ---- */


static void test_parse(void) {
    static const char k_uid[] = "{\"uid\":\"00000000-0000-4000-8000-000000000001\"}";
    static const char k_uid_missing[] = "{\"errCode\":-1}";
    static const char k_login_ok[] = "{\"succeed\":1,\"webLoginVid\":\"31415\",\"accessToken\":\"tok_abc\"}";
    static const char k_login_wait[] = "{\"succ\":0,\"logicCode\":\"LOGIN_TIMEOUT\"}";
    static const char k_login_expired[] = "{\"errCode\":-2012,\"errMsg\":\"登录超时\"}";
    static const char k_no_user[] = "{\"errCode\":-2010,\"errMsg\":\"用户不存在\",\"errLog\":\"test-error-log\",\"info\":\"\"}";
    static const char k_code_text[] = "{\"errcode\":\"-2012\"}";
    static const char k_content[] = "{\"bookId\":\"9\",\"content\":\"晨光落在窗台。\\r\\n　　小猫打了个哈欠。\"}";
    static const char k_content_empty[] = "{\"bookId\":\"9\",\"content\":\"\"}";
    static const char k_content_text[] = "晨光落在窗台。\r\n　　小猫打了个哈欠。";
    static const char k_no_state[] = "<html>no state</html>";
    static const char k_cut_state[] = "window.__INITIAL_STATE__={\"reader\":";

    int err = 0;
    char uid[64];
    wr_login_info_t info;

    CHECK(wr_parse_login_uid(k_uid, sizeof(k_uid) - 1, uid, sizeof(uid)));
    CHECK_STR(uid, "00000000-0000-4000-8000-000000000001");
    CHECK(!wr_parse_login_uid(k_uid_missing, sizeof(k_uid_missing) - 1, uid, sizeof(uid)));
    CHECK(wr_parse_login_info(k_login_ok, sizeof(k_login_ok) - 1, &info));
    CHECK(info.parsed && info.succeed && !strcmp(info.vid, "31415") && !strcmp(info.token, "tok_abc"));
    CHECK(wr_parse_login_info(k_login_wait, sizeof(k_login_wait) - 1, &info));
    CHECK(info.parsed && !info.succeed && !strcmp(info.logic_code, "LOGIN_TIMEOUT"));
    CHECK(wr_parse_login_info(k_login_expired, sizeof(k_login_expired) - 1, &info));
    CHECK(info.parsed && !info.succeed && info.err_code == -2012);
    CHECK(!wr_parse_login_info("<html>", 6, &info) && !info.parsed);

    CHECK(wr_json_error_code(k_no_user, sizeof(k_no_user) - 1, &err) && err == -2010);
    CHECK(wr_json_error_code(k_code_text, sizeof(k_code_text) - 1, &err) && err == -2012);
    CHECK(!wr_json_error_code("4D118A404955448D5064ADA578EC0994", 32, &err));
    CHECK(wr_is_empty_object("  {}\n", 5) && wr_is_empty_object("{}", 2));
    CHECK(!wr_is_empty_object("{\"a\":1}", 7) && !wr_is_empty_object("{", 1) && !wr_is_empty_object("", 0));

    wr_shelf_book_t* books = NULL;
    size_t count = 0;
    static const char shelf[] =
        "{\"errCode\":0,\"books\":[{\"bookId\":\"1\",\"title\":\"甲\",\"author\":\"A\",\"cover\":\"u\","
        "\"readUpdateTime\":1700000001},{\"bookId\":2,\"title\":\"乙\",\"author\":\"B\"}],\"bookProgress\":"
        "[{\"bookId\":\"2\",\"progress\":12.5,\"chapterUid\":33,\"chapterIdx\":3,\"chapterOffset\":456,"
        "\"updateTime\":1700000002}]}";
    CHECK(wr_parse_shelf(shelf, sizeof(shelf) - 1, &books, &count) && count == 2);
    if (books) {
        CHECK_STR(books[0].book_id, "1");
        CHECK(books[0].read_update_time == 1700000001 && books[0].progress == 101);
        CHECK_STR(books[1].book_id, "2");
        CHECK(books[1].progress == 12 && books[1].chapter_uid == 33 && books[1].chapter_offset == 456 &&
              books[1].update_time == 1700000002);
        free(books);
    }
    books = (wr_shelf_book_t*)0x1;
    CHECK(!wr_parse_shelf("{\"errCode\":-2010}", 15, &books, &count) && books == NULL && count == 0);

    static const char page[] =
        "<html><script>window.__INITIAL_STATE__={\"platform\":\"desktop\",\"reader\":{\"infoId\":\"x\","
        "\"bookInfo\":{\"bookId\":\"12345\",\"title\":\"测试书 \\\"引号\\\"\",\"author\":\"某人\",\"format\":\"epub\","
        "\"totalWords\":12345,\"cover\":\"https:\\u002F\\u002Fx\"},\"chapterInfos\":[{\"chapterUid\":1,\"chapterIdx\":1,"
        "\"title\":\"第一章 开始\",\"paid\":0,\"wordCount\":100},{\"chapterUid\":\"2\",\"chapterIdx\":2,"
        "\"title\":\"第二章\",\"paid\":1,\"price\":-1,\"wordCount\":200}],\"psvts\":\"abc123-XY_z\","
        "\"pclts\":0,\"token\":\"tkn-1\"},\"tricky\":{\"brace\":\"}\",\"esc\":\"\\\\\\\"\"}};(function(){})();</script>";
    wr_book_info_t bi;
    wr_toc_entry_t toc[2];
    CHECK(wr_parse_reader_page(page, sizeof(page) - 1, &bi, toc, 2, &count) && count == 2);
    CHECK_STR(bi.book_id, "12345");
    CHECK_STR(bi.title, "测试书 \"引号\"");
    CHECK_STR(bi.author, "某人");
    CHECK(!bi.txt_format && bi.total_words == 12345);
    CHECK_STR(bi.psvts, "abc123-XY_z");
    CHECK_STR(bi.pclts, "");
    CHECK_STR(bi.token, "tkn-1");
    CHECK(toc[0].uid == 1 && toc[0].idx == 1 && toc[0].words == 100 && !toc[0].paid);
    CHECK_STR(toc[0].title, "第一章 开始");
    CHECK(toc[1].uid == 2 && toc[1].idx == 2 && toc[1].words == 200 && toc[1].paid);
    // 目录多于容量时只填前几个，但章数照实返回。
    // With more chapters than capacity, only the first ones are filled while the count is real.
    CHECK(wr_parse_reader_page(page, sizeof(page) - 1, &bi, toc, 1, &count) && count == 2);
    CHECK(!wr_parse_reader_page(k_no_state, sizeof(k_no_state) - 1, &bi, toc, 2, &count));
    CHECK(!wr_parse_reader_page(k_cut_state, sizeof(k_cut_state) - 1, &bi, toc, 2, &count));

    char content[128];
    size_t content_len = 0;
    CHECK(wr_parse_txt_content(k_content, sizeof(k_content) - 1, content, sizeof(content), &content_len));
    CHECK(content_len == sizeof(k_content_text) - 1);
    CHECK_STR(content, k_content_text);
    CHECK(!wr_parse_txt_content(k_content_empty, sizeof(k_content_empty) - 1, content, sizeof(content), &content_len));
    CHECK(!wr_parse_txt_content("not json", 8, content, sizeof(content), &content_len));
    wr_copy_text(content, 5, "中文abc");
    CHECK_STR(content, "中");
    // 容量 4 恰好放得下一个汉字加结尾零；容量 3 放不下。
    // Capacity 4 fits one ideograph plus NUL; capacity 3 does not.
    wr_copy_text(content, 4, "中文abc");
    CHECK_STR(content, "中");
    wr_copy_text(content, 3, "中文abc");
    CHECK_STR(content, "");
    wr_copy_text(content, 0, "中文abc");
}

/* ---- 合成分片 / Synthetic known-answer shards ---- */

// A long, self-contained chapter list exercises metadata-only reads and a full index.
static void test_large_toc(void) {
    enum { chapters = 750, capacity = chapters * 72 + 256 };
    const char prefix[] = "window.__INITIAL_STATE__={\"reader\":{\"bookInfo\":{\"bookId\":\"fixture-book\","
                          "\"title\":\"Test book\",\"format\":\"txt\"},\"chapterInfos\":[";
    char* page = malloc(capacity);
    wr_toc_entry_t* toc = calloc(chapters, sizeof(*toc));
    CHECK(page && toc);
    if (page && toc) {
        size_t used = sizeof(prefix) - 1;
        memcpy(page, prefix, used);
        for (unsigned i = 0; i < chapters; ++i) {
            int written = snprintf(page + used, capacity - used,
                                   "%s{\"chapterUid\":%u,\"chapterIdx\":%u,\"wordCount\":%u}",
                                   i ? "," : "", 1000 + i, i + 1, 20 + i);
            if (written < 0 || (size_t)written >= capacity - used) break;
            used += (size_t)written;
        }
        const char suffix[] = "]}};";
        if (capacity - used >= sizeof(suffix)) {
            memcpy(page + used, suffix, sizeof(suffix));
            used += sizeof(suffix) - 1;
            wr_book_info_t info;
            size_t count = 0;
            CHECK(wr_parse_reader_page(page, used, &info, NULL, 0, &count) && count == chapters);
            CHECK(info.txt_format);
            CHECK(wr_parse_reader_page(page, used, &info, toc, chapters, &count) && count == chapters);
            CHECK(toc[0].uid == 1000 && toc[0].idx == 1 && toc[0].words == 20);
            CHECK(toc[chapters - 1].uid == 1000 + chapters - 1 && toc[chapters - 1].idx == chapters);
        } else {
            CHECK(false);
        }
    }
    free(toc);
    free(page);
}

static void test_fixtures(void) {
    // Fixed vectors exercise digest validation, shard decoding and text conversion.
    {
        static const char* const chunks[] = {
            "2D9734103476B2026E635653FFAE4787XPGh0b74-PGvZJHk-PGg48uivlei",
            "251821A2CE313E31BCFDE949EC7230B3vuzwvaDI-P45YC7qHA4yr5beh6-5",
            "29649A637FA8E1D471CA0B15FE5F71ABWw4CCPC9wPjwvYm9keTyPL2h0bWw-",
        };
        static const char plain[] = "<html><body><h2>试读</h2><p>纸猫巡逻。</p></body></html>";
        static const char expected[] = "试读\n　　纸猫巡逻。\n";
        const uint8_t* input[3];
        size_t lengths[3];
        for (size_t i = 0; i < 3; ++i) {
            input[i] = (const uint8_t*)chunks[i];
            lengths[i] = strlen(chunks[i]);
            CHECK(wr_shard_valid(input[i], lengths[i]));
        }
        uint8_t decoded[256];
        char text[256];
        size_t size = 0;
        CHECK(wr_decode_shards(input, lengths, 3, decoded, sizeof(decoded), &size));
        CHECK(size == sizeof(plain) - 1 && !memcmp(decoded, plain, size));
        CHECK(wr_xhtml_to_text((const char*)decoded, size, text, sizeof(text)) == sizeof(expected) - 1);
        CHECK_STR(text, expected);
    }
    {
        static const char* const chunks[] = {
            "1BC9002E76942F50DCFD666D9F78C345X5Zyr5CCo56546L4y64qX",
            "6881348870CEF9C5CE4382A072225202DQrkuIvkuIDnq5njgIINCg",
        };
        static const char plain[] = "猫在窗边。\r\n下一站。\r\n";
        static const char expected[] = "猫在窗边。\n下一站。\n";
        const uint8_t* input[2];
        size_t lengths[2];
        for (size_t i = 0; i < 2; ++i) {
            input[i] = (const uint8_t*)chunks[i];
            lengths[i] = strlen(chunks[i]);
            CHECK(wr_shard_valid(input[i], lengths[i]));
        }
        uint8_t decoded[256];
        char text[256];
        size_t size = 0;
        CHECK(wr_decode_shards(input, lengths, 2, decoded, sizeof(decoded), &size));
        CHECK(size == sizeof(plain) - 1 && !memcmp(decoded, plain, size));
        CHECK(wr_txt_normalize((const char*)decoded, size, text, sizeof(text)) == sizeof(expected) - 1);
        CHECK_STR(text, expected);
    }
}

/* ===================== 客户端流程（模拟传输）/ Client flows (mock transport) ===================== */

static uint8_t* g_shard[3];
static size_t g_shard_len[3];

static const char k_flow_xhtml[] =
    "<?xml version=\"1.0\" encoding=\"utf-8\"?><html><head><title>t</title></head><body><h2>章名</h2>"
    "<p>第一段正文，用来验证分片解码与转文本的完整流程是否正确。</p><p>第二段正文，补足长度让编码后的数据足以切成三个分片。"
    "一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十。</p>"
    "<p>第三段正文，继续补足长度，确保 base64url 与字符交换都能被覆盖到，而不只是在短数据上通过。"
    "一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十一二三四五六七八九十。</p></body></html>";
static const char k_flow_page[] =
    "<script>window.__INITIAL_STATE__={\"reader\":{\"bookId\":\"12345\",\"bookInfo\":{\"bookId\":\"12345\",\"title\":\"测试书\","
    "\"author\":\"某人\",\"format\":\"epub\",\"totalWords\":300},\"chapterInfos\":[{\"chapterUid\":1,\"chapterIdx\":1,"
    "\"title\":\"第一章\",\"wordCount\":100},{\"chapterUid\":2,\"chapterIdx\":2,\"title\":\"第二章\",\"wordCount\":200}],"
    "\"psvts\":\"abc123\",\"pclts\":0}};</script>";

static struct {
    int reader_gets, renewals, e0, e1, e3, t0;
    bool empty_first;
    bool auth_first;
    bool txt;
    bool always_empty;
    char shelf_body[128];
    char changed_skey[WR_COOKIE_MAX];
    int changed_calls;
    int clock;
    int login_polls;
    const char* report_response;
    wr_err_t report_error;
    unsigned read_posts;
    bool last_read_no_replay;
    char last_read_body[640]; ///< 最近一次 /web/book/read 的请求体开头。/ Start of the last /web/book/read body.
    const char* skills_response;
    const char* cloud_response;
    unsigned cloud_requests;
} g_mock;

// 用字面量长度回复，避免手数出错。/ Reply with the literal's exact length.
#define MOCK_REPLY(req, literal) mock_reply((req), (literal), sizeof(literal) - 1)

static void mock_reset(void) {
    memset(&g_mock, 0, sizeof(g_mock));
    g_mock.clock = 1637971300;
    snprintf(g_mock.shelf_body, sizeof(g_mock.shelf_body), "{\"errCode\":-2010,\"errMsg\":\"user missing\"}");
}

static void mock_reply(wr_http_t* req, const char* body, size_t len) {
    req->status = 200;
    req->data = (char*)malloc(len + 1);
    memcpy(req->data, body, len);
    req->data[len] = '\0';
    req->len = len;
}

static void mock_reply_shard(wr_http_t* req, int which) {
    req->status = 200;
    req->data = (char*)malloc(g_shard_len[which] + 1);
    memcpy(req->data, g_shard[which], g_shard_len[which]);
    req->data[g_shard_len[which]] = '\0';
    req->len = g_shard_len[which];
}

static int mock_http(wr_http_t* req) {
    bool post = strcmp(req->method, "POST") == 0;
    if (!post && strcmp(req->url, "https://weread.qq.com/api/skills/apikeyGet?only_show=1") == 0) {
        CHECK(req->no_redirect && req->no_retry && req->cookie && !req->auth);
        CHECK_STR(req->x_vid, "vid-1");
        CHECK_STR(req->x_skey, "skey-1");
        const char* reply = g_mock.skills_response ? g_mock.skills_response : "{\"apikey\":\"fixture-key\"}";
        mock_reply(req, reply, strlen(reply));
    } else if (post && strcmp(req->url, "https://i.weread.qq.com/api/agent/gateway") == 0) {
        CHECK(req->no_redirect && req->no_retry && !req->cookie && !req->x_vid && !req->x_skey);
        CHECK_STR(req->auth, "Bearer fixture-key");
        CHECK(strstr(req->body, "\"api_name\":\"/readdata/detail\"") &&
              strstr(req->body, "\"mode\":\"weekly\"") && strstr(req->body, "\"skill_version\":\"1.0.6\""));
        ++g_mock.cloud_requests;
        const char* reply = g_mock.cloud_response ? g_mock.cloud_response :
            "{\"code\":0,\"data\":{\"baseTime\":1638115200,\"readTimes\":{\"1638460800\":99,\"1638547200\":\"173\"},\"totalReadTime\":4242}}";
        mock_reply(req, reply, strlen(reply));
        snprintf(req->set_cookies[0], sizeof(req->set_cookies[0]), "wr_skey=wrong-host");
    } else if (!post && strstr(req->url, "/web/reader/")) {
        ++g_mock.reader_gets;
        mock_reply(req, k_flow_page, sizeof(k_flow_page) - 1);
    } else if (post && strstr(req->url, "/web/login/renewal")) {
        ++g_mock.renewals;
        MOCK_REPLY(req, "{\"succ\":1}");
        snprintf(req->set_cookies[0], sizeof(req->set_cookies[0]), "wr_skey=renewed");
    } else if (post && strstr(req->url, "/web/book/read")) {
        ++g_mock.read_posts;
        g_mock.last_read_no_replay = req->no_replay;
        if (req->body) snprintf(g_mock.last_read_body, sizeof(g_mock.last_read_body), "%s", req->body);
        if (g_mock.report_error != WR_OK) return g_mock.report_error;
        if (g_mock.report_response) mock_reply(req, g_mock.report_response, strlen(g_mock.report_response));
        else MOCK_REPLY(req, "{\"succ\":1}");
    } else if (!post && strstr(req->url, "/web/shelf/sync")) {
        mock_reply(req, g_mock.shelf_body, strlen(g_mock.shelf_body));
    } else if (!post && strstr(req->url, "/api/auth/getLoginUid")) {
        MOCK_REPLY(req, "{\"uid\":\"uid-123\"}");
    } else if (!post && strstr(req->url, "/api/auth/getLoginInfo")) {
        // 第一次轮询未扫码，第二次确认登录。
        // The first poll is unscanned; the second confirms the login.
        if (++g_mock.login_polls < 3) MOCK_REPLY(req, "{\"succ\":0,\"logicCode\":\"WAIT\"}");
        else MOCK_REPLY(req, "{\"succeed\":1,\"webLoginVid\":\"v-9\",\"accessToken\":\"t-9\"}");
    } else if (post && strstr(req->url, "/chapter/e_0")) {
        ++g_mock.e0;
        if (g_mock.txt) {
            static const char content[] = "{\"bookId\":\"12345\",\"content\":\"晨光落在窗台。\\r\\n　　小猫打了个哈欠。\"}";
            mock_reply(req, content, sizeof(content) - 1);
        } else if (g_mock.auth_first && g_mock.e0 == 1) {
            MOCK_REPLY(req, "{\"errCode\":-2012,\"errMsg\":\"login timeout\"}");
        } else if (g_mock.always_empty || (g_mock.empty_first && g_mock.e0 == 1)) {
            MOCK_REPLY(req, "{}");
        } else {
            mock_reply_shard(req, 0);
        }
    } else if (post && strstr(req->url, "/chapter/e_1")) {
        ++g_mock.e1;
        mock_reply_shard(req, 1);
    } else if (post && strstr(req->url, "/chapter/e_3")) {
        ++g_mock.e3;
        mock_reply_shard(req, 2);
    } else {
        req->status = 404;
        mock_reply(req, "", 0);
    }
    return WR_OK;
}

static uint32_t mock_now(void) {
    return (uint32_t)g_mock.clock++;
}

static uint32_t mock_random(void) {
    return 4242;
}

static void mock_session_changed(const wr_session_t* session) {
    ++g_mock.changed_calls;
    snprintf(g_mock.changed_skey, sizeof(g_mock.changed_skey), "%s", session->skey);
}

static const wr_platform_t k_mock_platform = {
    .http = mock_http,
    .now_s = mock_now,
    .random = mock_random,
    .session_changed = mock_session_changed,
    .log = NULL,
    .cancel = NULL,
};

static wr_session_t mock_session(void) {
    wr_session_t session = {0};
    snprintf(session.vid, sizeof(session.vid), "vid-1");
    snprintf(session.skey, sizeof(session.skey), "skey-1");
    snprintf(session.rt, sizeof(session.rt), "rt-1");
    snprintf(session.fp, sizeof(session.fp), "424242");
    return session;
}

static void test_client_flow(void) {
    encode_shards(k_flow_xhtml, sizeof(k_flow_xhtml) - 1, 3, g_shard, g_shard_len);
    CHECK(g_shard[0] && g_shard[1] && g_shard[2]);
    wr_client_t client;
    wr_book_t book;
    char* text = NULL;
    size_t text_len = 0;
    wr_err_t err;

    // 正常：一次阅读页 + 三个分片。
    // Normal: one reader page and three shards.
    mock_reset();
    wr_session_t session = mock_session();
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_book_load(&client, "12345", &book) == WR_OK && book.chapter_count == 2 && book.chapters[0].uid == 1);
    CHECK_STR(book.info.psvts, "abc123");
    err = wr_chapter_load(&client, &book, 0, &text, &text_len);
    CHECK(err == WR_OK && text && text_len > 20);
    if (text) {
        CHECK(strncmp(text, "章名\n　　第一段正文，", 25) == 0);
        free(text);
        text = NULL;
    }
    CHECK(g_mock.reader_gets == 1 && g_mock.e0 == 1 && g_mock.e1 == 1 && g_mock.e3 == 1 && g_mock.renewals == 0);
    // 章节越界。/ Chapter out of range.
    CHECK(wr_chapter_load(&client, &book, 2, &text, &text_len) == WR_ERR_ARG);
    wr_book_free(&book);

    // 首个分片回 {}：刷新票据后重来。
    // First shard answers {}: refresh tickets and retry.
    mock_reset();
    g_mock.empty_first = true;
    session = mock_session();
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_book_load(&client, "12345", &book) == WR_OK);
    err = wr_chapter_load(&client, &book, 0, &text, &text_len);
    CHECK(err == WR_OK && text);
    free(text);
    text = NULL;
    CHECK(g_mock.reader_gets == 2 && g_mock.e0 == 2);
    wr_book_free(&book);

    // 一直是 {}：刷新一次后放弃，报不可用。
    // {} every time: refresh once, then give up as unavailable.
    mock_reset();
    g_mock.always_empty = true;
    session = mock_session();
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_book_load(&client, "12345", &book) == WR_OK);
    CHECK(wr_chapter_load(&client, &book, 0, &text, &text_len) == WR_ERR_UNAVAIL && text == NULL);
    CHECK(g_mock.reader_gets == 2 && g_mock.e0 == 2);
    wr_book_free(&book);

    // 会话过期：续期一次，吸收新 Cookie，再重试成功。
    // Expired session: renew once, absorb the new cookie, then succeed on retry.
    mock_reset();
    g_mock.auth_first = true;
    session = mock_session();
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_book_load(&client, "12345", &book) == WR_OK);
    err = wr_chapter_load(&client, &book, 0, &text, &text_len);
    CHECK(err == WR_OK && text);
    free(text);
    text = NULL;
    CHECK(g_mock.renewals == 1 && g_mock.e0 == 2);
    CHECK_STR(client.session.skey, "renewed");
    CHECK_STR(g_mock.changed_skey, "renewed");
    CHECK(g_mock.changed_calls == 1);

    // 上报成功后回到正常计数。
    // A successful report resets the auth counter.
    wr_read_params_t params = {
        .book_id = "12345", .chapter_uid = "1", .chapter_idx = 1, .psvts = "abc123", .report = true, .rt = 30,
    };
    CHECK(wr_read_report(&client, &params) == WR_OK && client.auth_failures == 0 && g_mock.last_read_no_replay);
    // 时长未获确认；除非服务器明确拒绝，否则重发可能重复计时。
    // Without a time acknowledgment, replay can double-count unless the server explicitly rejected it.
    mock_reset();
    g_mock.report_response = "{}";
    session = mock_session();
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_read_report(&client, &params) == WR_ERR_UNCERTAIN);
    CHECK(strstr(g_mock.last_read_body, "\"rt\":30") != NULL);
    g_mock.report_response = "{\"synckey\":null}";
    CHECK(wr_read_report(&client, &params) == WR_ERR_UNCERTAIN);
    g_mock.report_response = "{\"errCode\":-1}";
    CHECK(wr_read_report(&client, &params) == WR_ERR_PROTO);
    g_mock.report_response = "{\"synckey\":100}";
    CHECK(wr_read_report(&client, &params) == WR_OK);
    unsigned read_posts = g_mock.read_posts;
    g_mock.report_error = WR_ERR_UNCERTAIN;
    CHECK(wr_read_report(&client, &params) == WR_ERR_UNCERTAIN && g_mock.read_posts == read_posts + 1);
    g_mock.report_error = WR_OK;
    g_mock.report_response = "{}";
    // “进入章节”不带时长，允许 {}，位置另行读回。/ Entering carries no time and can return {}; verify separately.
    params.report = false;
    CHECK(wr_read_report(&client, &params) == WR_OK && !g_mock.last_read_no_replay);
    CHECK(strstr(g_mock.last_read_body, "\"rt\"") == NULL && strstr(g_mock.last_read_body, "\"co\"") != NULL);
    params.report = true;
    params.rt = 0;
    g_mock.report_response = "{\"success\":true}";
    CHECK(wr_read_report(&client, &params) == WR_OK && !g_mock.last_read_no_replay);
    // 未登录上报：没有会话就不发。/ A report without a session is not sent at all.
    wr_client_init(&client, &k_mock_platform, NULL);
    CHECK(wr_read_report(&client, &params) == WR_ERR_AUTH);
    wr_book_free(&book);

    // 书架：-2010 视为需要登录，未登录时不发续期。
    // Shelf: -2010 counts as auth, and no renewal is attempted without a session.
    mock_reset();
    wr_client_init(&client, &k_mock_platform, NULL);
    wr_shelf_book_t* books = (wr_shelf_book_t*)0x1;
    size_t count = 1;
    CHECK(wr_shelf_sync(&client, &books, &count) == WR_ERR_AUTH && books == NULL && count == 0 && g_mock.renewals == 0);

    // TXT 书：e_0 直接给出明文。
    // TXT book: e_0 carries the content directly.
    mock_reset();
    g_mock.txt = true;
    session = mock_session();
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_book_load(&client, "12345", &book) == WR_OK);
    err = wr_chapter_load(&client, &book, 1, &text, &text_len);
    CHECK(err == WR_OK && text);
    if (text) {
        CHECK_STR(text, "晨光落在窗台。\n　　小猫打了个哈欠。\n");
        free(text);
        text = NULL;
    }
    CHECK(g_mock.e0 == 1 && g_mock.e1 == 0 && g_mock.e3 == 0);
    wr_book_free(&book);

    // 登录：未扫码时保持等待，扫码后写入会话并生成指纹。
    // Login: wait while unscanned, then store the session and create a fingerprint.
    mock_reset();
    wr_client_init(&client, &k_mock_platform, NULL);
    char qr[192];
    CHECK(wr_login_begin(&client, qr, sizeof(qr)) == WR_OK);
    CHECK_STR(qr, "https://weread.qq.com/web/confirm?uid=uid-123");
    CHECK(wr_login_poll(&client) == WR_ERR_PENDING && wr_login_poll(&client) == WR_ERR_PENDING);
    CHECK(wr_login_poll(&client) == WR_OK && wr_client_has_session(&client));
    CHECK_STR(client.session.vid, "v-9");
    CHECK_STR(client.session.skey, "t-9");
    CHECK_STR(client.session.fp, "4242");
    CHECK_STR(g_mock.changed_skey, "t-9");
    wr_book_free(&book);

    free(g_shard[0]);
    free(g_shard[1]);
    free(g_shard[2]);
}

/* ===================== 缓存与映射 / Store and mapping ===================== */

static char s_tmp_dir[512];

static void make_tmp_dir(void) {
    snprintf(s_tmp_dir, sizeof(s_tmp_dir), "/tmp/weread_test_%d", (int)getpid());
    mkdir(s_tmp_dir, 0755);
    snprintf(s_tmp_dir + strlen(s_tmp_dir), sizeof(s_tmp_dir) - strlen(s_tmp_dir), "/books");
    mkdir(s_tmp_dir, 0755);
}

static void test_store(void) {
    make_tmp_dir();
    char owner_a[33], owner_b[33], queue_a[WR_PATH_MAX], queue_b[WR_PATH_MAX], guest[WR_PATH_MAX];
    wr_md5_hex("account-a", 9, owner_a);
    wr_md5_hex("account-b", 9, owner_b);
    CHECK(wr_pending_account_path(s_tmp_dir, owner_a, owner_a, queue_a) && strstr(queue_a, "/pending.bin"));
    CHECK(wr_pending_account_path(s_tmp_dir, owner_a, owner_b, queue_b) && strstr(queue_b, owner_b));
    CHECK(wr_pending_account_path(s_tmp_dir, owner_b, owner_a, queue_a) && strstr(queue_a, "/pending.bin"));
    CHECK(wr_pending_account_path(s_tmp_dir, owner_b, "", guest) && strstr(guest, "/pending-guest.bin"));
    CHECK(!wr_pending_account_path(s_tmp_dir, owner_a, "../bad", guest));
    char index_dir[600], txt_path[600], index_path[600], pending_path[600];
    snprintf(index_dir, sizeof(index_dir), "%s/../idx", s_tmp_dir);
    snprintf(pending_path, sizeof(pending_path), "%s/../pending.bin", s_tmp_dir);

    wr_book_info_t info = {0};
    snprintf(info.book_id, sizeof(info.book_id), "99");
    snprintf(info.psvts, sizeof(info.psvts), "ticket-1");
    snprintf(info.title, sizeof(info.title), "测试书: 名字/里有*非法字符");
    snprintf(info.author, sizeof(info.author), "作者甲");
    info.total_words = 1000;
    wr_toc_entry_t entries[4] = {
        {.uid = 10, .idx = 1, .words = 100, .title = "第一章 原样保留"},
        {.uid = 11, .idx = 2, .words = 300, .title = "自序"},
        {.uid = 12, .idx = 3, .words = 600, .title = "这是一个非常非常非常非常非常长的章节标题肯定超过四十个字节"},
        {.uid = 13, .idx = 4, .words = 0, .title = ""},
    };
    static const char* const bodies[] = {
        "　　第一章的正文内容。\n",
        "自序\n　　这是自序的正文。\n",
        "　　长标题章节的正文。\n　　第二段。\n",
        "",
    };

    wr_book_writer_t writer;
    CHECK(wr_book_writer_begin(&writer, s_tmp_dir, index_dir, &info) == WR_OK);
    snprintf(txt_path, sizeof(txt_path), "%s", writer.final_path);
    snprintf(index_path, sizeof(index_path), "%s", writer.index_path);
    for (int i = 0; i < 4; ++i) {
        CHECK(wr_book_writer_chapter(&writer, &entries[i], bodies[i], strlen(bodies[i])) == WR_OK);
    }
    CHECK(wr_book_writer_finish(&writer, true) == WR_OK);
    CHECK(writer.index.count == 4 && writer.index.word_total == 1000);

    // 文件名里的非法字符与空白被替换。/ Illegal characters and whitespace in the name are replaced.
    const char* file_name = strrchr(txt_path, '/') + 1;
    CHECK_STR(file_name, "测试书_名字_里有_非法字符.txt");
    // 磁盘上的索引与内存一致。
    // The index on disk matches memory.
    wr_index_t loaded;
    CHECK(wr_index_load(index_path, &loaded) && loaded.count == 4 && loaded.txt_size == writer.index.txt_size);
    CHECK_STR(loaded.info.title, info.title);
    // TXT 路径必须随索引保存：扫描时靠它确认书文件还在，否则会把好索引当孤儿删掉。
    // The TXT path must be saved with the index: the scan relies on it to tell that the book still exists.
    CHECK_STR(loaded.txt_path, txt_path);
    CHECK_STR(loaded.info.psvts, info.psvts);
    CHECK(loaded.entries[2].chapter_uid == 12 && loaded.entries[3].chapter_idx == 4);
    wr_index_free(&loaded);
    {
        wr_book_info_t peek;
        char peek_path[WR_PATH_MAX];
        uint32_t peek_size;
        CHECK(wr_index_peek(index_path, &peek, peek_path, sizeof(peek_path), &peek_size));
        CHECK(peek_size == writer.index.txt_size);
        CHECK_STR(peek_path, txt_path);
        CHECK_STR(peek.book_id, "99");
        CHECK_STR(peek.title, info.title);
        CHECK(!wr_index_peek("/nonexistent/weread.idx", &peek, peek_path, sizeof(peek_path), NULL));
        CHECK(wr_index_matches_book(index_path, txt_path, writer.index.txt_size));
        CHECK(!wr_index_matches_book(index_path, "/sdcard/books/imported.txt", writer.index.txt_size));
        CHECK(!wr_index_matches_book("/nonexistent/weread.idx", txt_path, writer.index.txt_size));
        CHECK(!wr_index_matches_book(index_path, txt_path, writer.index.txt_size + 1));
        CHECK(!wr_index_load_for_book(index_path, txt_path, writer.index.txt_size + 1, &loaded));
        CHECK(loaded.count == 0 && loaded.entries == NULL);
        CHECK(wr_index_load_for_book(index_path, txt_path, writer.index.txt_size, &loaded));
        CHECK(loaded.count == writer.index.count);
        wr_index_free(&loaded);
    }
    CHECK(!wr_index_load("/nonexistent/weread.idx", &loaded) && loaded.count == 0);

    // 标题行：原样可用则保留，否则加“第N章”，且不超过 40 字节。
    // Headings: qualifying titles stay, others get "第N章", all within 40 bytes.
    FILE* txt = fopen(txt_path, "rb");
    CHECK(txt != NULL);
    char file_text[4096] = "";
    size_t file_len = txt ? fread(file_text, 1, sizeof(file_text) - 1, txt) : 0;
    if (txt) fclose(txt);
    file_text[file_len] = '\0';
    // 文首是原始书名与作者。/ The file starts with the real title and author.
    CHECK(strncmp(file_text, "《测试书: 名字/里有*非法字符》\n作者：作者甲\n", 61) == 0);
    CHECK(strstr(file_text, "\n第一章 原样保留\n　　第一章的正文内容。\n") != NULL);
    // 章名与正文首行相同时，正文首行被去掉。
    // When the body's first line equals the title, that line is dropped.
    CHECK(strstr(file_text, "\n第2章 自序\n　　这是自序的正文。\n") != NULL);
    CHECK(strstr(file_text, "\n第2章 自序\n自序") == NULL);
    static const char k_empty[] = "\n第4章\n（本章暂无内容）\n";
    CHECK(strstr(file_text, k_empty) == file_text + file_len - (sizeof(k_empty) - 1));
    {
        const char* heading = strstr(file_text, "\n第3章 ");
        CHECK(heading != NULL);
        size_t line = strcspn(heading + 1, "\n");
        CHECK(line > 0 && line <= 40);
    }
    // 同一本书再写一次覆盖原文件；另一本书同名则加 bookId。
    // Writing the same book again replaces the file; another book with the name gets its bookId appended.
    CHECK(wr_book_writer_begin(&writer, s_tmp_dir, index_dir, &info) == WR_OK);
    CHECK(strcmp(writer.final_path, txt_path) == 0);
    CHECK(wr_book_writer_chapter(&writer, &entries[0], bodies[0], strlen(bodies[0])) == WR_OK);
    CHECK(wr_book_writer_finish(&writer, false) == WR_ERR_UNAVAIL);
    wr_index_free(&writer.index);
    wr_book_info_t other = info;
    snprintf(other.book_id, sizeof(other.book_id), "100");
    CHECK(wr_book_writer_begin(&writer, s_tmp_dir, index_dir, &other) == WR_OK);
    CHECK(strstr(writer.final_path, "100.txt") != NULL);
    wr_book_writer_abort(&writer);
    wr_book_writer_abort(&writer);

    // 位置换算：章首、章中、章末与反向映射。
    // Position mapping: chapter start, middle, end, and the reverse mapping.
    CHECK(wr_index_load(index_path, &loaded) && loaded.count == 4);
    txt = fopen(txt_path, "rb");
    wr_position_t position;
    CHECK(txt && wr_index_position(&loaded, loaded.entries[0].txt_offset, txt, &position));
    CHECK(position.chapter_uid == 10 && position.chapter_idx == 1 && position.chapter_offset == 0 && position.progress == 0);
    CHECK_STR(position.summary, "第一章的正文内容。");
    uint64_t mid = loaded.entries[2].txt_offset + (loaded.entries[3].txt_offset - loaded.entries[2].txt_offset) / 2;
    CHECK(wr_index_position(&loaded, mid, txt, &position) && position.chapter_uid == 12);
    CHECK(position.progress >= 40 && position.progress <= 100);
    CHECK(wr_index_position(&loaded, UINT64_MAX, txt, &position) && position.chapter_uid == 13 && position.progress == 100);
    if (txt) fclose(txt);
    CHECK(wr_index_offset_for(&loaded, 12, 0) == loaded.entries[2].txt_offset);
    CHECK(wr_index_offset_for(&loaded, 12, UINT32_MAX) < loaded.entries[3].txt_offset);
    CHECK(wr_index_offset_for(&loaded, 777, 5) == 0);
    wr_index_free(&loaded);

    txt = fopen(txt_path, "ab");
    CHECK(txt != NULL);
    if (txt) { fputs("local edit", txt); fclose(txt); }
    CHECK(wr_book_writer_begin(&writer, s_tmp_dir, index_dir, &info) == WR_OK);
    CHECK(strstr(writer.final_path, "99.txt") != NULL);
    char collision[WR_PATH_MAX];
    snprintf(collision, sizeof(collision), "%s", writer.final_path);
    wr_book_writer_abort(&writer);
    txt = fopen(collision, "wb");
    CHECK(txt != NULL);
    if (txt) { fputs("local book", txt); fclose(txt); }
    CHECK(wr_book_writer_begin(&writer, s_tmp_dir, index_dir, &info) == WR_OK);
    CHECK(strstr(writer.final_path, "99 (2).txt") != NULL);
    wr_book_writer_abort(&writer);
    remove(collision);

    CHECK(wr_index_remove_book(index_path, "/sdcard/books/other-book.txt"));
    CHECK(wr_index_load(index_path, &loaded));
    wr_index_free(&loaded);
    CHECK(wr_index_remove_book(index_path, txt_path));
    CHECK(!wr_index_load(index_path, &loaded));
    CHECK(wr_index_remove_book(index_path, txt_path));

    // 待上传表：累加、换槽、落盘后重读、清账。
    // Pending reports: accumulate, switch slots, reload from disk, settle.
    wr_pending_store_t pending;
    remove(pending_path);
    CHECK(wr_pending_load(&pending, pending_path) == WR_OK && pending.dirty == false);
    wr_position_t a = {.chapter_idx = 3, .chapter_uid = 30, .chapter_offset = 40, .progress = 7, .summary = "摘要"};
    CHECK(wr_pending_update(&pending, &a, "book-a", "书甲", "ps-1", 12, true, 1000) == WR_OK);
    CHECK(wr_pending_update(&pending, &a, "book-a", "书甲", "ps-1", 30, false, 1010) == WR_OK);
    CHECK(pending.slots[0].in_use && pending.slots[0].seconds == 42 && pending.slots[0].position_dirty);
    CHECK_STR(pending.slots[0].psvts, "ps-1");
    CHECK(wr_pending_update(&pending, &a, "book-b", "书乙", NULL, 5, true, 1020) == WR_OK && pending.slots[1].in_use);
    CHECK(wr_pending_at(&pending, 1) != NULL && wr_pending_at(&pending, 2) == NULL && wr_pending_at(&pending, -1) == NULL);
    // 不经重启重新读取：字段完整保留。
    // Reload without a restart: every field survives.
    wr_pending_store_t reloaded;
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK);
    CHECK(reloaded.slots[0].seconds == 42 && reloaded.slots[0].chapter_uid == 30 && reloaded.slots[0].position_dirty);
    CHECK_STR(reloaded.slots[0].book_title, "书甲");
    CHECK_STR(reloaded.slots[0].summary, "摘要");
    CHECK_STR(reloaded.slots[0].psvts, "ps-1");
    CHECK(reloaded.slots[1].seconds == 5 && reloaded.slots[1].inflight == 0 && !reloaded.slots[2].in_use);
    CHECK(reloaded.confirmed_seconds == 0 && reloaded.unconfirmed_seconds == 0);
    // 旧文件在最后一槽结束。附加段损坏不清空待上传表。
    // A legacy file ends after its last slot. A damaged trailer still leaves the queue readable.
    struct stat pending_file = {0};
    CHECK(stat(pending_path, &pending_file) == 0);
    CHECK(truncate(pending_path, pending_file.st_size - 1) == 0);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_ERR_IO && reloaded.slots[0].seconds == 42 &&
          reloaded.slots[1].seconds == 5 && reloaded.confirmed_seconds == 0);
    CHECK(truncate(pending_path, pending_file.st_size - 28) == 0);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.slots[0].position_dirty &&
          reloaded.slots[1].seconds == 5 && reloaded.unconfirmed_seconds == 0);
    // 领取：秒数转入在途并落盘。
    // Claim: seconds move to in-flight and are saved.
    CHECK(wr_pending_claim(&pending) == WR_OK);
    CHECK(pending.slots[0].seconds == 0 && pending.slots[0].inflight == 42 && pending.slots[1].inflight == 5);
    wr_pending_t claimed_a = pending.slots[0];
    wr_pending_t claimed_b = pending.slots[1];
    wr_position_t newer = a;
    ++newer.chapter_offset;
    CHECK(wr_pending_update(&pending, &newer, "book-a", "书甲", "ps-1", 3, true, 1025) == WR_OK);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.slots[0].seconds == 3 &&
          reloaded.confirmed_seconds == 0 && reloaded.unconfirmed_seconds == 47);
    // 正常结算：只传上去一部分时差额退回待传，位置未被接受时仍标脏。
    // A partial upload returns the difference to pending; an old acknowledgment preserves a newer position.
    CHECK(wr_pending_settle(&pending, 0, &claimed_a, 12, true) == WR_OK);
    CHECK(pending.slots[0].seconds == 33 && pending.slots[0].inflight == 0 && pending.slots[0].position_dirty);
    CHECK(pending.slots[0].chapter_offset == newer.chapter_offset);
    CHECK(wr_pending_settle(&pending, 1, &claimed_b, 0, false) == WR_OK);
    CHECK(pending.slots[1].seconds == 5 && pending.slots[1].inflight == 0 && pending.slots[1].position_dirty);
    CHECK(wr_pending_settle(&pending, 5, &claimed_b, 1, true) == WR_ERR_ARG);
    wr_pending_record_receipts(&pending, 10, 2);
    CHECK(wr_pending_save(&pending) == WR_OK);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.confirmed_seconds == 10 &&
          reloaded.unconfirmed_seconds == 2 && reloaded.slots[0].seconds == 33);
    CHECK(wr_pending_claim(&pending) == WR_OK);
    claimed_a = pending.slots[0];
    claimed_b = pending.slots[1];
    CHECK(wr_pending_settle(&pending, 0, &claimed_a, 33, true) == WR_OK && !pending.slots[0].position_dirty);
    CHECK(wr_pending_settle(&pending, 1, &claimed_b, 5, true) == WR_OK && !pending.slots[1].position_dirty);
    wr_pending_record_receipts(&pending, 38, 0);
    CHECK(wr_pending_save(&pending) == WR_OK);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.slots[0].seconds == 0 && reloaded.slots[1].seconds == 0);
    CHECK(reloaded.confirmed_seconds == 48 && reloaded.unconfirmed_seconds == 2);
    // FAT 换名中断后，仍可载入上一份完整列表。/ An interrupted FAT replacement can load the previous full queue.
    char previous[sizeof(pending_path) + sizeof(".prev") - 1];
    snprintf(previous, sizeof(previous), "%s.prev", pending_path);
    CHECK(rename(pending_path, previous) == 0);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.confirmed_seconds == 48);
    CHECK(wr_pending_save(&reloaded) == WR_OK);
    CHECK(access(previous, F_OK) != 0);
    // 领取后重启：在途秒数结果未知，载入时清零，宁可少算也不重复上报。
    // Restart after a claim: the in-flight outcome is unknown, so loading drops it rather than reporting twice.
    CHECK(wr_pending_update(&pending, &a, "book-a", "书甲", "ps-1", 9, false, 1030) == WR_OK && wr_pending_claim(&pending) == WR_OK);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.slots[0].seconds == 0 && reloaded.slots[0].inflight == 0);
    CHECK(reloaded.confirmed_seconds == 48 && reloaded.unconfirmed_seconds == 11);
    CHECK(wr_pending_save(&reloaded) == WR_OK);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && reloaded.unconfirmed_seconds == 11);
    CHECK(wr_pending_settle(&pending, 0, &claimed_a, 0, false) == WR_OK && pending.slots[0].seconds == 9);
    memset(reloaded.path, 'a', sizeof(reloaded.path) - 1);
    reloaded.path[sizeof(reloaded.path) - 1] = '\0';
    reloaded.slots[0].seconds = 9;
    CHECK(wr_pending_claim(&reloaded) == WR_ERR_IO && reloaded.slots[0].seconds == 9 && reloaded.slots[0].inflight == 0);
    for (int i = 2; i < WR_PENDING_SLOTS; ++i) {
        char id[24];
        snprintf(id, sizeof(id), "book-%d", i);
        CHECK(wr_pending_update(&pending, &a, id, id, "old-ticket", 20, true, 1040 + i) == WR_OK);
    }
    CHECK(wr_pending_update(&pending, &a, "book-b", "书乙", "old-ticket", 50, true, 1020) == WR_OK);
    CHECK(wr_pending_claim(&pending) == WR_OK);
    claimed_b = pending.slots[1];
    CHECK(wr_pending_update(&pending, &newer, "book-new", "新书", NULL, 7, true, 1070) == WR_OK);
    CHECK(pending.slots[1].inflight == 50 && !strcmp(pending.slots[1].book_id, "book-b"));
    int extra_i = WR_PENDING_SLOTS;
    CHECK(wr_pending_capacity(&pending) == WR_PENDING_SLOTS + 1);
    CHECK(wr_pending_at(&pending, extra_i)->seconds == 7 && !strcmp(wr_pending_at(&pending, extra_i)->book_id, "book-new"));
    CHECK(wr_pending_settle(&pending, 1, &claimed_b, 50, true) == WR_OK);
    CHECK(wr_pending_claim_chunk(&pending, extra_i, "book-new", 5) == WR_OK);
    CHECK(wr_pending_at(&pending, extra_i)->seconds == 2 && wr_pending_at(&pending, extra_i)->inflight == 5);
    CHECK(wr_pending_load(&reloaded, pending_path) == WR_OK && wr_pending_at(&reloaded, extra_i)->seconds == 2);
    wr_pending_free(&reloaded);
    CHECK(wr_pending_claim_chunk(&pending, extra_i, "book-new", 1) != WR_OK);
    wr_cloud_progress_t remote = {.chapter_uid = "99", .chapter_offset=0, .has_chapter_offset=true, .update_time=1800000002};
    wr_pending_t local = {.chapter_uid=96,.updated_s=1800000001,.position_dirty=true};
    CHECK(wr_progress_protect_remote(&local,&remote));
    local.updated_s++;
    CHECK(wr_progress_protect_remote(&local,&remote));
    local.updated_s++;
    CHECK(!wr_progress_protect_remote(&local,&remote));
    local.position_dirty=false;
    CHECK(wr_progress_protect_remote(&local,&remote));
    local.chapter_uid=99;
    CHECK(!wr_progress_protect_remote(&local,&remote));
    local.chapter_uid=96;
    local.position_dirty = true;
    local.updated_s = 0;
    remote.update_time = 0;
    local.rejected_remote = wr_remote_key(&remote);
    CHECK(!wr_progress_protect_remote(&local, &remote));
    remote.chapter_offset++;
    CHECK(wr_progress_protect_remote(&local, &remote));
    CHECK(wr_pending_update_choice(&pending,&newer,"book-new","书",NULL,0,true,0,local.rejected_remote)==WR_OK);
    CHECK(wr_pending_load(&reloaded,pending_path)==WR_OK);
    CHECK(wr_remote_key_matches(wr_pending_at(&reloaded,extra_i)->rejected_remote,local.rejected_remote));
    wr_pending_free(&reloaded);
    // 损坏的文件报错并清空表。/ A damaged file reports an error and clears the table.
    FILE* bad = fopen(pending_path, "wb");
    if (bad) {
        fputs("garbage", bad);
        fclose(bad);
    }
    wr_pending_free(&pending);
    CHECK(wr_pending_load(&pending, pending_path) == WR_ERR_IO && !pending.slots[0].in_use);
}

static int s_alloc_calls;

static void* counting_malloc(size_t size) {
    ++s_alloc_calls;
    return malloc(size);
}

static void* counting_realloc(void* ptr, size_t size) {
    ++s_alloc_calls;
    return realloc(ptr, size);
}

static void test_mem_hooks(void) {
    // 大块缓冲走注入的分配函数；传 NULL 恢复标准库。设备上注入的是 PSRAM。
    // The larger buffers go through the injected allocators; NULL restores the C library. The device
    // injects PSRAM.
    s_alloc_calls = 0;
    wr_mem_set_hooks(counting_malloc, counting_realloc);
    void* p = wr_malloc(1000);
    p = wr_realloc(p, 20000);
    CHECK(p != NULL && s_alloc_calls == 2);
    free(p);
    wr_mem_set_hooks(NULL, NULL);
    p = wr_malloc(1000);
    CHECK(p != NULL && s_alloc_calls == 2);
    free(p);
}

static void test_cloud_progress(void) {
    wr_cloud_progress_t cloud;
    static const char body[] =
        "{\"expires\":1609462800,\"updated\":[{\"bookId\":\"other\",\"progress\":50,\"chapterUid\":\"9\"},"
        "{\"bookId\":\"book-1\",\"progress\":4.25,\"chapterUid\":\"31415\",\"chapterIdx\":3,"
        "\"chapterOffset\":77,\"updateTime\":1609459200,\"appId\":\"web\"}]}";
    CHECK(wr_parse_cloud_progress(body, sizeof(body) - 1, "book-1", &cloud));
    CHECK(cloud.percent_x100 == 425 && cloud.has_chapter_offset && cloud.chapter_offset == 77 && cloud.update_time == 1609459200);
    CHECK(cloud.has_chapter_idx && cloud.chapter_idx == 3);
    CHECK_STR(cloud.chapter_uid, "31415");
    const char nested[] = "{\"bookId\":\"wrong\",\"book\":{\"progress\":7}}";
    CHECK(!wr_parse_cloud_progress(nested, strlen(nested), "book-1", &cloud));
    const char millis[] = "{\"progress\":7,\"updateTime\":\"1609459200000\"}";
    CHECK(wr_parse_cloud_progress(millis, strlen(millis), "book-1", &cloud) && cloud.update_time == 1609459200);
    // 别的书不算；没有 bookId 的对象算；坏 JSON 报错。/ Another book does not count; an object without
    // bookId does; damaged JSON fails.
    CHECK(!wr_parse_cloud_progress(body, sizeof(body) - 1, "book-2", &cloud));
    static const char anonymous[] = "{\"progress\":12,\"chapterUid\":7}";
    CHECK(wr_parse_cloud_progress(anonymous, sizeof(anonymous) - 1, "any", &cloud) && cloud.percent_x100 == 1200);
    CHECK_STR(cloud.chapter_uid, "7");
    CHECK(!cloud.has_chapter_offset);
    static const char first_page[] = "{\"progress\":1,\"chapterUid\":7,\"chapterOffset\":\"0\"}";
    CHECK(wr_parse_cloud_progress(first_page, sizeof(first_page) - 1, "any", &cloud) &&
          cloud.has_chapter_offset && cloud.chapter_offset == 0);
    const char empty[] = "{\"updated\":[]}";
    CHECK(wr_parse_cloud_progress(empty, strlen(empty), "any", &cloud) && !cloud.chapter_uid[0]);
    const char error[] = "{\"errCode\":-2012,\"updated\":[]}";
    CHECK(!wr_parse_cloud_progress(error, strlen(error), "any", &cloud));
    CHECK(!wr_parse_cloud_progress("not json", 8, "any", &cloud));
    CHECK(!wr_parse_cloud_progress(NULL, 0, "any", &cloud));
}

static void test_cloud_reading_today(void) {
    const uint32_t beijing_midnight = 1638547200;
    const uint32_t today = wr_beijing_day(beijing_midnight);
    CHECK(wr_beijing_day(beijing_midnight - 1) + 1 == today);
    CHECK(wr_beijing_day(beijing_midnight + 86399) == today);
    CHECK(wr_beijing_day(beijing_midnight + 86400) == today + 1);
    uint32_t returned_day = 0;
    uint64_t seconds = 0;
    wr_client_t client;
    wr_session_t session = mock_session();
    mock_reset();
    g_mock.clock = beijing_midnight;
    wr_client_init(&client, &k_mock_platform, &session);
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_OK);
    CHECK(returned_day == today && seconds == 173 && g_mock.cloud_requests == 1);
    CHECK_STR(client.session.skey, "skey-1");
    g_mock.cloud_response = "{\"readTimes\":{},\"totalReadTime\":74}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_OK && seconds == 0);
    g_mock.cloud_response = "{\"totalReadTime\":500}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_PROTO);
    g_mock.cloud_response = "{\"result\":{\"baseTime\":1638720000,\"readTimes\":{}}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_PROTO);
    g_mock.cloud_response = "{\"baseTime\":0,\"readTimes\":{}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_PROTO);
    g_mock.cloud_response = "{\"succ\":1,\"data\":{\"readTimes\":{\"1638547200\":77}}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_OK && seconds == 77);
    g_mock.cloud_response = "{\"data\":{\"readTimes\":{\"1638547200\":-40}}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_PROTO);
    g_mock.cloud_response = "{\"data\":{\"readTimes\":{\"1638547200\":173},\"errCode\":-2041}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_NEEDS_KEY);
    g_mock.cloud_response = "{\"baseTime\":1638547200,\"readTimes\":{\"1638547200\":173},\"upgrade_info\":{\"version\":\"new\"}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_OK && seconds == 173);
    g_mock.cloud_response = "{\"dailyReadTimes\":{\"1638547200\":362}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_OK && seconds == 362);
    g_mock.cloud_response = "{\"upgrade_info\":{\"version\":\"new\"}}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_PROTO);
    unsigned calls = g_mock.cloud_requests;
    g_mock.skills_response = "{\"apikey\":\"\"}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_NEEDS_KEY && g_mock.cloud_requests == calls);
    g_mock.skills_response = "{\"errCode\":-2012}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_AUTH && g_mock.cloud_requests == calls);
    g_mock.skills_response = "{\"apikey\":\"bad\\r\\nheader\"}";
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_PROTO && g_mock.cloud_requests == calls);
    wr_client_init(&client, &k_mock_platform, NULL);
    CHECK(wr_reading_today_fetch(&client, &returned_day, &seconds) == WR_ERR_AUTH && g_mock.cloud_requests == calls);
}

static void test_mixed_position(void) {
    wr_index_entry_t entry = {.chapter_uid = 7, .native_len = 1020};
    wr_index_t idx = {.count = 1, .entries = &entry};
    snprintf(idx.txt_path, sizeof(idx.txt_path), "/tmp/glint-anchor-XXXXXX");
    int fd = mkstemp(idx.txt_path);
    FILE* f = fd >= 0 ? fdopen(fd, "wb+") : NULL;
    CHECK(f != NULL);
    if (!f) return;
    fputs("标题\n", f);
    for (int i = 0; i < 1015; ++i) fputc('A', f);
    uint64_t emoji = (uint64_t)ftell(f);
    fputs("🐈中x\n", f);
    idx.txt_size = (uint64_t)ftell(f);
    fflush(f);
    uint64_t off;
    wr_position_t pos;
    CHECK(wr_index_text_offset(&idx, 7, 0, &off) && off == 0);
    CHECK(wr_index_text_offset(&idx, 7, 1015, &off) && off == emoji);
    CHECK(wr_index_text_offset(&idx, 7, 1016, &off) && off == emoji);
    CHECK(wr_index_text_offset(&idx, 7, 1017, &off) && off == emoji + 4);
    CHECK(wr_index_text_offset(&idx, 7, 1018, &off) && off == emoji + 7);
    CHECK(wr_index_position(&idx, emoji + 2, f, &pos) && pos.chapter_offset == 1015);
    CHECK(wr_index_position(&idx, emoji + 4, f, &pos) && pos.chapter_offset == 1017);
    CHECK(!wr_index_text_offset(&idx, 9, 1, &off));
    CHECK(!wr_index_text_offset(&idx, 7, 1021, &off));
    entry.native_len = 1025;
    CHECK(!wr_index_text_offset(&idx, 7, 1023, &off));
    fclose(f);
    remove(idx.txt_path);
}

int main(void) {
    test_hash();
    test_ids();
    test_bodies();
    test_shards();
    test_find_json_string();
    test_text();
    test_parse();
    test_client_flow();
    test_store();
    test_mixed_position();
    test_mem_hooks();
    test_cloud_progress();
    test_cloud_reading_today();
    test_large_toc();
    test_fixtures();
    printf("%d checks, %d failed\n", s_total, s_failed);
    return s_failed ? 1 : 0;
}
