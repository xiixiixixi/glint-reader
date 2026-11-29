#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 xiixiixixi
# SPDX-License-Identifier: Apache-2.0
"""Exercise the firmware's actual staging, SHA-256, cancellation and publication with real files."""
from pathlib import Path
import shlex
import shutil
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
SOURCE = ROOT / 'main/font'
FONT = ROOT / 'sdcard/fonts/ChillDuanSansVF.ttf'
LICENSE = ROOT / 'sdcard/fonts/OFL.txt'


def run():
    with tempfile.TemporaryDirectory(prefix='glint-font-') as name:
        temp = Path(name)
        shutil.copy(SOURCE / 'font_download.c', temp)
        (temp / 'psa').mkdir()
        headers = {
            'esp_log.h': '#define ESP_LOGI(...) ((void)0)',
            'esp_timer.h': '#include <stdint.h>\nint64_t esp_timer_get_time(void);',
            'esp_heap_caps.h': '#include <stdlib.h>\n#define heap_caps_malloc(n, caps) malloc(n)',
            'ttf_font.h': '''const char* ttf_font_path(void);
                int ttf_font_open_builtin(void);
                int ttf_font_open(const char*);''',
            'read_pico_sd.h': '''#include <stdbool.h>
                #include <stdint.h>
                #define ESP_OK 0
                typedef struct { bool mounted; uint32_t mount_generation; } read_pico_sd_info_t;
                int read_pico_sd_get_info(read_pico_sd_info_t* info);''',
            'esp_vfs_fat.h': '''#include <stdint.h>
                int esp_vfs_fat_info(const char*, uint64_t*, uint64_t*);''',
            'psa/crypto.h': '''#include <openssl/evp.h>
                typedef EVP_MD_CTX* psa_hash_operation_t;
                #define PSA_HASH_OPERATION_INIT NULL
                #define PSA_SUCCESS 0
                #define PSA_ALG_SHA_256 1
                #define psa_crypto_init() 0
                static int psa_hash_setup(EVP_MD_CTX** ctx, int alg) {
                    (void)alg;
                    *ctx = EVP_MD_CTX_new();
                    return *ctx && EVP_DigestInit_ex(*ctx, EVP_sha256(), NULL) ? 0 : -1;
                }
                static int psa_hash_update(EVP_MD_CTX** ctx, const void* data, size_t size) {
                    return EVP_DigestUpdate(*ctx, data, size) ? 0 : -1;
                }
                static int psa_hash_finish(EVP_MD_CTX** ctx, unsigned char* out, size_t capacity, size_t* used) {
                    unsigned len = 0;
                    if (capacity < 32 || !EVP_DigestFinal_ex(*ctx, out, &len)) return -1;
                    *used = len;
                    return 0;
                }
                static void psa_hash_abort(EVP_MD_CTX** ctx) { EVP_MD_CTX_free(*ctx); *ctx = NULL; }''',
        }
        for filename, content in headers.items():
            (temp / filename).write_text(content + '\n')
        (temp / 'license.S').write_text(
            '.text\n.global _binary_OFL_txt_start\n_binary_OFL_txt_start:\n'
            f'.incbin "{LICENSE}"\n.global _binary_OFL_txt_end\n_binary_OFL_txt_end:\n')
        (temp / 'test.c').write_text(HARNESS)
        flags = shlex.split(subprocess.check_output(
            ['pkg-config', '--cflags', '--libs', 'libcrypto'], text=True))
        subprocess.run(['cc', '-std=gnu11', '-Wall', '-Wextra', '-Werror',
                        '-fsanitize=address,undefined', '-DFONT_DOWNLOAD_DIR="fonts"',
                        '-I.', '-I' + str(SOURCE), 'font_download.c', 'test.c', 'license.S',
                        '-o', 'test', *flags], cwd=temp, check=True)
        subprocess.run([str(temp / 'test'), FONT], cwd=temp, check=True)
        assert (temp / 'fonts/ChillDuanSansVF.ttf').read_bytes() == FONT.read_bytes()
        assert (temp / 'fonts/ChillDuanSans-OFL.txt').read_bytes() == LICENSE.read_bytes()


