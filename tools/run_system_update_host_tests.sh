#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
set -eu
cd "$(dirname "$0")/.."
dist=$(mktemp -d)
trap 'rm -rf "$dist"' EXIT
mkdir -p "$dist/freertos" "$dist/psa"
for header in esp_app_desc.h esp_crt_bundle.h esp_heap_caps.h esp_http_client.h esp_log.h esp_ota_ops.h \
              esp_system.h esp_timer.h freertos/FreeRTOS.h freertos/task.h nvs.h psa/crypto.h read_pico_transfer.h weread.h; do
  touch "$dist/$header"
done
json=managed_components/espressif__cjson/cJSON
cc -std=c11 -g -Wall -Wextra -Werror -Wno-deprecated-declarations -fsanitize=address,undefined \
    -I"$dist" -Imain/update -I"$json" $(pkg-config --cflags libcrypto) \
    tools/system_update_host_test.c main/update/update_manifest.c "$json/cJSON.c" \
    $(pkg-config --libs libcrypto) -o "$dist/update"
"$dist/update"
