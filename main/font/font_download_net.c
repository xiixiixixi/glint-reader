/*
 * SPDX-FileCopyrightText: 2026 xiixiixixi
 * SPDX-License-Identifier: Apache-2.0
 *
 * 带证书校验的分块字体下载，借用唯一的联网任务。/ Verified HTTPS font stream on the shared network worker.
 */
#include "font_download_net.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/stream_buffer.h"
#include "weread.h"

#define PINNED_FONT "/gh/xiixiixixi/glint-reader@v0.1.0/sdcard/fonts/ChillDuanSansVF.ttf"
static const char* const sources[] = {
    "https://fastly.jsdelivr.net" PINNED_FONT,
    "https://xiixiixixi.github.io/glint-reader/fonts/ChillDuanSansVF.ttf",
    "https://gcore.jsdelivr.net" PINNED_FONT
};
// 仅联网任务读写。/ Accessed only on the network worker.
static size_t preferred_source;
#define STREAM_CAPACITY (96 * 1024)
#define CONNECT_TIMEOUT_MS 12000

struct font_stream {
    StaticStreamBuffer_t control;
    StreamBufferHandle_t queue;
    uint8_t* storage;
    unsigned request_offset;
    atomic_int state;
    atomic_uint refs;
    atomic_bool cancelled;
    bool range_matches;
    unsigned delivered_bytes;
    bool ignored_range;
    int http_status;
};

static void release(font_stream_t* s) {
    if (atomic_fetch_sub(&s->refs, 1) != 1) return;
    vStreamBufferDelete(s->queue);
    free(s->storage);
    free(s);
}

static esp_err_t on_header(esp_http_client_event_t* event) {
    font_stream_t* s = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_STATUS_CODE) s->http_status = esp_http_client_get_status_code(event->client);
    if (event->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(event->header_key, "Content-Range") == 0) {
        char expected[64];
        snprintf(expected, sizeof(expected), "bytes %u-%u/%u", s->request_offset, FONT_DOWNLOAD_BYTES - 1,
                 FONT_DOWNLOAD_BYTES);
        s->range_matches = strcmp(expected, event->header_value) == 0;
    }
    return ESP_OK;
}

static font_download_state_t receive_body(font_stream_t* s, esp_http_client_handle_t http, bool allow_full) {
    if (s->request_offset) {
        char range[32];
        snprintf(range, sizeof(range), "bytes=%u-", s->request_offset);
        if (esp_http_client_set_header(http, "Range", range) != ESP_OK) return FONT_DL_NETWORK_ERROR;
    }
    if (esp_http_client_set_header(http, "Accept-Encoding", "identity") != ESP_OK) return FONT_DL_NETWORK_ERROR;
    int64_t deadline = esp_timer_get_time() + CONNECT_TIMEOUT_MS * 1000;
    esp_err_t connected;
    do {
        if (atomic_load(&s->cancelled) || esp_timer_get_time() >= deadline) return FONT_DL_NETWORK_ERROR;
        connected = esp_http_client_open(http, 0);
        if (connected == ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(20));
    } while (connected == ESP_ERR_HTTP_EAGAIN);
    if (connected != ESP_OK) return FONT_DL_NETWORK_ERROR;
    int64_t length;
    deadline = esp_timer_get_time() + CONNECT_TIMEOUT_MS * 1000;
    do {
        if (atomic_load(&s->cancelled) || esp_timer_get_time() >= deadline) return FONT_DL_NETWORK_ERROR;
        length = esp_http_client_fetch_headers(http);
        if (length == -ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(200));
    } while (length == -ESP_ERR_HTTP_EAGAIN);
    if (length < 0 || (s->http_status != 200 && !(s->http_status == 206 && s->range_matches)))
        return FONT_DL_NETWORK_ERROR;
    unsigned offset = s->http_status == 200 ? 0 : s->request_offset;
    if (length && length != FONT_DOWNLOAD_BYTES - offset) return FONT_DL_VERIFY_ERROR;
    if (s->request_offset && s->http_status == 200 && !allow_full) {
        s->ignored_range = true;
        return FONT_DL_NETWORK_ERROR;
    }
    atomic_store(&s->state, FONT_DL_DOWNLOADING);
    esp_http_client_set_timeout_ms(http, 1500);
    uint8_t block[4096];
    int64_t last_read = esp_timer_get_time();
    while (!atomic_load(&s->cancelled)) {
        int got = esp_http_client_read(http, (char*)block, sizeof(block));
        if (got == -ESP_ERR_HTTP_EAGAIN && esp_timer_get_time() - last_read < 15000000) {
            vTaskDelay(pdMS_TO_TICKS(60));
            continue;
        }
        if (got < 0) return FONT_DL_NETWORK_ERROR;
        if (!got) break;
        if ((unsigned)got > FONT_DOWNLOAD_BYTES - offset) return FONT_DL_VERIFY_ERROR;
        // 全量备用响应只能跳过已有前缀，绝不重置或混入已经写好的字节。
        // When a fallback ignores Range, skip the durable prefix instead of resetting or duplicating it.
        size_t skip = offset < s->request_offset ? s->request_offset - offset : 0;
        if (skip > (size_t)got) skip = (size_t)got;
        size_t sent = skip;
        while (sent < (size_t)got && !atomic_load(&s->cancelled)) {
            sent += xStreamBufferSend(s->queue, block + sent, got - sent, pdMS_TO_TICKS(25));
        }
        s->delivered_bytes += sent - skip;
        offset += (unsigned)got;
        last_read = esp_timer_get_time();
        if (offset == FONT_DOWNLOAD_BYTES && esp_http_client_is_complete_data_received(http)) break;
    }
    return offset == FONT_DOWNLOAD_BYTES && esp_http_client_is_complete_data_received(http)
            ? FONT_DL_INSTALLED : FONT_DL_NETWORK_ERROR;
}

