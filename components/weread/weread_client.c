/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 微信读书客户端流程的实现。流程参考 CrossMux（MIT，见 LICENSE_CROSSMUX）：先拉阅读页取票据，
 * 再 POST 分片；空对象或 403 时刷新票据重试，-2012 时续期会话一次。
 *
 * WeRead client flows. The sequence follows CrossMux (MIT, see LICENSE_CROSSMUX):
 * fetch the reader page for tickets, then POST shards; refresh tickets on an
 * empty object or 403, and renew the session once on -2012.
 */

#include "weread_client.h"

#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "wr_text.h"
#include "wr_mem.h"

#ifdef WR_DUMP
#include <sys/stat.h>
static const char* s_dump_dir;
static int s_dump_seq;

void wr_client_set_dump_dir(const char* dir) {
    s_dump_dir = dir;
}

// 把请求与响应落盘，便于离线复现。/ Save the request and response for offline replay.
static void dump(const wr_http_t* request) {
    if (!s_dump_dir || !s_dump_dir[0] || request->no_redirect) return;
    mkdir(s_dump_dir, 0700);
    char path[512];
    snprintf(path, sizeof(path), "%s/%03d-%s.txt", s_dump_dir, ++s_dump_seq, request->method);
    FILE* f = fopen(path, "wb");
    if (!f) return;
    fprintf(f, "%s %s\nReferer: %s\nCookie: %s\n\n", request->method, request->url, request->referer ? request->referer : "",
            request->cookie ? request->cookie : "");
    if (request->body) fprintf(f, "%.*s\n\n", (int)request->body_len, request->body);
    if (request->data) fwrite(request->data, 1, request->len, f);
    fclose(f);
}
#else
void wr_client_set_dump_dir(const char* dir) {
    (void)dir;
}
#define dump(request) ((void)(request))
#endif

#define LOG(client, ...) \
    do { \
        if ((client)->platform->log) (client)->platform->log(__VA_ARGS__); \
    } while (0)

const char* wr_strerror(wr_err_t err) {
    switch (err) {
        case WR_OK: return "ok";
        case WR_ERR_NET: return "network";
        case WR_ERR_AUTH: return "login expired";
        case WR_ERR_PROTO: return "bad response";
        case WR_ERR_STATUS: return "http status";
        case WR_ERR_UNAVAIL: return "chapter unavailable";
        case WR_ERR_NOMEM: return "out of memory";
        case WR_ERR_ARG: return "bad argument";
        case WR_ERR_CANCEL: return "cancelled";
        case WR_ERR_PENDING: return "waiting for scan";
        case WR_ERR_CLOCK: return "clock not synced";
        case WR_ERR_IO: return "storage";
        case WR_ERR_UNCERTAIN: return "time report not confirmed";
        case WR_ERR_NEEDS_KEY: return "WeRead Skills authorization unavailable";
    }
    return "unknown";
}

void wr_client_init(wr_client_t* client, const wr_platform_t* platform, const wr_session_t* session) {
    memset(client, 0, sizeof(*client));
    client->platform = platform;
    if (session) client->session = *session;
}

bool wr_client_has_session(const wr_client_t* client) {
    return client->session.vid[0] && client->session.skey[0];
}

void wr_client_cookie_header(const wr_client_t* client, char* out, size_t cap) {
    out[0] = '\0';
    if (client->session.vid[0]) snprintf(out + strlen(out), cap - strlen(out), "wr_vid=%s", client->session.vid);
    if (client->session.skey[0]) snprintf(out + strlen(out), cap - strlen(out), "%swr_skey=%s", out[0] ? "; " : "", client->session.skey);
    if (client->session.rt[0]) snprintf(out + strlen(out), cap - strlen(out), "%swr_rt=%s", out[0] ? "; " : "", client->session.rt);
}

static bool cancelled(const wr_client_t* client) {
    const volatile bool* flag = client->platform->cancel;
    return flag && *flag;
}

// 吸收响应里的 wr_* Cookie；设备指纹不在其中，单独发送。
// Absorb wr_* cookies from the response; the fingerprint is sent separately and never absorbed.
static void absorb_cookies(wr_client_t* client, const wr_http_t* response) {
    bool changed = false;
    for (int i = 0; i < WR_SET_COOKIE_SLOTS && response->set_cookies[i][0]; ++i) {
        char* equals = strchr(response->set_cookies[i], '=');
        if (!equals) continue;
        *equals = '\0';
        const char* name = response->set_cookies[i];
        const char* value = equals + 1;
        char* slot = strcmp(name, "wr_vid") == 0 ? client->session.vid
                      : strcmp(name, "wr_skey") == 0 ? client->session.skey
                      : strcmp(name, "wr_rt") == 0 ? client->session.rt : NULL;
        if (slot && strcmp(slot, value) != 0) {
            snprintf(slot, WR_COOKIE_MAX, "%s", value);
            changed = true;
        }
    }
    if (changed && client->platform->session_changed) client->platform->session_changed(&client->session);
}

