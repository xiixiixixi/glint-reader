/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 设备侧平台层的实现。Wi-Fi 的起停顺序与传书组件一致：网络接口、事件循环、驱动都在
 * 不用时整体释放，浅睡前不留 Wi-Fi。
 *
 * Device platform layer. Wi-Fi is raised and torn down in the same order as
 * the transfer component: netif, event loop and driver are all released when
 * idle, so no Wi-Fi survives into light sleep.
 */

#include "weread_net.h"

#include <stdarg.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_sntp.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "nvs.h"

#include "read_pico_transfer.h"

#define TAG "weread_net"

#define WR_CONNECT_WAIT_MS 20000
#define WR_CONNECT_RETRY_MS 1000
#define WR_CONNECT_SETTLE_MS 100
#define WR_SNTP_WAIT_MS 12000
#define WR_SNTP_RETRY_MS 2000
#define WR_HTTP_TIMEOUT_MS 20000
#define WR_HTTP_MAX_RESPONSE (6 * 1024 * 1024)
#define WR_NVS_NS "weread"
#define WR_TIME_VALID_S 1600000000

static const int k_bit_got_ip = BIT0;

static EventGroupHandle_t s_events;
static volatile bool s_disconnected; ///< 收到过断开事件，等待重连。/ A disconnect arrived and a reconnect is pending.
static esp_netif_t* s_netif;
static esp_event_handler_instance_t s_wifi_event, s_ip_event;
static atomic_bool s_wifi_ready;
static atomic_bool s_has_ip;
static bool s_started, s_loop_owned, s_up;
static bool s_ps_saved; ///< 空闲省电已打开。/ Power save is on because the network is idle.
static uint8_t s_channel; ///< 上次连上的信道，仅作扫描起点。/ Channel of the last connection; only the scan's starting point.
static esp_http_client_handle_t s_client;
static bool s_client_no_redirect;
static volatile bool s_cancel;

/* ---- 时钟与取消 / Clock and cancellation ---- */

static bool cancelled(void) {
    return s_cancel;
}

static bool time_valid(void) {
    return (uint64_t)time(NULL) >= WR_TIME_VALID_S;
}

/* ---- 内部栈上的 flash 操作 / Flash-touching work on an internal stack ---- */

// IDF 不允许栈在 PSRAM 上的任务执行会关闭 flash 缓存的操作：读写 NVS、启动或停止 Wi-Fi 时读写
// 射频校准数据，都会触发断言并重启。调用方（微信读书后台任务）的栈就在 PSRAM 里，所以这类操作
// 放进一个短暂的任务去做，它的栈在内部内存中；调用方等它做完再继续。
// IDF does not allow a task whose stack is in PSRAM to do anything that disables the
// flash cache: NVS access and the RF calibration data read or written when Wi-Fi starts
// or stops all trip an assert and reboot. The caller (the WeRead worker) keeps its stack
// in PSRAM, so such work runs on a short-lived task with an internal stack and the caller
// waits for it to finish.

#define WR_FLASH_TASK_STACK 8192

typedef struct {
    void (*fn)(void*);
    void* arg;
    SemaphoreHandle_t done;
} flash_job_t;

static void flash_task(void* param) {
    flash_job_t* job = param;
    job->fn(job->arg);
    // 最后一步才唤醒调用方：此后不再访问 job，因为它在调用方的栈上。
    // Wake the caller last: job lives in the caller's frame and must not be touched after this.
    xSemaphoreGive(job->done);
    vTaskDelete(NULL);
}

// 在内部栈上运行 fn(arg) 并等待结束；任务建不起来（内部内存不足）时返回 false，什么也不做。
// Run fn(arg) on an internal stack and wait for it; returns false without running anything
// if the task cannot be created (internal memory exhausted).
bool weread_net_run_on_flash_stack(void (*fn)(void*), void* arg) {
    flash_job_t job = {.fn = fn, .arg = arg, .done = xSemaphoreCreateBinary()};
    if (!job.done) return false;
    // xTaskCreate 的任务栈总是从内部内存分配。/ xTaskCreate always allocates the stack internally.
    if (xTaskCreate(flash_task, "weread_flash", WR_FLASH_TASK_STACK, &job, 5, NULL) != pdPASS) {
        vSemaphoreDelete(job.done);
        return false;
    }
    xSemaphoreTake(job.done, portMAX_DELAY);
    vSemaphoreDelete(job.done);
    return true;
}

