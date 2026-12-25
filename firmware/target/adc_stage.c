// SPDX-License-Identifier: GPL-3.0-only
#include "adc_stage.h"
#include <string.h>

static bool valid(bool authorized, const volatile uint8_t *slot, size_t length,
                  uint8_t *sram, size_t capacity)
{
    uintptr_t src=(uintptr_t)slot, dst=(uintptr_t)sram;
    if (!authorized || !slot || !sram || length!=ADC_STAGE_BYTES || capacity<length ||
        ((src|dst)&15) || (src>dst ? src-dst : dst-src)<length)
        return false;
#ifdef __riscv
    /* timbre.ld program and local RAM. Exclude entry sectors, settings,
     * ROM scratch, diagnostic markers and the application stack. */
    if (src<0x48002000u || src>0x48036000u-length ||
        dst<0x102000u || dst>0x13ef80u-length)
        return false;
#endif
    return true;
}

/* The image checksum covers the table. Here only its layout is checked, a
 * zero low byte in each word, and that it is not blank. */
static enum adc_progress advance(struct adc_check *c, const volatile uint8_t *slot, uint8_t *sram)
{
    if (!c->offset) c->any=0;
    if (c->offset==ADC_STAGE_BYTES) return c->any ? ADC_VERIFIED : ADC_INVALID;
    uint8_t *block=sram+c->offset;
    for (unsigned i=0;i<64;i++) {
        uint8_t byte=slot[c->offset+i];
        if (!(i&3) && byte) return ADC_INVALID;
        c->any|=byte;
        block[i]=byte;
    }
    c->offset+=64;
    return ADC_MORE;
}

enum adc_progress adc_stage_slice(struct adc_check *c, const volatile uint8_t *slot,
                                  size_t length, uint8_t *sram)
{
    if (!c || c->offset>ADC_STAGE_BYTES || (c->offset&63) ||
        !valid(true,slot,length,sram,ADC_STAGE_BYTES)) return ADC_INVALID;
    return advance(c,slot,sram);
}

bool spv_adc_stage(bool authorized, const volatile uint8_t *slot, size_t length,
                   uint8_t *sram, size_t capacity)
{
    if (!valid(authorized,slot,length,sram,capacity)) return false;
    struct adc_check c={0};
    enum adc_progress result;
    do result=advance(&c,slot,sram); while (result==ADC_MORE);
    if (result==ADC_VERIFIED) return true;
    memset(sram,0,ADC_STAGE_BYTES);
    return false;
}
