// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/boot.h"

bool timbre_check_sample(const struct timbre_timing *c, uint32_t ms,
                         uint32_t low, uint32_t high, struct timbre_reading *r)
{
    if (!c || !r || !c->origin_known || ms>TIMBRE_DEADLINE_MS ||
        !c->cycles_per_ms || c->cycles_per_ms>UINT32_MAX/(TIMBRE_DEADLINE_MS+1u) ||
        c->tolerance>(c->cycles_per_ms-1u)/2u || c->max_skew>=c->cycles_per_ms)
        return false;
    uint32_t expected=ms*c->cycles_per_ms;
    uint32_t actual=high-c->origin;
    uint32_t error=actual>expected ? actual-expected : expected-actual;
    if (error>c->tolerance)
        return false;
    uint32_t skew=high-low;
    if (skew>actual || skew>c->max_skew)
        r->coherent=false;
    return true;
}

static bool pressed(struct timbre_reading *s, unsigned pad, bool active_low)
{
    uint32_t bank = pad < 32 ? s->low : s->high;
    return ((bank & (UINT32_C(1) << (pad % 32))) != 0) != active_low;
}

enum timbre_boot_result timbre_boot(const struct timbre_early_port *p)
{
    if (!p || !p->prepare_inputs || !p->observe || !p->restore_inputs ||
        !p->request_and_verify || !p->reset || p->up_pad >= 64 ||
        p->down_pad >= 64 || p->up_pad == p->down_pad)
        return BOOT_PORT_INVALID;

    timbre_recovery state;
    timbre_recovery_init(&state);
    void *context = p->context;
    if (!p->prepare_inputs(context)) {
        if (!p->restore_inputs(context))
            return BOOT_RESTORE_FAILURE;
        return BOOT_INPUT_FAILURE;
    }

    /* Strict progress bounds the number of calls even on timer failure.
     * The independent hardware bound for each callback still needs proof. */
    uint32_t earliest = 0;
    while (state.decision == TIMBRE_PENDING) {
        struct timbre_reading s = {0};
        uint32_t now = UINT32_MAX;
        if (!p->observe(context, TIMBRE_DEADLINE_MS, &now, &s) ||
            now < earliest || now > TIMBRE_DEADLINE_MS)
            break;
        earliest = now + 1;
        bool valid = s.low_ok && s.high_ok && s.fresh && s.coherent && (s.low | s.high);
        timbre_recovery_tick(&state, now, valid, pressed(&s, p->up_pad, p->active_low),
                             pressed(&s, p->down_pad, p->active_low));
    }

    bool restored = p->restore_inputs(context);
    /* Once selected, even a pad restore failure must not suppress rescue. */
    if (state.decision == TIMBRE_USB_RECOVERY) {
        if (!p->request_and_verify(context))
            return BOOT_REQUEST_FAILURE;
        p->reset(context);
        return BOOT_RESET_RETURNED;
    }
    if (!restored)
        return BOOT_RESTORE_FAILURE;
    return state.decision == TIMBRE_NORMAL ? BOOT_NORMAL : BOOT_CLOCK_FAILURE;
}
