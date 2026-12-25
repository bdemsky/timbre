// SPDX-License-Identifier: GPL-3.0-only
#include "usb_bus.h"
#include "timbre/controls.h"

/* HS EP1 IN. The mode,
 * grouped writes and TX-empty checks follow the EP3 hypothesis.
 * Never consume the destructive TX interrupt map in this unit. */
enum { MIC_EP = MIC_IN & 15, MIC_MODE = TX_MODE | ISO_MODE, TX_FULL = 1, TX_OCCUPIED = 3 };

static bool select_mic(struct spv_usb *d, uint32_t *saved)
{
    return rd(d, USB_INDEX, BYTE, saved) && spv_select(d, MIC_EP);
}

/* EP1 status alone cannot justify disconnecting playback and HID, and a
 * detached device cannot confirm that recording stopped. Withdraw the
 * grant and abandon the endpoint. At most two packets, accepted while
 * permission was valid, can remain in the FIFO. */
static void quarantine(struct spv_usb *d)
{
    struct usb_device *u=&d->app.usb;
    d->mic_quarantined=true;
    if (u->mic.requested) usb_capture_request(u,false);
    else if (u->mic.armed || u->mic.busy) usb_capture_stop(u);
    u->mic.available=false;
}

void spv_mic_reply(struct spv_usb *d, uint8_t reply[64])
{
    const struct mic_source *m=&d->app.usb.mic;
    if (!d->mic_quarantined || reply[8]!=(OMEL_MIC|128) || reply[25]) return;
    reply[27]=reply[31]=reply[33]=reply[34]=0;
    for (unsigned i=0;i<4;i++) reply[42+i]=(uint8_t)(m->epoch>>(8*i));
    timbre_report_crc(reply+1,reply+60);
}

/* No reuse after an uncertain retirement. Inside IRQ dispatch, the
 * caller owns the failure path and completes the parent source. */
bool spv_mic_flush(struct spv_usb *d)
{
    uint32_t saved, status;
    if (!(spv_tx_events(d)&2) || d->mic_quarantined) return true;
    if (!select_mic(d,&saved)) return false;
    /* EP1 is independently owned. FLUSH_COMPLETE checks other endpoints,
     * where a pending HID reply or playback packet is legitimate here.
     * Require the selected FIFO empty and its flush command retired. */
    bool ok=spv_command(d,TX_GROUP,MIC_MODE | TX_FLUSH_CLEAR) &&
        rd(d,USB_TX_CSR,HALF,&status);
    /* Each command retires one of the two packets. */
    for (unsigned i=0;ok && i<2 && (status & TX_OCCUPIED);i++)
        ok=spv_command(d,TX_GROUP,MIC_MODE | TX_FLUSH_CLEAR) &&
           rd(d,USB_TX_CSR,HALF,&status);
    if (ok && (status & (MIC_MODE|TX_OCCUPIED|8u))!=MIC_MODE) quarantine(d);
    return spv_select(d,saved) && ok;
}

bool spv_mic_complete(struct spv_usb *d)
{
    struct usb_device *u=&d->app.usb;
    uint32_t csr;
    if (!u->mic.busy) return true;
    if (!spv_select(d,MIC_EP) || !rd(d,USB_TX_CSR,HALF,&csr)) return false;
    if ((csr & (MIC_MODE|8u))!=MIC_MODE) {
        quarantine(d);
        return true;
    }
    /* A delayed edge can coincide with the next submission. */
    if (csr & TX_FULL) return true;
    return usb_capture_done(u,u->mic.epoch,u->mic.ticket);
}

static bool enter(struct spv_usb *d)
{
    if (!d || d->busy || d->state!=USB_ONLINE || d->io_fault || !d->irq_live ||
        !d->playback || d->app.usb.suspended) return false;
    d->busy=true;
    if (!known(d,CORE_ACCESS) || !known(d,PHY_STABLE) || !known(d,OUTPUT_POLICY_OK)) {
        (void)spv_fail(d);
        d->busy=false;
        return false;
    }
    return true;
}

