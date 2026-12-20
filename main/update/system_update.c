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

// HTTPS 只访问发布所用的固定仓库与镜像。/ Only the fixed release repository and its mirrors can supply update data.
static const struct {
    const char* base;
    const char* manifest;
    bool publisher;
} sources[] = {
    {"https://gcore.jsdelivr.net/gh/xiixiixixi/glint-reader@updates/", "stable/update.json", false},
    {"https://testingcf.jsdelivr.net/gh/xiixiixixi/glint-reader@updates/", "stable/update.json", false},
    {"https://xiixiixixi.github.io/glint-reader/", "update.json", true},
    {"https://raw.githubusercontent.com/xiixiixixi/glint-reader/updates/", "stable/update.json", true},
    {"https://fastly.jsdelivr.net/gh/xiixiixixi/glint-reader@updates/", "stable/update.json", false},
};
#define SOURCE_COUNT (sizeof(sources) / sizeof(sources[0]))
#define TAG "system_update"
#define US_PER_SEC 1000000LL
#define DAY_SECONDS 86400
#define AUTO_RETRY_SECONDS (6 * 3600)
#define VALID_EPOCH_SECONDS 1600000000LL
#define BLOCK 4096
#define RELEASES_URL "https://github.com/xiixiixixi/glint-reader/releases/"
#define CHECK_TIMEOUT_US (40 * US_PER_SEC)
#define PROBE_TIMEOUT_US (6 * US_PER_SEC)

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
    s_status.state = order > 0 ? UPDATE_AVAILABLE : UPDATE_IDLE;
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

typedef struct {
    int status;
    char range[80];
    char version[UPDATE_VERSION_CAP];
} headers_t;

static esp_err_t header_event(esp_http_client_event_t* event) {
    headers_t* h = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_STATUS_CODE) h->status = esp_http_client_get_status_code(event->client);
    if (event->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(event->header_key, "Content-Range") == 0)
        snprintf(h->range, sizeof(h->range), "%s", event->header_value);
    // 只取本仓库的正式版本号，不跟随跳转。/ Never follow a Location or use it as a download URL.
    if (event->event_id == HTTP_EVENT_ON_HEADER && h->status == 302 && !strcasecmp(event->header_key, "Location")) {
        const char prefix[] = RELEASES_URL "tag/";
        const char* value = event->header_value;
        if (!strncmp(value, prefix, sizeof(prefix) - 1)) {
            const char* tag = value + sizeof(prefix) - 1;
            int order;
            if (strlen(tag) < sizeof(h->version) && update_version_compare(tag, system_update_version(), &order) && order >= 0)
                strcpy(h->version, tag);
        }
    }
    return ESP_OK;
}

static esp_http_client_handle_t open_download(const char* url, headers_t* headers, size_t offset,
                                               size_t expected_size, int64_t until) {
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
    int64_t deadline = until ? until : esp_timer_get_time() + 15 * US_PER_SEC;
    esp_err_t err;
    do {
        if (atomic_load(&s_job.cancel) || esp_timer_get_time() >= deadline) goto fail;
        err = esp_http_client_open(http, 0);
        if (err == ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(40));
    } while (err == ESP_ERR_HTTP_EAGAIN);
    if (err != ESP_OK) goto fail;
    if (!until) deadline = esp_timer_get_time() + 15 * US_PER_SEC;
    int64_t length;
    do {
        if (atomic_load(&s_job.cancel) || esp_timer_get_time() >= deadline) goto fail;
        length = esp_http_client_fetch_headers(http);
        if (length == -ESP_ERR_HTTP_EAGAIN) vTaskDelay(pdMS_TO_TICKS(80));
    } while (length == -ESP_ERR_HTTP_EAGAIN);
    if (length < 0) goto fail;
    if (!strcmp(url, RELEASES_URL "latest")) {
        if (headers->status == 302 && headers->version[0]) return http;
        goto fail;
    }
    if (headers->status == 206 && offset) {
        char range[80];
        snprintf(range, sizeof(range), "bytes %u-%u/%u", (unsigned)offset,
                 (unsigned)(expected_size - 1), (unsigned)expected_size);
        if (strcmp(range, headers->range) != 0) goto fail;
    } else if (headers->status != 200) goto fail;
    const size_t response_offset = headers->status == 206 ? offset : 0;
    if (expected_size && length && (uint64_t)length != expected_size - response_offset) goto fail;
    esp_http_client_set_timeout_ms(http, 1500);
    return http;
fail:
    ESP_LOGW(TAG, "GET failed, HTTP %d, offset %u", headers->status, (unsigned)offset);
    esp_http_client_cleanup(http);
    return NULL;
}

