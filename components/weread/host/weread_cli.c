/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书命令行工具：在电脑上用与设备完全相同的客户端、缓存和协议代码联网，
 * 用来在上设备之前验证登录、书架、取章与上报。只在电脑上编译，不进固件。
 *
 * WeRead CLI: exercises the exact client, cache and protocol code the device
 * runs, to verify login, shelf, chapter loading and reports before flashing.
 * Host only; never part of the firmware.
 *
 * 用法 / Usage:
 *   weread_cli anon <bookId> [章节序号|chapter]     不登录，取免费试读章节
 *   weread_cli login                                扫码登录（会话存 ~/.weread/session）
 *   weread_cli whoami                               续期并检查会话
 *   weread_cli shelf                                列出书架
 *   weread_cli book <bookId> [--from N] [--count M] [--out DIR]   下载章节为 TXT 与索引
 *   weread_cli chapter <bookId> <章节序号>           取一章并打印
 *   weread_cli report <bookId> <chapterUid> <ci> <co> <pr> <rt> --yes   手动上报一次
 */

#include <curl/curl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qrcodegen.h"
#include "weread_client.h"
#include "wr_store.h"
#include "wr_text.h"

/* ---- 传输：libcurl / Transport: libcurl ---- */

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} buffer_t;

static bool buffer_append(buffer_t* b, const char* data, size_t len) {
    if (b->len + len + 1 > b->cap) {
        size_t cap = b->cap ? b->cap : 8192;
        while (cap < b->len + len + 1) cap *= 2;
        char* next = (char*)realloc(b->data, cap);
        if (!next) return false;
        b->data = next;
        b->cap = cap;
    }
    memcpy(b->data + b->len, data, len);
    b->len += len;
    b->data[b->len] = '\0';
    return true;
}

static void trim(char* s) {
    size_t n = strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\t' || s[n - 1] == '\r' || s[n - 1] == '\n')) s[--n] = '\0';
}

// 只收集 wr_* 的 Set-Cookie，保留 name=value。
// Collect only wr_* Set-Cookie headers as name=value.
static size_t on_header(char* ptr, size_t size, size_t nmemb, void* user) {
    wr_http_t* req = (wr_http_t*)user;
    size_t len = size * nmemb;
    char line[1024];
    if (len >= sizeof(line)) return len;
    memcpy(line, ptr, len);
    line[len] = '\0';
    trim(line);
    const char* prefix = "set-cookie:";
    if (strncasecmp(line, prefix, strlen(prefix)) != 0) return len;
    char* name = line + strlen(prefix);
    while (*name == ' ') ++name;
    if (strncmp(name, "wr_", 3) != 0) return len;
    char* equals = strchr(name, '=');
    if (!equals) return len;
    char* end = strchr(equals + 1, ';');
    if (end) *end = '\0';
    for (int i = 0; i < WR_SET_COOKIE_SLOTS; ++i) {
        if (!req->set_cookies[i][0]) {
            snprintf(req->set_cookies[i], sizeof(req->set_cookies[i]), "%s", name);
            break;
        }
    }
    return len;
}

static size_t on_body(char* ptr, size_t size, size_t nmemb, void* user) {
    buffer_t* b = (buffer_t*)user;
    return buffer_append(b, ptr, size * nmemb) ? size * nmemb : 0;
}

