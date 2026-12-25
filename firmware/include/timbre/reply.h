// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_REPLY_H
#define TIMBRE_REPLY_H
#include "timbre/settings.h"
/* The answer to one PHONE_READ, sent as tones in place of the microphone.
 * The tones only exist in the USB stream. */
enum { REPLY_BYTES=512, REPLY_LIVE=SETTINGS_BYTES, REPLY_PART=32, REPLY_FRAME=4+2+REPLY_PART+2,
       REPLY_PASSES=3, REPLY_BAUD=2000 };
struct reply {
    uint32_t epoch, phase, clock, sum;
    uint8_t nonce, part, passes, frame[REPLY_FRAME], record[REPLY_BYTES];
    uint16_t bit;
    uint8_t request; /* nonce of a PHONE_READ not answered yet */
    bool active, wanted;
};
/* The record must already be complete apart from its checksum and seal. */
void reply_start(struct reply *, uint8_t nonce, uint32_t epoch);
/* Replaces 24-bit samples while an answer is active. A new microphone epoch
 * cancels it, so nothing is left over for the next recording. */
bool reply_fill(struct reply *, uint32_t epoch, unsigned rate, int32_t *mono24, unsigned frames);
#endif