// 发一次请求。200/401/403 的响应体交给调用方判断，其它状态码直接报错。
// Perform one exchange. Bodies for 200/401/403 go back to the caller; other statuses fail here.
static wr_err_t request(wr_client_t* client, wr_http_t* req, char** body, size_t* len) {
    *body = NULL;
    *len = 0;
    if (cancelled(client)) return WR_ERR_CANCEL;
    char cookie[WR_COOKIE_MAX * 3 + 64];
    req->cookie = NULL;
    if (!req->auth) {
        wr_client_cookie_header(client, cookie, sizeof(cookie));
        if (client->session.fp[0]) {
            snprintf(cookie + strlen(cookie), sizeof(cookie) - strlen(cookie), "%swr_fp=%s", cookie[0] ? "; " : "",
                     client->session.fp);
        }
        req->cookie = cookie[0] ? cookie : NULL;
    }
    req->data = NULL;
    req->len = 0;
    req->status = 0;
    req->set_cookies[0][0] = '\0';
    int err = client->platform->http(req);
    dump(req);
    LOG(client, "%s %s -> %d, %u bytes%s", req->method, req->url, req->status, (unsigned)req->len,
        err == WR_OK ? "" : " (failed)");
    if (req->data) {
        *body = req->data;
        *len = req->len;
    }
    if (err != WR_OK) {
        free(req->data);
        *body = NULL;
        *len = 0;
        if (err == WR_ERR_CANCEL || err == WR_ERR_UNCERTAIN) return err;
        return WR_ERR_NET;
    }
    if (!req->auth) absorb_cookies(client, req);
    if (req->status != 200 && req->status != 401 && req->status != 403) {
        free(req->data);
        *body = NULL;
        *len = 0;
        return WR_ERR_STATUS;
    }
    return WR_OK;
}

// 响应是带非零 errCode 的 JSON 时给出错误类别。-2010（用户不存在）与 -2012（登录超时）都归为鉴权。
// Classify a JSON response with a non-zero errCode. -2010 (no such user) and -2012 (login timeout) both count as auth.
static wr_err_t json_error_of(const char* body, size_t len, int* code, bool* is_json) {
    *code = 0;
    *is_json = wr_json_error_code(body, len, code);
    if (!*is_json || *code == 0) return WR_OK;
    return (*code == -2012 || *code == -2010) ? WR_ERR_AUTH : WR_ERR_PROTO;
}

typedef struct {
    char* body;
    size_t len;
    int status;
} wr_response_t;

wr_err_t wr_session_renew(wr_client_t* client) {
    static const char body[] = "{\"rq\":\"%2Fweb%2Fbook%2Fread\",\"ql\":false}";
    if (!wr_client_has_session(client)) return WR_ERR_AUTH;
    wr_http_t req = {
        .method = "POST",
        .url = WR_HOST "/web/login/renewal",
        .body = body,
        .body_len = sizeof(body) - 1,
    };
    char* response = NULL;
    size_t len = 0;
    wr_err_t err = request(client, &req, &response, &len);
    if (err != WR_OK) return err;
    wr_login_info_t info;
    int code = 0;
    bool is_json = false;
    wr_err_t kind = req.status == 200 ? json_error_of(response, len, &code, &is_json) : WR_ERR_AUTH;
    bool ok = kind == WR_OK && wr_parse_login_info(response, len, &info) && info.succeed && wr_client_has_session(client);
    free(response);
    if (ok) {
        client->auth_failures = 0;
        return WR_OK;
    }
    // 续期被拒说明会话已作废，清掉本地凭据让界面重新登录。
    // A rejected renewal invalidates the session; drop local credentials so the UI asks for a login.
    client->session.vid[0] = client->session.skey[0] = client->session.rt[0] = '\0';
    if (client->platform->session_changed) client->platform->session_changed(&client->session);
    return kind == WR_ERR_NET ? WR_ERR_NET : WR_ERR_AUTH;
}

// 带一次自动续期的请求。响应体由调用方 free。
// Request with a single automatic renewal. The caller frees the response body.
static wr_err_t call(
    wr_client_t* client, const char* method, const char* url, const char* referer, const char* body,
    int timeout_ms, wr_response_t* response
) {
    memset(response, 0, sizeof(*response));
    for (int attempt = 0; attempt < 2; ++attempt) {
        wr_http_t req = {
            .method = method,
            .url = url,
            .referer = referer,
            .body = body,
            .body_len = body ? strlen(body) : 0,
            .timeout_ms = timeout_ms,
        };
        wr_err_t err = request(client, &req, &response->body, &response->len);
        response->status = req.status;
        if (err != WR_OK) return err;
        int code = 0;
        bool is_json = false;
        wr_err_t kind = json_error_of(response->body, response->len, &code, &is_json);
        if (kind == WR_ERR_PROTO) {
            free(response->body);
            response->body = NULL;
            return WR_ERR_PROTO;
        }
        if (kind == WR_OK) return WR_OK;
        free(response->body);
        response->body = NULL;
        response->len = 0;
        if (attempt == 1) return WR_ERR_AUTH;
        if (++client->auth_failures > 4) return WR_ERR_AUTH;
        err = wr_session_renew(client);
        if (err != WR_OK) return err;
    }
    return WR_ERR_AUTH;
}

/* ---- 登录 / Login ---- */

wr_err_t wr_login_begin(wr_client_t* client, char* qr_url, size_t cap) {
    client->login_uid[0] = '\0';
    wr_response_t response;
    wr_err_t err = call(client, "GET", WR_HOST "/api/auth/getLoginUid", NULL, NULL, 0, &response);
    if (err != WR_OK) return err;
    char uid[64];
    bool ok = wr_parse_login_uid(response.body, response.len, uid, sizeof(uid)) && strlen(uid) < sizeof(client->login_uid);
    free(response.body);
    if (!ok) return WR_ERR_PROTO;
    snprintf(client->login_uid, sizeof(client->login_uid), "%s", uid);
    int n = snprintf(qr_url, cap, WR_HOST "/web/confirm?uid=%s", uid);
    return n > 0 && (size_t)n < cap ? WR_OK : WR_ERR_ARG;
}

