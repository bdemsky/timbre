// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_BOOT_H
#define TIMBRE_BOOT_H
#include "timbre/recovery.h"

/* These operations must be bounded and available at first entry. No
 * application data, interrupts, floating point or relocated dependencies. */
struct timbre_reading {
    uint32_t low, high;
    bool low_ok, high_ok, fresh, coherent;
};
/* Synthetic policy until connection origin and the timebase are qualified.
 * The independent scheduler supplies elapsed ms. Counters are sampled in
 * low-bank then high-bank order, with less than one full wrap per window. */
struct timbre_timing {
    uint32_t origin, cycles_per_ms, tolerance, max_skew;
    bool origin_known;
};
bool timbre_check_sample(const struct timbre_timing *clock, uint32_t elapsed_ms,
                         uint32_t low_cycle, uint32_t high_cycle,
                         struct timbre_reading *reading);

struct timbre_early_port {
    void *context;
    bool (*prepare_inputs)(void *);
    /* Independent time source, connection-relative. The first poll can be
     * late. Later polls advance at least one ms and never skip the deadline.
     * Return true with an invalid reading on silence, false on clock error. */
    bool (*observe)(void *, uint32_t deadline_ms, uint32_t *now,
                    struct timbre_reading *reading);
    bool (*restore_inputs)(void *);
    bool (*request_and_verify)(void *);
    void (*reset)(void *);
    unsigned up_pad, down_pad;
    bool active_low;
};

enum timbre_boot_result {
    BOOT_PORT_INVALID, BOOT_INPUT_FAILURE, BOOT_CLOCK_FAILURE, BOOT_RESTORE_FAILURE,
    BOOT_REQUEST_FAILURE, BOOT_RESET_RETURNED, BOOT_NORMAL
};

/* Only BOOT_NORMAL permits the platform to continue to normal runtime init.
 * A successful reset never returns. */
enum timbre_boot_result timbre_boot(const struct timbre_early_port *port);
#endif
