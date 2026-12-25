// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_PCM_RATE_H
#define SPV_PCM_RATE_H
#include <stdbool.h>
#include <stdint.h>

/* Physical ASP uses two 32-bit slots independently of USB sample width.
 * DS1155F2 tables 4-5 and 4-6, sections 7.1.6 and 7.1.7.
 * Source 3 and divider encoding.
 * These settings describe clocks, never permission to expose an endpoint. */
struct spv_pcm_rate {
    uint32_t hz, source_hz, feedback, packet_bytes, turn_us;
    unsigned divider, asp_clock, rate_code, denominator;
    unsigned mclk_bit, pll_integer, pll_fraction_msb, pll_divider, pll_cal;
    bool family44;
};

bool spv_pcm_plan(unsigned rate, unsigned bits, struct spv_pcm_rate *out);

/* Only steady configuration bytes. Never rewrite read or masked requests. */
static inline unsigned spv_pcm_register(const struct spv_pcm_rate *p, unsigned reg, unsigned value)
{
    if (value > 255)
        return value;
    switch (reg) {
    case 0x010006: return (value & ~4u) | p->mclk_bit;
    case 0x01000b: return p->rate_code;
    case 0x030004: return p->pll_fraction_msb;
    case 0x030005: return p->pll_integer;
    case 0x030008: return p->pll_divider;
    case 0x03000a: return p->pll_cal;
    case 0x040012: return p->denominator;
    default: return value;
    }
}

/* 16.16 frames per high-speed microframe. Preserve the existing 48 kHz
 * response slope while keeping the relative trim limit across octaves. */
static inline uint32_t spv_pcm_feedback(const struct spv_pcm_rate *p, unsigned fill,
                                        unsigned low, unsigned high)
{
    /* In the normal fill band neither trim nor its limit is needed. */
    if (fill >= low && fill <= high)
        return p->feedback;
    unsigned limit = p->feedback / 1000u;
    unsigned distance = fill < low ? low - fill : fill - high;
    /* Each higher octave empties this same ring twice as quickly.
     * Keep correction per frame of fill error approximately equal in ppm. */
    unsigned scale = p->feedback > (24u<<16) ? 8 :
                     p->feedback > (12u<<16) ? 4 :
                     p->feedback > (6u<<16) ? 2 : 1;
    unsigned slope = 4u * scale;
    unsigned delta = distance > limit / slope ? limit : distance * slope;
    return fill < low ? p->feedback + delta : p->feedback - delta;
}
#endif