// 登录接口是长轮询：服务器挂住连接等扫码，超时即视为仍在等待。
// The login endpoint long-polls: the server holds the connection until a scan, so a timeout means still waiting.
wr_err_t wr_login_poll(wr_client_t* client) {
    if (!client->login_uid[0]) return WR_ERR_ARG;
    // 续期凭据只认这次登录服务器下发的那一份，先清掉上一个账号留下的。
    // Only a refresh token issued for this login counts; drop any left by a previous account.
    client->session.rt[0] = '\0';
    char url[192];
    snprintf(url, sizeof(url), WR_HOST "/api/auth/getLoginInfo?uid=%s&otp=", client->login_uid);
    wr_response_t response;
    wr_err_t err = call(client, "GET", url, WR_HOST "/", NULL, WR_LOGIN_POLL_MS, &response);
    if (err == WR_ERR_NET && response.status == 0) return WR_ERR_PENDING;
    if (err != WR_OK) return err;
    wr_login_info_t info;
    bool parsed = wr_parse_login_info(response.body, response.len, &info);
    free(response.body);
    if (!parsed) return response.status == 200 ? WR_ERR_PENDING : WR_ERR_PROTO;
    if (info.err_code == -2012 || info.err_code == -2010) return WR_ERR_AUTH;
    if (!info.succeed) {
        // LOGIN_TIMEOUT 表示二维码过期，需要重新取码；其余情况继续等。
        // LOGIN_TIMEOUT means the QR code expired and a new one is needed; otherwise keep waiting.
        return strcmp(info.logic_code, "LOGIN_TIMEOUT") == 0 ? WR_ERR_AUTH : WR_ERR_PENDING;
    }
    if (!info.vid[0] || !info.token[0]) return WR_ERR_PROTO;
    snprintf(client->session.vid, sizeof(client->session.vid), "%s", info.vid);
    snprintf(client->session.skey, sizeof(client->session.skey), "%s", info.token);
    // 会话密钥几小时就过期。服务器随登录响应下发续期凭据 wr_rt（Set-Cookie，上面请求时已吸收），
    // 必须留着：之后会话过期时靠它调 /web/login/renewal 换新密钥，不必重新扫码。
    // The session key expires after a few hours. The server issues the refresh token wr_rt
    // with the login response (Set-Cookie, absorbed during the request above) and it must be
    // kept: when the session expires it is what /web/login/renewal uses to issue a new key,
    // so the user does not have to scan again.
    // 网站用无符号 32 位十进制指纹区分设备；没有就生成一个并一直沿用。
    // The site tells devices apart by an unsigned 32-bit decimal fingerprint; create one once and keep it.
    if (!client->session.fp[0]) {
        uint32_t value = client->platform->random ? client->platform->random() : 0;
        snprintf(client->session.fp, sizeof(client->session.fp), "%u", (unsigned)value);
    }
    client->auth_failures = 0;
    if (client->platform->session_changed) client->platform->session_changed(&client->session);
    return WR_OK;
}

/* ---- 云端阅读时长 / Account reading time ---- */

#define WR_SKILLS_REFERER WR_HOST "/r/weread-skills"
#define WR_SKILLS_KEY_URL WR_HOST "/api/skills/apikeyGet?only_show=1"
#define WR_AGENT_GATEWAY "https://i.weread.qq.com/api/agent/gateway"
#define WR_CLOUD_TODAY_HTTP_MS 5000

static void clear_reading_secret(char* bytes, size_t len) {
    volatile char* p = bytes;
    while (len--) *p++ = '\0';
}

static bool usable_skill_key(const char* text, size_t cap) {
    if (strlen(text) + sizeof("Bearer ") > cap) return false;
    for (const unsigned char* byte = (const unsigned char*)text; *byte; ++byte) {
        if (*byte <= 0x20 || *byte >= 0x7f) return false;
    }
    return true;
}

static wr_err_t cloud_response_status(const cJSON* json) {
    // upgrade_info 只提示升级；同一响应的统计数据仍然有效。
    // upgrade_info is advisory; the accompanying statistics are still usable.
    if (!cJSON_IsObject(json)) return WR_ERR_PROTO;
    static const char* const names[] = {"errCode", "errcode", "errorCode", "code"};
    for (size_t i = 0; i < sizeof(names) / sizeof(*names); ++i) {
        const cJSON* code = cJSON_GetObjectItemCaseSensitive(json, names[i]);
        if (!code || cJSON_IsNull(code)) continue;
        double value;
        if (cJSON_IsNumber(code)) value = code->valuedouble;
        else if (cJSON_IsString(code) && code->valuestring) {
            char* end;
            const char* str = code->valuestring;
            value = strtod(str, &end);
            if (end == str || *end) return WR_ERR_PROTO;
        } else {
            return WR_ERR_PROTO;
        }
        if (value == -2012 || value == -2041 || value == -2010) return WR_ERR_AUTH;
        if (value != 0) return WR_ERR_PROTO;
    }
    const cJSON* success = cJSON_GetObjectItemCaseSensitive(json, "succ");
    if (!success || cJSON_IsTrue(success) || (cJSON_IsNumber(success) && success->valuedouble == 1) ||
        (cJSON_IsString(success) && strcmp(success->valuestring, "1") == 0)) {
        return WR_OK;
    }
    return WR_ERR_PROTO;
}

