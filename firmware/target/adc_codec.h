// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ADC_CODEC_H
#define TIMBRE_ADC_CODEC_H
#include "adc_load.h"

enum adc_codec_state { CODEC_IDLE, CODEC_PENDING, CODEC_RUNNING, CODEC_STOPPED,
                       CODEC_FAULT, CODEC_UNCERTAIN };
struct adc_codec {
    const struct spv_bus *bus;
    uint32_t epoch;
    unsigned attenuation, rate, bits;
    enum adc_codec_state state;
    unsigned step;
    bool ready;
};
/* Single foreground owner, initialized bias, no previously active capture.
 * Shared operation requires an already compatible playback clock. Never publish USB
 * samples based on CODEC_RUNNING alone. Revoke publication before stop. */
bool adc_codec_begin(struct adc_codec *, struct adc_load *, uint32_t epoch,
                     bool permitted, bool exclusive, unsigned attenuation);
/* Call between USB services until READY, then enable. */
bool adc_codec_advance(struct adc_codec *);
bool adc_clock_matches(const struct spv_bus *);
bool adc_codec_enable(struct adc_codec *, uint32_t epoch, bool permitted);
bool adc_codec_stop(struct adc_codec *);
#endif
