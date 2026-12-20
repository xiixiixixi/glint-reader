// SPDX-License-Identifier: Apache-2.0
// 微光掌机。只执行卡带指令，不加载厂商启动画面。/ No external BIOS is loaded.
#include "core.h"
#define PEANUT_GB_12_COLOUR 0
#include "peanut_gb.h"
struct ink_gb {
    struct gb_s cpu;
    const uint8_t *rom;
    uint8_t *ram,*image;
    size_t length,ram_size;
    bool failed,changed;
};
size_t ink_gb_bytes(void) {return sizeof(ink_gb);}
size_t ink_gb_ram_size(ink_gb *s) {return s->ram_size;}
bool ink_gb_dirty(ink_gb *s) {return s->changed;}
void ink_gb_clean(ink_gb *s) {s->changed=false;}
static uint8_t cart_read(struct gb_s *g,uint_fast32_t addr) {
    ink_gb *s=g->direct.priv;
    return addr<s->length ? s->rom[addr] : 255;
}
static uint8_t save_read(struct gb_s *g,uint_fast32_t addr) {
    ink_gb *s=g->direct.priv;
    return addr<s->ram_size ? s->ram[addr] : 255;
}
static void save_write(struct gb_s *g,uint_fast32_t addr,uint8_t v) {
    ink_gb *s=g->direct.priv;
    if (addr<s->ram_size && s->ram[addr]!=v) {
        s->ram[addr]=v;
        s->changed=true;
    }
}
static void fault(struct gb_s *g,enum gb_error_e code,uint16_t addr) {
    (void)code; (void)addr;
    ((ink_gb *)g->direct.priv)->failed=true;
}
static void scanline(struct gb_s *g,const uint8_t *pixels,uint_fast8_t y) {
    ink_gb *s=g->direct.priv;
    if (y<144) for (unsigned x=0;x<160;x++) s->image[160*y+x]=pixels[x]&3;
}
int ink_gb_init(ink_gb *s,const uint8_t *rom,size_t length,uint8_t *ram,uint8_t *image) {
    memset(s,0,sizeof(*s));
    int code=ink_gb_validate(rom,length);
    if (code) return code;
    s->rom=rom; s->length=length; s->ram=ram; s->image=image;
    if (gb_init(&s->cpu,cart_read,save_read,save_write,fault,s)!=GB_INIT_NO_ERROR ||
        gb_get_save_size_s(&s->cpu,&s->ram_size) || s->ram_size>INK_GB_SRAM) return 3;
    if (s->cpu.mbc==2) s->cpu.cart_ram=1;
    if (!s->cpu.cart_ram) s->ram_size=0;
    if (s->cpu.mbc==0 && s->ram_size) s->cpu.enable_cart_ram=1;
    memset(ram,255,s->ram_size);
    memset(image,0,INK_GB_PIXELS);
    gb_init_lcd(&s->cpu,scanline);
    return 0;
}
int ink_gb_step(ink_gb *s,uint8_t mask) {
    if (s->failed || !s->rom) return -1;
    struct gb_s *g=&s->cpu;
    if (mask & g->direct.joypad) g->hram_io[IO_IF]|=CONTROL_INTR;
    g->direct.joypad=(uint8_t)~mask;
    g->gb_frame=false;
    // 给坏文件设定单帧上限。/ A bad cartridge cannot hold the caller in the frame loop.
    for (unsigned n=0;!g->gb_frame && !s->failed && n<40000;n++) __gb_step_cpu(g);
    if (!g->gb_frame) s->failed=true;
    return s->failed ? -1 : 0;
}