static const cJSON* cloud_response_data(const cJSON* root) {
    if (cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "readTimes")) ||
        cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "dailyReadTimes"))) return root;
    const cJSON* data = cJSON_GetObjectItemCaseSensitive(root, "data");
    if (cJSON_IsObject(data)) return data;
    const cJSON* result = cJSON_GetObjectItemCaseSensitive(root, "result");
    return cJSON_IsObject(result) ? result : root;
}

static wr_err_t read_skill_authorization(wr_client_t* client, char* auth, size_t cap) {
    wr_http_t req = {
        .method = "GET",
        .url = WR_SKILLS_KEY_URL,
        .referer = WR_SKILLS_REFERER,
        .x_vid = client->session.vid,
        .x_skey = client->session.skey,
        .timeout_ms = WR_CLOUD_TODAY_HTTP_MS,
        .no_redirect = true,
        .no_retry = true,
    };
    char* body;
    size_t len;
    wr_err_t err = request(client, &req, &body, &len);
    if (err != WR_OK) return err;
    cJSON* json = body ? cJSON_ParseWithLength(body, len) : NULL;
    err = req.status == 401 ? WR_ERR_AUTH : req.status == 403 ? WR_ERR_NEEDS_KEY : cloud_response_status(json);
    cJSON* key = cJSON_GetObjectItemCaseSensitive(json, "apikey");
    if (err == WR_OK) {
        const char* text = cJSON_IsString(key) ? key->valuestring : NULL;
        if (!text || !*text) {
            err = WR_ERR_NEEDS_KEY;
        } else if (!usable_skill_key(text, cap)) {
            err = WR_ERR_PROTO;
        } else {
            snprintf(auth, cap, "Bearer %s", text);
        }
    }
    if (cJSON_IsString(key)) clear_reading_secret(key->valuestring, strlen(key->valuestring));
    cJSON_Delete(json);
    if (body) clear_reading_secret(body, len);
    free(body);
    return err;
}

// 只记已知字段形状与相对日期；绝不记录响应正文或请求头。
// Log known schema flags and relative dates only, never response bodies or request headers.
static void log_cloud_shape(wr_client_t* client, const char* body, size_t len, uint32_t day, wr_err_t status) {
    if (!client->platform->log) return;
    cJSON* root = body ? cJSON_ParseWithLength(body, len) : NULL;
    const cJSON* data = cloud_response_data(root);
    const cJSON* buckets = cJSON_GetObjectItemCaseSensitive(data, "readTimes");
    const cJSON* daily = cJSON_GetObjectItemCaseSensitive(data, "dailyReadTimes");
    const cJSON* base = cJSON_GetObjectItemCaseSensitive(data, "baseTime");
    const char* first = cJSON_IsObject(buckets) && buckets->child ? buckets->child->string : NULL;
    const size_t first_len = first ? strlen(first) : 0;
    const bool digits = first_len && strspn(first, "0123456789") == first_len;
    const char* stamp_shape = !first_len ? "none" : digits && first_len == 13 ? "milliseconds" :
                              digits && first_len <= 10 ? "seconds" :
                              first_len == 10 && first[4] == '-' && first[7] == '-' ? "date" : "other";
    double base_stamp = cJSON_IsNumber(base) ? base->valuedouble : 0;
    if (cJSON_IsString(base) && base->valuestring) {
        char* end;
        base_stamp = strtod(base->valuestring, &end);
        if (end == base->valuestring || *end) base_stamp = 0;
    }
    int base_delta = base_stamp > 0 && base_stamp <= UINT32_MAX
                     ? (int)wr_beijing_day((uint32_t)base_stamp) - (int)day : -999;
    char today_key[24];
    snprintf(today_key, sizeof(today_key), "%llu", (unsigned long long)day * 86400 - 8 * 3600);
    LOG(client, "cloud reading schema: status=%d root=%d data=%d result=%d upgrade=%d daily_object=%d daily_array=%d "
        "read_times_object=%d buckets=%d bucket_format=%s base_delta=%d today_key=%d",
        status, cJSON_IsObject(root), cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "data")),
        cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(root, "result")),
        cJSON_GetObjectItemCaseSensitive(root, "upgrade_info") != NULL,
        cJSON_IsObject(daily), cJSON_IsArray(daily), cJSON_IsObject(buckets), cJSON_GetArraySize(buckets),
        stamp_shape, base_delta, cJSON_GetObjectItemCaseSensitive(buckets, today_key) != NULL);
    cJSON_Delete(root);
}

