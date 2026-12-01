/* SPDX-License-Identifier: Apache-2.0
 * 在线检查及双分区安装。/ Check stable releases and stage them in the inactive OTA slot.
 */
#include "system_update.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_heap_caps.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"
#include "psa/crypto.h"
#include "read_pico_transfer.h"
#include "weread.h"

#define BASE "https://xiixiixixi.github.io/glint-reader/"
#define TAG "system_update"
#define US_PER_SEC 1000000LL
#define DAY_SECONDS 86400
#define AUTO_RETRY_SECONDS (6 * 3600)
#define VALID_EPOCH_SECONDS 1600000000LL
#define BLOCK 4096

typedef struct {
    int64_t checked;
    update_release_t release;
} release_cache_t;

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static system_update_status_t s_status;
static release_cache_t s_cache;
static bool s_loaded, s_working;
static int64_t s_retry_us, s_last_auto_check;
static const esp_partition_t* s_staged;
static struct {
    bool install;
    update_release_t release;
    atomic_bool cancel;
} s_job;

const char* system_update_version(void) {
    return esp_app_get_description()->version;
}

static bool newer(const char* version) {
    int result;
    return update_version_compare(version, system_update_version(), &result) && result > 0;
}

static void record_cache(const release_cache_t* cache) {
    portENTER_CRITICAL(&s_lock);
    s_cache = *cache;
    s_status.available[0] = 0;
    if (newer(cache->release.version))
        memcpy(s_status.available, cache->release.version, sizeof(s_status.available));
    portEXIT_CRITICAL(&s_lock);
}

// 本地只缓存提醒，真正安装前从受信任发布源重新读取清单。/ Cached metadata is for the reminder; installation fetches it again.
static void load_cache(void) {
    if (s_loaded) return;
    s_loaded = true;
    release_cache_t cache = {0};
    nvs_handle_t nvs;
    if (nvs_open("glint_update", NVS_READONLY, &nvs) != ESP_OK) return;
    (void)nvs_get_i64(nvs, "auto_since", &s_last_auto_check);
    size_t size = sizeof(cache);
    esp_err_t err = nvs_get_blob(nvs, "stable_v1", &cache, &size);
    nvs_close(nvs);
    if (err != ESP_OK || size != sizeof(cache) || cache.checked <= 0 ||
        !memchr(cache.release.version, 0, sizeof(cache.release.version))) return;
    int order;
    if (!update_version_compare(cache.release.version, system_update_version(), &order)) return;
    record_cache(&cache);
    s_status.state = order > 0 ? UPDATE_AVAILABLE : UPDATE_CURRENT;
}

static void save_cache(const update_release_t* release) {
    release_cache_t cache = {.checked = time(NULL), .release = *release};
    record_cache(&cache);
    nvs_handle_t nvs;
    if (nvs_open("glint_update", NVS_READWRITE, &nvs) == ESP_OK) {
        if (nvs_set_blob(nvs, "stable_v1", &cache, sizeof(cache)) == ESP_OK) (void)nvs_commit(nvs);
        nvs_close(nvs);
    }
}

system_update_status_t system_update_status(void) {
    load_cache();
    portENTER_CRITICAL(&s_lock);
    system_update_status_t status = s_status;
    portEXIT_CRITICAL(&s_lock);
    return status;
}

bool system_update_available(char version[UPDATE_VERSION_CAP]) {
    system_update_status_t status = system_update_status();
    if (version) memcpy(version, status.available, sizeof(status.available));
    return status.available[0] != 0;
}

static void set_state(system_update_state_t state, unsigned percent) {
    portENTER_CRITICAL(&s_lock);
    s_status.state = state;
    s_status.percent = percent;
    portEXIT_CRITICAL(&s_lock);
}

typedef struct { int status; char range[80]; } headers_t;

static esp_err_t header_event(esp_http_client_event_t* event) {
    headers_t* h = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_STATUS_CODE) h->status = esp_http_client_get_status_code(event->client);
    if (event->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(event->header_key, "Content-Range") == 0)
        snprintf(h->range, sizeof(h->range), "%s", event->header_value);
    return ESP_OK;
}

