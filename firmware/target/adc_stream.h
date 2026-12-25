// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_ADC_STREAM_H
#define TIMBRE_ADC_STREAM_H
#include "adc_codec.h"
#include "usb_port.h"

enum rx_stream_state { MIC_IDLE, MIC_READY, MIC_FILLING, MIC_FULL, MIC_CLOSED, MIC_QUARANTINED };
struct adc_stream {
    struct spv_usb *usb;
    struct adc_codec *codec;
    volatile uint32_t *slots;
    uint32_t address, epoch, started;
    unsigned half, frames, intervals;
    bool flowing, primed; /* the receiver has completed one read */
    uint32_t corrections, max_poll_us;
    int32_t last_delta;
    uint8_t fault;
    enum rx_stream_state state;
};
/* Serialized foreground only. Requires exclusive idle DMA4 and 96 bytes
 * of private SRAM disjoint from the table and all other DMA leases.
 * Signed samples occupy the low 16 or 24 bits of each word. */
bool adc_stream_open(struct adc_stream *, struct spv_usb *, struct adc_codec *,
                     volatile uint32_t slots[2*MIC_FRAMES], uint32_t address);
bool adc_stream_request(struct adc_stream *, uint32_t now_us);
bool adc_stream_poll(struct adc_stream *, uint32_t now_us);
/* Poll an in-flight read after publication has been revoked. No EP1 write. */
bool adc_stream_discard(struct adc_stream *, uint32_t now_us);
bool adc_stream_close(struct adc_stream *);
#endif