static int http_curl(wr_http_t* req) {
    CURL* curl = curl_easy_init();
    buffer_t body = {0};
    if (!curl || !buffer_append(&body, "", 0)) {
        curl_easy_cleanup(curl);
        free(body.data);
        return WR_ERR_NET;
    }
    struct curl_slist* headers = NULL;
    headers = curl_slist_append(headers, "User-Agent: " WR_USER_AGENT);
    headers = curl_slist_append(headers, "Accept: application/json, text/plain, */*");
    char header[1024];
    if (req->auth) {
        snprintf(header, sizeof(header), "Authorization: %s", req->auth);
        headers = curl_slist_append(headers, header);
    } else {
        headers = curl_slist_append(headers, "Origin: https://weread.qq.com");
        snprintf(header, sizeof(header), "Referer: %s", req->referer ? req->referer : "https://weread.qq.com/");
        headers = curl_slist_append(headers, header);
    }
    if (req->body) headers = curl_slist_append(headers, "Content-Type: application/json;charset=UTF-8");
    if (!req->auth && req->cookie) {
        snprintf(header, sizeof(header), "Cookie: %s", req->cookie);
        headers = curl_slist_append(headers, header);
    }
    if (req->x_vid) {
        snprintf(header, sizeof(header), "X-Vid: %s", req->x_vid);
        headers = curl_slist_append(headers, header);
    }
    if (req->x_skey) {
        snprintf(header, sizeof(header), "X-Skey: %s", req->x_skey);
        headers = curl_slist_append(headers, header);
    }
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_URL, req->url);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, req->no_redirect ? 0L : 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, (long)(req->timeout_ms ? req->timeout_ms : 20000));
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, req);
    if (req->body && strcmp(req->method, "POST") == 0) {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, (long)req->body_len);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, req->body);
    } else {
        curl_easy_setopt(curl, CURLOPT_HTTPGET, 1L);
    }
    CURLcode rc = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    req->status = (int)status;
    req->data = body.data;
    req->len = body.len;
    if (rc != CURLE_OK) {
        fprintf(stderr, "  curl: %s\n", curl_easy_strerror(rc));
        return WR_ERR_NET;
    }
    return WR_OK;
}

/* ---- 平台注入 / Platform hooks ---- */

static uint32_t now_s(void) {
    return (uint32_t)time(NULL);
}

static uint32_t random_u32(void) {
    return arc4random();
}

static volatile bool s_cancel;

static void log_line(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    fputs("  ", stderr);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}

static char s_session_path[600];

// 会话文件只给本人读写。/ The session file is readable by its owner only.
static void save_session(const wr_session_t* session) {
    char temp[640];
    snprintf(temp, sizeof(temp), "%s.tmp", s_session_path);
    FILE* f = fopen(temp, "w");
    if (!f) return;
    chmod(temp, 0600);
    fprintf(f, "vid=%s\nskey=%s\nrt=%s\nfp=%s\n", session->vid, session->skey, session->rt, session->fp);
    fclose(f);
    rename(temp, s_session_path);
}

static bool load_session(wr_session_t* session) {
    FILE* f = fopen(s_session_path, "r");
    if (!f) return false;
    char line[WR_COOKIE_MAX + 16];
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "vid=", 4) == 0) {
            trim(line + 4);
            snprintf(session->vid, sizeof(session->vid), "%s", line + 4);
        } else if (strncmp(line, "skey=", 5) == 0) {
            trim(line + 5);
            snprintf(session->skey, sizeof(session->skey), "%s", line + 5);
        } else if (strncmp(line, "rt=", 3) == 0) {
            trim(line + 3);
            snprintf(session->rt, sizeof(session->rt), "%s", line + 3);
        } else if (strncmp(line, "fp=", 3) == 0) {
            trim(line + 3);
            snprintf(session->fp, sizeof(session->fp), "%s", line + 3);
        }
    }
    fclose(f);
    return session->vid[0] && session->skey[0];
}

static const wr_platform_t k_platform = {
    .http = http_curl,
    .now_s = now_s,
    .random = random_u32,
    .session_changed = save_session,
    .log = log_line,
    .cancel = &s_cancel,
};

static void on_signal(int sig) {
    (void)sig;
    s_cancel = true;
}

// 在终端里用半高方块画出二维码，四周留四格静区。
// Draw the QR code with half-height blocks, keeping a four-module quiet zone.
static void print_qr(const char* text) {
    static uint8_t qrcode[qrcodegen_BUFFER_LEN_MAX];
    static uint8_t temporary[qrcodegen_BUFFER_LEN_MAX];
    if (!qrcodegen_encodeText(text, temporary, qrcode, qrcodegen_Ecc_MEDIUM, 1, 10, qrcodegen_Mask_AUTO, true)) {
        fprintf(stderr, "QR encode failed\n");
        return;
    }
    int size = qrcodegen_getSize(qrcode);
    for (int y = -2; y < size + 2; y += 2) {
        for (int x = -2; x < size + 2; ++x) {
            bool top = y >= 0 && y < size && qrcodegen_getModule(qrcode, x, y);
            bool bottom = y + 1 >= 0 && y + 1 < size && qrcodegen_getModule(qrcode, x, y + 1);
            fputs(top && bottom ? "█" : top ? "▀" : bottom ? "▄" : " ", stdout);
        }
        fputc('\n', stdout);
    }
}

