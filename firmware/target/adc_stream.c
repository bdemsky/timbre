// SPDX-License-Identifier: GPL-3.0-only
#include "adc_stream.h"
#include "registers.h"
#include "usb_bus.h"

enum { ADC_DMA=0x20020400, ADC_FIFO=0x20170128, DONE4=16, START4=0x100010, STOP4=0x100000,
       /* Trial policy, not measured limits. Six samples take 125 us at
        * 48 kHz, so an empty receiver cannot meet a one-interval bound.
        * The first read also spans codec and filter startup. */
       FIRST_READ_US=10000, READ_US=1000 };

/* Low-aligned, as observed at 24 bits on the DAC: reading bits 31:8 gave
 * exactly 0..65535, the top of a signed sample with no sign extension.
 * The 16-bit placement is inferred from an all-constant recording. */
static int32_t sample24(uint32_t word,unsigned bits)
{
    if (bits==16) word<<=8;
    return (int32_t)((word&0xffffffu)^0x800000u)-8388608;
}

#ifdef __riscv
#define NATIVE(b) ((b)->native_index!=NULL)
#else
#define NATIVE(b) false
#define stream_fence() ((void)0)
#endif

/* These run several times per packet, up to 8000 packets a second. The
 * platform keeps no record of this DMA channel or the capture clock, so
 * the polling owner can skip both callbacks. Same access, same fences. */
static bool put(const struct spv_bus *b,uint32_t reg,uint32_t value)
{
    if (NATIVE(b)) {
        stream_fence();
        *(volatile uint32_t *)(uintptr_t)reg=value;
        stream_fence();
        return true;
    }
    return b->write(b->ctx,reg,WORD,value);
}
static bool get(const struct spv_bus *b,uint32_t reg,uint32_t *v)
{
    if (NATIVE(b)) {
        stream_fence();
        *v=*(volatile const uint32_t *)(uintptr_t)reg;
        stream_fence();
        return true;
    }
    return b->read(b->ctx,reg,WORD,v);
}
static bool pending(const struct spv_bus *b,uint32_t *v)
{
    return get(b,DMA_PENDING,v);
}
static bool settle(const struct spv_bus *b)
{
    if (NATIVE(b)) {
        stream_fence();
        return true;
    }
    return b->fence(b->ctx);
}
static bool current(const struct adc_stream *s)
{
    const struct usb_device *u=&s->usb->app.usb;
    return s->codec->state==CODEC_RUNNING && s->codec->epoch==s->epoch &&
           u->mic.epoch==s->epoch && !s->usb->app.health.reason &&
           s->usb->state==USB_ONLINE && !s->usb->io_fault && usb_capture_due(u);
}
static void wipe(volatile uint32_t *p,unsigned n)
{
    while (n--) *p++=0;
}

bool adc_stream_open(struct adc_stream *s,struct spv_usb *d,struct adc_codec *c,
                     volatile uint32_t slots[2*MIC_FRAMES],uint32_t address)
{
    if (!s || !d || !c || s->state!=MIC_IDLE || c->state!=CODEC_RUNNING ||
        !slots || ((uintptr_t)slots&3) || (address&3) ||
        address<0x100000 || address>0x140000-96 || !d->app.usb.caps.high_speed ||
        (c->bits!=16 && c->bits!=24)) return false;
#ifdef __riscv
    if ((uintptr_t)slots!=address) return false;
#endif
    struct mic_format f={c->rate,(uint8_t)(c->bits/8-1),(uint8_t)c->attenuation};
    if (!spv_mic_arm(d,c->epoch,f)) {
        /* The host may have replaced the request during codec startup. */
        (void)adc_codec_stop(c);
        return false;
    }
    *s=(struct adc_stream){.usb=d,.codec=c,.epoch=c->epoch,.address=address,
                           .slots=slots,.state=MIC_READY};
    return true;
}

bool adc_stream_close(struct adc_stream *s)
{
    if (s->state!=MIC_READY && s->state!=MIC_FILLING && s->state!=MIC_FULL)
        return s->state==MIC_CLOSED;
    bool active=s->state==MIC_FILLING;
    s->state=MIC_QUARANTINED;
    /* Never revoke a successor's permission. No fresh owner may rearm
     * until this stream has retired its codec and channel lease. */
    bool ok=s->usb->app.usb.mic.epoch!=s->epoch || spv_mic_revoke(s->usb);
    if (active) {
        const struct spv_bus *b=s->codec->bus;
        (void)put(b,DMA_ENABLE,STOP4);
        (void)b->fence(b->ctx);
    } else wipe(s->slots,2*MIC_FRAMES);
    if (!adc_codec_stop(s->codec) || active || !ok) return false;
    s->state=MIC_CLOSED;
    return true;
}

static bool abort_stream(struct adc_stream *s)
{
    (void)adc_stream_close(s);
    return false;
}

