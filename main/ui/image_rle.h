// SPDX-License-Identifier: Apache-2.0
// 分段读取内置图，无需将整张图解压到内存。/ Stream packed art without a second framebuffer.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    const uint8_t* next;
    size_t bytes;
    size_t pending;
    bool repeat;
    uint8_t value;
} image_rle_t;

// 一个编码段可跨越条带边界；高位决定重复或原样，低七位为长度减一。
// Runs may cross strip boundaries. High bit selects repeats, low seven bits give length minus one.
static inline bool image_rle_read(image_rle_t* r, uint8_t* dst, size_t size) {
    while (size) {
        if (!r->pending) {
            if (r->bytes < 2) return false;
            uint8_t control = *r->next++;
            --r->bytes;
            r->pending = 1u + (control & 127u);
            r->repeat = (control & 128u) != 0;
            if (r->repeat) {
                r->value = *r->next++;
                --r->bytes;
            } else if (r->pending > r->bytes) {
                return false;
            }
        }
        size_t n = r->pending < size ? r->pending : size;
        if (r->repeat) {
            memset(dst, r->value, n);
        } else {
            memcpy(dst, r->next, n);
            r->next += n;
            r->bytes -= n;
        }
        r->pending -= n;
        size -= n;
        dst += n;
    }
    return true;
}