/* ---- Wi-Fi / Wi-Fi ---- */

static void on_event(void* arg, esp_event_base_t base, int32_t id, void* data) {
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        // 连接由 wifi_up 在稍作停顿后发起。/ wifi_up connects after a short settle.
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        // 记住路由器的信道，下次从这里开始扫（真机全频段扫描要 6 秒，2026-11-27）。
        // Remember the router's channel so the next scan starts there (a full sweep took 6 s on the device, 2026-11-27).
        const wifi_event_sta_connected_t* event = data;
        if (event && event->channel >= 1 && event->channel <= 14) s_channel = event->channel;
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_has_ip = false;
        const wifi_event_sta_disconnected_t* event = data;
        if (s_events) xEventGroupClearBits(s_events, k_bit_got_ip);
        s_disconnected = true;
        // 15 = 四次握手超时（常见于密码不对），201 = 找不到网络。
        // 15 = 4-way handshake timeout (often a wrong password), 201 = network not found.
        ESP_LOGW(TAG, "sta disconnected reason=%u rssi=%d", event ? (unsigned)event->reason : 0,
                 event ? (int)event->rssi : 0);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_has_ip = true;
        if (s_events) xEventGroupSetBits(s_events, k_bit_got_ip);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        s_has_ip = false;
        if (s_events) xEventGroupClearBits(s_events, k_bit_got_ip);
    }
}

void weread_net_release_http(void) {
    if (s_client) {
        esp_http_client_cleanup(s_client);
        s_client = NULL;
    }
}

// 必须在内部栈上执行：停止 Wi-Fi 会读写 flash 里的射频校准数据。
// Must run on an internal stack: stopping Wi-Fi reads and writes the RF calibration data in flash.
static void wifi_down(void) {
    weread_net_release_http();
    s_up = false;
    s_ps_saved = false;
    if (s_started) {
        esp_err_t err = esp_wifi_stop();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_STARTED && err != ESP_ERR_WIFI_NOT_INIT) {
            ESP_LOGW(TAG, "Wi-Fi stop postponed: %s", esp_err_to_name(err));
            return;
        }
        s_started = false;
    }
    if (s_wifi_ready) {
        esp_err_t err = esp_wifi_deinit();
        if (err != ESP_OK && err != ESP_ERR_WIFI_NOT_INIT) {
            if (err == ESP_ERR_WIFI_NOT_STOPPED) s_started = true;
            ESP_LOGW(TAG, "Wi-Fi deinit postponed: %s", esp_err_to_name(err));
            return;
        }
        s_wifi_ready = false;
    }
    if (s_wifi_event) {
        esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, s_wifi_event);
        s_wifi_event = NULL;
    }
    if (s_ip_event) {
        esp_event_handler_instance_unregister(IP_EVENT, ESP_EVENT_ANY_ID, s_ip_event);
        s_ip_event = NULL;
    }
    s_has_ip = false;
    if (s_netif) {
        esp_netif_destroy_default_wifi(s_netif);
        s_netif = NULL;
    }
    if (s_loop_owned) {
        esp_event_loop_delete_default();
        s_loop_owned = false;
    }
    if (s_events) xEventGroupClearBits(s_events, k_bit_got_ip);
}

// 空闲时不断开 Wi-Fi，只切到省电：断开重连要一两秒，停止 Wi-Fi 时还偶发卡十秒
//（2026-11-27 真机：wifi:timeout when WiFi un-init）。下一次请求前再关掉省电。
// When idle, keep Wi-Fi associated and switch it to power save: tearing down and redialling costs
// a second or two and the stop once hung for ten seconds (device, 2026-11-27: "timeout when WiFi
// un-init"). Power save is switched off again before the next request.
bool weread_net_idle(void) {
    if (!s_up || s_ps_saved) return false;
    esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    s_ps_saved = true;
    return true;
}

