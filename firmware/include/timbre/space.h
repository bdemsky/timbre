// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_SPACE_H
#define TIMBRE_SPACE_H
#include <stdbool.h>
#include "measured.h"
#include <stdint.h>

enum { SCENE_BYTES=34, SCENE_PRESETS=8, EAR_TAPS=256, WALL_TAPS=384, ROOM_TAPS=800 };
/* Byte fields have the same order as the independent configuration page.
 * Frequencies use 50 Hz steps except bass (10 Hz). Gains are percentages.
 * Compensation and target values are signed half dB. */
struct timbre_scene {
    uint8_t enabled, width_low, width_high, width_freq, feed_low, feed_high,
            feed_freq, bass, angle, depth, direct, early, late, decay_10ms,
            trim_quarter_db, quality[4];
    int8_t correction[3], target[3];
    uint8_t reserved[9];
};
_Static_assert(sizeof(struct timbre_scene)==SCENE_BYTES,"scene byte layout");
extern const struct timbre_scene timbre_presets[SCENE_PRESETS];

struct space_history {
    float ear[2][EAR_TAPS], wall[2][WALL_TAPS], room[4][ROOM_TAPS];
};
struct space_path {
    struct timbre_scene scene;
    bool width_only;
    unsigned quality, stride, phase, frames, ticks, delay, taps[3], length[4], pos[4];
    float w[2], feed[2], a_width, a_feed, a_bass, a_ear, ear_mix, ear_fraction;
    float width_lp, feed_lp, bass_lp, ear_lp[2], direct, early, late, feedback[4];
    float smooth_alpha, reciprocal, trim, tone[3], cutoff[2], tone_lp[2][2], smooth[2][4], wet[2], step[2];
    union { struct space_history h; struct measured binaural; };
};
struct timbre_space {
    struct space_path path[2];
    unsigned active, remaining, fade, switches;
    uint32_t rate;
    float peak;
    bool measured;
};
bool timbre_scene_valid(const struct timbre_scene *s);
bool space_open(struct timbre_space *m, const struct timbre_scene *s, uint32_t rate);
bool space_change(struct timbre_space *m, const struct timbre_scene *s);
void space_clear(struct timbre_space *m);
void space_frame(struct timbre_space *m, float *l, float *r);
/* Steady path only. The PCM conversion pass owns peak tracking. */
void space_span(struct timbre_space *, float samples[][2], unsigned n, float crossfeed);
unsigned space_ops(const struct space_path *p, bool worst);
#endif
