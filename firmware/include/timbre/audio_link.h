// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_AUDIO_LINK_H
#define TIMBRE_AUDIO_LINK_H
#include <stdbool.h>
#include <stdint.h>
/* Commands from a phone web page as two tones in the playback stream.
 * Integer only, no allocation. */
enum { LINK_MAX=32, LINK_RING=128 };
struct link {
    uint32_t phase[2], step[2], tick, tick_step;
    int32_t z1, z2;
    float tone[2][2], quarter[4][4];
    int8_t ring[LINK_RING];
    uint32_t count;               /* quarter symbols seen */
    int32_t best;
    uint32_t start;               /* quarter index of the first data bit */
    uint8_t state, length, wait;
    uint16_t bits;
    int8_t soft[16*(LINK_MAX+2)];
    uint8_t data[LINK_MAX+2];
    /* Asleep, only a short probe for the leading tone runs. */
    float heard[3][2];
    uint16_t left; /* samples to the end of this quarter symbol */
    uint16_t nap, nap_length, window, seen, awake, awake_length;
    uint8_t hits, stride, offset, slow;
    uint32_t synced, rejected, wakes;
};
/* Any 44.1 or 48 kHz multiple up to 8. Above the base rate it uses every
 * second, fourth or eighth sample. The tones survive, music above 22 kHz
 * folds back as a little extra noise. */
/* Full scale is 32767. One turn is 2^32. */
int32_t link_sine(uint32_t phase);
/* CRC-16 of first and then n bytes. */
uint16_t link_crc(const uint8_t *, unsigned n, uint8_t first);
bool link_open(struct link *, unsigned rate);
/* Interleaved stereo, left justified in 32 bits. Returns the payload length
 * when a frame passes. At most one frame can end in a call below 1 ms. */
unsigned link_feed(struct link *, const int32_t *stereo, unsigned frames);
#endif
