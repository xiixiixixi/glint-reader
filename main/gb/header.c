// SPDX-License-Identifier: Apache-2.0
// 在模拟器使用容量索引前查验卡带头。/ Validate the header before accessing bank tables.
#include "core.h"
int ink_gb_validate(const uint8_t *h,size_t size) {
    if (!h || size<32768 || size>INK_GB_MAX || h[0x148]>6 ||
        size!=(32768u<<h[0x148]) || h[0x149]>5) return 1;
    if (h[0x143]==0xc0) return 2;
    switch(h[0x147]) {
    case 0: case 1: case 2: case 3: case 5: case 6:
    case 8: case 9: case 15: case 16: case 17: case 18: case 19:
    case 25: case 26: case 27: break;
    default: return 3;
    }
    uint8_t check=0;
    for (unsigned i=0x134;i<=0x14c;i++) check=check-h[i]-1;
    return check==h[0x14d] ? 0 : 4;
}