static bool leave(struct spv_usb *d, bool ok)
{
    if (!ok) (void)spv_fail(d);
    d->busy=false;
    return ok;
}

#ifdef __riscv
#define MIC_NATIVE 1
/* The polling owner's own backend, with EP1 selected. The platform tracks
 * EP0 and the index only, so nothing is lost without its callbacks. */
static bool native_mic(const struct spv_usb *d)
{
    return d->bus.native_index && *d->bus.native_index==MIC_EP;
}
#endif

static bool mic_status(struct spv_usb *d,uint32_t *csr)
{
#ifdef MIC_NATIVE
    if (native_mic(d)) {
        stream_fence();
        *csr=*(volatile const uint16_t *)(uintptr_t)USB_TX_CSR;
        stream_fence();
        return true;
    }
#endif
    return rd(d,USB_TX_CSR,HALF,csr);
}

/* Fill the FIFO and mark the packet ready. The same widths, order and
 * fences as spv_fifo and spv_command. Data is word aligned. */
static bool mic_packet(struct spv_usb *d,uint8_t *data,unsigned n)
{
#ifdef MIC_NATIVE
    if (native_mic(d) && n && n<=64 && !((uintptr_t)data&3)) {
        const uintptr_t fifo=USB_FIFO+4*MIC_EP;
        const uint8_t *p=__builtin_assume_aligned(data,4);
        for (;n>=4;n-=4,p+=4) {
            uint32_t w;
            __builtin_memcpy(&w,p,4);
            stream_fence();
            *(volatile uint32_t *)fifo=w;
            stream_fence();
        }
        if (n&2) {
            stream_fence();
            *(volatile uint16_t *)fifo=(uint16_t)(p[0] | p[1]<<8);
            stream_fence();
            p+=2;
        }
        if (n&1) {
            stream_fence();
            *(volatile uint8_t *)fifo=*p;
            stream_fence();
        }
        stream_fence();
        uint32_t limit=*(volatile const uint16_t *)(uintptr_t)(CORE+TX_GROUP);
        stream_fence();
        stream_fence();
        *(volatile uint32_t *)(uintptr_t)(CORE+TX_GROUP)=limit | ((uint32_t)(MIC_MODE | EP_READY)<<16);
        stream_fence();
        return true;
    }
#endif
    return spv_fifo(&d->bus,MIC_EP,true,data,n) && spv_command(d,TX_GROUP,MIC_MODE | EP_READY);
}

static bool send_mic(struct spv_usb *d,uint8_t *data,unsigned n)
{
    uint32_t csr;
    if (!mic_packet(d,data,n) || !mic_status(d,&csr)) return false;
    if ((csr & (MIC_MODE|8u))!=MIC_MODE) quarantine(d);
    /* The endpoint holds two packets. Room for another counts as done. */
    else if (d->app.usb.mic.busy && !(csr & TX_FULL))
        (void)usb_capture_done(&d->app.usb,d->app.usb.mic.epoch,d->app.usb.mic.ticket);
    return true;
}

/* Keep the host supplied until the first ADC packet,
 * including without permission or while playback clocks are unavailable.
 * macOS restarts an input that returns more than 16 empty packets while
 * locking. These zeros never come from the ADC and hold no ADC lease.
 * Only an observed free EP1 buffer allows another. Arm and prime flush the
 * last one before the first real sample, even if its IRQ is delayed. */
