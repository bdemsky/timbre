// SPDX-License-Identifier: GPL-3.0-only
#include "pcm_rate.h"
#include "ring.h"
#include "usb_bus.h"

/* The timer pair is unavailable to other code throughout calibration.
 * Use the independent time source provided by the bus (mcycle on Melody). */
static bool wait_us(struct spv_usb *usb, unsigned us)
{
    uint64_t start, now;
    if (!spv_time(&usb->bus, &start))
        return false;
    uint64_t ticks = (uint64_t)us * usb->bus.ticks_per_us;
    for (unsigned poll = 0; poll < 65536; ++poll) {
        if (!spv_time(&usb->bus, &now))
            return false;
        if (now - start >= ticks)
            return now - start <= ticks + 100u * usb->bus.ticks_per_us;
    }
    return false;
}

static bool field(struct spv_usb *usb, uint32_t address, uint32_t mask, uint32_t value)
{
    return spv_configure(usb, address, (struct spv_field){mask, value});
}

static bool sample(struct spv_usb *usb, unsigned trim, bool *pass, bool family44)
{
    uint32_t reference, measured;
    if (!field(usb, AUDIO_TRIM, 0xf0000, trim << 16) || !wait_us(usb, 1000) ||
        !field(usb, AUDIO_PLL, 1, 1) || !field(usb, GATE, TIMER_GATE, TIMER_GATE) ||
        !field(usb, RESET, TIMER_GATE, TIMER_GATE) || !wr(usb, TIMER_SELECT, WORD, 5) ||
        !wr(usb, TIMER_SELECT1, WORD, 11) || !wait_us(usb, 2000) ||
        !wr(usb, TIMER_CONTROL, WORD, 3) || !wr(usb, TIMER_CONTROL1, WORD, 3) ||
        !wait_us(usb, 130) || !rd(usb, TIMER_REFERENCE, WORD, &reference) ||
        !rd(usb, TIMER_MEASURED, WORD, &measured) || !field(usb, AUDIO_PLL, 1, 0) ||
        !wait_us(usb, 60) || !wr(usb, TIMER_CONTROL, WORD, 0) ||
        !wr(usb, TIMER_CONTROL1, WORD, 0) || !field(usb, GATE, TIMER_GATE, 0) ||
        !field(usb, RESET, TIMER_GATE, 0))
        return false;
    if (!reference || !measured)
        return false;
    if (family44) {
        /* 1.8816 = 1176/625. Even UINT32_MAX * 1176 * 1004166 fits. */
        uint64_t scale44 = (uint64_t)reference * 1176;
        *pass = measured >= scale44 * 995834 / 625000000 &&
                measured <= scale44 * 1004166 / 625000000;
        return true;
    }
    /* 2.048 = 256/125. Preserve truncation until the final division. */
    uint64_t scale = (uint64_t)reference * 256;
    *pass = measured >= scale * 995834 / 125000000 && measured <= scale * 1004166 / 125000000;
    return true;
}

static bool select_family(struct spv_usb *usb, bool family44)
{
    if (!field(usb, AUDIO_PLL, 0x1f00, 0x200) || !field(usb, AUDIO_PLL, 0x1f0000, family44 ? 0x30000 : 0x40000) ||
        !wr(usb, AUDIO_FRACTION, WORD, family44 ? 0xc3611 : 0x18937) || !field(usb, AUDIO_PLL, 12, 4) ||
        !field(usb, AUDIO_PLL, 0xf0, 0x40) || !field(usb, AUDIO_PLL, 2, 2))
        return false;
    return true;
}
/* The caller must have inhibited outputs and no active DMA reader. */
bool spv_reselect_rate(struct spv_usb *usb, const struct spv_trim *trim, unsigned rate)
{
    struct spv_pcm_rate pcm;
    if (!usb || !trim || !trim->checked || trim->disjoint || !spv_pcm_plan(rate, 32, &pcm))
        return false;
    unsigned selected = pcm.family44 ? trim->selected44 : trim->selected;
    unsigned passing = pcm.family44 ? trim->passing44 : trim->passing;
    if (selected >= 16 || !(passing & (1u << selected)))
        return false;
    return select_family(usb, pcm.family44) && field(usb, AUDIO_TRIM, 0xf0000, selected << 16) &&
           field(usb, AUDIO_PLL, 0xf0, 0x10) && field(usb, AUDIO_PLL, 1, 1);
}
static bool calibrate(struct spv_usb *usb, const struct spv_pll_plan *plan,
                      struct spv_trim *result, bool family44)
{
    if (!usb || !plan || !result || usb->state != USB_COLD || usb->exposed ||
        !plan->timers_exclusive || !usb->bus.ticks_per_us || usb->bus.ticks_per_us > 1000 ||
        !known(usb, OUTPUT_POLICY_OK) || !known(usb, WATCHDOG_MARGIN) ||
        (plan->cached && plan->trim > 15))
        return false;
    *result = (struct spv_trim){0};
    if (!select_family(usb, family44))
        return false;
    unsigned selected = plan->trim;
    bool pass = false;
    if (!plan->cached) {
        unsigned low = 16, high = 0;
        for (unsigned trim = 0; trim < 16; ++trim) {
            if (!sample(usb, trim, &pass, family44))
                return false;
            if (pass) {
                result->passing |= 1u << trim;
                if (low == 16)
                    low = trim;
                else if (trim != high + 1)
                    result->disjoint = true;
                high = trim;
            }
        }
        if (low == 16 || result->disjoint)
            return false;
        selected = (low + high) / 2;
    }
    if (!sample(usb, selected, &pass, family44) || !pass || !field(usb, AUDIO_PLL, 0xf0, 0x10) ||
        !field(usb, AUDIO_PLL, 1, 1))
        return false;
    result->selected = selected;
    result->checked = true;
    return true;
}

bool spv_audio_pll(struct spv_usb *usb, const struct spv_pll_plan *plan, struct spv_trim *result)
{
    if (!calibrate(usb, plan, result, false))
        return false;
    /* Leave the other family active through reset. Never share trims. */
    struct spv_trim other;
    const struct spv_pll_plan scan = {.timers_exclusive = plan->timers_exclusive};
    if (!calibrate(usb, &scan, &other, true)) {
        result->checked = false;
        return false;
    }
    result->passing44 = other.passing;
    result->selected44 = other.selected;
    return true;
}
