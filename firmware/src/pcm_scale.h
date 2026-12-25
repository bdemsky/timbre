// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_PCM_SCALE_H
#define TIMBRE_PCM_SCALE_H
#include <stdint.h>

/* gain is Q0.32 strictly below unity. Magnitudes include |INT32_MIN|.
 * The largest rounded product fits INT32_MAX. Round ties away from zero
 * for both polarities, without depending on signed right shifts. */
static inline int32_t pcm_magnitude(uint32_t magnitude, uint32_t gain)
{
    uint64_t product = (uint64_t)magnitude * gain;
    int32_t absolute = (int32_t)((product >> 32) + ((uint32_t)product >> 31));
    return absolute;
}

static inline int32_t pcm_scaled(uint32_t magnitude, int32_t sample, uint32_t gain)
{
    int32_t absolute = pcm_magnitude(magnitude,gain);
    return sample < 0 ? -absolute : absolute;
}
/* Q0.32 from binary32 below unity is at most 0xffffff00.
 * Compare the fractional word against one half, excluding the exact
 * tie for negative products. Signed high word is the floor, so adding
 * this one-bit adjustment implements rounding away from zero at ties. */
static inline int32_t pcm_signed_scale(int32_t sample, uint32_t gain)
{
    int64_t product=(int64_t)sample*gain;
    int32_t integral=(int32_t)((uint64_t)product>>32);
    uint32_t threshold=UINT32_C(0x7fffffff)+((uint32_t)sample>>31);
    return integral+((uint32_t)product>threshold);
}
#endif
