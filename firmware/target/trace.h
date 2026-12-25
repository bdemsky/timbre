// SPDX-License-Identifier: GPL-3.0-only
#ifndef SPV_TRACE_H
#define SPV_TRACE_H
#include "platform.h"
/* Low three bits request active-low LED pads 21,32,33. Upper bits
 * count extra pulses on terminal exit. */
enum spv_light {
    DESCRIPTORS_READY = 53, SOFT_CONNECTED = 54, RESET_LAYOUT = 55,
    ENTERED_C = 15,
    CLOCK_SWITCHED = 17,
    TIMER_READ = 18,
    TIMER_RATIO = 19,
    TIMER_READY = 20,
    LOW_PADS = 21,
    TRIM_DONE = 22,
    ID_DONE = 25,
    BOARD_READY = 26,
    CORE_SEEN = 27,
    DISCONNECTED = 28,
    USB_GATED = 29,
    PHY_READY = 30,
    FIFO_READY = 33,
    USB_ATTACHED = 41,
    RESET_SEEN = 35,
    SPEED_READY = 36,
    FIRST_SETUP = 37,
    ADDRESS_DONE = 38,
    HID_CONFIGURED = 42,
    AUDIO_CONFIGURED = 43,
    LOST_CONNECTION = 44,
    ID_READ = 45,
    CYCLE_CHECK = 49,
    CYCLE_RUNNING = 52
};
unsigned spv_control_code(const struct spv_usb *);
struct spv_indicator {
    uint32_t changed;
    unsigned selected, pulses;
};
void spv_status_led(struct spv_target *, struct spv_indicator *, uint32_t);
void spv_enum_tick(const struct spv_io *, uint32_t);
void spv_trace(const struct spv_io *, enum spv_light);
static inline bool usb_mark(struct spv_usb *d, enum spv_light stage)
{
    if (d->bus.trace_io)
        spv_trace(d->bus.trace_io, stage);
    return true;
}
#endif
