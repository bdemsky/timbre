// SPDX-License-Identifier: GPL-3.0-only
/* Optional digital output on the shared 3.5 mm jack, off by default. */
#include "first.h"
#include "usb_bus.h"

/* Bit 0 available, 1 transmitting, 2 fault. */
SPV_SETUP
static unsigned state(void *ctx)
{
    struct spv_target *t = ctx;
    uint32_t pad;
    bool fault = t->exit_failed || t->usb.app.health.reason || (t->pair && t->pair->fault);
    bool on = t->ring->coax.enabled && t->ring->digital.dma == DMA_ACTIVE &&
              rd(&t->usb, PAD22, WORD, &pad) && pad == 6;
    return (fault ? 4u : 1u) | (on ? 2u : 0u);
}

SPV_SETUP
void spv_coax_bind(struct spv_target *t)
{
    t->ring->coax.route = (struct timbre_coax){t, state};
    t->usb.app.usb.service.coax = &t->ring->coax.route;
}

/* Called with both readers off and port 1 already running unconnected.
 * The caller starts both channels with a single write. */
SPV_SETUP
bool spv_coax_arm(struct spv_target *t, uint32_t ring)
{
    struct spv_usb *u = &t->usb;
    uint32_t v;
    if (!t->pair || !t->pair->coax)
        return true;
    if (!rd(u, PAD22, WORD, &v) || v || !rd(u, DMA_PENDING, WORD, &v) ||
        ((v & COAX_BIT) && !wr(u, DMA_PENDING, WORD, COAX_BIT)) ||
        !wr(u, COAX_CHANNEL, WORD, ring) || !wr(u, COAX_CHANNEL + 4, WORD, 3) ||
        !wr(u, COAX_CHANNEL + 8, WORD, COAX_FIFO) || !wr(u, COAX_CHANNEL + 12, WORD, 3) ||
        !wr(u, COAX_CHANNEL + 20, WORD, COAX_CONTROL) ||
        !wr(u, COAX_CHANNEL + 16, WORD, RING_BYTES - 1))
        return false;
    /* From here on a failure has something to undo. */
    t->ring->coax.enabled = true;
    return wr(u, PAD22, WORD, 6) && u->bus.fence(u->bus.ctx);
}

/* Disconnect the pin first. The reader only ever reads the ring, so a late
 * stop cannot damage anything. */
SPV_SETUP
void spv_coax_stop(struct spv_ring *r)
{
    struct spv_usb *u = r->digital.owner;
    if (!r->coax.enabled)
        return;
    r->coax.enabled = false;
    (void)wr(u, PAD22, WORD, 0);
    (void)wr(u, DMA_ENABLE, WORD, COAX_STOP);
    (void)u->bus.fence(u->bus.ctx);
}
