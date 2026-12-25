// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_USB_BUS_H
#define TIMBRE_USB_BUS_H
#include "usb_port.h"
#include "registers.h"
/* Initialization and quiescent reconfiguration only. Leave transaction
 * primitives and every steady playback handler resident. */
#ifdef __riscv
#define SPV_SETUP __attribute__((noinline, section(".text.session_setup")))
#else
#define SPV_SETUP
#endif
bool spv_disconnected(const struct spv_bus *);
bool spv_clock_start(struct spv_usb *);
bool spv_reconnect_class(struct spv_usb *);
static inline bool known(const struct spv_usb *d, enum spv_fact fact)
{
    return d->bus.known(d->bus.ctx, fact);
}
static inline bool rd(struct spv_usb *d, uint32_t addr, enum spv_width width, uint32_t *v)
{
    return d->bus.read(d->bus.ctx, addr, width, v);
}
#ifdef __riscv
/* Only after verifying the native polling backend. Never use for
 * tracked EP0 reads, unaligned words or a dynamic register sweep. */
static inline __attribute__((always_inline)) void stream_fence(void)
{
    __asm__ volatile("fence iorw, iorw" ::: "memory");
}
/* Only for successive reads in a fixed native survey. The preceding
 * read's closing fence is also this read's opening fence. No intervening
 * callback, memory store or unrelated MMIO access is allowed. */
static inline __attribute__((always_inline)) uint32_t stream_next_word(uint32_t address)
{
    uint32_t word=*(volatile const uint32_t *)(uintptr_t)address;
    stream_fence();
    return word;
}
static inline __attribute__((always_inline)) uint32_t stream_word(uint32_t address)
{
    stream_fence();
    return stream_next_word(address);
}
#endif
/* Exact-width reads with no platform bookkeeping. Only the physical
 * polling backend can bypass the two indirect calls. Preserve both I/O
 * barriers and every destructive event read. EP0 CSR reads still pass
 * through the tracked owner. */
static inline __attribute__((always_inline)) bool stream_read(struct spv_usb *d, uint32_t addr, enum spv_width width, uint32_t *v)
{
#ifdef __riscv
    if (d->bus.native_reads &&
        ((width==WORD && (addr==DMA_REMAINING || addr==DMA_PENDING || addr==USB_INDEX_GROUP ||
                          addr==PHY || addr==PHY_AUX || addr==PAD0+12 || addr==PAD0+16 ||
                          addr==PAD0+20 || addr==PAD0+56)) ||
         (width==HALF && (addr==USB_TX_EVENT || addr==USB_RX_EVENT ||
                          addr==USB_RX_COUNT || addr==USB_RX_CSR || addr==USB_RX_LIMIT)) ||
         (width==BYTE && addr==USB_BUS_EVENT))) {
        if (width==WORD) {
            *v=stream_word(addr);
            return true;
        }
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        if (width==HALF) *v=*(volatile const uint16_t *)(uintptr_t)addr;
        else *v=*(volatile const uint8_t *)(uintptr_t)addr;
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        return true;
    }
#endif
    return rd(d,addr,width,v);
}
/* Destructive lanes. Snapshot each exactly once, bus before endpoints,
 * and publish the three locals only after the final full I/O fence. */
static inline __attribute__((always_inline)) bool stream_events(struct spv_usb *d,
    uint32_t *bus, uint32_t *tx, uint32_t *rx)
{
    uint32_t b, t, r;
#ifdef __riscv
    if (d->bus.native_reads) {
        /* One base register avoids hoisting three fixed addresses to
         * the stack in the polling loop. Early clobbers keep the base
         * live until RX. All three offsets come from registers.h. */
        __asm__ volatile(
            "fence iorw, iorw\n\t"
            "lbu %[bus],%c[bus_off](%[base])\n\t"
            "fence iorw, iorw\n\t"
            "lhu %[tx],%c[tx_off](%[base])\n\t"
            "fence iorw, iorw\n\t"
            "lhu %[rx],%c[rx_off](%[base])\n\t"
            "fence iorw, iorw"
            : [bus] "=&r"(b), [tx] "=&r"(t), [rx] "=r"(r)
            : [base] "r"(CORE), [bus_off] "i"(USB_BUS_EVENT-CORE),
              [tx_off] "i"(USB_TX_EVENT-CORE), [rx_off] "i"(USB_RX_EVENT-CORE)
            : "memory");
    } else
#endif
    if (!rd(d, USB_BUS_EVENT, BYTE, &b) || !rd(d, USB_TX_EVENT, HALF, &t) ||
        !rd(d, USB_RX_EVENT, HALF, &r))
        return false;
    *bus=b;
    *tx=t;
    *rx=r;
    return true;
}
static inline bool wr(struct spv_usb *d, uint32_t addr, enum spv_width width, uint32_t v)
{
    return d->bus.write(d->bus.ctx, addr, width, v);
}
/* Two fixed aligned word stores in the polling path. Preserve the same
 * index shadow as platform.store after the trailing I/O fence. EP0 TX
 * commands (including setup tickets) always use the platform callback. */
static inline __attribute__((always_inline)) bool stream_store(struct spv_usb *d,
                                                              uint32_t addr, uint32_t value)
{
#ifdef __riscv
    uint8_t *index = d->bus.native_index;
    if (index && (addr == USB_INDEX_GROUP || (addr == USB_RX_LIMIT && *index == PLAY_OUT))) {
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        *(volatile uint32_t *)(uintptr_t)addr = value;
        __asm__ volatile("fence iorw, iorw" ::: "memory");
        if (addr == USB_INDEX_GROUP)
            *index = (uint8_t)(value >> 16);
        return true;
    }
#endif
    return wr(d, addr, WORD, value);
}
/* False only when register access failed, which is terminal for USB. A
 * readable but inconsistent EP1 sets mic_quarantined and returns true.
 * Callers that need a retired FIFO must check that flag as well. */
bool spv_mic_flush(struct spv_usb *);
/* Keep a permission reply truthful if its own flush quarantined EP1. */
void spv_mic_reply(struct spv_usb *, uint8_t reply[64]);
bool spv_mic_complete(struct spv_usb *);
static inline unsigned spv_tx_events(const struct spv_usb *d)
{
    /* Keep interrupts routed until the next USB personality. Permission
     * changes can leave stale TX edges after the last FIFO flush. */
    if (app_adaptive(&d->app)) return 0x41u;
    if (d->playback && d->app.usb.descriptors.config[4]==4) return 0x4b;
    return d->playback ? 0x49u : 0x41u;
}
/* POWER is a speed consistency check, not a PHY lock measurement. */
static inline bool spv_full_speed(struct spv_usb *d)
{
    uint32_t power;
    return rd(d,CORE+1,BYTE,&power) && (power&0x70u)==0x40u;
}
bool spv_update(struct spv_usb *, uint32_t addr, uint32_t mask, uint32_t bits);
bool spv_command(struct spv_usb *, unsigned base, unsigned command);
bool spv_select(struct spv_usb *, unsigned ep);
bool spv_response(void *, uint32_t, uint8_t, const uint8_t *, unsigned, uint32_t);
bool spv_sync(struct spv_usb *, bool reconfigure);
bool spv_reset(struct spv_usb *);
bool spv_negotiate(struct spv_usb *);
bool spv_fail(struct spv_usb *);
#endif
