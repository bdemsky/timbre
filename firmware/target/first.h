// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_FIRST_H
#define SPV_FIRST_H
#include "ring.h"
#include "pcm_rate.h"

/* Fixed digital loss, half dB. The host volume is the total loss, with
 * PCM applying the remainder. Never derive startup gain from the ceiling. */
enum { SPV_FIXED_LOSS = 0 };

/* Inputs are supplied by a board integrator, never USB. */
struct pair_binding;
struct first_board {
    unsigned ticks_per_us;
    bool bench_audio; /* Experimental observed sequence, no electrical witness. */
    bool hid_trace, cycle_trace, transport_probe;
    struct spv_cycle_clock *cycle_clock;
    bool owned, isolated, watchdog, usb_access, fifo, local_xip, ordered_status;
    bool serial_verified, dma_verified, pullups_safe, converters_powered;
    uint8_t xti_mode; /* enum clock_test or zero for normal operation */
    const char *serial;
    struct timbre_hardware *experiment;
    bool high_range_qualified; /* Explicit board binding, never a host preference. */
    bool dre_experiment; /* Send the DRE preference. Register meaning is inferred. */
    bool class_two; /* Cold attachment only. Zero retains adaptive mode. */
    struct spv_journal *journal;
    const struct spv_journal_binding *banks;
};
struct first_observation {
    uint32_t trim[2], processor;
    bool alternate;
};
void spv5048_candidate(const struct first_board *, const struct pair_binding *);
enum probe_error {
    NO_PROBE_ERROR,
    NO_DIGITAL_CLOCK,
    PROBE_BUS,
    PROBE_TIMEOUT,
    ID_CHANGED,
    ID_FAMILY,
    MUTE_MISMATCH,
    CONTROLS_CHANGED,
    FIELD_REJECTED
};
enum probe_stage {
    PROBE_NONE,
    PROBE_CLOCK,
    PROBE_CONTROLLER,
    PROBE_RESET,
    PROBE_IDS,
    PROBE_REPEAT,
    PROBE_MUTE,
    PROBE_READBACK,
    PROBE_DIGITAL
};
bool spv_xti_field(const struct spv_io *);
bool spv_asp1_internal(struct spv_usb *, unsigned clock);
void spv_xti_capture(const struct spv_io *, struct timbre_hardware *, enum xti_phase);
bool spv_probe_muted(struct spv_target *);
unsigned spv_measure_scale(const struct spv_io *, uint32_t (*cycles)(void),
                           struct timbre_hardware *);
bool spv_ports_held(const struct spv_target *);
bool spv_controls_low(const struct spv_io *);
bool spv_boot_controls(const struct spv_io *);
bool spv_board_prepare(const struct spv_io *, const struct first_board *,
                       struct first_observation *);
bool spv_first_start(struct spv_target *, const struct spv_io *, const struct first_board *,
                     struct first_observation *, struct spv_ring *, struct spv_ring_plan *,
                     struct spv_pair *);

/* No board-level electrical witness has yet been established. */
struct pair_measurement {
    bool clocks, isolated, serial_silent, jack, dma_visible, level_safe;
    unsigned vp_mv[2], positive_mv[2], negative_magnitude_mv[2], ohms[2];
    unsigned positive_z[2], negative_z[2];
};
struct pair_binding {
    void *ctx;
    bool (*measure)(void *, struct pair_measurement *);
    bool (*inhibit)(void *, bool);
    bool (*confirmed)(void *, unsigned address, unsigned reg, bool read, unsigned command);
    struct spv_pair_id approved;
    bool topology, external, class_ab, boosted, high_range_qualified;
};
enum pair_phase {
    PAIR_OFF,
    RESET_LOW,
    RESET_HIGH,
    IDENTIFY,
    CONFIRM_ID,
    PLL_SETUP,
    PLL_EVENT,
    PLL_SELECT,
    INTERFACE_SETUP,
    ATTENUATE,
    ROUTE,
    SUPPLY,
    RANGE,
    CALIBRATE,
    RAIL4,
    RAIL3,
    REGULATE,
    BRACKET,
    HP_ON,
    RESTORE_KEY,
    LEVEL,
    ARMED,
    UNMUTE,
    RELEASE_WAIT,
    PLAYING,
    STOP_GATE,
    STOP_MUTE,
    HP_DOWN,
    PDN_EVENT,
    ASP_DOWN,
    LOWER3,
    LOWER4,
    DISCHARGE,
    INTERNAL_OFF,
    STOPPED
};
enum pair_fault {
    PAIR_OK,
    UNSAFE,
    NO_RESPONSE,
    AMBIGUOUS,
    BUS_FAULT,
    BAD_PART,
    CLOCK_ERROR,
    EVENT_TIMEOUT,
    STREAM_LOST,
    OUTPUT_FAULT,
    SERIAL_PARKED /* Diagnostic only. Never a completed shutdown. */
};
enum shutdown_state { SHUT_NONE, SHUT_RUNNING, SHUT_COMPLETE, SHUT_INCOMPLETE };
/* Snapshot evidence for the current stop. Never read status twice. */
struct stop_record {
    uint32_t start, elapsed, blocks;
    uint32_t rail_us[2], request_us[2], first_us[2], done_us[2], asp_us;
    uint8_t asp_valid, asp[2][2], old_power[2], mute[2];
    uint8_t cause, terminal, phase, chip, power[2], mask[2], stale[2], last[2];
    uint8_t samples[2][512], overflow;
    uint16_t count[2];
};
struct spv_pair {
    struct stop_record stop;
    uint8_t pdn_seen, pdn_low, rail_step, filter;
    uint32_t rail_at;
    bool restart, dre_experiment, dre_on;
    struct spv_pcm_rate pcm; /* Frozen through shutdown, including readbacks. */
    enum shutdown_state shutdown;
    uint32_t stop_started, silent_since;
    unsigned keys, hp, supplies;
    bool cancelling;
    struct pair_binding binding;
    struct spv_pair_id observed;
    enum pair_phase phase;
    enum pair_fault fault;
    unsigned chip, index, byte, reg, value, result, pass, confirmed, addr, last_addr, last_reg;
    uint32_t since, issued, delay, generation;
    unsigned high_pads, locked;
    unsigned reset_step, clock_index, experiment;
    uint8_t protected_chips;
    bool bench_audio, checking, transport_probe;
    bool settling;
#ifndef __riscv
    bool audition, pll_only;
#endif
    struct timbre_follow follow;
    bool active, pending, reading, modify, released;
    /* One-bit playback, chosen at every start like the rate. */
    bool dsd;
    /* Digital output, chosen the same way. Never with DSD. */
    bool coax;
    uint8_t dsd_seen, dsd_next, dsd_status[2], dsd_loss[2][2];
    uint32_t dsd_polled;
};
/* 128 clocks per frame in use, the reviewed fixed word otherwise. */
static inline unsigned spv_asp1_clock(const struct spv_pair *p)
{
    if (p && p->coax) return ((p->pcm.divider/2u - 1u) << 4) | 3u;
    return 0x73u;
}
bool spv_read_session(const struct timbre_hardware *, unsigned, uint8_t *);
bool spv_pair_pad(struct spv_target *, unsigned, bool);
bool spv_pair_service(struct spv_target *, bool live, bool progress);
void spv_pair_abort_reason(struct spv_target *, enum pair_fault, enum audio_fault);
void spv_pair_abort(struct spv_target *, enum pair_fault);
#endif