static void usage(void) {
    fputs(
        "usage: weread_cli anon <bookId> [chapter]\n"
        "       weread_cli login\n"
        "       weread_cli whoami\n"
        "       weread_cli shelf\n"
        "       weread_cli book <bookId> [--from N] [--count M] [--out DIR]\n"
        "       weread_cli chapter <bookId> <chapter>\n"
        "       weread_cli report <bookId> <chapterUid> <ci> <co> <pr> <rt> --yes\n",
        stderr);
}

static void print_book(const wr_book_t* book, size_t toc_rows) {
    printf("%s  %s / %s  format=%s  words=%u  chapters=%u\n", book->info.book_id, book->info.title, book->info.author,
           book->info.txt_format ? "txt" : "epub", book->info.total_words, (unsigned)book->chapter_count);
    printf("psvts=%s pclts=%s token=%s\n", book->info.psvts, book->info.pclts, book->info.token);
    for (size_t i = 0; i < book->chapter_count && i < toc_rows; ++i) {
        printf("  [%3zu] uid=%-6llu idx=%-4u words=%-6u paid=%u %s\n", i, (unsigned long long)book->chapters[i].uid,
               book->chapters[i].idx, book->chapters[i].words, book->chapters[i].paid, book->chapters[i].title);
    }
}

static void print_text_head(const char* text, size_t len, size_t limit) {
    size_t shown = len < limit ? len : limit;
    // 截断到 UTF-8 边界。/ Cut on a UTF-8 boundary.
    while (shown < len && shown > 0 && ((unsigned char)text[shown] & 0xc0) == 0x80) --shown;
    fwrite(text, 1, shown, stdout);
    if (shown < len) printf("\n… (%zu bytes total)\n", len);
}

/* ---- 子命令 / Commands ---- */

static int cmd_anon(int argc, char** argv) {
    if (argc < 3) return 2;
    wr_client_t client;
    wr_client_init(&client, &k_platform, NULL);
    wr_book_t book;
    wr_err_t err = wr_book_load(&client, argv[2], &book);
    if (err != WR_OK) {
        fprintf(stderr, "book load: %s\n", wr_strerror(err));
        return 1;
    }
    print_book(&book, 8);
    size_t index = argc > 3 ? (size_t)atoi(argv[3]) : 1;
    char* text = NULL;
    size_t text_len = 0;
    clock_t started = clock();
    err = wr_chapter_load(&client, &book, index, &text, &text_len);
    printf("chapter %zu: %s, %zu bytes, %.0f ms\n", index, wr_strerror(err), text_len,
           (double)(clock() - started) * 1000.0 / CLOCKS_PER_SEC);
    if (text) {
        print_text_head(text, text_len, 700);
        free(text);
    }
    wr_book_free(&book);
    return err == WR_OK ? 0 : 1;
}

static int cmd_login(void) {
    wr_client_t client;
    wr_client_init(&client, &k_platform, NULL);
    char qr_url[192];
    wr_err_t err = wr_login_begin(&client, qr_url, sizeof(qr_url));
    if (err != WR_OK) {
        fprintf(stderr, "login begin: %s\n", wr_strerror(err));
        return 1;
    }
    printf("请用微信读书 App 扫码 / Scan with the WeRead app:\n%s\n\n", qr_url);
    print_qr(qr_url);
    time_t deadline = time(NULL) + 240;
    while (time(NULL) < deadline && !s_cancel) {
        err = wr_login_poll(&client);
        if (err == WR_OK) {
            printf("登录成功 / logged in (vid %s…)\n", client.session.vid);
            return 0;
        }
        if (err != WR_ERR_PENDING) {
            fprintf(stderr, "login: %s\n", wr_strerror(err));
            return 1;
        }
    }
    fprintf(stderr, "login: %s\n", s_cancel ? "cancelled" : "timeout");
    return 1;
}

