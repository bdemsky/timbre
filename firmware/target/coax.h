// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_COAX_H
#define TIMBRE_COAX_H
#include "timbre/service.h"
struct spv_ring;
struct spv_target;
/* S/PDIF beside the analog output. A second reader, channel 7, follows
 * the same ring as channel 2 and feeds serial port 1. */
struct spv_coax {
    struct timbre_coax route;
    bool enabled;
};
enum {
    COAX_CHANNEL = 0x20020700,
    COAX_FIFO = 0x20150020,
    /* The word of channel 2 with destination request 6 instead of 5. In
     * all four channels used here, bits 20-23 are the destination request
     * and 4-7 the source request. The destination is one fixed address. */
    COAX_CONTROL = 0x0c65fc06,
    COAX_BIT = 1u << 7,
    COAX_STOP = COAX_BIT << 16,
    COAX_START = COAX_STOP | COAX_BIT
};
void spv_coax_bind(struct spv_target *);
bool spv_coax_arm(struct spv_target *, uint32_t ring);
void spv_coax_stop(struct spv_ring *);
#endif
