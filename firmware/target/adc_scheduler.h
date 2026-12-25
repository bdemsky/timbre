// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ADC_SCHEDULER_H
#define TIMBRE_ADC_SCHEDULER_H
#include "adc_stream.h"

/* Dedicated local memory, held until every DMA lease is retired. */
struct adc_storage {
    _Alignas(16) uint8_t table[ADC_STAGE_BYTES];
    uint32_t slots[2*MIC_FRAMES];
};
enum adc_phase { ADC_WAIT, ADC_LOAD, ADC_CONFIGURE, ADC_ENABLE, ADC_CAPTURE, ADC_HOLD };
/* Page 103 failure code after an inconsistent EP1 status. */
enum { ADC_EP1_LOST=10 };
enum adc_clock_owner { ADC_BLOCKED, ADC_EXCLUSIVE, ADC_PLAYBACK, ADC_JOIN_RESET,
                       ADC_JOIN_PLL, ADC_JOIN_DMA, ADC_DRAIN, ADC_PARKED,
                       ADC_RESTART, ADC_RETURN, ADC_SWITCH };
struct adc_scheduler {
    struct adc_storage *memory;
    const volatile uint8_t *slot;
    uint32_t address;
    struct adc_load load;
    struct adc_codec codec;
    struct adc_stream stream;
    uint32_t next, packets, late, stops;
    uint32_t poll_ms, sample_ms;
    uint32_t playback_generation, playback_rate;
    uint32_t peak_cycles;
    uint32_t silence_due, silence_epoch;
    bool silencing;
    unsigned silence_fraction;
    uint8_t failure;
    enum adc_clock_owner lease;
    bool watching, paused;
    enum adc_phase phase;
};
bool adc_storage_valid(const struct adc_scheduler *);
struct spv_target;
enum adc_clock_owner adc_clocks(const struct spv_target *);
void adc_service(struct adc_scheduler *, struct spv_usb *, const struct spv_bus *,
                 uint32_t ms, uint32_t us, enum adc_clock_owner);
void adc_cancel(struct adc_scheduler *, struct spv_usb *);
#endif