static void wifi_down_job(void* arg) {
    (void)arg;
    wifi_down();
}

void weread_net_down(void) {
    weread_net_run_on_flash_stack(wifi_down_job, NULL);
}

// 必须在内部栈上执行：读保存的 Wi-Fi 账号和启动 Wi-Fi 都要访问 flash。
// Must run on an internal stack: reading the saved Wi-Fi credentials and starting Wi-Fi
// both touch the flash.
// 连接「传书」页保存的网络。STA 设置与原厂传书页一致（2026-11-26 在这台设备上验证过能连上）；
// 联网期间关闭省电；每轮最多 20 秒，断开后隔 1 秒重连。
// Join the network saved on the Transfer page with the same station settings as the
// stock Transfer page (verified to connect on this device on 2026-11-26); power save is
// off while up; a round allows 20 seconds, reconnecting 1 second after each disconnect.
static esp_err_t wifi_up(void) {
    char ssid[33] = {0};
    char password[65] = {0};
    esp_err_t err = read_pico_transfer_load_wifi(ssid, password);
    if (err != ESP_OK) return err;
    if (!s_events) s_events = xEventGroupCreate();
    if (!s_events) {
        memset(password, 0, sizeof(password));
        return ESP_ERR_NO_MEM;
    }
    err = esp_netif_init();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) goto done;
    err = esp_event_loop_create_default();
    if (err == ESP_OK) s_loop_owned = true;
    else if (err != ESP_ERR_INVALID_STATE) goto done;
    s_netif = esp_netif_create_default_wifi_sta();
    if (!s_netif) {
        err = ESP_ERR_NO_MEM;
        goto fail;
    }
    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    err = esp_wifi_init(&init);
    if (err != ESP_OK) goto fail;
    s_wifi_ready = true;
    err = esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, &s_wifi_event);
    if (err != ESP_OK) goto fail;
    err = esp_event_handler_instance_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, &s_ip_event);
    if (err != ESP_OK) goto fail;
    err = esp_wifi_set_storage(WIFI_STORAGE_RAM);
    if (err != ESP_OK) goto fail;
    err = esp_wifi_set_mode(WIFI_MODE_STA);
    if (err != ESP_OK) goto fail;
    wifi_config_t wifi = {0};
    memcpy(wifi.sta.ssid, ssid, strlen(ssid));
    memcpy(wifi.sta.password, password, strlen(password));
    wifi.sta.threshold.authmode = password[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wifi.sta.pmf_cfg.capable = true;
    wifi.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;
    // 从上次的信道开始扫，找不到再扫完其余信道。/ Start scanning on the last channel; the rest is still scanned when it is not found.
    wifi.sta.channel = s_channel;
    err = esp_wifi_set_config(WIFI_IF_STA, &wifi);
    if (err != ESP_OK) goto fail;
    err = esp_wifi_start();
    if (err != ESP_OK) goto fail;
    s_started = true;
    // 联网只在短时间内进行：关掉省电，避免 TLS 握手时丢包和秒级延迟（CrossMux 传输时同样关闭）。
    // Networking only runs in short bursts: disable power save to avoid dropped
    // packets and multi-second delays during TLS handshakes (CrossMux does the same for transfers).
    esp_wifi_set_ps(WIFI_PS_NONE);
    s_disconnected = false;
    vTaskDelay(pdMS_TO_TICKS(WR_CONNECT_SETTLE_MS));
    // 第一次连接必须在这里发起（2026-11-27 真机日志：漏了它，每次都要等下面循环里 5 秒的兜底才开始连）。
    // The first connect must be issued here (device log, 2026-11-27: without it every attempt waited for
    // the loop's 5-second fallback before connecting at all).
    err = esp_wifi_connect();
    if (err != ESP_OK) goto fail;

    int64_t started = esp_timer_get_time();
    int64_t last_try = started;
    while (!cancelled()) {
        EventBits_t bits = xEventGroupWaitBits(s_events, k_bit_got_ip, pdFALSE, pdFALSE, pdMS_TO_TICKS(200));
        if (bits & k_bit_got_ip) break;
        int64_t now = esp_timer_get_time();
        if (now - started >= (int64_t)WR_CONNECT_WAIT_MS * 1000) {
            err = ESP_ERR_TIMEOUT;
            goto fail;
        }
        // 断开后隔 1 秒再连；一直没断开也没连上时每 5 秒重新发起。
        // Reconnect 1 second after a disconnect; if nothing happens at all, restart every 5 seconds.
        if (s_disconnected && now - last_try >= (int64_t)WR_CONNECT_RETRY_MS * 1000) {
            s_disconnected = false;
            last_try = now;
            esp_wifi_connect();
        } else if (!s_disconnected && now - last_try >= (int64_t)5000000) {
            last_try = now;
            esp_wifi_disconnect();
            esp_wifi_connect();
        }
    }
    if (cancelled()) {
        err = ESP_ERR_INVALID_STATE;
        goto fail;
    }
    goto done;

fail:
    wifi_down();
done:
    memset(password, 0, sizeof(password));
    return err;
}

