// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_MEASURED_H
#define TIMBRE_MEASURED_H
#include <stdint.h>
#include <stdbool.h>

enum measured_mode {
    M_OFF,
    M_DRY,
    M_15,
    M_30,
    M_75,
    M_STUDIO,
    M_ROOM,
    M_PANORAMA,
    M_DEEP,
    M_FRONT,
    M_XL,
    M_3D,
    M_NATURAL,
    M_WIDE,
    M_EXPANSIVE,
    M_LAB1,
    M_LAB24 = M_LAB1 + 23,
    M_CLASSIC,
    M_SPLIT,
    M_VIRTUAL
};
enum { KEMAR_VERSION = 1 };
struct measured_choice {
    uint8_t version, mode, strength, trim, direct, early, late;
};
enum { MEASURED_TAPS = 96, RESAMPLE_TAPS = 23, UP_PHASE = 12 };
struct measured_delay {
    /* The final N-1 entries mirror the first N-1 for contiguous FIR reads. */
    float fir[2][2 * MEASURED_TAPS - 1], wall[2][928], tail[1740], native[2][79];
    float down[2][2 * RESAMPLE_TAPS - 1];
    /* Store only base-rate samples. Odd interpolator inputs are zero. */
    float up[2][2 * UP_PHASE - 1];
    uint16_t wall_lag[2][16];
};
struct personal_eq {
    float a, b, c, mix, s1, s2;
};
struct measured {
    /* Keep incoming levels out of the outgoing room and direct paths. */
    struct measured_choice choice, applied;
    uint8_t mode, next;
    bool changing;
    uint8_t latency, balance;
    unsigned rate, hz;
    /* Largest computed length is 557 * (384000 / 48000) = 4456.
     * The hall cursors wrap at 293 or earlier. Keep long-running
     * frame counts wide and spend the saved bytes on rate constants. */
    uint16_t length[4];
    float release_k, power_k, bass_k, width_step, split_k[2], feed_k[2];
    unsigned attacks;
    float level, level_target, level_delta, step, pan[2], pivot[2], headroom;
    struct personal_eq personal[6];
    uint8_t width, feed, depth, room;
    /* measured_clear zeros the transient fields from frames to delay.
     * The cursors and valid lengths invalidate the delay storage. */
    unsigned frames, wp, age, raw_pos;
    uint16_t pos, valid, level_left;
    uint16_t tp[4], hall_pos[8];
    float power[2], hp[2], lp[2], damp[4], bass, gain, blend;
    float dynamics[5], raw[2][29], allpass[3], amount, hall[8];
    struct measured_delay delay;
};
static inline bool measured_transitioning(const struct measured *m)
{
    return m->changing || m->blend < 1 || m->level_left;
}
bool personal_valid(const uint8_t tuning[24]);
bool personal_prepare(struct measured *, const uint8_t tuning[24]);
bool measured_valid(struct measured_choice);
void measured_open(struct measured *, unsigned rate, struct measured_choice, bool speakers,
                   unsigned balance);
void measured_clear(struct measured *);
bool measured_changeable(const struct measured *, struct measured_choice);
bool measured_change(struct measured *, struct measured_choice, bool speakers);
void measured_frame(struct measured *, float *, float *);
/* The same output as one measured_frame per stereo frame. */
void measured_span(struct measured *, float frame[][2], unsigned n);
#endif