static int cmd_whoami(void) {
    wr_session_t session = {0};
    if (!load_session(&session)) {
        fputs("no saved session; run: weread_cli login\n", stderr);
        return 1;
    }
    wr_client_t client;
    wr_client_init(&client, &k_platform, &session);
    wr_err_t err = wr_session_renew(&client);
    printf("renew: %s\n", wr_strerror(err));
    return err == WR_OK ? 0 : 1;
}

static int cmd_shelf(void) {
    wr_session_t session = {0};
    if (!load_session(&session)) {
        fputs("no saved session; run: weread_cli login\n", stderr);
        return 1;
    }
    wr_client_t client;
    wr_client_init(&client, &k_platform, &session);
    wr_shelf_book_t* books = NULL;
    size_t count = 0;
    wr_err_t err = wr_shelf_sync(&client, &books, &count);
    if (err != WR_OK) {
        fprintf(stderr, "shelf: %s\n", wr_strerror(err));
        return 1;
    }
    printf("%zu books\n", count);
    for (size_t i = 0; i < count; ++i) {
        printf("  %-3zu %s  %s / %s", i, books[i].book_id, books[i].title, books[i].author);
        if (books[i].progress <= 100) {
            printf("  %u%% ch=%llu+%u @%u", books[i].progress, (unsigned long long)books[i].chapter_uid,
                   books[i].chapter_offset, books[i].update_time);
        }
        printf("\n");
    }
    free(books);
    return 0;
}

static int cmd_chapter(int argc, char** argv) {
    if (argc < 4) return 2;
    wr_session_t session = {0};
    load_session(&session);
    wr_client_t client;
    wr_client_init(&client, &k_platform, &session);
    wr_book_t book;
    wr_err_t err = wr_book_load(&client, argv[2], &book);
    if (err != WR_OK) {
        fprintf(stderr, "book load: %s\n", wr_strerror(err));
        return 1;
    }
    char* text = NULL;
    size_t text_len = 0;
    err = wr_chapter_load(&client, &book, (size_t)atoi(argv[3]), &text, &text_len);
    if (err == WR_OK) {
        fwrite(text, 1, text_len, stdout);
        free(text);
    } else {
        fprintf(stderr, "chapter: %s\n", wr_strerror(err));
    }
    wr_book_free(&book);
    return err == WR_OK ? 0 : 1;
}

