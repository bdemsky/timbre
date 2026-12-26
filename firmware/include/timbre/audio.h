// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_AUDIO_H
#define TIMBRE_AUDIO_H
#include "space.h"
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

enum { TIMBRE_START_LOSS = 80 }; /* -40 dB digital, independent of analog gain */
enum { TIMBRE_BANDS = 10, TIMBRE_SLOTS = 3 };
/* An EQ preset adds its own filters after the user's bands. */
enum { TIMBRE_GENRES = 7, TIMBRE_GENRE_BANDS = 3, TIMBRE_FILTERS = TIMBRE_BANDS + TIMBRE_GENRE_BANDS };
/* Points where the effect of an EQ on loudness is measured. */
enum { TIMBRE_LEVELS = TIMBRE_FILTERS + 42, TIMBRE_MOST_BOOST = 40 /* half dB */ };
enum { TIMBRE_QUEUE = 1024 };
enum timbre_shape { TIMBRE_PEAK, TIMBRE_LOW_SHELF, TIMBRE_HIGH_SHELF };
struct timbre_band { float hz, q, db; enum timbre_shape shape; };
struct timbre_profile {
    unsigned count;
    struct timbre_band bands[TIMBRE_BANDS];
    float preamp_db; /* Kept for older pages. The DAC works out its own. */
    float crossfeed;
    bool eq, spatial;
    uint8_t genre; /* Preset on top of the bands, 0 for none. Never stored in a bank. */
    struct timbre_scene scene;
};
struct timbre_slot { struct timbre_profile profile; uint32_t revision; };
struct timbre_bank { struct timbre_slot user[TIMBRE_SLOTS]; };
bool timbre_profile_valid(const struct timbre_profile *p);
bool timbre_commit(struct timbre_bank *bank, unsigned slot, uint32_t revision,
                   const struct timbre_profile *complete);

/* Exact post-volume magnitudes for a single block, before editor trim. */
struct timbre_peaks {
    uint32_t left, right;
    bool valid, dop_quiet;
    /* timbre_interval only. Frames before a completed mute in this
     * interval, independent of whether the peak shortcut is valid. */
    uint16_t mute_prefix;
};
struct timbre_frame { int32_t left, right; };
struct timbre_filter { float a, b, c, mix, dry, low_mix, s1[2], s2[2], twice_g; };
struct timbre_audio {
    /* Small fields first, within reach of short instructions. */
    uint16_t previous_count;
    bool correction_valid;
    unsigned fade_left;
    float previous_preamp;
    float fade_ratio; /* gain of the fading EQ over that of the next */
    unsigned head, used, bytes, count, ramp, attenuation;
    uint32_t rate, underruns, overruns, clipped, malformed;
    float preamp, crossfeed, gain, target, gain_slope;
    /* Cubic anchored at the nearer endpoint, in sample units. */
    struct { float base, linear, quadratic, cubic, reverse; unsigned length; } envelope;
    bool muted, eq_bypassed, fault;
    uint8_t leading_peaks; /* Active prefix, after zero-gain removal. */
    uint8_t boost; /* Half dB of volume loss that the EQ takes back. */
    /* The next equalizer, designed one filter at a time into outgoing. */
    struct { uint8_t step, bands, count, leading_peaks, boost; bool ready, bypassed; float preamp; } plan;
    struct timbre_space space;
    struct timbre_frame queue[TIMBRE_QUEUE];
    struct timbre_filter filters[TIMBRE_FILTERS];
    struct timbre_filter outgoing[TIMBRE_FILTERS]; /* Fading out, or the plan. */
    /* The effective EQ behind the plan, and behind the filters once valid. */
    struct {
        struct timbre_band bands[TIMBRE_BANDS];
        unsigned count;
        bool enabled;
        uint8_t genre;
    } correction;
    /* Used while designing: warped band centers, and the power response there,
     * at fixed frequencies, close to half the rate and at zero. */
    struct { float center[TIMBRE_FILTERS], power[TIMBRE_LEVELS]; } level;
};
bool timbre_audio_open(struct timbre_audio *a, uint32_t rate, unsigned bits,
                       const struct timbre_profile *profile);
/* Design one more filter of the next EQ while the current one plays.
 * True once timbre_eq_fade has nothing left to compute. Designing all of
 * them at once would take longer than a USB packet can wait. */
bool timbre_eq_prepare(struct timbre_audio *,const struct timbre_profile *);
static inline bool timbre_eq_preparing(const struct timbre_audio *a)
{
    return a->plan.step && !a->plan.ready;
}
/* Replace common EQ ahead of a latency-compatible renderer. */
bool timbre_eq_fade(struct timbre_audio *,const struct timbre_profile *);
bool timbre_volume(struct timbre_audio *a, unsigned attenuation_half_db, bool mute);
bool timbre_enqueue(struct timbre_audio *a, const uint8_t *pcm, size_t length);
/* One sample of the same volume envelope on scalar and block paths. */
void timbre_gain_step(struct timbre_audio *);
struct timbre_frame timbre_render(struct timbre_audio *a);
/* Caller has selected serial PEQ or spatial processing, checked capacity, and excluded
 * mute and scene transitions. Scratch is bounded to one microframe. */
enum { TIMBRE_EQ_SPAN = 48 };
bool timbre_eq_span(struct timbre_audio *, struct timbre_frame *, unsigned, struct timbre_peaks *);
void timbre_flush(struct timbre_audio *a);
#endif