static void fetch(void* context, esp_err_t connection) {
    font_stream_t* s = context;
    font_download_state_t result = connection == ESP_ERR_NOT_FOUND ? FONT_DL_NO_WIFI : FONT_DL_NETWORK_ERROR;
    const size_t count = sizeof(sources) / sizeof(sources[0]);
    size_t full_source = count;
    for (size_t i = 0; i <= count && connection == ESP_OK && !atomic_load(&s->cancelled); ++i) {
        const bool allow_full = i == count;
        if (allow_full && full_source == count) break;
        size_t source = allow_full ? full_source : (preferred_source + i) % count;
        s->range_matches = false;
        s->ignored_range = false;
        s->http_status = 0;
        esp_http_client_config_t config = {
            .url = sources[source],
            .is_async = true,
            .timeout_ms = 600,
            .crt_bundle_attach = esp_crt_bundle_attach,
            .disable_auto_redirect = true,
            .buffer_size = 4096,
            .event_handler = on_header,
            .user_data = s
        };
        esp_http_client_handle_t http = esp_http_client_init(&config);
        if (!http) continue;
        ESP_LOGI("font_download", "font source %u, offset %u", (unsigned)source + 1, s->request_offset);
        result = receive_body(s, http, allow_full);
        if (result != FONT_DL_INSTALLED && !atomic_load(&s->cancelled))
            ESP_LOGW("font_download", "source %u HTTP %d, result %d",
                     (unsigned)source + 1, s->http_status, (int)result);
        esp_http_client_cleanup(http);
        if (s->ignored_range && full_source == count) full_source = source;
        if (s->delivered_bytes || result == FONT_DL_INSTALLED) {
            bool move_on = result != FONT_DL_INSTALLED && !atomic_load(&s->cancelled) &&
                           s->delivered_bytes < 16 * 1024;
            preferred_source = move_on ? (source + 1) % count : source;
            break;
        }
    }
    atomic_store(&s->state, result);
    release(s);
}

font_stream_t* font_stream_start(unsigned offset) {
    font_stream_t* s = heap_caps_calloc(1, sizeof(*s), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!s) return NULL;
    s->storage = heap_caps_malloc(STREAM_CAPACITY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s->storage) {
        free(s);
        return NULL;
    }
    s->queue = xStreamBufferCreateStatic(STREAM_CAPACITY, 1, s->storage, &s->control);
    s->request_offset = offset;
    atomic_init(&s->refs, 2);
    atomic_init(&s->cancelled, false);
    atomic_init(&s->state, FONT_DL_CONNECTING);
    if (!weread_network_job_start(fetch, s)) {
        atomic_store(&s->refs, 1);
        release(s);
        return NULL;
    }
    return s;
}

size_t font_stream_read(font_stream_t* s, void* buf, size_t size) {
    return xStreamBufferReceive(s->queue, buf, size, 0);
}

font_download_state_t font_stream_state(font_stream_t* s) {
    font_download_state_t state = atomic_load(&s->state);
    return xStreamBufferBytesAvailable(s->queue) ? FONT_DL_DOWNLOADING : state;
}

void font_stream_close(font_stream_t* s) {
    if (!s) return;
    atomic_store(&s->cancelled, true);
    weread_network_job_cancel(s);
    release(s);
}