static void wifi_up_job(void* arg) {
    *(esp_err_t*)arg = wifi_up();
}

// TLS 证书校验依赖正确时间：设备没有 RTC，必须先对时。
// TLS certificate checks need the right time, and the device has no RTC, so sync first.
static esp_err_t sync_time(void) {
    if (time_valid()) return ESP_OK;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    // 两个对时服务器轮着问（CONFIG_LWIP_SNTP_MAX_SERVERS=2）：2026-11-27 真机上只配一个时
    // 开机后第一次联网连续 12 秒都对不上时，网络被拆掉重来。
    // Ask two time servers in turn (CONFIG_LWIP_SNTP_MAX_SERVERS=2): with a single server the first
    // connection after boot once failed to sync for 12 s on the device, 2026-11-27, and the network
    // was torn down and brought back.
    esp_sntp_setservername(0, "ntp.aliyun.com");
    esp_sntp_setservername(1, "ntp.tencent.com");
    esp_sntp_init();
    int64_t started = esp_timer_get_time();
    int64_t last_request = started;
    while (!time_valid() && !cancelled() && esp_timer_get_time() - started < (int64_t)WR_SNTP_WAIT_MS * 1000) {
        vTaskDelay(pdMS_TO_TICKS(200));
        // 对时走 UDP，第一个请求可能丢；客户端自己要一小时后才会重发，这里每 2 秒重新发起。
        // SNTP is UDP and the first request can be lost; on its own the client would not resend
        // for an hour, so start over every 2 seconds.
        if (!time_valid() && esp_timer_get_time() - last_request >= (int64_t)WR_SNTP_RETRY_MS * 1000) {
            last_request = esp_timer_get_time();
            esp_sntp_stop();
            esp_sntp_init();
        }
    }
    esp_sntp_stop();
    return time_valid() ? ESP_OK : ESP_ERR_TIMEOUT;
}

bool weread_net_is_up(void) {
    // 停止超时仍持有驱动；后台会继续尝试释放。/ Keep ownership visible until teardown succeeds so the worker can retry.
    return s_wifi_ready;
}

bool weread_net_has_ip(void) {
    return s_wifi_ready && s_has_ip;
}

volatile bool* weread_net_cancel_flag(void) {
    return &s_cancel;
}

