/* SPDX-License-Identifier: Apache-2.0
 * 运行实际下载和切换逻辑，仅替换硬件与传输边界。/ Run the real updater with fake hardware and transport.
 */
#include <assert.h>
#include <setjmp.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <openssl/evp.h>

#include "system_update.h"

typedef int esp_err_t, esp_ota_img_states_t, nvs_handle_t, portMUX_TYPE;
typedef unsigned esp_ota_handle_t;
typedef struct { unsigned size; char label[12]; } esp_partition_t;
typedef struct { char version[32], project_name[32]; } esp_app_desc_t;
typedef struct response* esp_http_client_handle_t;
typedef struct { void* user_data; int event_id; esp_http_client_handle_t client; const char *header_key, *header_value; } esp_http_client_event_t;
typedef struct {
    const char* url;
    void* crt_bundle_attach;
    bool disable_auto_redirect, is_async;
    int timeout_ms, buffer_size;
    esp_err_t (*event_handler)(esp_http_client_event_t*);
    void* user_data;
} esp_http_client_config_t;
typedef EVP_MD_CTX* psa_hash_operation_t;
enum {
    ESP_OK, ESP_FAIL, ESP_ERR_NOT_FOUND, ESP_ERR_HTTP_EAGAIN, NVS_READONLY, NVS_READWRITE,
    MALLOC_CAP_INTERNAL, MALLOC_CAP_8BIT, ESP_OTA_IMG_PENDING_VERIFY, OTA_WITH_SEQUENTIAL_WRITES,
    HTTP_EVENT_ON_STATUS_CODE, HTTP_EVENT_ON_HEADER
};
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define esp_crt_bundle_attach ((void*)1)
#define PSA_HASH_OPERATION_INIT NULL
#define PSA_ALG_SHA_256 1
#define PSA_SUCCESS 0
#define pdMS_TO_TICKS(x) (x)
#define heap_caps_malloc(n, flags) malloc(n)
static void logger(const char* t, const char* fmt, ...) { (void)t; (void)fmt; }
#define ESP_LOGI logger
#define ESP_LOGW logger
static int psa_crypto_init(void) { return 0; }
static int psa_hash_setup(psa_hash_operation_t* c, int a) { (void)a; *c=EVP_MD_CTX_new(); return !EVP_DigestInit_ex(*c, EVP_sha256(), NULL); }
static int psa_hash_update(psa_hash_operation_t* c, const void* p, size_t n) { return !EVP_DigestUpdate(*c, p, n); }
static int psa_hash_finish(psa_hash_operation_t* c, uint8_t* out, size_t cap, size_t* n) {
    unsigned size=0; assert(cap==32); int ok=EVP_DigestFinal_ex(*c, out, &size); *n=size; return !ok;
}
static void psa_hash_abort(psa_hash_operation_t* c) { EVP_MD_CTX_free(*c); *c=NULL; }

static char manifest[512], mirror_body[512];
static const char* const allowed[] = {
    "https://gcore.jsdelivr.net/gh/xiixiixixi/glint-reader@updates/",
    "https://testingcf.jsdelivr.net/gh/xiixiixixi/glint-reader@updates/",
    "https://xiixiixixi.github.io/glint-reader/",
    "https://raw.githubusercontent.com/xiixiixixi/glint-reader/updates/",
    "https://fastly.jsdelivr.net/gh/xiixiixixi/glint-reader@updates/",
};
static int corrupt_mirror = -1;
static const char* latest_location;
static unsigned blocked_manifests, pinned_reads;
static bool block_pinned, stall_discovery;
static unsigned stale_manifests, manifest_reads[5];
static unsigned image_reads[5];
static bool ignore_range;
static uint8_t image[9512], received[sizeof(image)];
static const char *served_version, *served_project;
static unsigned written, arms, aborts, ends, range_requests, checks, accepts, rolls;
static int64_t clock_us;
static bool active_handle, drop_once, truncate, invalid_range, bad_image, interrupt, ready_to_restart;
static bool is_pending, wifi_up, wifi_configured, deny_job, real_stack;
static int connection;
static jmp_buf reboot;
static esp_partition_t ota0 = {4194304, "ota_0"}, ota1 = {4194304, "ota_1"};
static const esp_app_desc_t self = {"v0.2.2","Read_Pico"};
static unsigned char saved[256];
static size_t saved_size;
static bool open_saved;
static int64_t saved_auto_check;
static unsigned network_jobs;
static time_t wall_time = 1712345678;
static time_t test_time(time_t* out) { if (out) *out=wall_time; return wall_time; }