static int read_block(esp_http_client_handle_t http, void* dest, size_t cap, int64_t deadline) {
    if (!deadline) deadline = esp_timer_get_time() + 12 * US_PER_SEC;
    while (!atomic_load(&s_job.cancel) && esp_timer_get_time() < deadline) {
        const int got = esp_http_client_read(http, dest, cap);
        if (got != -ESP_ERR_HTTP_EAGAIN) return got;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return -1;
}

static system_update_state_t read_manifest(unsigned source, const char* tag, update_release_t* release, int64_t deadline) {
    char url[160];
    if (tag) snprintf(url, sizeof(url), "%sfirmware/%s/update.json", sources[source].base, tag);
    else snprintf(url, sizeof(url), "%s%s", sources[source].base, sources[source].manifest);
    headers_t headers;
    esp_http_client_handle_t http = open_download(url, &headers, 0, 0, deadline);
    if (!http) return UPDATE_NETWORK_ERROR;
    char* body = malloc(2049);
    size_t size = 0;
    int got = 0;
    if (body) {
        while (size < 2049 && (got = read_block(http, body + size, 2049 - size, deadline)) > 0) {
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
        if (!valid || (tag && strcmp(release->version, tag))) state = UPDATE_VERIFY_ERROR;
        else if (!update_version_compare(release->version, system_update_version(), &order)) state = UPDATE_UNSUPPORTED;
        else state = order > 0 ? UPDATE_AVAILABLE : UPDATE_CURRENT;
    }
    free(body);
    return state;
}

// 版本号及已见版本的摘要都是单调约束，滞后的镜像不能撤掉已有提醒。
// Never replace a known release by an older mirror response or different bytes for the same version.
static system_update_state_t fetch_manifest(update_release_t* release, unsigned* source_out) {
    system_update_state_t best = UPDATE_NETWORK_ERROR;
    bool rejected = false;
    const int64_t start = esp_timer_get_time();
    const int64_t until = start + CHECK_TIMEOUT_US;
    headers_t hint;
    esp_http_client_handle_t http = open_download(RELEASES_URL "latest", &hint, 0, 0, start + PROBE_TIMEOUT_US);
    if (http) esp_http_client_cleanup(http);
    else hint.version[0] = 0;

    // 优先读取独立版本清单，发布同步期间仍可用原地址。/ Fall back to the rolling manifests during propagation.
    // 下载时发布页可能断线，最后仍可按已选版本重取清单并核对摘要。
    // During an outage, revalidate the selected offer against its pinned manifest as a last resort.
    const char* retry_tag = !hint.version[0] && s_job.install && newer(s_job.release.version) ? s_job.release.version : NULL;
    unsigned count = (hint.version[0] || retry_tag) ? 2 * SOURCE_COUNT : SOURCE_COUNT;
    for (unsigned attempt = 0; attempt < count && !atomic_load(&s_job.cancel); ++attempt) {
        int64_t now = esp_timer_get_time();
        if (now >= until) break;
        int64_t deadline = now + PROBE_TIMEOUT_US;
        unsigned i = attempt % SOURCE_COUNT;
        const char* tag = attempt < SOURCE_COUNT ? (hint.version[0] ? hint.version : NULL) : retry_tag;
        update_release_t candidate = {0};
        system_update_state_t state = read_manifest(i, tag, &candidate, deadline < until ? deadline : until);
        if (state == UPDATE_UNSUPPORTED) return state;
        if (state != UPDATE_CURRENT && state != UPDATE_AVAILABLE) {
            if (state == UPDATE_VERIFY_ERROR) rejected = true;
            continue;
        }
        int current_order;
        if (!update_version_compare(candidate.version, system_update_version(), &current_order) || current_order < 0) continue;
        int published_order;
        if (hint.version[0] && update_version_compare(candidate.version, hint.version, &published_order) && published_order < 0)
            continue;
        // 加速节点会共用旧数据。/ A cached mirror alone cannot confirm that the installed version is current.
        if (state == UPDATE_CURRENT && !hint.version[0] && !sources[i].publisher) continue;
        int cache_order = 1;
        if (s_job.release.version[0] && update_version_compare(candidate.version, s_job.release.version, &cache_order)) {
            if (cache_order < 0) continue;
            if (!cache_order && (candidate.size != s_job.release.size ||
                memcmp(candidate.sha256, s_job.release.sha256, sizeof(candidate.sha256)) != 0)) {
                rejected = true;
                continue;
            }
        }
        bool same = (best == UPDATE_CURRENT || best == UPDATE_AVAILABLE) && !strcmp(candidate.version, release->version);
        *release = candidate;
        *source_out = i;
        best = state;
        // 新发现的版本或用户刚选定的版本可以直接使用。/ A newly discovered or explicitly selected offer needs no further probe.
        if (state == UPDATE_AVAILABLE && (tag || cache_order > 0 || s_job.install || same)) break;
        if (state == UPDATE_CURRENT && hint.version[0]) break;
    }
    if (best == UPDATE_NETWORK_ERROR && rejected) return UPDATE_VERIFY_ERROR;
    return best;
}

static system_update_state_t receive_image(const update_release_t* release, esp_ota_handle_t handle,
                                          psa_hash_operation_t* hash, uint8_t* block, unsigned first,
                                          unsigned* last_source) {
    unsigned offset = 0, stalled = 0;
    for (unsigned attempt = 0; attempt < 128 && stalled < SOURCE_COUNT * 2 && !atomic_load(&s_job.cancel); ++attempt) {
        unsigned source = (first + attempt) % SOURCE_COUNT;
        *last_source = source;
        char url[176];
        snprintf(url, sizeof(url), "%sfirmware/%s/Read_Pico.bin", sources[source].base, release->version);
        headers_t headers;
        unsigned initial = offset;
        esp_http_client_handle_t http = open_download(url, &headers, offset, release->size, 0);
        if (!http) { ++stalled; continue; }
        ESP_LOGI(TAG, "image source %u, offset %u, HTTP %d", source + 1, offset, headers.status);
        unsigned position = headers.status == 206 ? offset : 0;
        system_update_state_t result = UPDATE_NETWORK_ERROR;
        int got;
        while ((got = read_block(http, block, BLOCK, 0)) > 0) {
            if ((unsigned)got > release->size - position) break;
            // 镜像忽略 Range 时从完整响应跳过已写前缀。/ A full response may safely skip the already-written prefix.
            unsigned skip = offset - position;
            if (skip > (unsigned)got) skip = (unsigned)got;
            position += (unsigned)got;
            unsigned append = (unsigned)got - skip;
            if (append) {
                if (psa_hash_update(hash, block + skip, append) != PSA_SUCCESS) { result = UPDATE_VERIFY_ERROR; break; }
                if (esp_ota_write(handle, block + skip, append) != ESP_OK) { result = UPDATE_FLASH_ERROR; break; }
                offset += append;
                set_state(UPDATE_DOWNLOADING, offset * 100u / release->size);
            }
            if (position == release->size && esp_http_client_is_complete_data_received(http)) {
                result = UPDATE_STAGED;
                break;
            }
        }
        if (!got && offset == release->size && position == offset && esp_http_client_is_complete_data_received(http))
            result = UPDATE_STAGED;
        esp_http_client_cleanup(http);
        if (result != UPDATE_NETWORK_ERROR) return result;
        if (offset == release->size) return UPDATE_VERIFY_ERROR;
        stalled = initial == offset ? stalled + 1 : 0;
    }
    return UPDATE_NETWORK_ERROR;
}

static system_update_state_t stage(const update_release_t* release, unsigned* source, bool* bad_digest) {
    *bad_digest = false;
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
    result = receive_image(release, handle, &hash, block, *source, source);
    if (result != UPDATE_STAGED || atomic_load(&s_job.cancel)) goto done;
    uint8_t digest[32];
    size_t bytes;
    result = UPDATE_VERIFY_ERROR;
    if (psa_hash_finish(&hash, digest, sizeof(digest), &bytes) != PSA_SUCCESS || bytes != sizeof(digest)) goto done;
    if (memcmp(digest, release->sha256, bytes) != 0) { *bad_digest = true; goto done; }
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
    unsigned source = 0;
    system_update_state_t state = fetch_manifest(&release, &source);
    if (!atomic_load(&s_job.cancel) && (state == UPDATE_AVAILABLE || state == UPDATE_CURRENT)) {
        save_cache(&release);
        if (s_job.install && state == UPDATE_AVAILABLE &&
            strcmp(s_job.release.version, release.version) == 0) {
            bool bad_digest;
            state = stage(&release, &source, &bad_digest);
            if (bad_digest && !atomic_load(&s_job.cancel)) {
                // 摘要不符时舍弃整个暂存镜像，限一次从另一来源重写。/ Discard unauthenticated bytes and restart once from another source.
                source = (source + 1) % SOURCE_COUNT;
                set_state(UPDATE_DOWNLOADING, 0);
                state = stage(&release, &source, &bad_digest);
            }
        }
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
