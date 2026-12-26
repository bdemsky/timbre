// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_PROFILES_H
#define TIMBRE_PROFILES_H
#include "timbre/runtime.h"

/* Authoring requires an explicitly bound editor or private profile pipe.
 * Bind a zeroed session to one fresh, exclusively owned runtime.
 * Discard both on reconnect. Serialize all requests. */
enum { PROFILE_BYTES = 102 };
enum omel_operation {
    OMEL_HELLO = 1,
    OMEL_READ_BANK = 2,
    OMEL_STAGE = 3,
    OMEL_COMMIT = 4,
    OMEL_ABORT = 5,
    OMEL_DIAG = 6,
    OMEL_SCENE_SET = 7,
    OMEL_SCENE_GET = 8,
    OMEL_COST = 9,
    OMEL_SAVE = 10,
    OMEL_JOURNAL_GET = 11,
    OMEL_SELECT = 12,
    OMEL_PREFS = 13,
    OMEL_UPDATE_PREFS = 14,
    OMEL_NAME = 15,
    OMEL_GLOBALS = 16,
    OMEL_METERS = 17,
    OMEL_DEFAULTS = 18,
    OMEL_LISTEN = 19,
    OMEL_HEALTH = 20, OMEL_MEASURED = 21, OMEL_TIMING = 22, OMEL_PERSONAL = 23, OMEL_HARDWARE = 24, OMEL_DOWNLOADER = 25, OMEL_CLOCK_CASE = 26, OMEL_MIC = 27, OMEL_UAC = 28, OMEL_SPDIF = 29
};
bool timbre_decode(struct timbre_profile *v, const uint8_t data[PROFILE_BYTES]);
/* OMEL hardware page 5. Byte offsets in the ring, times in source ticks. */
struct timbre_publication {
    uint32_t result, previous, current, checked, destination, before, after, blocks;
};
/* Write-once snapshots, stored on the device. No host-selected MMIO. */
enum xti_phase { XTI_INHERITED, XTI_PREPARED, XTI_COLD_RESET, XTI_STREAM_RESET,
                 XTI_START_A, XTI_START_B, XTI_POLL_A, XTI_POLL_B, XTI_TIMEOUT, XTI_COUNT };
enum clock_test { CLOCK_BASE=1, CLOCK_ASP, CLOCK_FIELD, CLOCK_POWER_LAST,
                  CLOCK_DIV_ORDER, CLOCK_KEEP_RCO, CLOCK_RESELECT, CLOCK_DELAY, CLOCK_BIAS };
struct xti_record {
    uint8_t reset[2][6], reset_count[2], protected_chips, powered;
    uint8_t between[2], armed_status[2], status_reads[2];
    uint32_t power_us[2];
    uint32_t values[XTI_COUNT][20], valid, attempted;
    uint32_t start_us[2], first_us[2], last_us[2];
    uint8_t mode, first[2], started, polled;
};
/* Raw probe values are meaningful only with their presence bits. */
struct timbre_follow {
    uint32_t quiet_us, stop[2], gap[2];
    uint8_t bytes[2][7], present[2], matched[2], rate_100us[2];
};
struct timbre_cadence {
    uint32_t before_start, direct, after_filter;
    uint8_t status, valid, verified;
};
struct timbre_hardware {
    struct timbre_cadence cadence[2];
    bool timed_probe, gate_probe, gates_valid;
    uint32_t gates[14];
    struct timbre_follow follow;
    struct xti_record xti;
    struct timbre_publication publication;
    /* OMEL hardware page 7. Context records describe the measured pass. */
    uint32_t service_context, gap_context, last_context, feedback_passes;
    uint32_t feedback_peak, block_peak, underruns, fault_gap_us;
    uint32_t clock_tree[8];
    bool clock_tree_valid;
    uint8_t clock_probe[2][16];
    uint8_t audition_log[10]; /* diagnostic pages 24 and 39 */
    uint32_t processor, trim[2], cycles, ticks, scale, last_command, wire_status;
    uint32_t dma_position,blocks,uncertain,coalesced,elapsed,service,gap,missed;
    uint8_t id[10],samples,stage,chip,alternate,pll,dma,disabled,reason,probe_error,pads;
    uint8_t bench_audio,phase,pair_fault,shutdown,release,loss;
    uint32_t high_pads;
    uint32_t first_cycles, first_ticks;
    uint8_t hid_trace, first_power, window, timer_passes, setup_seen;
    bool (*sample)(void *, uint32_t *, uint64_t *);
    void *sample_ctx;
    bool (*select_clock)(void *, uint8_t);
    void *clock_ctx;
    bool start_probe;
    uint8_t start_attempted, start_valid;
    uint32_t start_domains[2][7];
    uint32_t reset_history[7], analog_sample[5];
    uint8_t history_count, analog_state;
    uint8_t extra_state[2], id_probe;
    uint32_t extra_start[2][14];
    uint32_t accessory_raw;
    uint16_t accessory_polls;
    bool accessory_valid;
};
struct timbre_class_control {
    void *owner;
    bool (*request)(void *, unsigned, const uint8_t token[8]);
    uint8_t previous[8];
};
struct timbre_coax {
    void *owner;
    unsigned (*state)(void *);
};
struct timbre_profiles {
    struct timbre_coax *coax;
    struct timbre_journal *journal;
    struct usb_device *capture;
    uint8_t *download; /* 1 enters mask ROM, 2 starts this firmware again */
    const struct timbre_hardware *hardware;
    struct timbre_editor *editor;
    const struct timbre_storage *storage;
    struct timbre_settings *settings;
    uint8_t token[8], staging[PROFILE_BYTES], stored[TIMBRE_SLOTS][PROFILE_BYTES];
    uint32_t revision, next;
    unsigned slot, pages;
    uint16_t attached_pid;
    struct timbre_class_control *classes;
};
enum profile_status {
    PROFILE_OK,
    PROFILE_RANGE,
    PROFILE_ORDER,
    PROFILE_CONFLICT,
    PROFILE_BUSY,
    PROFILE_UNKNOWN,
    PROFILE_STORAGE
};
/* Refresh the 102-byte form of all three EQ slots. False if one is invalid. */
bool timbre_encode(const struct timbre_profile *, uint8_t out[PROFILE_BYTES]);
bool timbre_encode_banks(struct timbre_profiles *, const struct timbre_runtime *);
#endif