wr_err_t wr_reading_today_fetch(wr_client_t* client, uint32_t* day, uint64_t* seconds) {
    if (!client || !day || !seconds) return WR_ERR_ARG;
    if (!wr_client_has_session(client)) return WR_ERR_AUTH;
    char auth[WR_COOKIE_MAX + sizeof("Bearer ")] = {0};
    wr_err_t err = read_skill_authorization(client, auth, sizeof(auth));
    if (err != WR_OK) return err;

    uint32_t now = client->platform->now_s();
    if (!now) {
        clear_reading_secret(auth, sizeof(auth));
        return WR_ERR_CLOCK;
    }
    uint32_t today = wr_beijing_day(now);
    char query[124];
    snprintf(query, sizeof(query),
             "{\"api_name\":\"/readdata/detail\",\"mode\":\"weekly\",\"baseTime\":%lu,\"skill_version\":\"1.0.6\"}",
             (unsigned long)now);
    wr_http_t req = {
        .method = "POST",
        .url = WR_AGENT_GATEWAY,
        .body = query,
        .body_len = strlen(query),
        .auth = auth,
        .timeout_ms = WR_CLOUD_TODAY_HTTP_MS,
        .no_redirect = true,
        .no_retry = true,
    };
    char* body;
    size_t len;
    err = request(client, &req, &body, &len);
    clear_reading_secret(auth, sizeof(auth));
    if (err != WR_OK) return err;
    if (req.status == 401 || req.status == 403) {
        err = WR_ERR_NEEDS_KEY;
    } else {
        cJSON* json = body ? cJSON_ParseWithLength(body, len) : NULL;
        err = cloud_response_status(json);
        if (err == WR_OK) {
            const cJSON* data = cloud_response_data(json);
            if (data != json) err = cloud_response_status(data);
        }
        cJSON_Delete(json);
        if (err == WR_ERR_AUTH) err = WR_ERR_NEEDS_KEY;
        if (err == WR_OK && !wr_parse_reading_today(body, len, today, seconds)) {
            log_cloud_shape(client, body, len, today, err);
            err = WR_ERR_PROTO;
        } else if (err == WR_ERR_PROTO) {
            log_cloud_shape(client, body, len, today, err);
        }
    }
    free(body);
    if (err == WR_OK) *day = today;
    return err;
}

/* ---- 书架与书 / Shelf and books ---- */

wr_err_t wr_shelf_fetch(wr_client_t* client, char** body, size_t* len) {
    *body = NULL;
    *len = 0;
    wr_response_t response;
    wr_err_t err = call(client, "GET", WR_HOST "/web/shelf/sync", NULL, NULL, 0, &response);
    if (err != WR_OK) return err;
    *body = response.body;
    *len = response.len;
    return WR_OK;
}

wr_err_t wr_shelf_sync(wr_client_t* client, wr_shelf_book_t** books, size_t* count) {
    *books = NULL;
    *count = 0;
    char* body = NULL;
    size_t len = 0;
    wr_err_t err = wr_shelf_fetch(client, &body, &len);
    if (err != WR_OK) return err;
    bool ok = wr_parse_shelf(body, len, books, count);
    free(body);
    return ok ? WR_OK : WR_ERR_PROTO;
}

void wr_reader_url(const char* book_id, const char* chapter_uid, char* out, size_t cap) {
    char book[WR_ID_MAX], chapter[WR_ID_MAX];
    if (!wr_encode_id(book_id, book, sizeof(book))) {
        out[0] = '\0';
        return;
    }
    if (chapter_uid && wr_encode_id(chapter_uid, chapter, sizeof(chapter))) {
        snprintf(out, cap, WR_HOST "/web/reader/%sk%s", book, chapter);
    } else {
        snprintf(out, cap, WR_HOST "/web/reader/%s", book);
    }
}

bool wr_book_reserve(wr_book_t* book, size_t count) {
    wr_toc_entry_t* chapters = wr_realloc(book->chapters, count * sizeof(*chapters));
    if (!chapters && count) return false;
    book->chapters = chapters;
    return true;
}

void wr_book_free(wr_book_t* book) {
    free(book->chapters);
    memset(book, 0, sizeof(*book));
}

wr_err_t wr_book_load(wr_client_t* client, const char* book_id, wr_book_t* book) {
    memset(book, 0, sizeof(*book));
    char url[320];
    wr_reader_url(book_id, NULL, url, sizeof(url));
    for (int attempt = 0; attempt < 2; ++attempt) {
        wr_response_t response;
        wr_err_t err = call(client, "GET", url, url, NULL, 0, &response);
        if (err != WR_OK) return err;
        size_t count = 0;
        wr_book_info_t info;
        bool ok = wr_parse_reader_page(response.body, response.len, &info, NULL, 0, &count);
        bool no_memory = ok && count && !wr_book_reserve(book, count);
        if (ok && !no_memory) {
            memset(book->chapters, 0, count * sizeof(*book->chapters));
            ok = wr_parse_reader_page(response.body, response.len, &info, book->chapters, count, &count);
        }
        free(response.body);
        if (!ok || no_memory) {
            wr_book_free(book);
            return no_memory ? WR_ERR_NOMEM : WR_ERR_PROTO;
        }
        book->info = info;
        book->chapter_count = count;
        if (count > 0) return WR_OK;
        // 会话过期时这一页仍是 200，只是不带目录（实测 45 KB，正常 245 KB）。续期一次再取；
        // 还是没有目录就按登录过期处理，绝不能当成“0 章的书”下载成功。
        // With an expired session this page still answers 200 but carries no table of contents
        // (45 KB where a valid session gets 245 KB). Renew once and fetch it again; still
        // nothing means the login has expired, never a book with zero chapters.
        if (attempt == 1 || ++client->auth_failures > 4) return WR_ERR_AUTH;
        LOG(client, "reader page has no chapters, renewing the session");
        err = wr_session_renew(client);
        if (err != WR_OK) return err;
    }
    return WR_ERR_AUTH;
}

