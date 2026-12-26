// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_SERVICE_H
#define TIMBRE_SERVICE_H
#include "profiles.h"

/* The ordinary USB service has no editor. An explicitly injected control
 * session may edit the shared runtime bank and simulator preferences. */
struct timbre_listen {
    uint8_t mode, strength, trim_tenths, eq, depth, room;
};
/* First fault remains visible for the connection. Phase is derived from
 * the current owners immediately before serving a report. */
struct timbre_health {
    uint8_t phase, reason, detail;
    uint32_t timer_scale, max_service, max_gap, max_transition, deadline_misses, timed_passes;
    uint32_t incidents, missed;
    uint32_t uncertain_status, generation, lost_keys, feedback_busy, feedback_invalid;
    uint8_t configuration, alternate, ownership;
    uint8_t pair_phase, pair_fault, pair_addr, pair_last;
    uint16_t pair_count;
    uint32_t pair_reg;
};
/* One profile as in a settings record. */
struct timbre_kept {
    uint8_t wire[PROFILE_BYTES], name[8], listen[6], bank[7], tuning[24];
};
enum { VERSION_MAJOR = 0, VERSION_MINOR = 2, VERSION_PATCH = 2 };
struct timbre_editor {
    const struct timbre_health *health;
    const struct timbre_storage *storage;
    struct timbre_settings *settings;
    uint8_t *loss;
    bool *mute;
    uint8_t selected, brightness;
    uint8_t converter_options, filter, live_filter;
    bool live_supply_ab, converter_running, commanded_dre;
    /* Volatile only. Bit 0 = low, bit 1 = high. Zero means no binding. */
    uint8_t range_mask;
    const uint8_t *serial_descriptor; /* Count-prefixed ASCII, NULL if unavailable. */
    bool high_range, live_high_range;
    /* Host volume to output level, in half dB of loss. High is 6 dB louder,
     * so a switch trims the level by as much and then moves the host's own
     * volume with key presses. What is left of the trim fades out toward
     * the top of the host's range. */
    bool range_aligned;     /* Range the present trim belongs to. */
    uint8_t range_pivot, range_seen, range_presses, range_from;
    int16_t range_trim, range_held; /* Held level plus one, or 0. */
    uint32_t range_ms;
    bool class_ab, dre, refresh;
    uint8_t steps, balance, local_keys, speakers, width, feed, spatial, bypass, reference;
    uint8_t genre; /* Transient ten-band EQ in place of the active USER EQ. */
    uint8_t names[TIMBRE_SLOTS][8];
    uint8_t tuning[TIMBRE_SLOTS][24];
    struct measured_choice bank[TIMBRE_SLOTS];
    struct timbre_listen listen[TIMBRE_SLOTS];
    uint32_t peaks[2], frames;
    uint8_t applied_left, applied_right;
    uint8_t trim_key[2];
    uint8_t strength[TIMBRE_SLOTS]; /* Last adjustable strength, kept across Dry and 30°. */
    uint32_t trim_q32[2];
    /* Requests to repeat after power-up. A host's own microphone volume or
     * an automatic fall back to Class 1 never changes them. */
    uint8_t mic_gain;
    bool mic_off, class_one, coax;
};
/* The selected slot is what plays, and edits change it at once. This is the
 * same profile as it was last loaded or saved. Loading a profile puts it back
 * first. Outside the editor, so that packet code keeps its short offsets. */
extern struct timbre_kept timbre_saved;
/* High range is 6 dB louder. Start that much lower, so the first sound
 * without a host volume is never louder than in Low. A range still to be
 * changed keeps its level in timbre_range, so count the one before it. */
static inline uint8_t timbre_start_loss(const struct timbre_editor *e)
{
    return (uint8_t)(TIMBRE_START_LOSS+(e && e->range_aligned ? 12 : 0)+
                     (e && e->range_trim<0 ? -e->range_trim : 0));
}
enum { OMEL_READ = 8, OMEL_EDIT = 16, OMEL_JOURNAL = 32, OMEL_CAPTURE = 64, OMEL_ADAPTIVE_ROM = 128, OMEL_IDLE_MS = 2000, OMEL_HISTORY = 8 };
/* Saving happens later, in the idle board owner. A command only asks. */
enum journal_state { JOURNAL_SAVED=1, JOURNAL_PENDING, JOURNAL_FAILED, JOURNAL_HELD };
enum journal_reason { JOURNAL_NONE, JOURNAL_WAITING, JOURNAL_FLASH, JOURNAL_FOREIGN,
                      JOURNAL_SKIPPED, JOURNAL_READ_ONLY };
struct timbre_journal {
    void *owner;
    const struct timbre_settings *head; /* what flash holds */
    /* Compare the settings with the saved ones now. Never touches flash. */
    void (*update)(void *);
    uint8_t state, reason;
    bool request;
};
struct timbre_service {
    struct timbre_coax *coax;
    struct timbre_journal *journal;
    struct timbre_class_control *classes;
    struct usb_device *capture;
    const struct timbre_hardware *hardware;
    struct timbre_profiles session;
    struct timbre_editor *editor;
    uint8_t retired[OMEL_HISTORY][8], last[64], reply[64];
    uint32_t last_ms;
    unsigned cursor;
    uint8_t converter_loss; /* Fixed analog-path digital attenuation in half dB. */
    bool cached, read_only;
    uint8_t *download; /* 1 enters mask ROM, 2 starts this firmware again */
};
/* A live scene override must still be cleared by reselecting a slot.
 * Measured renderers count their own transitions in the same counter. */
