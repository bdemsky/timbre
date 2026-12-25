// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_STREAM_H
#define TIMBRE_STREAM_H
#include "timbre/runtime.h"

/* One serialized playback pipe. Keep epoch storage alive across reconnects.
 * Backends must detach DMA ownership before calling the functions below. */
struct timbre_pipe {
    uint32_t epoch;
    struct timbre_runtime *runtime;
    unsigned max_packet, prefill;
    bool primed;
    /* DSD in PCM frames (DoP). dop says what the host sends, dop_ready that
     * the converters decode it. dop_rate remembers the last rate that
     * carried it, so that the next track starts in the right mode. */
    bool dop, dop_ready;
    uint8_t dop_marker, dop_lost;
    uint32_t dop_rate, dop_bad;
};

struct timbre_format {
    uint32_t rate;
    unsigned bits, ticks, max_packet, prefill;
    enum timbre_route route;
    unsigned slot;
};

uint32_t timbre_pipe_open_prepared(struct timbre_pipe *p, struct timbre_runtime *r,
                          const struct timbre_format *f,
                          const struct timbre_ready *ready);
uint32_t timbre_pipe_open(struct timbre_pipe *pipe, struct timbre_runtime *runtime,
                          const struct timbre_format *format,
                          const struct timbre_dac_bus *bus,
                          const struct timbre_dac_revision approved[2]);
void timbre_pipe_close(struct timbre_pipe *pipe);
/* One owned output block. A quiet prefill is successful service. */
bool timbre_interval(struct timbre_pipe *p, uint32_t epoch, struct timbre_frame *out,
                     unsigned frames, unsigned loss, bool mute, struct timbre_peaks *meter);
bool timbre_receive(struct timbre_pipe *pipe, uint32_t epoch,
                    const uint8_t *packet, size_t length);
/* Destination is a caller-owned stereo buffer, two int32_t per frame.
 * Valid-sized buffers receive silence on missing, stale or faulted streams. */
bool timbre_fill(struct timbre_pipe *pipe, uint32_t epoch,
                 struct timbre_frame *dest, size_t frames);
#endif