static int cmd_book(int argc, char** argv) {
    if (argc < 3) return 2;
    size_t from = 0, count = 5;
    const char* out = "/tmp/weread_books";
    for (int i = 3; i + 1 < argc; ++i) {
        if (!strcmp(argv[i], "--from")) from = (size_t)atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--count")) count = (size_t)atoi(argv[i + 1]);
        else if (!strcmp(argv[i], "--out")) out = argv[i + 1];
    }
    mkdir(out, 0755);
    char index_dir[600];
    snprintf(index_dir, sizeof(index_dir), "%s/.weread", out);
    wr_session_t session = {0};
    load_session(&session);
    wr_client_t client;
    wr_client_init(&client, &k_platform, &session);
    wr_book_t book;
    wr_err_t err = wr_book_load(&client, argv[2], &book);
    if (err != WR_OK) {
        fprintf(stderr, "book load: %s\n", wr_strerror(err));
        return 1;
    }
    print_book(&book, 0);
    if (from >= book.chapter_count) {
        fprintf(stderr, "--from beyond the last chapter\n");
        wr_book_free(&book);
        return 2;
    }
    if (from + count > book.chapter_count) count = book.chapter_count - from;

    wr_book_writer_t writer;
    err = wr_book_writer_begin(&writer, out, index_dir, &book.info);
    if (err != WR_OK) {
        fprintf(stderr, "writer: %s\n", wr_strerror(err));
        wr_book_free(&book);
        return 1;
    }
    clock_t started = clock();
    size_t done = 0;
    for (size_t i = from; i < from + count && !s_cancel; ++i) {
        char* text = NULL;
        size_t text_len = 0;
        err = wr_chapter_load(&client, &book, i, &text, &text_len);
        if (err == WR_ERR_CANCEL) break;
        if (err == WR_OK) {
            err = wr_book_writer_chapter(&writer, &book.chapters[i], text, text_len);
            ++done;
        }
        printf("  chapter %zu: %s%s\n", i, wr_strerror(err), err == WR_OK ? "" : " (skipped)");
        free(text);
        if (err == WR_ERR_AUTH || err == WR_ERR_NET || err == WR_ERR_CANCEL) break;
    }
    double elapsed = (double)(clock() - started) / CLOCKS_PER_SEC;
    err = wr_book_writer_finish(&writer, done > 0);
    if (err != WR_OK) {
        fprintf(stderr, "finish: %s\n", wr_strerror(err));
        wr_index_free(&writer.index);
        wr_book_free(&book);
        return 1;
    }
    printf("%zu chapters in %.1f s (%.2f s/chapter)\n%s\n%s\n", done, elapsed, done ? elapsed / done : 0.0,
           writer.index.txt_path, writer.index_path);
    // 用索引反查末章位置，验证映射自洽。
    // Map the last chapter back through the index to check the mapping.
    FILE* txt = fopen(writer.index.txt_path, "rb");
    wr_position_t position;
    if (txt && wr_index_position(&writer.index, writer.index.entries[writer.index.count - 1].txt_offset, txt, &position)) {
        printf("last chapter position: idx=%u uid=%llu co=%u pr=%u sm=%s\n", position.chapter_idx,
               (unsigned long long)position.chapter_uid, position.chapter_offset, position.progress, position.summary);
    }
    if (txt) fclose(txt);
    wr_index_free(&writer.index);
    wr_book_free(&book);
    return done ? 0 : 1;
}

static int cmd_report(int argc, char** argv) {
    if (argc < 9 || strcmp(argv[8], "--yes") != 0) {
        fputs("report needs: <bookId> <chapterUid> <ci> <co> <pr> <rt> --yes\n", stderr);
        return 2;
    }
    wr_session_t session = {0};
    if (!load_session(&session)) {
        fputs("no saved session; run: weread_cli login\n", stderr);
        return 1;
    }
    wr_client_t client;
    wr_client_init(&client, &k_platform, &session);
    wr_read_params_t params = {
        .book_id = argv[2],
        .chapter_uid = argv[3],
        .chapter_idx = (uint32_t)atoi(argv[4]),
        .chapter_offset = (uint32_t)atoi(argv[5]),
        .progress = (uint32_t)atoi(argv[6]),
        .rt = (uint32_t)atoi(argv[7]),
        .report = true,
    };
    wr_err_t err = wr_read_report(&client, &params);
    printf("report: %s\n", wr_strerror(err));
    return err == WR_OK ? 0 : 1;
}

int main(int argc, char** argv) {
    signal(SIGINT, on_signal);
    const char* home = getenv("HOME");
    if (home) {
        char dir[512];
        snprintf(dir, sizeof(dir), "%s/.weread", home);
        mkdir(dir, 0700);
        snprintf(s_session_path, sizeof(s_session_path), "%s/session", dir);
    }
    if (argc < 2) {
        usage();
        return 2;
    }
    if (argc >= 3 && !strcmp(argv[1], "dump")) {
        wr_client_set_dump_dir(argv[2]);
        argv += 2;
        argc -= 2;
    }
    curl_global_init(CURL_GLOBAL_DEFAULT);
    int result;
    if (!strcmp(argv[1], "anon")) result = cmd_anon(argc, argv);
    else if (!strcmp(argv[1], "login")) result = cmd_login();
    else if (!strcmp(argv[1], "whoami")) result = cmd_whoami();
    else if (!strcmp(argv[1], "shelf")) result = cmd_shelf();
    else if (!strcmp(argv[1], "chapter")) result = cmd_chapter(argc, argv);
    else if (!strcmp(argv[1], "book")) result = cmd_book(argc, argv);
    else if (!strcmp(argv[1], "report")) result = cmd_report(argc, argv);
    else {
        usage();
        result = 2;
    }
    curl_global_cleanup();
    return result;
}
