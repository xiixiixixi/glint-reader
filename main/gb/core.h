// SPDX-License-Identifier: Apache-2.0
// 黑白掌机的内存由调用方持有。/ All buffers remain owned by the caller.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>
#define INK_GB_MAX (2u*1024u*1024u)
#define INK_GB_SRAM (128u*1024u)
#define INK_GB_PIXELS (160u*144u)
typedef struct ink_gb ink_gb;
size_t ink_gb_bytes(void);
int ink_gb_validate(const uint8_t *header, size_t size);
int ink_gb_init(ink_gb *s,const uint8_t *rom,size_t length,uint8_t *ram,uint8_t *image);
size_t ink_gb_ram_size(ink_gb *s);
int ink_gb_step(ink_gb *s,uint8_t mask);
bool ink_gb_dirty(ink_gb *s);
void ink_gb_clean(ink_gb *s);