// 读回一本书的云端进度：GET /web/book/getProgress?bookId=。用来核对上报是否生效。
// Read a book's cloud progress back: GET /web/book/getProgress?bookId=, to confirm a report took.
wr_err_t wr_progress_fetch(wr_client_t* client, const char* book_id, wr_cloud_progress_t* out) {
    memset(out, 0, sizeof(*out));
    if (!wr_safe_token(book_id)) return WR_ERR_ARG;
    char url[192];
    uint64_t cache_key = (uint64_t)client->platform->now_s() * 1000u + client->platform->random() % 1000u;
    snprintf(url, sizeof(url), WR_HOST "/web/book/getProgress?bookId=%s&_=%llu", book_id,
             (unsigned long long)cache_key);
    wr_response_t response;
    wr_err_t err = call(client, "GET", url, NULL, NULL, 0, &response);
    if (err != WR_OK) return err;
    bool ok = wr_parse_cloud_progress(response.body, response.len, book_id, out);
    free(response.body);
    return ok ? WR_OK : WR_ERR_PROTO;
}

wr_err_t wr_book_refresh(wr_client_t* client, wr_book_t* book, const char* chapter_uid) {
    char url[320];
    wr_reader_url(book->info.book_id, chapter_uid, url, sizeof(url));
    wr_response_t response;
    wr_err_t err = call(client, "GET", url, url, NULL, 0, &response);
    if (err != WR_OK) return err;
    char psvts[WR_PSVTS_MAX], pclts[WR_PSVTS_MAX], token[WR_TOKEN_MAX];
    bool ok = wr_find_json_string((const uint8_t*)response.body, response.len, "psvts", psvts, sizeof(psvts)) &&
              wr_safe_token(psvts);
    if (ok) {
        snprintf(book->info.psvts, sizeof(book->info.psvts), "%s", psvts);
        book->info.pclts[0] = '\0';
        if (wr_find_json_string((const uint8_t*)response.body, response.len, "pclts", pclts, sizeof(pclts)) &&
            wr_safe_token(pclts) && wr_has_usable_pclts(pclts)) {
            snprintf(book->info.pclts, sizeof(book->info.pclts), "%s", pclts);
        }
        book->info.token[0] = '\0';
        if (wr_find_json_string((const uint8_t*)response.body, response.len, "token", token, sizeof(token)) &&
            wr_safe_token(token)) {
            snprintf(book->info.token, sizeof(book->info.token), "%s", token);
        }
    }
    free(response.body);
    return ok ? WR_OK : WR_ERR_PROTO;
}

/* ---- 章节正文 / Chapter content ---- */

typedef enum {
    RESP_SHARD, ///< <MD5 前缀><编码正文>。/ <MD5 prefix><encoded body>.
    RESP_EMPTY_OBJECT, ///< {}，票据或权限不对。/ {}, wrong ticket or entitlement.
    RESP_META, ///< TXT 书的章节明文 JSON。/ JSON holding a TXT chapter.
    RESP_ERROR, ///< 带 errCode 的 JSON。/ JSON carrying errCode.
    RESP_ZIP, ///< 整本压缩包，暂不支持。/ Whole-book archive, unsupported.
    RESP_OTHER,
} wr_response_kind_t;

static wr_response_kind_t classify(const char* body, size_t len) {
    size_t i = 0;
    while (i < len && (body[i] == ' ' || body[i] == '\t' || body[i] == '\r' || body[i] == '\n')) ++i;
    if (len - i >= 4 && memcmp(body + i, "PK\x03\x04", 4) == 0) return RESP_ZIP;
    if (i < len && body[i] == '{') {
        if (wr_is_empty_object(body + i, len - i)) return RESP_EMPTY_OBJECT;
        int code = 0;
        if (wr_json_has_key(body + i, len - i, "bookId")) return RESP_META;
        return wr_json_error_code(body + i, len - i, &code) ? RESP_ERROR : RESP_OTHER;
    }
    if (len - i >= 33 && wr_is_hex(body + i, 32) && wr_shard_valid((const uint8_t*)body + i, len - i)) return RESP_SHARD;
    return RESP_OTHER;
}

// 取一个分片。403 原样返回给调用方（可能是章节受限而不是登录问题）。
// Fetch one shard. A 403 goes back to the caller (it may be a chapter restriction, not a login issue).
static wr_err_t fetch_shard(
    wr_client_t* client, const wr_book_t* book, const char* chapter_uid, const char* endpoint, char** body,
    size_t* len, wr_response_kind_t* kind
) {
    *body = NULL;
    *len = 0;
    *kind = RESP_OTHER;
    uint32_t now = client->platform->now_s();
    if (!now) return WR_ERR_CLOCK;
    char request_body[WR_BODY_MAX], referer[320], url[96];
    if (!wr_build_content_body(book->info.book_id, chapter_uid, book->info.psvts, now, client->platform->random(),
                               request_body, sizeof(request_body))) {
        return WR_ERR_ARG;
    }
    wr_reader_url(book->info.book_id, chapter_uid, referer, sizeof(referer));
    snprintf(url, sizeof(url), WR_HOST "/web/book/chapter/%s", endpoint);
    wr_http_t req = {
        .method = "POST",
        .url = url,
        .referer = referer,
        .body = request_body,
        .body_len = strlen(request_body),
    };
    wr_err_t err = request(client, &req, body, len);
    if (err != WR_OK) return err;
    if (req.status == 401) {
        free(*body);
        *body = NULL;
        return WR_ERR_AUTH;
    }
    *kind = req.status == 403 ? RESP_EMPTY_OBJECT : classify(*body, *len);
    if (*kind == RESP_OTHER) {
        free(*body);
        *body = NULL;
        *len = 0;
    }
    return WR_OK;
}