struct response {
    esp_http_client_config_t config;
    size_t length, offset, cursor;
    bool is_image, complete, discovery, pinned;
    unsigned mirror;
    const char* body;
};
static esp_http_client_handle_t esp_http_client_init(const esp_http_client_config_t* cfg) {
    assert(cfg->crt_bundle_attach && cfg->disable_auto_redirect);
    struct response* h=calloc(1,sizeof(*h)); h->config=*cfg;
    if (!strcmp(cfg->url,"https://github.com/xiixiixixi/glint-reader/releases/latest")) {
        h->discovery=true;
        return h;
    }
    const char* path=NULL;
    for (unsigned i=0; i<sizeof(allowed)/sizeof(allowed[0]); ++i) {
        size_t n=strlen(allowed[i]);
        if (!strncmp(cfg->url,allowed[i],n)) { h->mirror=i; path=cfg->url+n; break; }
    }
    assert(path);
    h->is_image=strstr(path,"/Read_Pico.bin")!=NULL;
    if (h->is_image) { assert(!strncmp(path,"firmware/v",10)); ++image_reads[h->mirror]; }
    else if (!strcmp(path,"firmware/v0.3.0/update.json") || !strcmp(path,"firmware/v0.2.2/update.json") ||
             !strcmp(path,"firmware/v0.4.0/update.json")) { h->pinned=true; ++pinned_reads; }
    else { assert(!strcmp(path,h->mirror==2?"update.json":"stable/update.json")); ++checks; ++manifest_reads[h->mirror]; }
    h->body=(!h->pinned && stale_manifests & (1u << h->mirror))?mirror_body:manifest;
    h->length=h->is_image?sizeof(image):strlen(h->body);
    return h;
}
static void esp_http_client_set_header(struct response* h,const char* key,const char* value) {
    if (!strcmp(key,"Range")) { unsigned n; assert(sscanf(value,"bytes=%u-",&n)==1); h->offset=n; h->cursor=ignore_range?0:n; range_requests++; }
}
static void esp_http_client_set_timeout_ms(struct response* h,int ms){(void)h;(void)ms;}
static int esp_http_client_get_status_code(struct response* h){return h->discovery ? 302 : h->offset && !ignore_range ? 206 : 200;}
static int esp_http_client_open(struct response* h,int n){
    (void)n;
    if (h->discovery) return stall_discovery ? ESP_ERR_HTTP_EAGAIN : latest_location ? ESP_OK : ESP_FAIL;
    if (h->pinned) return block_pinned ? ESP_FAIL : ESP_OK;
    return !h->is_image && (blocked_manifests & (1u << h->mirror)) ? ESP_FAIL : ESP_OK;
}
static int64_t esp_http_client_fetch_headers(struct response* h) {
    esp_http_client_event_t e={.user_data=h->config.user_data,.client=h,.event_id=HTTP_EVENT_ON_STATUS_CODE};
    h->config.event_handler(&e);
    if (h->discovery) {
        e.event_id=HTTP_EVENT_ON_HEADER;e.header_key="location";e.header_value=latest_location;h->config.event_handler(&e);
    }
    if (h->offset && !ignore_range) {
        char r[80]; snprintf(r,sizeof(r),"bytes %zu-%zu/%zu", h->offset + invalid_range,h->length-1,h->length);
        e.event_id=HTTP_EVENT_ON_HEADER;e.header_key="Content-Range";e.header_value=r;h->config.event_handler(&e);
    }
    return h->length-h->cursor;
}
static int esp_http_client_read(struct response* h,void* buf,int cap) {
    assert(!h->discovery);
    if (h->is_image && h->cursor && (truncate || drop_once)) {drop_once=false; return -1;}
    size_t avail=h->length-h->cursor;
    size_t got=avail < (unsigned)cap?avail:(unsigned)cap;
    if (got>1000) got=1000;
    const uint8_t* src=h->is_image?image:(const uint8_t*)h->body;
    memcpy(buf,src+h->cursor,got);
    if ((bad_image || (int)h->mirror==corrupt_mirror) && h->is_image && h->cursor==0 && got) ((uint8_t*)buf)[0]^=1;
    h->cursor+=got;h->complete=h->cursor==h->length;
    if (interrupt && h->is_image && h->cursor>2000) system_update_cancel();
    return (int)got;
}
static bool esp_http_client_is_complete_data_received(struct response* h){return h->complete;}
static void esp_http_client_cleanup(struct response* h){free(h);}
static void vTaskDelay(int ms){clock_us+=(int64_t)ms*1000;}
static int64_t esp_timer_get_time(void){return clock_us;}
static const esp_app_desc_t* esp_app_get_description(void){return &self;}
static const esp_partition_t* esp_ota_get_next_update_partition(void* x){(void)x;return &ota1;}
static const esp_partition_t* esp_ota_get_running_partition(void){return &ota0;}
static int esp_ota_begin(const esp_partition_t* p,unsigned type,unsigned* h){assert(real_stack && p==&ota1 && type==OTA_WITH_SEQUENTIAL_WRITES);written=0;active_handle=true;*h=44;return ESP_OK;}
static int esp_ota_write(unsigned h,const void* p,unsigned n){assert(real_stack && h==44 && active_handle && n+written<=sizeof(received));memcpy(received+written,p,n);written+=n;return ESP_OK;}
static int esp_ota_abort(unsigned h){assert(h==44 && active_handle);aborts++;active_handle=false;return ESP_OK;}
static int esp_ota_end(unsigned h){assert(real_stack && h==44 && active_handle);ends++;active_handle=false;return ESP_OK;}
static int esp_ota_get_partition_description(const esp_partition_t* p,esp_app_desc_t* d){assert(p==&ota1);snprintf(d->project_name,32,"%s",served_project);snprintf(d->version,32,"%s",served_version);return ESP_OK;}
static int esp_ota_set_boot_partition(const esp_partition_t* p){assert(p==&ota1 && !active_handle && ends);arms++; return ESP_OK;}
static void esp_restart(void){longjmp(reboot,1);}
static int esp_ota_get_state_partition(const esp_partition_t* p,int* state){assert(p==&ota0);*state=is_pending?ESP_OTA_IMG_PENDING_VERIFY:0;return ESP_OK;}
static int esp_ota_mark_app_valid_cancel_rollback(void){accepts++;return ESP_OK;}
static int esp_ota_mark_app_invalid_rollback_and_reboot(void){rolls++;return ESP_OK;}
static const char* esp_err_to_name(int err){(void)err;return "ok";}
static bool weread_net_is_up(void){return wifi_up;}
static bool weread_net_run_on_flash_stack(void (*fn)(void*),void* ctx){real_stack=true;fn(ctx);real_stack=false;return true;}
static bool weread_network_job_start(void (*fn)(void*,int),void* ctx){if(deny_job)return false;++network_jobs;fn(ctx,connection);return true;}
static void weread_network_job_cancel(void* ctx){(void)ctx;}
static bool weread_prepare_standby(void){return ready_to_restart;}
static void weread_resume_standby(void){}
static int read_pico_transfer_get_saved_wifi(char ssid[33],bool* configured){(void)ssid;*configured=wifi_configured;return ESP_OK;}
static int nvs_open(const char* k,int mode,int* h){assert(!strcmp(k,"glint_update"));if(mode==NVS_READONLY&&!open_saved)return ESP_ERR_NOT_FOUND;*h=1;return ESP_OK;}
static void nvs_close(int h){assert(h==1);}
static int nvs_get_blob(int h,const char* k,void* p,size_t* n){(void)h;(void)k;if(!saved_size || *n<saved_size)return ESP_FAIL;memcpy(p,saved,saved_size);*n=saved_size;return ESP_OK;}
static int nvs_set_blob(int h,const char* k,const void* p,size_t n){(void)h;(void)k;assert(real_stack && n<=sizeof(saved));memcpy(saved,p,n);saved_size=n;open_saved=true;return ESP_OK;}
static int nvs_get_i64(int h,const char* k,int64_t* v){(void)h;assert(!strcmp(k,"auto_since"));if(!saved_auto_check)return ESP_ERR_NOT_FOUND;*v=saved_auto_check;return ESP_OK;}
static int nvs_set_i64(int h,const char* k,int64_t v){(void)h;assert(!strcmp(k,"auto_since"));saved_auto_check=v;open_saved=true;return ESP_OK;}
static int nvs_commit(int h){(void)h;return ESP_OK;}

