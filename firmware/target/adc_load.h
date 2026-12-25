// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ADC_LOAD_H
#define TIMBRE_ADC_LOAD_H
#include "adc_stage.h"

struct spv_bus;
/* Only the two validated recording rates have a divider. */
static inline uint32_t adc_nominal(unsigned rate)
{
    return rate==48000 ? 0xfa000u : rate==44100 ? 0x1101beu : 0;
}
enum adc_load_state { RX_EMPTY, RX_SETTLE, RX_STAGED, RX_LOADING, RX_LOADED, RX_CONSUMED,
                      RX_CANCELLED, RX_FAILED, RX_QUARANTINE };
/* One foreground owner per request. The caller leases DMA6, the RX
 * engine and this aligned SRAM region exclusively until retirement.
 * Never reuse a quarantined region on a disable request alone. */
struct adc_load {
    const struct spv_bus *bus;
    uint8_t *workspace;
    uint32_t address, epoch, since, rate;
    unsigned bits;
    enum adc_load_state state;
    bool shared;
    struct adc_check check;
};
bool adc_load_begin(struct adc_load *, const struct spv_bus *, uint8_t *, size_t,
                    uint32_t address, uint32_t epoch, uint32_t now_ms,
                    unsigned rate, unsigned bits);
enum adc_load_state adc_load_step(struct adc_load *, uint32_t current_epoch,
                                  bool permitted, uint32_t now_ms,
                                  const volatile uint8_t *slot, size_t length);
#endif
