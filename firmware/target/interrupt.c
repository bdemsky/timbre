// SPDX-License-Identifier: GPL-3.0-only
#include "digital.h"
#include "usb_bus.h"

/* External, already decoded Andes source. No generic claim operation.
 * Machine interrupts stay masked during every ownership transition. */
SPV_SETUP
bool spv_irq_route(struct spv_usb *owner, unsigned source, bool enable)
{
    if (!owner || (source != USB_SOURCE && source != DMA_SOURCE && source != TIMER_SOURCE))
        return false;
    uint32_t bank = source >= 32 ? IRQ_ENABLE : IRQ_ENABLE_LOW;
    uint32_t bit = 1u << (source % 32);
    if (enable && (owner->bus.polling || !known(owner, IRQ_CONTEXT) ||
                   !wr(owner, IRQ_PRIORITY_BASE + 4 * source, WORD, 2)))
        return false;
    return spv_configure(owner, bank, (struct spv_field){bit, enable ? bit : 0}) &&
           owner->bus.fence(owner->bus.ctx);
}

bool spv_irq_complete(struct spv_usb *owner, unsigned source)
{
    if (!owner || owner->bus.polling ||
        (source != USB_SOURCE && source != DMA_SOURCE && source != TIMER_SOURCE))
        return false;
    return wr(owner, IRQ_COMPLETE, WORD, source) && owner->bus.fence(owner->bus.ctx);
}

SPV_SETUP
bool spv_timer_start(struct spv_usb *owner, unsigned interval)
{
    if (!owner || !interval || interval > UINT32_MAX / 512u || !known(owner, WATCHDOG_MARGIN))
        return false;
    uint32_t pending;
    return rd(owner, TIMER_PENDING, WORD, &pending) && !(pending & 1) &&
           wr(owner, TIMER_SELECT, WORD, 1) && wr(owner, TIMER_LOAD, WORD, interval * 512u) &&
           spv_configure(owner, TIMER_ENABLE, (struct spv_field){1, 1}) &&
           wr(owner, TIMER_CONTROL, WORD, 3);
}