static esp_http_client_handle_t open_download(const char* url, headers_t* headers, size_t offset,
                                               size_t expected_size) {
    *headers = (headers_t){0};
    const esp_http_client_config_t cfg = {
        .url = url, .crt_bundle_attach = esp_crt_bundle_attach, .disable_auto_redirect = true,
        .is_async = true, .timeout_ms = 750, .buffer_size = BLOCK,
        .event_handler = header_event, .user_data = headers,
    };
    esp_http_client_handle_t http = esp_http_client_init(&cfg);
    if (!http) return NULL;
    esp_http_client_set_header(http, "Accept-Encoding", "identity");
    if (offset) {
        char range[48];
        snprintf(range, sizeof(range), "bytes=%u-", (unsigned)offset);
        esp_http_client_set_header(http, "Range", range);
    }
    int64_t deadline = esp_timer_get_time() + 15 * US_PER_SEC;
    esp_err_t err;
    do {
        if (atomic_load(&s_job.cancel) || esp_timer_get_time() >= deadline) goto fail;
        err = esp_http_client_open(http, 0);
        if (err == ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(40));
    } while (err == ESP_ERR_HTTP_EAGAIN);
    if (err != ESP_OK) goto fail;
    deadline = esp_timer_get_time() + 15 * US_PER_SEC;
    int64_t length;
    do {
        if (atomic_load(&s_job.cancel) || esp_timer_get_time() >= deadline) goto fail;
        length = esp_http_client_fetch_headers(http);
        if (length == -ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(80));
    } while (length == -ESP_ERR_HTTP_EAGAIN);
    if (length < 0) goto fail;
    if (offset) {
        char range[80];
        snprintf(range, sizeof(range), "bytes %u-%u/%u", (unsigned)offset,
                 (unsigned)(expected_size - 1), (unsigned)expected_size);
        if (headers->status != 206 || strcmp(range, headers->range) != 0) goto fail;
    } else if (headers->status != 200) goto fail;
    if (expected_size && length && (uint64_t)length != expected_size - offset) goto fail;
    esp_http_client_set_timeout_ms(http, 1500);
    return http;
fail:
    ESP_LOGW(TAG, "GET failed, HTTP %d, offset %u", headers->status, (unsigned)offset);
    esp_http_client_cleanup(http);
    return NULL;
}