esp_err_t weread_net_up(void) {
    if (s_wifi_ready && (!s_up || !(xEventGroupGetBits(s_events) & k_bit_got_ip))) {
        // 断线或上次没有完全停止时，先收完旧驱动再重新连接。/ Finish a partial teardown or drop a stale link before reconnecting.
        weread_net_down();
        if (s_wifi_ready) return ESP_FAIL;
        if (cancelled()) return ESP_ERR_TIMEOUT;
    }
    if (s_up) {
        if (s_ps_saved) {
            esp_wifi_set_ps(WIFI_PS_NONE);
            s_ps_saved = false;
        }
        return ESP_OK;
    }
    read_pico_transfer_status_t transfer;
    read_pico_transfer_get_status(&transfer);
    // 传书页在用网络时不能同时起 Wi-Fi 驱动。
    // The Wi-Fi driver cannot start while the transfer page owns the network.
    if (transfer.state != READ_PICO_TRANSFER_STOPPED) return ESP_ERR_INVALID_STATE;
    esp_err_t err = ESP_OK;
    if (!weread_net_run_on_flash_stack(wifi_up_job, &err)) err = ESP_ERR_NO_MEM;
    if (err == ESP_OK) err = sync_time();
    if (err != ESP_OK) {
        weread_net_down();
        return err;
    }
    ESP_LOGI(TAG, "network up, time synced; internal %u (largest %u)", (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
    s_up = true;
    return ESP_OK;
}

/* ---- HTTPS 传输 / HTTPS transport ---- */

typedef struct {
    wr_http_t* request;
    char* data;
    size_t len;
    size_t cap;
    bool overflow;
    bool headers_sent;
} http_context_t;

// 后台任务一次只有一个在途请求，上下文用单一静态指针。
// The worker has one in-flight request at a time, so a single static context pointer suffices.
static http_context_t* s_context;

// Set-Cookie: wr_skey=value; Path=/; … 只留 wr_* 的 name=value。
// Set-Cookie: wr_skey=value; Path=/; … keep only wr_* pairs as name=value.
static void take_cookie(wr_http_t* request, const char* header) {
    while (*header == ' ' || *header == '\t') ++header;
    if (strncmp(header, "wr_", 3) != 0) return;
    const char* equals = strchr(header, '=');
    if (!equals) return;
    const char* end = strchr(equals + 1, ';');
    size_t len = end ? (size_t)(end - header) : strlen(header);
    while (len && (header[len - 1] == ' ' || header[len - 1] == '\r')) --len;
    if (!len || len >= sizeof(request->set_cookies[0])) return;
    for (int i = 0; i < WR_SET_COOKIE_SLOTS; ++i) {
        if (request->set_cookies[i][0]) continue;
        memcpy(request->set_cookies[i], header, len);
        request->set_cookies[i][len] = '\0';
        return;
    }
}

static esp_err_t on_http_event(esp_http_client_event_t* event) {
    http_context_t* context = s_context;
    if (!context) return ESP_OK;
    if (event->event_id == HTTP_EVENT_HEADERS_SENT) {
        context->headers_sent = true;
    } else if (event->event_id == HTTP_EVENT_ON_HEADER) {
        if (event->header_key && event->header_value && strcasecmp(event->header_key, "set-cookie") == 0) {
            take_cookie(context->request, event->header_value);
        }
    } else if (event->event_id == HTTP_EVENT_ON_DATA && event->data && event->data_len > 0) {
        size_t len = (size_t)event->data_len;
        if (context->len + len + 1 > WR_HTTP_MAX_RESPONSE) {
            context->overflow = true;
            return ESP_OK;
        }
        if (context->len + len + 1 > context->cap) {
            size_t cap = context->cap ? context->cap : 16384;
            while (cap < context->len + len + 1) cap *= 2;
            // 响应体放 PSRAM，为 HTTPS 解密预留内部内存。/ Keep response bodies in PSRAM to leave internal memory for TLS.
            char* next = (char*)heap_caps_realloc(context->data, cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
            if (!next) {
                context->overflow = true;
                return ESP_OK;
            }
            context->data = next;
            context->cap = cap;
        }
        memcpy(context->data + context->len, event->data, len);
        context->len += len;
        context->data[context->len] = '\0';
    }
    return ESP_OK;
}

static void set_header(const char* key, const char* value) {
    esp_http_client_delete_header(s_client, key);
    if (value && value[0]) esp_http_client_set_header(s_client, key, value);
}

// 同一主机的请求复用一条 TLS 连接；复用失败（对端已关闭）时新建连接重试一次。
// Requests to one host share a TLS connection; if the reused socket fails, retry once on a fresh one.
static int http_esp(wr_http_t* request) {
    if (!s_up) return WR_ERR_NET;
    // 禁止携带账号授权跨域跳转；继续复用策略相同的连接。
    // Keep credentials on their original host, while reusing connections with the same policy.
    if (s_client && s_client_no_redirect != request->no_redirect) {
        esp_http_client_cleanup(s_client);
        s_client = NULL;
    }
    http_context_t context = {.request = request};
    s_context = &context;
    bool post = request->body && strcmp(request->method, "POST") == 0;
    esp_err_t result = ESP_FAIL;
    int attempts = request->no_retry ? 1 : 2;
    for (int attempt = 0; attempt < attempts; ++attempt) {
        if (cancelled()) {
            result = ESP_ERR_INVALID_STATE;
            break;
        }
        if (!s_client) {
            // 复用句柄，每次重设 URL、方法和请求头。/ Reuse the handle and reset the URL, method and headers each time.
            esp_http_client_config_t config = {
                .url = request->url,
                .event_handler = on_http_event,
                .timeout_ms = WR_HTTP_TIMEOUT_MS,
                .buffer_size = 2048,
                .buffer_size_tx = 4096,
                .crt_bundle_attach = esp_crt_bundle_attach,
                .keep_alive_enable = true,
                .disable_auto_redirect = request->no_redirect,
            };
            s_client = esp_http_client_init(&config);
            if (!s_client) {
                result = ESP_FAIL;
                break;
            }
            s_client_no_redirect = request->no_redirect;
        }
        esp_http_client_set_url(s_client, request->url);
        esp_http_client_set_method(s_client, post ? HTTP_METHOD_POST : HTTP_METHOD_GET);
        esp_http_client_set_timeout_ms(s_client, request->timeout_ms ? request->timeout_ms : WR_HTTP_TIMEOUT_MS);
        // Bearer 请求只发通用头，不带网页来源或 Cookie。
        // Bearer requests use generic headers without web origin or cookies.
        bool generic = request->auth != NULL;
        set_header("User-Agent", WR_USER_AGENT);
        set_header("Accept", generic ? "application/json" : "application/json, text/plain, */*");
        set_header("Origin", generic ? NULL : "https://weread.qq.com");
        set_header("Referer", generic ? NULL : request->referer ? request->referer : "https://weread.qq.com/");
        set_header("Cookie", generic ? NULL : request->cookie);
        set_header("Authorization", request->auth);
        set_header("X-Vid", request->x_vid);
        set_header("X-Skey", request->x_skey);
        set_header("Content-Type", post ? (generic ? "application/json" : "application/json;charset=UTF-8") : NULL);
        esp_http_client_set_post_field(s_client, post ? (char*)request->body : NULL, post ? (int)request->body_len : 0);
        result = esp_http_client_perform(s_client);
        if (result == ESP_OK) {
            request->status = esp_http_client_get_status_code(s_client);
            break;
        }
        esp_http_client_close(s_client);
        free(context.data);
        context.data = NULL;
        context.len = 0;
        context.cap = 0;
        context.overflow = false;
        // 时长上报一旦可能已到服务端，失去响应时不能用另一条连接重发。
        // Once a time report may have reached the server, a lost response cannot trigger a replay.
        if (request->no_replay && context.headers_sent) break;
    }
    if (s_client && request->no_redirect) {
        set_header("X-Vid", NULL);
        set_header("X-Skey", NULL);
        set_header("Authorization", NULL);
        set_header("Cookie", NULL);
    }
    s_context = NULL;
    request->data = context.data;
    request->len = context.len;
    if (result != ESP_OK) {
        // 带上内部 RAM 余量：TLS 只在内部 RAM 不够时才连不上（2026-11-27）。
        // With the internal RAM headroom: TLS fails to connect only when it runs out (2026-11-27).
        ESP_LOGW(TAG, "%s %s failed: %s (internal %u, largest %u)", request->method, request->url, esp_err_to_name(result),
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL), (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL));
        free(request->data);
        request->data = NULL;
        request->len = 0;
        if (request->no_replay && context.headers_sent) return WR_ERR_UNCERTAIN;
        return result == ESP_ERR_INVALID_STATE ? WR_ERR_CANCEL : WR_ERR_NET;
    }
    if (context.overflow) {
        free(request->data);
        request->data = NULL;
        request->len = 0;
        if (request->no_replay) return WR_ERR_UNCERTAIN;
        return WR_ERR_NOMEM;
    }
    return WR_OK;
}

/* ---- 时钟、随机数、日志 / Clock, randomness, logging ---- */

static uint32_t now_s(void) {
    time_t now = time(NULL);
    return now >= WR_TIME_VALID_S ? (uint32_t)now : 0;
}

static uint32_t random_u32(void) {
    return esp_random();
}

static void log_line(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    esp_log_writev(ESP_LOG_INFO, TAG, fmt, args);
    esp_log_write(ESP_LOG_INFO, TAG, "\n");
    va_end(args);
}

/* ---- 会话持久化 / Session persistence ---- */

static void put_session_value(nvs_handle_t handle, const char* key, const char* value) {
    if (value && value[0]) nvs_set_str(handle, key, value);
    else nvs_erase_key(handle, key);
}

// 三个入口都会在后台任务上被调用，所以 NVS 的读写都放到内部栈上（见 weread_net_run_on_flash_stack）。
// All three entry points can be called on the worker, so the NVS access runs on an internal
// stack (see weread_net_run_on_flash_stack).

static void session_save(const wr_session_t* session) {
    nvs_handle_t handle;
    if (nvs_open(WR_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) return;
    put_session_value(handle, "vid", session->vid);
    put_session_value(handle, "skey", session->skey);
    put_session_value(handle, "rt", session->rt);
    put_session_value(handle, "fp", session->fp);
    nvs_commit(handle);
    nvs_close(handle);
}

static void session_save_job(void* arg) {
    session_save(arg);
}

static void session_changed(const wr_session_t* session) {
    weread_net_run_on_flash_stack(session_save_job, (void*)session);
}

static void get_session_value(nvs_handle_t handle, const char* key, char* out, size_t cap) {
    size_t len = cap;
    if (nvs_get_str(handle, key, out, &len) != ESP_OK) out[0] = '\0';
}

static void session_load(wr_session_t* out) {
    nvs_handle_t handle;
    if (nvs_open(WR_NVS_NS, NVS_READONLY, &handle) != ESP_OK) return;
    get_session_value(handle, "vid", out->vid, sizeof(out->vid));
    get_session_value(handle, "skey", out->skey, sizeof(out->skey));
    get_session_value(handle, "rt", out->rt, sizeof(out->rt));
    get_session_value(handle, "fp", out->fp, sizeof(out->fp));
    nvs_close(handle);
}

static void session_load_job(void* arg) {
    session_load(arg);
}

static void session_clear(void) {
    nvs_handle_t handle;
    if (nvs_open(WR_NVS_NS, NVS_READWRITE, &handle) != ESP_OK) return;
    const char* const keys[] = {"vid", "skey", "rt"};
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) nvs_erase_key(handle, keys[i]);
    nvs_commit(handle);
    nvs_close(handle);
}

static void session_clear_job(void* arg) {
    (void)arg;
    session_clear();
}

void weread_net_session_load(wr_session_t* out) {
    memset(out, 0, sizeof(*out));
    weread_net_run_on_flash_stack(session_load_job, out);
}

void weread_net_session_clear(void) {
    weread_net_run_on_flash_stack(session_clear_job, NULL);
}

static const wr_platform_t k_platform = {
    .http = http_esp,
    .now_s = now_s,
    .random = random_u32,
    .session_changed = session_changed,
    .log = log_line,
    .cancel = &s_cancel,
};

const wr_platform_t* weread_net_platform(void) {
    return &k_platform;
}
