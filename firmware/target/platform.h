// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_PLATFORM_H
#define TIMBRE_PLATFORM_H
#include "audio_bus.h"

/* Clock bring-up sequence used by the release. */
#define SPV_CLOCK_SEQUENCE 9

/* The only substitution below the controller drivers is raw bus access.
 * An RV32 build supplies volatile accesses. Tests supply memory models. */
struct spv_io {
    void *context;
    bool (*read)(void *, uint32_t, enum spv_width, uint32_t *);
    bool (*write)(void *, uint32_t, enum spv_width, uint32_t);
    bool (*fence)(void *);
};

enum spv_delivery { SOURCE_MASKED_POLL, EXTERNAL_VECTOR_34 };
struct spv_binding {
    enum spv_delivery delivery;
    uint32_t ticks_per_us, fifo_bytes;
    bool isolated, core_accessible, watchdog_margin, inherited_clocks;
    struct timbre_hardware *experiment;
    struct spv_cycle_clock *cycle_clock;
    /* Optional. Board supplies private leases and an initial observation. */
    struct adc_scheduler *microphone;
    bool accessory_valid, mic_automatic;
    unsigned accessory_raw;
    bool software_download;
    bool standalone_buttons; /* Own both input pads. Fixed read-only audition bank. */
    bool measure_service;    /* Include an extra MTIME read after DMA service. */
    bool volatile_editor;    /* Disconnected serial experiments only. No storage binding. */
    bool wire_limits, tolerate_phy_inference, ordered_dataend, external_vector_installed;
    bool class_two; /* Cold attachment only. Zero retains adaptive mode. */
    struct spv_journal *journal; /* zeroed owner of the two settings banks */
    const struct spv_journal_binding *banks;
};
struct spv_button_state {
    uint32_t generation, last, since_press, since_release;
    bool armed, held, released, pending;
    uint32_t duration, single_since;
    uint8_t single, contacts;
    bool local, extended;
};
/* Same PLAYING boundary as the one-second window, but retained until
 * the next converter startup. Index 1 means EP0 or HID OUT service. */
struct spv_pass_stats {
    uint32_t count, peak, at_limit;
};
static inline void spv_count_pass(struct spv_pass_stats *s, uint32_t ticks, uint32_t interval)
{
    if (s->count != UINT32_MAX) ++s->count;
    if (ticks > s->peak) s->peak = ticks;
    if (ticks >= interval && s->at_limit != UINT32_MAX) ++s->at_limit;
}
struct spv_load {
    uint32_t wall, usb, ring, render, productive, frames, peak;
    uint32_t packet, dsp, ten, plain;
};
static inline uint32_t load_stamp(void)
{
#ifdef __riscv
    uint32_t stamp;
    __asm__ volatile("csrr %0, mcycle" : "=r"(stamp) :: "memory");
    return stamp;
#else
    return 0;
#endif
}
struct spv_target {
    struct spv_button_state keys;
    /* Keep gesture history across audio alternate changes. The scanner
     * itself must still disarm on every USB generation or mode change. */
    struct {
        uint32_t scans, invalid, gestures, last_ms;
        uint32_t low, high, stable;
        uint8_t action, slot;
    } button_log;
    struct headset_keys inline_keys;
    uint32_t join_ms;
    bool join_timing, joined; /* one reattachment for a late headset */
    uint32_t inline_ms;
    uint8_t inline_action; /* one action waiting for EP6 */
    bool buttons_ready;
    struct spv_pair *pair;
    struct spv_ring *ring;
    const struct spv_ring_plan *plan;
    struct spv_usb usb;
    struct spv_io io;
    struct spv_binding binding;
    uint64_t previous;
    uint32_t fraction, elapsed_ms, stagnant;
    /* Wrapping microsecond view of previous, shared throughout one pump.
     * DMA publication still takes independent reader and cycle samples. */
    uint32_t pump_us;
    uint32_t armed_ticket;
    uint8_t index, csr0;
    bool initialized;
    bool pads_checked;
    uint8_t download; /* 1 for mask ROM, 2 for a plain restart */
    bool draining_download, reset_attempted;
    struct spv_journal *journal;
    uint32_t journal_ms;
    uint8_t recovery; /* 0 idle, 1 waiting after a fault, 2 holding reset */
    uint32_t download_ms, fault_ms;
    /* No assertion of DMA idle based solely on a disable command. */
    unsigned exit_step, exit_ms, exit_left;
    uint32_t exit_before, exit_raw, exit_pending;
    uint8_t exit_reason;
    bool exit_failed, switching, reclocked;
    uint32_t switch_ms;
    struct {
        uint32_t rate, generation, ahead, queued;
        uint8_t bits, phase;
    } reader_fault;
    struct {
        unsigned packets, bytes, overrun, data_error, gaps, csr;
        unsigned first_packet, first_gap, first_phase, first_reg, first_csr;
        unsigned previous_usb, previous_ring, first_usb, first_ring;
        /* Zeroed with EP7 counters at the start of each stream. */
        uint32_t shortage_packet, shortage_pcm, shortage_age, shortage_service;
        uint16_t shortage_lead, shortage_queued;
        uint8_t shortage_phase;
        bool shortage_seen;
        bool yielded;
    } rx_stats;
    struct spv_pass_stats pass[2];
    struct spv_load load, completed;
    uint32_t load_start;
    struct {
        unsigned generation, muted, starvation, delayed, low, high;
        unsigned under_base, over_base, max_gap, max_render, last_pcm, max_pcm_gap;
    } stream;
};

/* RV32 only. Returns typed register primitives without touching the bus. */
struct spv_io spv_mmio(void);
/* One attempt from exclusively owned zero storage. No implicit platform
 * approval. False after a transaction requires a fresh cold context. */
bool spv_start(struct spv_target *, const struct spv_io *, const struct spv_binding *,
               const struct timbre_board *);
/* Optional disconnected serial sink. Plan and zeroed ring must outlive
 * the target. Invalid plans fall back to HID before USB exposure. */
bool spv_start_serial(struct spv_target *, const struct spv_io *, const struct spv_binding *,
                      const struct timbre_board *, struct spv_ring *, const struct spv_ring_plan *);
/* One bounded pass. In vector mode call exactly once per delivered USB
 * vector. Poll mode never completes an interrupt-controller source. */
bool spv_pump(struct spv_target *);
bool spv_recovering(struct spv_target *);
/* DMA stopped after a parked session, converters held in reset. */
bool spv_retired(const struct spv_target *);
/* No audio, recording, control transfer or fault. Settings may be saved. */
bool spv_idle(struct spv_target *);
/* Read a single available monotonic timestamp. False invalidates timing. */
bool spv_milliseconds(struct spv_target *, uint32_t *);
/* Playback must stop and start again for a new sample rate or output range. */
bool spv_restart_wanted(const struct spv_target *);
#endif