static int read_block(esp_http_client_handle_t http, void* dest, size_t cap) {
    int64_t deadline = esp_timer_get_time() + 12 * US_PER_SEC;
    while (!atomic_load(&s_job.cancel) && esp_timer_get_time() < deadline) {
        const int got = esp_http_client_read(http, dest, cap);
        if (got != -ESP_ERR_HTTP_EAGAIN) return got;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return -1;
}

static system_update_state_t fetch_manifest(update_release_t* release) {
    headers_t headers;
    esp_http_client_handle_t http = open_download(BASE "update.json", &headers, 0, 0);
    if (!http) return UPDATE_NETWORK_ERROR;
    char* body = malloc(2049);
    size_t size = 0;
    int got = 0;
    if (body) {
        while (size < 2049 && (got = read_block(http, body + size, 2049 - size)) > 0) {
            size += (size_t)got;
            if (esp_http_client_is_complete_data_received(http)) break;
        }
    }
    bool complete = body && got >= 0 && esp_http_client_is_complete_data_received(http);
    esp_http_client_cleanup(http);
    system_update_state_t state = UPDATE_NETWORK_ERROR;
    if (complete) {
        bool valid = update_manifest_parse(body, size, release);
        int order;
        if (!valid) state = UPDATE_VERIFY_ERROR;
        else if (!update_version_compare(release->version, system_update_version(), &order)) state = UPDATE_UNSUPPORTED;
        else state = order > 0 ? UPDATE_AVAILABLE : UPDATE_CURRENT;
    }
    free(body);
    return state;
}

static system_update_state_t receive_image(const update_release_t* release, esp_ota_handle_t handle,
                                          psa_hash_operation_t* hash, uint8_t* block) {
    char url[160];
    snprintf(url, sizeof(url), BASE "firmware/%s/Read_Pico.bin", release->version);
    unsigned offset = 0;
    for (unsigned attempt = 0; attempt < 4 && !atomic_load(&s_job.cancel); ++attempt) {
        headers_t headers;
        esp_http_client_handle_t http = open_download(url, &headers, offset, release->size);
        if (!http) continue;
        system_update_state_t result = UPDATE_NETWORK_ERROR;
        int got;
        while ((got = read_block(http, block, BLOCK)) > 0) {
            if ((unsigned)got > release->size - offset) { result = UPDATE_VERIFY_ERROR; break; }
            if (psa_hash_update(hash, block, got) != PSA_SUCCESS) { result = UPDATE_VERIFY_ERROR; break; }
            if (esp_ota_write(handle, block, got) != ESP_OK) { result = UPDATE_FLASH_ERROR; break; }
            offset += (unsigned)got;
            set_state(UPDATE_DOWNLOADING, offset * 100u / release->size);
            if (offset == release->size && esp_http_client_is_complete_data_received(http)) break;
        }
        if (offset == release->size && result == UPDATE_NETWORK_ERROR)
            result = esp_http_client_is_complete_data_received(http) ? UPDATE_STAGED : UPDATE_VERIFY_ERROR;
        esp_http_client_cleanup(http);
        if (result != UPDATE_NETWORK_ERROR) return result;
    }
    return UPDATE_NETWORK_ERROR;
}

static system_update_state_t stage(const update_release_t* release) {
    const esp_partition_t* target = esp_ota_get_next_update_partition(NULL);
    if (!target || target == esp_ota_get_running_partition() || release->size > target->size)
        return UPDATE_UNSUPPORTED;
    psa_hash_operation_t hash = PSA_HASH_OPERATION_INIT;
    esp_ota_handle_t handle = 0;
    uint8_t* block = heap_caps_malloc(BLOCK, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    system_update_state_t result = UPDATE_FLASH_ERROR;
    if (!block || psa_crypto_init() != PSA_SUCCESS || psa_hash_setup(&hash, PSA_ALG_SHA_256) != PSA_SUCCESS) goto done;
    if (esp_ota_begin(target, OTA_WITH_SEQUENTIAL_WRITES, &handle) != ESP_OK) goto done;
    ESP_LOGI(TAG, "staging %s into %s, %u bytes", release->version, target->label, (unsigned)release->size);
    result = receive_image(release, handle, &hash, block);
    if (result != UPDATE_STAGED || atomic_load(&s_job.cancel)) goto done;
    uint8_t digest[32];
    size_t bytes;
    result = UPDATE_VERIFY_ERROR;
    if (psa_hash_finish(&hash, digest, sizeof(digest), &bytes) != PSA_SUCCESS ||
        bytes != sizeof(digest) || memcmp(digest, release->sha256, bytes) != 0) goto done;
    esp_err_t verified = esp_ota_end(handle);
    handle = 0;
    if (verified != ESP_OK) goto done;
    esp_app_desc_t desc;
    if (esp_ota_get_partition_description(target, &desc) != ESP_OK ||
        strncmp(desc.project_name, "Read_Pico", sizeof(desc.project_name)) != 0 ||
        strncmp(desc.version, release->version, sizeof(desc.version)) != 0) goto done;
    portENTER_CRITICAL(&s_lock);
    s_staged = target;
    portEXIT_CRITICAL(&s_lock);
    result = UPDATE_STAGED;
done:
    if (handle) esp_ota_abort(handle);
    psa_hash_abort(&hash);
    free(block);
    return result;
}

static void run_connected(void* unused) {
    (void)unused;
    update_release_t release = {0};
    system_update_state_t state = fetch_manifest(&release);
    if (!atomic_load(&s_job.cancel) && (state == UPDATE_AVAILABLE || state == UPDATE_CURRENT)) {
        save_cache(&release);
        if (s_job.install && state == UPDATE_AVAILABLE &&
            strcmp(s_job.release.version, release.version) == 0) state = stage(&release);
    }
    if (atomic_load(&s_job.cancel)) {
        portENTER_CRITICAL(&s_lock);
        if (s_job.install) s_staged = NULL;
        portEXIT_CRITICAL(&s_lock);
        state = UPDATE_CANCELLED;
    }
    set_state(state, state == UPDATE_STAGED ? 100 : 0);
    ESP_LOGI(TAG, "check/install result %d, installed %s, offered %s", state,
             system_update_version(), release.version);
}

static void network_job(void* context, esp_err_t connected) {
    if (atomic_load(&s_job.cancel)) set_state(UPDATE_CANCELLED, 0);
    else if (connected == ESP_OK) {
        if (!weread_net_run_on_flash_stack(run_connected, context)) set_state(UPDATE_BUSY, 0);
    } else set_state(connected == ESP_ERR_NOT_FOUND ? UPDATE_NO_WIFI : UPDATE_NETWORK_ERROR, 0);
    portENTER_CRITICAL(&s_lock);
    s_working = false;
    portEXIT_CRITICAL(&s_lock);
}

static bool queue_job(bool install) {
    load_cache();
    portENTER_CRITICAL(&s_lock);
    if (s_working || s_staged || (install && !s_status.available[0])) {
        portEXIT_CRITICAL(&s_lock);
        return false;
    }
    s_working = true;
    s_job.install = install;
    s_job.release = s_cache.release;
    atomic_store(&s_job.cancel, false);
    s_status.state = install ? UPDATE_DOWNLOADING : UPDATE_CHECKING;
    s_status.percent = 0;
    portEXIT_CRITICAL(&s_lock);
    if (weread_network_job_start(network_job, &s_job)) return true;
    portENTER_CRITICAL(&s_lock);
    s_working = false;
    s_status.state = UPDATE_BUSY;
    portEXIT_CRITICAL(&s_lock);
    return false;
}

void system_update_auto_check(void) {
    const int64_t now = esp_timer_get_time();
    if (now < s_retry_us || now < 8 * US_PER_SEC) return;
    s_retry_us = now + 30 * US_PER_SEC;
    load_cache();
    portENTER_CRITICAL(&s_lock);
    const int64_t last = s_cache.checked;
    const bool busy = s_working || s_staged;
    portEXIT_CRITICAL(&s_lock);
    if (busy) return;
    time_t wall = time(NULL);
    if (last > 0 && wall >= last && wall - last < DAY_SECONDS) return;
    if (s_last_auto_check > 0 && wall >= s_last_auto_check &&
        wall - s_last_auto_check < AUTO_RETRY_SECONDS) return;
    // 丢失时钟后先搭用现有网络，避免每次重启都单独开无线。/ After clock loss, prefer an existing link over waking the radio at each boot.
    if (wall < VALID_EPOCH_SECONDS && (last > wall || s_last_auto_check > wall) &&
        !weread_net_is_up() && now < AUTO_RETRY_SECONDS * US_PER_SEC) return;
    if (!weread_net_is_up()) {
        // 本地阅读也能每天得知更新；没有已保存的无线网络时跳过。/ Local readers also get reminders with a configured network.
        char ssid[33];
        bool configured = false;
        if (read_pico_transfer_get_saved_wifi(ssid, &configured) != ESP_OK || !configured) {
            s_retry_us = now + 10 * 60 * US_PER_SEC;
            return;
        }
    }
    if (!queue_job(false)) return;
    s_retry_us = now + AUTO_RETRY_SECONDS * US_PER_SEC;
    // 掉线也要留住本次尝试；手动检查仍然随时可用。/ Persist accepted attempts even if offline. Manual checks bypass this deadline.
    s_last_auto_check = wall > 0 ? wall : 1;
    nvs_handle_t nvs;
    if (nvs_open("glint_update", NVS_READWRITE, &nvs) == ESP_OK) {
        esp_err_t saved = nvs_set_i64(nvs, "auto_since", s_last_auto_check);
        if (saved == ESP_OK) saved = nvs_commit(nvs);
        if (saved != ESP_OK) ESP_LOGW(TAG, "update backoff not saved: %s", esp_err_to_name(saved));
        nvs_close(nvs);
    }
}

void system_update_check(void) { queue_job(false); }
void system_update_download(void) { queue_job(true); }

void system_update_cancel(void) {
    portENTER_CRITICAL(&s_lock);
    const bool active = s_working;
    if (active) atomic_store(&s_job.cancel, true);
    portEXIT_CRITICAL(&s_lock);
    if (active) weread_network_job_cancel(&s_job);
}

void system_update_restart(void) {
    portENTER_CRITICAL(&s_lock);
    const esp_partition_t* partition = !s_working ? s_staged : NULL;
    portEXIT_CRITICAL(&s_lock);
    if (!partition) return;
    if (!weread_prepare_standby()) { set_state(UPDATE_RESTART_BUSY, 100); return; }
    if (esp_ota_set_boot_partition(partition) == ESP_OK) {
        ESP_LOGI(TAG, "restarting into verified %s", partition->label);
        esp_restart();
    }
    weread_resume_standby();
    set_state(UPDATE_RESTART_BUSY, 100);
}

static bool boot_pending(void) {
    esp_ota_img_states_t state;
    return esp_ota_get_state_partition(esp_ota_get_running_partition(), &state) == ESP_OK &&
           state == ESP_OTA_IMG_PENDING_VERIFY;
}

void system_update_boot_ok(void) {
    if (boot_pending()) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        ESP_LOGI(TAG, "first boot %s, confirmation %s", system_update_version(), esp_err_to_name(err));
    }
}

void system_update_boot_failed(void) {
    if (boot_pending()) (void)esp_ota_mark_app_invalid_rollback_and_reboot();
}
