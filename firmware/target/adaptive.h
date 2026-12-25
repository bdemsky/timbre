// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ADAPTIVE_H
#define TIMBRE_ADAPTIVE_H
#include "timbre/stream.h"

enum { ADAPTIVE_TAPS=64, ADAPTIVE_PHASES=64, ADAPTIVE_PACKET=100 };
/* Input has at most 24 significant bits, which a float holds exactly. */
struct adaptive_frame { float left, right; };
struct adaptive_pcm {
    struct adaptive_frame history[2*ADAPTIVE_TAPS];
    unsigned oldest, phase;
    int32_t ppm_q12;
    unsigned clipped;
};

/* Called once per nonempty full-speed OUT packet under the application
 * lock. Raw PCM has just been decoded into the last n queue positions.
 * One additional free position is reserved for rate adaptation. */
bool adaptive_packet(struct adaptive_pcm *, struct timbre_pipe *, unsigned n);
#endif