bool adc_stream_request(struct adc_stream *s,uint32_t now)
{
    if (s->state!=MIC_READY) return false;
    if (!current(s)) return abort_stream(s);
    const struct usb_device *u=&s->usb->app.usb;
    if (u->mic.busy) return false;
    const struct spv_bus *b=s->codec->bus;
    s->frames=usb_capture_due(u)+usb_capture_owed(u);
    uint32_t v;
    if (s->frames<5 || s->frames>MIC_FRAMES || !pending(b,&v) || (v&DONE4) ||
        !put(b,ADC_DMA,ADC_FIFO) || !put(b,ADC_DMA+4,3) ||
        !put(b,ADC_DMA+8,s->address+s->half*MIC_FRAMES*4) || !put(b,ADC_DMA+12,3) ||
        !put(b,ADC_DMA+20,0xca67ed5) || !put(b,ADC_DMA+16,s->frames*4-1) ||
        !settle(b) || !pending(b,&v) || (v&DONE4))
        return abort_stream(s);
    s->state=MIC_FILLING;
    s->started=now;
    if (!put(b,DMA_ENABLE,START4) || !settle(b)) return abort_stream(s);
    return true;
}

static bool complete(struct adc_stream *s,uint32_t now)
{
    const struct spv_bus *b=s->codec->bus;
    uint32_t v;
    uint32_t age=now-s->started;
    if (age>s->max_poll_us) s->max_poll_us=age;
    if (!pending(b,&v)) return abort_stream(s);
    /* A long pass can also be the late one, not the finished read. */
    if (age>=(s->flowing ? READ_US : FIRST_READ_US) && !(s->flowing && (v&DONE4))) {
        s->fault=6;
        return abort_stream(s);
    }
    if (!(v&DONE4)) return true;
    if (!put(b,DMA_PENDING,DONE4) || !settle(b) ||
        !pending(b,&v) || (v&DONE4)) return abort_stream(s);
    s->flowing=true;
    s->state=MIC_READY;
    return true;
}

bool adc_stream_discard(struct adc_stream *s,uint32_t now)
{
    if (s->state!=MIC_FILLING || s->usb->app.usb.mic.epoch==s->epoch) return false;
    return complete(s,now);
}

/* One observation per eight completed HS packets. No timer IRQ
 * ownership here. Never adjust from a pending or discarded DMA. */
static bool correct_clock(struct adc_stream *s)
{
    const struct spv_bus *b=s->codec->bus;
    enum { RATE=0x20170100 };
    uint32_t fill,lo,hi,left,active;
    unsigned rate=s->codec->rate;
    int32_t base=(int32_t)adc_nominal(rate);
    if (!base || !get(b,RATE+28,&fill) || !get(b,RATE+8,&lo) || !get(b,RATE+12,&hi) ||
        fill==UINT32_MAX || lo==UINT32_MAX || hi==UINT32_MAX ||
        !get(b,ADC_DMA+24,&left)) return false;
    int error=2048-(int)(fill&4095)-(int)(((lo&4095)+(hi&4095))/2);
    left&=0xffffu;
    if (left!=0xffffu) {
        if (!get(b,DMA_ENABLE,&active) || active==UINT32_MAX) return false;
        if (active&DONE4) {
            /* Count is bytes minus one. Reject another lease's length. */
            if (left>=4*s->frames) return false;
            error+=(int)(left>>2);
        }
    }
    if (!error) return true;
    /* Reduce 2^20/rate before multiplying. Error in [-6142,2053]
     * fits the signed product even at 44.1 kHz. Truncate toward zero. */
    int delta=rate==44100 ? error*262144/11025 : error*8192/375;
    if (!put(b,RATE,(uint32_t)(base+delta)) || !settle(b)) return false;
    ++s->corrections;
    s->last_delta=delta;
    return true;
}

bool adc_stream_poll(struct adc_stream *s,uint32_t now)
{
    if (s->state!=MIC_FILLING && s->state!=MIC_FULL) return false;
    if (!current(s)) return abort_stream(s);
    if (s->state==MIC_FILLING) {
        bool first=!s->flowing;
        if (!complete(s,now)) return false;
        if (s->state==MIC_FILLING) return true;
        /* The first packet also replaces the zeros sent so far. Retire
         * the read, empty EP1 and submit in separate passes. Together
         * they delayed playback service by more than one interval. */
        if (first) {
            s->state=MIC_FULL;
            return true;
        }
    } else if (!s->primed) {
        s->primed=true;
        if (!spv_mic_prime(s->usb)) {
            s->fault=8;
            return abort_stream(s);
        }
        return true;
    } else s->state=MIC_READY;
    if (++s->intervals==8) {
        s->intervals=0;
        if (!correct_clock(s)) {
            s->fault=7;
            return abort_stream(s);
        }
    }
    volatile uint32_t *src=s->slots+MIC_FRAMES*s->half;
    int32_t sample[MIC_FRAMES];
    for (unsigned i=0;i<s->frames;++i)
        sample[i]=sample24(src[i],s->codec->bits);
    wipe(src,MIC_FRAMES);
    s->half^=1;
    /* The existing EP1 owner enforces packet accounting and retirement.
     * With at most 36 bytes per interval we can avoid a second DMA lease. */
    bool ok=spv_mic_submit(s->usb,s->epoch,sample,s->frames);
    if (!ok) s->fault=8;
    for (unsigned i=0;i<MIC_FRAMES;i++) ((volatile int32_t *)sample)[i]=0;
    return ok || abort_stream(s);
}
