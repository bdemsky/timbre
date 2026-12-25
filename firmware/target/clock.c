// SPDX-License-Identifier: GPL-3.0-only
#include "usb_bus.h"
#include "trace.h"
#include "digital.h"
/* Exclusive disconnected owner. One attempt, no inferred PLL changes. */
SPV_SETUP
bool spv_clock_start(struct spv_usb *d)
{
    return spv_configure(d, RESET, (struct spv_field){USB_GATE_BIT, 0}) &&
           spv_configure(d, RESET, (struct spv_field){USB_GATE_BIT, USB_GATE_BIT}) &&
           spv_configure(d, GATE, (struct spv_field){USB_GATE_BIT, USB_GATE_BIT}) &&
           wr(d, USB_SELECT, WORD, 5) && known(d, RESET_COMPLETE) && usb_mark(d, USB_GATED) &&
           known(d, CORE_ACCESS) && spv_update(d, PHY, 8, 8) && spv_update(d, PHY, 2, 2) &&
           spv_update(d, PHY, 4, 4) && spv_update(d, PHY, 1, 0) &&
           spv_update(d, PHY_AUX, PHY_AUX_ENABLE, PHY_AUX_ENABLE);
}

/* Configuration registers are assumed stable under exclusive ownership.
 * Never use this routine for USB event groups, FIFO or W1C registers. */
SPV_SETUP
bool spv_configure(struct spv_usb *owner, uint32_t address, struct spv_field field)
{
    if (!owner || !valid_field(field))
        return false;
    switch (address) {
    case GATE:
    case RESET:
        if (field.mask != USB_GATE_BIT && field.mask != DMA_GATE && field.mask != ASP_GATE &&
            field.mask != ASP1_GATE && field.mask != TIMER_GATE && field.mask != I2C_GATE)
            return false;
        break;
    case PAD0:
    case PAD1:
    case PAD2:
    case PAD6:
    case PAD7:
    case AUDIO_PLL:
    case AUDIO_TRIM:
    case ASP_CLOCK:
    case ASP1_FORMAT:
    case ASP_FORMAT:
    case ASP_AUX:
    case ASP_CONTROL:
    case I2C_DIVIDER:
    case I2C_CLOCK:
    case DMA_CONTROL:
        break;
    case IRQ_ENABLE:
        if (field.mask != USB_IRQ_BIT)
            return false;
        break;
    case IRQ_ENABLE_LOW:
        if (field.mask != (1u << DMA_SOURCE) && field.mask != (1u << TIMER_SOURCE))
            return false;
        break;
    case TIMER_ENABLE:
        if (field.mask != 1)
            return false;
        break;
    default:
        return false;
    }
    uint32_t first, second, actual;
    if (!rd(owner, address, WORD, &first) || !rd(owner, address, WORD, &second) || first != second)
        return false;
    return wr(owner, address, WORD, (first & ~field.mask) | field.value) &&
           rd(owner, address, WORD, &actual) && actual == ((first & ~field.mask) | field.value);
}

SPV_SETUP
bool spv_domain(struct spv_usb *owner, uint32_t bit)
{
    if (bit != DMA_GATE && bit != ASP_GATE && bit != I2C_GATE)
        return false;
    const struct spv_field enable = {bit, bit};
    return known(owner, OUTPUT_POLICY_OK) && known(owner, WATCHDOG_MARGIN) &&
           spv_configure(owner, GATE, enable) && spv_configure(owner, RESET, enable);
}