bool spv_mic_silence(struct spv_usb *d,uint32_t epoch,unsigned *fraction)
{
    if (!d || !fraction || *fraction>=8000 || d->mic_quarantined) return false;
    const struct usb_device *u=&d->app.usb;
    const struct mic_format *f=&u->live.record;
    if (!u->caps.high_speed || !usb_active(u,MIC_IN) || u->mic.epoch!=epoch ||
        u->mic.ticket || u->mic.busy || d->app.health.reason ||
        (f->alt!=1 && f->alt!=2) || (f->rate!=44100 && f->rate!=48000) ||
        !enter(d)) return false;
    uint32_t saved, csr;
    if (!select_mic(d,&saved)) return leave(d,false);
    bool ok=mic_status(d,&csr);
    if (ok && (csr & (MIC_MODE|8u))!=MIC_MODE) quarantine(d);
    else if (ok && !(csr & TX_FULL)) {
        _Alignas(4) uint8_t bytes[18]={0};
        unsigned total=*fraction+f->rate, n=total/8000;
        int32_t tone[6];
        if (reply_fill(&phone_reply,epoch,f->rate,tone,n))
            usb_capture_pack(tone,n,1u+f->alt,bytes);
        ok=send_mic(d,bytes,n*(1u+f->alt));
        if (ok) *fraction=total%8000;
    }
    return leave(d,spv_select(d,saved) && ok) && !d->mic_quarantined;
}

bool spv_mic_arm(struct spv_usb *d, uint32_t epoch, struct mic_format applied)
{
    if (!enter(d)) return false;
    struct usb_device *u=&d->app.usb;
    if (d->app.health.reason || !usb_capture_arm(u,epoch,applied)) {
        d->busy=false;
        return false;
    }
    return leave(d,spv_mic_flush(d)) && !d->mic_quarantined;
}

/* A zero packet can still be waiting ahead of the first samples. */
bool spv_mic_prime(struct spv_usb *d)
{
    if (!enter(d)) return false;
    return leave(d,spv_mic_flush(d)) && !d->mic_quarantined;
}

bool spv_mic_submit(struct spv_usb *d, uint32_t epoch, const int32_t *pcm24, unsigned frames)
{
    if (!enter(d)) return false;
    struct usb_device *u=&d->app.usb;
    if (d->app.health.reason && u->mic.armed) {
        usb_capture_stop(u);
        (void)leave(d,spv_mic_flush(d));
        return false;
    }
    if (epoch!=u->mic.epoch || !u->mic.armed) {
        d->busy=false;
        return false;
    }
    _Alignas(4) uint8_t bytes[3*MIC_FRAMES];
    uint32_t ticket, saved, csr;
    int32_t tone[MIC_FRAMES];
    if (frames<=MIC_FRAMES && reply_fill(&phone_reply,epoch,u->live.record.rate,tone,frames)) pcm24=tone;
    size_t n=usb_capture_packet(u,epoch,pcm24,frames,bytes,sizeof bytes,&ticket);
    if (!n) {
        (void)leave(d,spv_mic_flush(d));
        return false;
    }
    if (!select_mic(d,&saved)) return leave(d,false);
    bool ok=mic_status(d,&csr);
    if (ok && (csr & (MIC_MODE|TX_FULL|8u))!=MIC_MODE) quarantine(d);
    else if (ok) ok=send_mic(d,bytes,(unsigned)n);
    return leave(d,spv_select(d,saved) && ok) && !d->mic_quarantined;
}

bool spv_mic_revoke(struct spv_usb *d)
{
    if (!d || !(spv_tx_events(d)&2) || d->busy) return false;
    if (d->app.usb.suspended) {
        /* Suspend has already retired the FIFO. No suspended MMIO. */
        usb_capture_request(&d->app.usb,false);
        return true;
    }
    if (!enter(d)) return false;
    usb_capture_request(&d->app.usb,false);
    return leave(d,spv_mic_flush(d)) && !d->mic_quarantined;
}

bool spv_mic_sense(struct spv_usb *d, uint32_t ms, bool valid, uint32_t raw, bool *reattach)
{
    if (!reattach || !enter(d)) return false;
    struct usb_device *u=&d->app.usb;
    uint32_t epoch=u->mic.epoch;
    bool exhausted=u->mic.exhausted;
    *reattach=usb_headset_sample(u,ms,valid,raw);
    return leave(d,(epoch==u->mic.epoch && exhausted==u->mic.exhausted) ||
                 spv_mic_flush(d));
}