static inline bool timbre_slot_current(const struct timbre_runtime *r, unsigned slot)
{
    return r->state == STREAMING && r->slot == slot && slot && slot <= TIMBRE_SLOTS &&
           r->active_revision == r->bank.user[slot - 1].revision &&
           (r->audio.space.measured || !r->audio.space.switches);
}
/* Preserve owner pointers while resetting volatile controls and meters. */
void timbre_editor_defaults(struct timbre_editor *);
/* The same preferences, keeping live state, volume and mute. */
void timbre_editor_reset(struct timbre_editor *);
void timbre_profile_copy(struct timbre_kept *, const struct timbre_editor *,
                         const struct timbre_runtime *, unsigned slot);
/* What plays counts as saved from now on. */
void timbre_keep(const struct timbre_editor *, const struct timbre_runtime *);
/* What plays differs from the profile it was loaded from. */
bool timbre_changed(const struct timbre_editor *, const struct timbre_runtime *);
/* Play a saved profile. Changes that were not saved are gone. */
bool timbre_load(struct timbre_editor *, struct timbre_runtime *, unsigned slot);
/* Save what plays as this profile and go on with it. The name stays. */
bool timbre_store(struct timbre_editor *, struct timbre_runtime *, unsigned slot);
/* Only after frame, session, slot and revision validation. Caller supplies
 * a zeroed response payload. Invalid values do not mutate preferences. */
enum profile_status timbre_edit(struct timbre_editor *, struct timbre_runtime *, const uint8_t *,
                                uint8_t *);
/* Resolve validated USER slot controls into a private profile copy. */
/* What slot plays on the measured renderer. The global reference setting
 * stands for Natural or Wide on USER1 while no renderer is chosen there. */
static inline bool timbre_uses_reference(const struct timbre_editor *e, unsigned slot)
{
    return slot == 1 && e->reference && !e->bank[0].mode;
}
enum { RANGE_STEP = 12 };
unsigned timbre_output_loss(struct timbre_editor *, unsigned host);
/* Loss the listener should get at this host volume. */
static inline unsigned timbre_loss(struct timbre_editor *e, unsigned host)
{
    return e && (e->range_trim || e->range_held) ? timbre_output_loss(e, host) : host;
}
/* The converter starts in e->high_range. Keep the level. */
void timbre_range(struct timbre_editor *, unsigned host);
/* Volume key that brings the host closer, or MEDIA_NONE. */
unsigned timbre_range_key(struct timbre_editor *, unsigned host, bool ready, uint32_t now);
struct measured_choice timbre_renderer(const struct timbre_editor *, unsigned slot);
/* Local choice of measured Dry, 30° or Panorama 3D, or the next in that
 * order. Returns true when the slot changed. */
enum timbre_step { STEP_DRY, STEP_30, STEP_3D, STEP_NEXT };
bool timbre_step_mode(struct timbre_editor *, unsigned slot, enum timbre_step);
void timbre_effective(const struct timbre_editor *, unsigned, struct timbre_profile *);
/* Modify rendered frames before submission. Never pass DMA-owned data.
 * Inhibited intervals clear phase history and leave samples unchanged. */
void timbre_post(struct timbre_editor *, struct timbre_frame *, unsigned, bool, const struct timbre_peaks *);
/* Trim and meter only the audible prefix of a block that ends in silence. */
static inline void timbre_post_interval(struct timbre_editor *editor, struct timbre_frame *out,
                                        unsigned frames, bool playing, const struct timbre_peaks *meter)
{
    if (meter->dop_quiet) playing=false;
    if (!playing && meter->mute_prefix && meter->mute_prefix<frames)
        timbre_post(editor,out,meter->mute_prefix,true,meter);
    timbre_post(editor,out,frames,playing,meter);
}
void timbre_expire(struct timbre_service *s);
bool timbre_report(struct timbre_service *s, struct timbre_runtime *r, uint32_t now,
                   const uint8_t *q, size_t n, uint8_t out[64]);
/* For commands by sound, see phone.h. Each replaces one part of a slot and
 * does nothing when it already matches.
 * Filters, preamp and EQ switch come from the first 68 profile bytes. An EQ
 * that is on must have a preamp that covers its largest boost. */
bool timbre_replace_eq(struct timbre_service *, struct timbre_runtime *, unsigned slot,
                       const uint8_t eq[68]);
bool timbre_switch_eq(struct timbre_service *, struct timbre_runtime *, unsigned slot, bool on);
/* Profile flag 2 and crossfeed, or TIMBRE_KEEP_STEREO alone, then the scene. */
enum { TIMBRE_KEEP_STEREO = 128 };
bool timbre_replace_scene(struct timbre_service *, struct timbre_runtime *, unsigned slot,
                          const uint8_t scene[3 + SCENE_BYTES]);
/* Default profiles and preferences while playing. Volume and mute stay. */
bool timbre_reset(struct timbre_service *, struct timbre_runtime *);
#endif