#define time test_time
#include "../main/update/system_update.c"
#undef time

static void simulate_wake(void) {
    s_retry_us = s_last_auto_check = 0;
    s_loaded = false;
    s_cache = (release_cache_t){0};
    clock_us = 10 * US_PER_SEC;
}

static void test_offline_check_backoff(void) {
    unsigned before = network_jobs;
    connection = ESP_FAIL;
    wifi_configured = true;
    wall_time += 2 * DAY_SECONDS;
    simulate_wake();
    system_update_auto_check();
    assert(network_jobs == before + 1 && saved_auto_check == wall_time);

    wall_time += 3600;
    simulate_wake();
    system_update_auto_check();
    assert(network_jobs == before + 1);
    system_update_check();
    assert(network_jobs == before + 2);

    time_t synced = wall_time;
    wall_time = 10;
    simulate_wake();
    system_update_auto_check();
    assert(network_jobs == before + 2);
    wall_time = synced + 5 * 3600;
    simulate_wake();
    system_update_auto_check();
    assert(network_jobs == before + 3);

    // 模拟从未对时但在深睡中持续计时的实时时钟。/ The RTC keeps counting over deep sleep even before internet time sync.
    saved_auto_check = 700;
    wall_time = 715;
    simulate_wake();
    system_update_auto_check();
    assert(network_jobs == before + 3);
    connection = ESP_OK;
    wall_time = synced + DAY_SECONDS;
}

