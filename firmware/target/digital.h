// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_DIGITAL_H
#define SPV_DIGITAL_H
#include "platform.h"

/* Only the engineering caller may supply register fields. They are never
 * parsed from USB, settings or a profile. Zero mask means unavailable. */
struct spv_field {
    uint32_t mask, value;
};
static inline bool valid_field(struct spv_field field)
{
    return field.mask && !(field.value & ~field.mask);
}
struct spv_serial_plan {
    unsigned pcm_bits;
    uint32_t source_hz;
    bool pads_owned, clock_receiver_isolated;
};
struct spv_wire_plan {
    uint32_t reference_hz;
    bool pads_owned, pullups_safe, converters_powered;
};
struct spv_dma_plan {
    struct spv_field control;
    enum count_unit unit;
    bool exclusive_quiescent, coherent_local_ram;
};
enum spv_digital_state { DIGITAL_COLD, DIGITAL_READY, DIGITAL_FAILED };
struct spv_digital {
    struct spv_usb *owner;
    enum spv_digital_state serial, wire;
    enum dma_state dma;
};

/* One disconnected serial transmitter, 48 kHz, two 32-bit slots. Caller
 * owns clocks and pads. Programs pads 0–2, never the converters. */
bool spv_serial_start_rate(struct spv_digital *, const struct spv_serial_plan *, unsigned rate);
/* Programs pads 6–7 and controller. Leaves rails and converter reset untouched. */
bool spv_wire_start(struct spv_digital *, const struct spv_wire_plan *);
struct spv_pair_id {
    uint8_t bytes[2][5];
};
/* Preserving word update of a stable configuration register only. */
bool spv_configure(struct spv_usb *, uint32_t address, struct spv_field);
bool spv_domain(struct spv_usb *, uint32_t bit);
#endif
