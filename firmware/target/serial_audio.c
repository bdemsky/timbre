// SPDX-License-Identifier: GPL-3.0-only
#include "pcm_rate.h"
#include "audio_io.h"
#include "digital.h"
#include "usb_bus.h"

bool spv_pcm_plan(unsigned rate, unsigned bits, struct spv_pcm_rate *out)
{
    if (!out || (bits != 16 && bits != 24 && bits != 32))
        return false;
    unsigned scale;
    switch (rate) {
    case 44100: case 48000: scale = 0; break;
    case 88200: case 96000: scale = 1; break;
    case 176400: case 192000: scale = 2; break;
    case 352800: case 384000: scale = 3; break;
    default: return false;
    }
    bool family44 = (rate >> scale) == 44100;
    unsigned divider = 16u >> scale;
    /* Reserve up to one extra stereo frame above the nominal ceiling.
     * 65536/8000 = 1024/125. Round once, before applying queue trim. */
    *out = (struct spv_pcm_rate){
        .hz = rate, .family44 = family44,
        .source_hz = family44 ? 45158400u : 49152000u,
        .feedback = (rate * 1024u + 62u) / 125u,
        .packet_bytes = ((rate + 7999u) / 8000u + 1u) * (bits / 4u),
        .turn_us = 2400000000u / rate,
        .divider = divider, .asp_clock = ((divider - 1u) << 4) | 3u,
        .rate_code = 2u * scale + (family44 ? 1u : 2u),
        .denominator = 8u >> scale,
        .mclk_bit = family44 ? 4u : 0u,
        .pll_integer = family44 ? 0x49u : 0x40u,
        .pll_fraction_msb = family44 ? 0x80u : 0u,
        .pll_divider = family44 ? 10u : 8u,
        .pll_cal = family44 ? 120u : 131u
    };
    return true;
}

bool spv_serial_rate(uint32_t hz, unsigned divisor, unsigned lrclk)
{
    struct spv_pcm_rate pcm;
    return spv_pcm_plan(lrclk, 32, &pcm) && hz == pcm.source_hz && divisor == pcm.divider;
}

/* A disconnected receiver and exclusive pads are mandatory even for a
 * digital-only experiment. */
bool spv_serial_start_rate(struct spv_digital *digital, const struct spv_serial_plan *plan,
                           unsigned rate)
{
    struct spv_pcm_rate pcm;
    if (!digital || !digital->owner || digital->serial != DIGITAL_COLD || !plan ||
        !plan->pads_owned || !plan->clock_receiver_isolated ||
        !spv_pcm_plan(rate, plan->pcm_bits, &pcm) || plan->source_hz != pcm.source_hz ||
         !audio_io_ready(&digital->owner->bus))
        return false;
    uint32_t control;
    switch (plan->pcm_bits) {
    case 16:
        control = 0x08080194;
        break;
    case 24:
        control = 0x08082994;
        break;
    case 32:
        control = 0x08080d94;
        break;
    default:
        return false;
    }
    struct spv_usb *owner = digital->owner;
    digital->serial = DIGITAL_FAILED;
    const struct spv_field off = {ASP_GATE, 0}, on = {ASP_GATE, ASP_GATE};
    const struct spv_field drive = {0xc0, 0x40}, function = {15, 6};
    if (!spv_configure(owner, RESET, off) || !spv_configure(owner, GATE, off) ||
        !spv_configure(owner, RESET, on) || !spv_configure(owner, GATE, on) ||
        !spv_configure(owner, PAD0, drive) || !spv_configure(owner, PAD1, drive) ||
        !spv_configure(owner, PAD2, drive) || !wr(owner, ASP_CLOCK, WORD, pcm.asp_clock) ||
        !spv_configure(owner, RESET, on) || !spv_configure(owner, GATE, on) ||
        !spv_configure(owner, PAD0, function) || !spv_configure(owner, PAD1, function) ||
        !spv_configure(owner, PAD2, function) || !spv_configure(owner, PAD2, function) ||
        !wr(owner, ASP_CONTROL, WORD, control) || !wr(owner, ASP_FORMAT, WORD, 0x30304) ||
        !wr(owner, ASP_AUX, WORD, 6) ||
        !spv_configure(owner, ASP_FORMAT, (struct spv_field){1, 0}) ||
        !spv_configure(owner, ASP_FORMAT, (struct spv_field){1, 1}) ||
        !spv_configure(owner, ASP_FORMAT, (struct spv_field){0x30000, 0x10000}))
        return false;
    digital->serial = DIGITAL_READY;
    return true;
}

/* No DMA7, no S/PDIF mux, no pad drive.
 * Decline the comparison if the inherited pad is not already disabled. */
bool spv_asp1_internal(struct spv_usb *u, unsigned clock)
{
    const struct spv_field off = {ASP1_GATE, 0}, on = {ASP1_GATE, ASP1_GATE};
    uint32_t pad;
    return rd(u, PAD22, WORD, &pad) && !pad && spv_configure(u, RESET, off) &&
           spv_configure(u, GATE, off) && spv_configure(u, RESET, on) &&
           spv_configure(u, GATE, on) && wr(u, ASP1_CLOCK, WORD, clock) &&
           spv_configure(u, RESET, on) && spv_configure(u, GATE, on) &&
           wr(u, ASP1_CONTROL, WORD, 0x08080c92) && wr(u, ASP1_FORMAT, WORD, 0x30304) &&
           wr(u, ASP1_AUX, WORD, 0) && spv_configure(u, ASP1_FORMAT, (struct spv_field){1, 0}) &&
           spv_configure(u, ASP1_FORMAT, (struct spv_field){1, 1}) && rd(u, PAD22, WORD, &pad) &&
           !pad;
}