static void make_manifest(const char* board,const char* version, int size,const char* digest) {
    snprintf(manifest,sizeof(manifest),"{\"board\":\"%s\",\"version\":\"%s\",\"size\":%d,\"sha256\":\"%s\"}\n",board,version,size,digest);
}
int main(void) {
    for(unsigned i=0;i<sizeof(image);i++)image[i]=(uint8_t)i;
    uint8_t bytes[32];unsigned n=0;EVP_Digest(image,sizeof(image),bytes,&n,EVP_sha256(),NULL);assert(n==32);
    char hex[65];for(unsigned i=0;i<n;i++)snprintf(hex+2*i,3,"%02x",bytes[i]);
    const char* board="read-pico-esp32s3";served_version="v0.3.0";served_project="Read_Pico";
    int cmp;update_release_t parsed={0};
    assert(update_version_compare("v1.10.0","v1.9.9",&cmp) && cmp==1);
    assert(update_version_compare("v0.3.0","v0.3.0",&cmp) && !cmp);
    assert(!update_version_compare("v1.0.0-rc1","v1.0.0",&cmp));
    assert(!update_version_compare("v1.00.0","v1.0.0",&cmp));
    assert(!update_version_compare("v4294967296.0.0","v1.0.0",&cmp));
    make_manifest("wrong",served_version,sizeof(image),hex);assert(!update_manifest_parse(manifest,strlen(manifest),&parsed));
    make_manifest(board,served_version,4194305,hex);assert(!update_manifest_parse(manifest,strlen(manifest),&parsed));
    make_manifest(board,served_version,sizeof(image),"zz");assert(!update_manifest_parse(manifest,strlen(manifest),&parsed));
    make_manifest(board,"v0.2.2",sizeof(image),hex);system_update_check();assert(system_update_status().state==UPDATE_CURRENT && !system_update_available(NULL));
    // 仅旧缓存可达时不能误报最新，也不能记为成功。/ Stale mirrors alone cannot confirm freshness.
    snprintf(mirror_body,sizeof(mirror_body),"%s",manifest);
    stale_manifests=31; blocked_manifests=(1u<<2)|(1u<<3);
    time_t last_check=s_cache.checked; ++wall_time;
    system_update_check();
    assert(system_update_status().state==UPDATE_NETWORK_ERROR && s_cache.checked==last_check);
    latest_location="https://example.org/releases/tag/v0.3.0";
    system_update_check();
    assert(!pinned_reads && system_update_status().state==UPDATE_NETWORK_ERROR);
    latest_location="https://github.com/xiixiixixi/glint-reader/releases/tag/v0.3.0/other";
    system_update_check();
    assert(!pinned_reads && system_update_status().state==UPDATE_NETWORK_ERROR);
    latest_location="https://github.com/xiixiixixi/glint-reader/releases/tag/v0.2.2";
    make_manifest(board,"v0.2.1",sizeof(image),hex);
    snprintf(mirror_body,sizeof(mirror_body),"%s",manifest);
    make_manifest(board,self.version,sizeof(image),hex);
    system_update_check();
    assert(pinned_reads==1 && system_update_status().state==UPDATE_CURRENT);
    latest_location="https://github.com/xiixiixixi/glint-reader/releases/tag/v0.3.0";
    last_check=s_cache.checked; ++wall_time;
    snprintf(mirror_body,sizeof(mirror_body),"%s",manifest);
    blocked_manifests=0;
    system_update_check();
    assert(pinned_reads && system_update_status().state==UPDATE_VERIFY_ERROR && s_cache.checked==last_check);
    make_manifest(board,served_version,sizeof(image),hex);
    block_pinned=true;system_update_check();
    assert(system_update_status().state==UPDATE_NETWORK_ERROR && s_cache.checked==last_check);
    block_pinned=false;blocked_manifests=(1u<<2)|(1u<<3);system_update_check();
    assert(system_update_status().state==UPDATE_AVAILABLE && !strcmp(system_update_status().available,served_version));
    latest_location=NULL;
    unsigned previous_pins=pinned_reads;
    system_update_download();
    assert(pinned_reads>previous_pins && system_update_status().state==UPDATE_STAGED && !arms);
    assert(written==sizeof(image) && !memcmp(image,received,written));
    s_staged=NULL;
    stale_manifests=3;stall_discovery=true;
    int64_t start=clock_us;
    memset(manifest_reads,0,sizeof(manifest_reads));system_update_check();
    assert(clock_us-start<10*US_PER_SEC && manifest_reads[4]==1 && system_update_status().state==UPDATE_AVAILABLE);
    stall_discovery=false;blocked_manifests=(1u<<2);system_update_check();
    assert(!strcmp(system_update_status().available,served_version) && manifest_reads[3]==2);
    blocked_manifests=0;stale_manifests=0;
    make_manifest(board,served_version,sizeof(image),hex);strcat(manifest,"!");assert(!update_manifest_parse(manifest,strlen(manifest),&parsed));
    make_manifest(board,served_version,sizeof(image),hex);system_update_check();assert(system_update_available(NULL) && !arms);
    s_loaded=false;s_status=(system_update_status_t){0};s_cache=(release_cache_t){0};assert(system_update_available(NULL));
    clock_us=10*US_PER_SEC;unsigned before=checks;system_update_auto_check();assert(checks==before);
    test_offline_check_backoff();
    deny_job=true;system_update_check();assert(system_update_status().state==UPDATE_BUSY);deny_job=false;
    connection=ESP_ERR_NOT_FOUND;system_update_check();assert(system_update_status().state==UPDATE_NO_WIFI);connection=ESP_OK;
    bad_image=true;system_update_download();assert(system_update_status().state==UPDATE_VERIFY_ERROR && aborts==2 && !arms);bad_image=false;
    interrupt=true;system_update_download();assert(system_update_status().state==UPDATE_CANCELLED && aborts==3 && !arms);interrupt=false;
    truncate=true;system_update_download();assert(system_update_status().state==UPDATE_NETWORK_ERROR && aborts==4 && !arms);truncate=false;
    drop_once=invalid_range=true;system_update_download();assert(system_update_status().state==UPDATE_NETWORK_ERROR && !arms);invalid_range=false;
    served_project="Other";system_update_download();assert(system_update_status().state==UPDATE_VERIFY_ERROR && !arms);served_project="Read_Pico";
    served_version="v0.2.1";system_update_download();assert(system_update_status().state==UPDATE_VERIFY_ERROR && !arms);served_version="v0.3.0";
    // 选定的新版不能被旧缓存或同版本的另一份摘要替换。/ Pin the accepted version and digest across stale mirrors.
    make_manifest(board,"v0.2.2",sizeof(image),hex); system_update_check();
    assert(system_update_status().state==UPDATE_NETWORK_ERROR && !strcmp(system_update_status().available,"v0.3.0"));
    snprintf(mirror_body,sizeof(mirror_body),"%s",manifest);stale_manifests=1;
    make_manifest(board,"v0.4.0",sizeof(image),hex);unsigned previous=ends;system_update_download();
    assert(system_update_status().state==UPDATE_AVAILABLE && !strcmp(system_update_status().available,"v0.4.0") && ends==previous && !arms);
    served_version="v0.4.0";stale_manifests=0;
    make_manifest(board,served_version,sizeof(image),"aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa");system_update_download();
    assert(system_update_status().state==UPDATE_VERIFY_ERROR && ends==previous && !arms);
    // 首个站点 TLS 失败，次站下载中途掉线，第三站忽略 Range。最终字节必须完全一致。
    // First source TLS failure, second source drops, third sends a full 200 response for the range.
    make_manifest(board,served_version,sizeof(image),hex);
    memset(image_reads,0,sizeof(image_reads));blocked_manifests=1;ignore_range=drop_once=true;range_requests=0;
    system_update_download();assert(system_update_status().state==UPDATE_STAGED && !arms && range_requests==1);
    assert(image_reads[0]==0 && image_reads[1]==1 && image_reads[2]==1);
    assert(written==sizeof(image) && !memcmp(image,received,written));
    s_staged=NULL;blocked_manifests=0;ignore_range=false;
    memset(image_reads,0,sizeof(image_reads));corrupt_mirror=0;system_update_download();
    assert(system_update_status().state==UPDATE_STAGED && !arms && image_reads[0]==1 && image_reads[1]==1);
    assert(written==sizeof(image) && !memcmp(image,received,written));system_update_restart();assert(!arms && system_update_status().state==UPDATE_RESTART_BUSY);
    ready_to_restart=true;if(!setjmp(reboot))system_update_restart();assert(arms==1);
    system_update_boot_ok();assert(!accepts);is_pending=true;system_update_boot_ok();system_update_boot_failed();assert(accepts==1 && rolls==1);
    puts("Device updater passed: release validation, cached notice, offline/wake retry limits and manual bypass, cancellation, interrupted stream and resume, honest retries, hash and project checks, separate boot activation and rollback.");
}
