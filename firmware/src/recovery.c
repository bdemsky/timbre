// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/recovery.h"

void timbre_recovery_init(timbre_recovery *state)
{
    *state = (timbre_recovery){ .decision = TIMBRE_PENDING };
}

timbre_decision timbre_recovery_tick(timbre_recovery *state, uint32_t elapsed_ms,
                                     bool valid, bool up, bool down)
{
    if (state->decision != TIMBRE_PENDING || elapsed_ms < TIMBRE_SETTLE_MS)
        return state->decision;

    if (elapsed_ms > TIMBRE_DEADLINE_MS) {
        state->decision = TIMBRE_NORMAL;
        return state->decision;
    }

    /* Zero cannot be a trusted timestamp, so it marks an empty run. */
    if (!valid || !up || !down) {
        state->last_ms = 0;
    } else {
        if (state->last_ms == 0 || elapsed_ms - state->last_ms > TIMBRE_MAX_GAP_MS)
            state->start_ms = elapsed_ms;
        state->last_ms = elapsed_ms;
        if (elapsed_ms - state->start_ms >= TIMBRE_HOLD_MS)
            state->decision = TIMBRE_USB_RECOVERY;
    }

    /* Give evidence at the deadline priority over the timeout. */
    if (elapsed_ms == TIMBRE_DEADLINE_MS && state->decision == TIMBRE_PENDING)
        state->decision = TIMBRE_NORMAL;
    return state->decision;
}
