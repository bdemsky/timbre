// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_RING_H
#define SPV_RING_H
#include "digital.h"

/* Fixed storage, no reuse by another DMA owner even after failure. */
enum { RING_BLOCKS = 400, BLOCK_FRAMES = 6, RING_BYTES = RING_BLOCKS * BLOCK_FRAMES * 8 };
/* Exactly floor(n/6) for n up to 4095. After removing the
 * factor two, 1366/4096 exceeds 1/3 by 1/6144. For n <= 2047 the
 * excess n/6144 stays below 1/3, the smallest gap to the next integer.
 * A byte cursor first drops its three within-frame bits. */
_Static_assert(BLOCK_FRAMES == 6 && RING_BYTES/8 < 4096 && TIMBRE_QUEUE < 4096,
               "block arithmetic requires bounded six-frame spans");
static inline unsigned spv_groups_of_six(unsigned n)
{
    return ((n >> 1) * 1366u) >> 12;
}
static inline unsigned spv_whole_blocks(unsigned frames)
{
    return spv_groups_of_six(frames);
}
/* Same bound as timbre_interval. An invalid event must fail before
 * indexing the serial staging area, even if capacity is misreported. */
static inline bool spv_render_span(unsigned frames, unsigned capacity)
{
    return frames && frames <= capacity && frames <= TIMBRE_QUEUE/2 &&
           spv_whole_blocks(frames) * BLOCK_FRAMES == frames;
}
/* The caller has checked the maximum packet length. Return zero for
 * a partial S24 stereo frame so the dispatcher handles malformed data. */
static inline unsigned spv_packed24_frames(unsigned bytes)
{
    _Static_assert(APP_PACKET_MAX < 4096, "packed PCM length bound");
    unsigned frames = spv_groups_of_six(bytes);
    return frames * 6u == bytes ? frames : 0;
}
/* Count whole DMA blocks beyond the one currently being consumed. */
enum {
    RING_LOW = 100, RING_LEAD = 200, RING_HIGH = 300, RING_CAP = 320,
    RING_GUARD = 16, RING_TURN_US = 50000,
    /* Allow a 2.75 ms gap after the last PCM packet at 384 kHz
     * while retaining the entire 79-block reader exclusion zone. */
    FAST_LOW = 264, FAST_LEAD = 276, FAST_HIGH = 288
};
enum spv_progress_encoding { UNKNOWN_PROGRESS, BYTES_LEFT, BYTES_LEFT_MINUS_ONE };
struct spv_pll_plan {
    bool timers_exclusive, cached;
    unsigned trim;
};
struct spv_trim {
    unsigned passing, selected;
    bool checked, disjoint;
    unsigned passing44, selected44;
};
/* One pre-attach attempt with exclusive timers, outside the recovery path.
 * On failure do not retry or use the audio clock. No lock guarantee. */
bool spv_audio_pll(struct spv_usb *, const struct spv_pll_plan *, struct spv_trim *);
bool spv_reselect_rate(struct spv_usb *, const struct spv_trim *, unsigned rate);
struct spv_ring_plan {
    struct spv_pll_plan clock;
    bool inherited_audio_clock;
    struct spv_serial_plan serial;
    struct spv_dma_plan dma;
    enum spv_progress_encoding remaining;
    /* Inclusive engineering bounds from cursor sample through the
     * publication fence. Zero is uncommissioned. */
    unsigned prefetch_bytes, publication_us;
    bool circular_source, isolated_sink;
};
struct spv_ring_timing {
    unsigned rate, turn_us, batch, guard, minimum, exposure;
};
/* gap < floor(lead_us) iff (gap+1)*rate <= ahead*6000000.
 * Reject a lap before multiplying. Both products are bounded by
 * 2400 frames times one million for a validated plan. */
static inline bool spv_lead_covers(const struct spv_ring_timing *t, unsigned ahead,
                                   uint32_t gap)
{
    return ahead <= RING_CAP && gap < t->turn_us &&
           (gap+1u)*t->rate <= ahead*(BLOCK_FRAMES*1000000u);
}
bool spv_ring_timing(const struct spv_ring_plan *, unsigned, struct spv_ring_timing *);
#include "coax.h"
struct spv_ring {
    struct spv_coax coax;
    struct spv_digital digital;
    struct spv_trim trim;
    struct timbre_frame rendered[8 * BLOCK_FRAMES];
    _Alignas(16) struct timbre_frame memory[RING_BLOCKS][BLOCK_FRAMES];
    uint32_t last_us, advanced_us, last_feedback_ms, blocks;
    unsigned position;
    /* Saturate each index separately. Published silence can lead the
     * DMA cursor by the entire software reserve. */
    struct spv_ring_timing timing;
    unsigned quiet_published, quiet_consumed;
    unsigned ahead;
    bool disable_requested;
};

static inline bool spv_silence_confirmed(const struct spv_ring *r)
{
    return r->quiet_published == RING_BLOCKS && r->quiet_consumed == RING_BLOCKS;
}

/* Address translation is defined separately by the RV32 and host ports.
 * RV32 accepts only the owned, aligned, local RAM array. */
bool spv_ring_address(const struct spv_ring *, uint32_t *address);
/* Cold validation only, without touching any peripheral. */
bool spv_ring_plan_valid(const struct spv_ring_plan *);
/* One serialized polling pass, after USB service. False latches a permanent
 * audio fault. USB remains usable unless its own service fails. */
bool spv_ring_service(struct spv_target *, uint32_t elapsed_ticks);
/* Request disable at most once. No subsequent reuse or assumption of idle. */
void spv_ring_quarantine(struct spv_ring *);
#endif