// TXT 明文规范化后输出。/ Normalize TXT content into the output buffer.
static wr_err_t finish_text(const char* raw, size_t raw_len, char** text, size_t* text_len) {
    char* out = (char*)wr_malloc(raw_len * 2 + 64);
    if (!out) return WR_ERR_NOMEM;
    size_t n = wr_txt_normalize(raw, raw_len, out, raw_len * 2 + 64);
    if (!n) {
        free(out);
        return WR_ERR_NOMEM;
    }
    *text = out;
    *text_len = n;
    return WR_OK;
}

wr_err_t wr_chapter_load(wr_client_t* client, wr_book_t* book, size_t index, char** text, size_t* text_len) {
    *text = NULL;
    *text_len = 0;
    if (!book || index >= book->chapter_count) return WR_ERR_ARG;
    char uid[24];
    snprintf(uid, sizeof(uid), "%llu", (unsigned long long)book->chapters[index].uid);
    bool renewed = false, refreshed = false;
    char* shard[3] = {0};
    size_t shard_len[3] = {0};

    // 所有分片统一从这里释放并置空，任何出口都不留悬空指针。
    // Every exit releases all shards here and nulls them, so no path keeps a dangling pointer.
#define RELEASE_SHARDS() \
    do { \
        for (int i = 0; i < 3; ++i) { \
            free(shard[i]); \
            shard[i] = NULL; \
        } \
    } while (0)
#define FAIL(err_value) \
    do { \
        RELEASE_SHARDS(); \
        return (err_value); \
    } while (0)

    for (;;) {
        if (cancelled(client)) return WR_ERR_CANCEL;
        if (!book->info.psvts[0]) {
            wr_err_t err = wr_book_refresh(client, book, uid);
            if (err != WR_OK) return err;
            refreshed = true;
        }

        wr_response_kind_t kind = RESP_OTHER;
        wr_err_t err = fetch_shard(client, book, uid, "e_0", &shard[0], &shard_len[0], &kind);
        if (err == WR_ERR_AUTH) goto renew;
        if (err != WR_OK) FAIL(err);

        int code = 0;
        if (kind == RESP_EMPTY_OBJECT) goto refresh;
        if (kind == RESP_ZIP) FAIL(WR_ERR_UNAVAIL);
        if (kind == RESP_ERROR) {
            wr_json_error_code(shard[0], shard_len[0], &code);
            if (code == -2012 || code == -2010) goto renew;
            FAIL(WR_ERR_PROTO);
        }
        if (kind == RESP_META) {
            // TXT 书：e_0 直接给出整章明文；为空时退回 t_0/t_1 分片。
            // TXT books return the whole chapter in e_0; fall back to t_0/t_1 when it is empty.
            char* content = (char*)wr_malloc(shard_len[0] + 1);
            size_t content_len = 0;
            bool has = content && wr_parse_txt_content(shard[0], shard_len[0], content, shard_len[0] + 1, &content_len);
            free(shard[0]);
            shard[0] = NULL;
            if (has) {
                wr_err_t done = finish_text(content, content_len, text, text_len);
                free(content);
                if (done != WR_OK) {
                    free(*text);
                    *text = NULL;
                }
                return done;
            }
            free(content);
            static const char* const k_txt[] = {"t_0", "t_1"};
            for (int i = 0; i < 2; ++i) {
                err = fetch_shard(client, book, uid, k_txt[i], &shard[i], &shard_len[i], &kind);
                if (err == WR_ERR_AUTH) goto renew;
                if (err != WR_OK) FAIL(err);
                if (kind == RESP_EMPTY_OBJECT) goto refresh;
                if (kind == RESP_ERROR) {
                    wr_json_error_code(shard[i], shard_len[i], &code);
                    if (code == -2012 || code == -2010) goto renew;
                }
                if (kind != RESP_SHARD) FAIL(WR_ERR_UNAVAIL);
            }
            size_t total = shard_len[0] + shard_len[1] - 64;
            uint8_t* plain = (uint8_t*)wr_malloc(total + 1);
            size_t plain_len = 0;
            bool ok = plain && total > 2 &&
                      wr_decode_shards((const uint8_t* const*)shard, shard_len, 2, plain, total, &plain_len);
            RELEASE_SHARDS();
            if (!ok) {
                free(plain);
                return WR_ERR_UNAVAIL;
            }
            wr_err_t done = finish_text((const char*)plain, plain_len, text, text_len);
            free(plain);
            if (done != WR_OK) {
                free(*text);
                *text = NULL;
            }
            return done;
        }
        if (kind != RESP_SHARD) FAIL(WR_ERR_PROTO);

        // 出版书：e_0 + e_1 + e_3 解出 XHTML 再转纯文本。
        // Published books: e_0 + e_1 + e_3 decode to XHTML, then to plain text.
        static const char* const k_epub[] = {"e_1", "e_3"};
        for (int i = 0; i < 2; ++i) {
            err = fetch_shard(client, book, uid, k_epub[i], &shard[i + 1], &shard_len[i + 1], &kind);
            if (err == WR_ERR_AUTH) goto renew;
            if (err != WR_OK) FAIL(err);
            if (kind == RESP_EMPTY_OBJECT) goto refresh;
            if (kind == RESP_ERROR) {
                wr_json_error_code(shard[i + 1], shard_len[i + 1], &code);
                if (code == -2012 || code == -2010) goto renew;
                FAIL(WR_ERR_PROTO);
            }
            if (kind != RESP_SHARD) FAIL(WR_ERR_UNAVAIL);
        }
        size_t total = shard_len[0] + shard_len[1] + shard_len[2] - 96;
        uint8_t* xhtml = (uint8_t*)wr_malloc(total + 1);
        size_t xhtml_len = 0;
        bool ok = xhtml && total > 2 &&
                  wr_decode_shards((const uint8_t* const*)shard, shard_len, 3, xhtml, total, &xhtml_len);
        RELEASE_SHARDS();
        if (!ok) {
            free(xhtml);
            return WR_ERR_UNAVAIL;
        }
        char* out = (char*)wr_malloc(xhtml_len * 2 + 64);
        size_t out_len = out ? wr_xhtml_to_text((const char*)xhtml, xhtml_len, out, xhtml_len * 2 + 64) : 0;
        free(xhtml);
        if (!out_len) {
            free(out);
            return WR_ERR_NOMEM;
        }
        *text = out;
        *text_len = out_len;
        return WR_OK;

    renew:
        // 会话过期：续期一次后重试，票据一并刷新。
        // Expired session: renew once and retry, refreshing the tickets as well.
        RELEASE_SHARDS();
        if (renewed) return WR_ERR_AUTH;
        renewed = true;
        book->info.psvts[0] = '\0';
        if (++client->auth_failures > 4) return WR_ERR_AUTH;
        err = wr_session_renew(client);
        if (err != WR_OK) return err;
        continue;

    refresh:
        // 服务器回 {} 多半是票据过期：刷新这一章的阅读页后重来。
        // {} usually means a stale ticket: refetch this chapter's reader page and retry.
        RELEASE_SHARDS();
        if (refreshed) return WR_ERR_UNAVAIL;
        book->info.psvts[0] = '\0';
        continue;
    }
#undef RELEASE_SHARDS
#undef FAIL
}

