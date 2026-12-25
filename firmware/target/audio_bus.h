// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_AUDIO_BUS_H
#define TIMBRE_AUDIO_BUS_H
#include "usb_port.h"

/* Injected transactions only. The candidate status bits cannot supply
 * ACK, byte data, wire STOP, DMA retirement or cache coherence. */
enum wire_phase { WIRE_READY, WIRE_ADDRESS, WIRE_DATA, WIRE_FINAL_NACK, WIRE_VALID, WIRE_STOP };
struct spv_i2c {
    const struct spv_bus *bus;
    bool (*proof)(void *, enum wire_phase);
    bool failed;
    struct timbre_hardware *trace;
};

enum count_unit { COUNT_UNKNOWN, COUNT_BYTES, COUNT_WORDS, COUNT_FRAMES };
enum dma_state { DMA_FREE, DMA_ACTIVE, DMA_QUARANTINED };
/* Arithmetic consistency only. Does not enable clocks or serial output. */
bool spv_serial_rate(uint32_t source_hz, unsigned divisor, unsigned measured_lrclk);
#endif
