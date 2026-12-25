// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_RECOVERY_H
#define TIMBRE_RECOVERY_H

#include <stdbool.h>
#include <stdint.h>

enum {
    TIMBRE_SETTLE_MS = 450,
    TIMBRE_HOLD_MS = 300,
    TIMBRE_MAX_GAP_MS = 25,
    TIMBRE_DEADLINE_MS = 1500
};

typedef enum {
    TIMBRE_PENDING,
    TIMBRE_NORMAL,
    TIMBRE_USB_RECOVERY
} timbre_decision;

/* Caller-owned storage. Initialize once per power-on and leave fields private. */
typedef struct {
    uint32_t start_ms;
    uint32_t last_ms;
    timbre_decision decision;
} timbre_recovery;

void timbre_recovery_init(timbre_recovery *state);

/* Feed nondecreasing elapsed milliseconds since connection. Normalize pressed
 * to true. Mark invalid banks and missing readings invalid, including at the
 * mandatory deadline tick if still pending. Only NORMAL permits app startup. */
timbre_decision timbre_recovery_tick(timbre_recovery *state, uint32_t elapsed_ms,
                                     bool valid, bool up, bool down);

#endif