/* ---- 上报 / Reports ---- */

wr_err_t wr_read_report(wr_client_t* client, const wr_read_params_t* params) {
    // 没有会话就不发，记录留给下次联网。
    // Without a session nothing is sent; the record waits for the next connection.
    if (!wr_client_has_session(client)) return WR_ERR_AUTH;
    wr_read_params_t p = *params;
    if (!p.now) {
        p.now = client->platform->now_s();
        if (!p.now) return WR_ERR_CLOCK;
    }
    if (p.report) {
        if (!p.ts) p.ts = (uint64_t)p.now * 1000u + client->platform->random() % 1000u;
        if (!p.rn) p.rn = client->platform->random() % 1000u;
    }
    char body[WR_BODY_MAX], referer[320];
    if (!wr_build_read_body(&p, body, sizeof(body))) return WR_ERR_ARG;
    wr_reader_url(p.book_id, p.chapter_uid, referer, sizeof(referer));
    bool counts_time = p.report && p.rt;
    for (int attempt = 0; attempt < 2; ++attempt) {
        wr_http_t req = {
            .method = "POST",
            .url = WR_HOST "/web/book/read",
            .referer = referer,
            .body = body,
            .body_len = strlen(body),
            .no_replay = counts_time,
        };
        char* response = NULL;
        size_t len = 0;
        wr_err_t err = request(client, &req, &response, &len);
        if (counts_time && err == WR_ERR_STATUS && req.status >= 500) return WR_ERR_UNCERTAIN;
        if (err != WR_OK) return err;
        int code = 0;
        bool confirmed = false;
        bool is_json = wr_parse_read_ack(response, len, &code, &confirmed);
        wr_err_t kind = WR_ERR_STATUS;
        if (req.status == 401 || code == -2012 || code == -2010) {
            kind = WR_ERR_AUTH;
        } else if (req.status == 200) {
            // 进入章节的 {} 只表示请求返回，位置需另行读回。时长要有明确确认。
            // An enter request can return {}; verify the position separately. Time requires an explicit acknowledgment.
            if (confirmed || (code == 0 && !counts_time && (!len || (!p.report && is_json)))) kind = WR_OK;
            else if (counts_time && code == 0) kind = WR_ERR_UNCERTAIN;
            else kind = WR_ERR_PROTO;
        }
        free(response);
        if (kind == WR_OK) {
            client->auth_failures = 0;
            return WR_OK;
        }
        if (kind != WR_ERR_AUTH || attempt == 1) return kind;
        if (++client->auth_failures > 4) return WR_ERR_AUTH;
        // 上报里的 ct 参与签名，重发前重新取时间。
        // ct is signed, so take a fresh time before resending.
        p.now = client->platform->now_s();
        if (!p.now) return WR_ERR_CLOCK;
        if (p.report) p.ts = (uint64_t)p.now * 1000u + client->platform->random() % 1000u;
        err = wr_session_renew(client);
        if (err != WR_OK) return err;
        if (!wr_build_read_body(&p, body, sizeof(body))) return WR_ERR_ARG;
    }
    return WR_ERR_AUTH;
}