HARNESS = r"""
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "font_download_net.h"
#include "read_pico_sd.h"

static const char* source;
static unsigned offset, limit = FONT_DOWNLOAD_BYTES, requested;
static unsigned card = 1, space = FONT_DOWNLOAD_BYTES * 3;
static bool corrupt, no_wifi;
static unsigned starts, recover_on_start;
static int64_t clock_us;
int64_t esp_timer_get_time(void) { return clock_us; }
struct font_stream { FILE* data; unsigned start; };
static struct font_stream stream;
int read_pico_sd_get_info(read_pico_sd_info_t* info) {
    info->mounted = card != 0; info->mount_generation = card; return 0;
}
int esp_vfs_fat_info(const char* mount, uint64_t* total, uint64_t* available) {
    (void)mount; *total = FONT_DOWNLOAD_BYTES * 3; *available = space; return 0;
}
const char* ttf_font_path(void) { return "builtin"; }
int ttf_font_open_builtin(void) { return 0; }
int ttf_font_open(const char* path) { (void)path; return 0; }

font_stream_t* font_stream_start(unsigned start) {
    assert(!stream.data);
    stream.data = fopen(source, "rb"); assert(stream.data);
    if (++starts == recover_on_start) limit = FONT_DOWNLOAD_BYTES;
    requested = start; offset = stream.start = start;
    assert(fseek(stream.data, offset, SEEK_SET) == 0);
    return &stream;
}
size_t font_stream_read(font_stream_t* s, void* buf, size_t size) {
    if (no_wifi) return 0;
    if (size > limit - offset) size = limit - offset;
    size_t got = fread(buf, 1, size, s->data);
    if (corrupt && offset == s->start && got) ((char*)buf)[0] ^= 1;
    offset += got; return got;
}
font_download_state_t font_stream_state(font_stream_t* s) {
    (void)s;
    if (no_wifi) return FONT_DL_NO_WIFI;
    if (offset < limit) return FONT_DL_DOWNLOADING;
    return offset == FONT_DOWNLOAD_BYTES ? FONT_DL_INSTALLED : FONT_DL_NETWORK_ERROR;
}
void font_stream_close(font_stream_t* s) {
    assert(s == &stream && s->data); fclose(s->data); s->data = NULL;
}
static void expect(font_download_state_t want) {
    for (unsigned i = 0; i < 4000; i++) {
        font_download_state_t state = font_download_status().state;
        if (state == want) return;
        if (state != FONT_DL_CONNECTING && state != FONT_DL_DOWNLOADING && state != FONT_DL_CHECKING) break;
        clock_us += 100000;
        font_download_tick();
    }
    fprintf(stderr, "expected %d, got %d\n", want, font_download_status().state); abort();
}
static void marker(const char* path, const char* text) {
    FILE* f = fopen(path, "wb"); assert(f); fputs(text, f); assert(fclose(f) == 0);
}
static void assert_old(void) {
    FILE* f = fopen(FONT_DOWNLOAD_PATH, "rb"); char text[16] = {0};
    assert(f); assert(fread(text, 1, sizeof(text), f) == 3); fclose(f); assert(strcmp(text, "old") == 0);
}
int main(int argc, char** argv) {
    assert(argc == 2); source = argv[1];
    font_download_enter(); expect(FONT_DL_IDLE);
    card = 0; font_download_start(); expect(FONT_DL_NO_CARD);
    card = 1; space = 0; font_download_start(); expect(FONT_DL_NO_SPACE);
    space = FONT_DOWNLOAD_BYTES * 3; no_wifi = true; font_download_start(); expect(FONT_DL_NO_WIFI);
    no_wifi = false;
    marker(FONT_DOWNLOAD_PATH, "old"); font_download_enter(); expect(FONT_DL_VERIFY_ERROR);
    unsigned before = starts;
    limit = 123457; font_download_start(); expect(FONT_DL_NETWORK_ERROR); assert_old();
    assert(starts == before + 4 && requested == 123457);
    font_download_start();
    font_download_tick(); // no progress: waiting between attempts
    before = starts; font_download_leave(); clock_us += 10000000; font_download_tick();
    assert(starts == before);
    limit = FONT_DOWNLOAD_BYTES; font_download_start(); assert(requested == 123457);
    font_download_tick(); font_download_leave(); assert_old();
    card = 2; font_download_enter(); expect(FONT_DL_VERIFY_ERROR);
    font_download_start(); assert(requested > 123457); font_download_tick();
    card = 3; font_download_tick(); expect(FONT_DL_NO_CARD); assert_old();
    corrupt = true; font_download_start(); assert(requested > 123457);
    expect(FONT_DL_VERIFY_ERROR); assert_old(); assert(access("fonts/glint-font.part", F_OK) != 0);
    corrupt = false;
    before = starts;
    limit = 99323; recover_on_start = starts + 3;
    font_download_start(); expect(FONT_DL_INSTALLED);
    assert(starts == before + 3 && requested == 99323); assert(font_download_status().percent == 100);
    assert(access("fonts/glint-font.prev", F_OK) != 0);
    font_download_leave(); font_download_enter(); expect(FONT_DL_INSTALLED);
    assert(rename(FONT_DOWNLOAD_PATH, "fonts/glint-font.prev") == 0);
    card = 4; font_download_enter(); expect(FONT_DL_CHECKING); expect(FONT_DL_INSTALLED);
    puts("Font installation: space, Wi-Fi, cancellation, card change, bounded automatic resume, no-progress cutoff, backoff cancellation, corrupt data, old-font recovery and full-font validation passed");
}
"""

if __name__ == '__main__':
    run()
