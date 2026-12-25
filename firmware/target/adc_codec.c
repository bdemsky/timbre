// SPDX-License-Identifier: GPL-3.0-only
#include "adc_codec.h"
#include "usb_port.h"
#include "registers.h"

/* Keep each read-modify-write distinct. */
enum { CODEC=0x20120000, SHARED_CLK=0x20002070 };
static bool field(const struct spv_bus *b, uint32_t reg, uint32_t mask, uint32_t value)
{
    uint32_t old;
    return b->read(b->ctx,reg,WORD,&old) &&
           b->write(b->ctx,reg,WORD,(old&~mask)|value);
}

static bool bias_domain(const struct spv_bus *b)
{
    return field(b,RESET,0,1u<<27) && field(b,GATE,0,1u<<27) &&
           field(b,DOMAIN_CONTROL,0,1u<<12);
}

/* A running playback clock is read-only to recording. Include the DMA
 * domain, which the shared table loader deliberately does not release. */
bool adc_clock_matches(const struct spv_bus *b)
{
    const unsigned mask=(1u<<27)|(1u<<22)|1u;
    uint32_t v;
    return b->read(b->ctx,GATE,WORD,&v) && v!=UINT32_MAX && (v&mask)==mask &&
           b->read(b->ctx,RESET,WORD,&v) && v!=UINT32_MAX && (v&mask)==mask &&
           b->read(b->ctx,DOMAIN_CONTROL,WORD,&v) && v!=UINT32_MAX && (v&4096) &&
           b->read(b->ctx,OSC_CONTROL,WORD,&v) && v!=UINT32_MAX && (v&1) &&
           b->read(b->ctx,SHARED_CLK,WORD,&v) && v==0x13;
}

static bool clocks(const struct spv_bus *b,bool shared)
{
    if (shared)
        return adc_clock_matches(b) && field(b,CODEC,0xe00,0x400) && field(b,CODEC,16,0);
    uint32_t osc;
    return bias_domain(b) && field(b,RESET,0,1u<<22) &&
           field(b,CODEC,0xe00,0x400) && field(b,CODEC,16,0) &&
           field(b,GATE,0,1u<<22) && b->read(b->ctx,OSC_CONTROL,WORD,&osc) &&
           ((osc&1) || (bias_domain(b) && field(b,OSC_CONTROL,0,1))) &&
           b->write(b->ctx,SHARED_CLK,WORD,0x13) && b->fence(b->ctx);
}

static bool channel(const struct spv_bus *b, unsigned i)
{
    uint32_t r=CODEC+4*i;
    if (!field(b,r,1u<<30,0) || !field(b,r,3u<<28,1u<<28) ||
        !field(b,r,1u<<21,0)) return false;
    if (!i && (!field(b,r,7u<<17,6u<<17) || !field(b,r,0,1u<<16) ||
               !field(b,r,0,1) || !field(b,CODEC+16,0,1u<<24))) return false;
    return field(b,r,0xf000,0x4000) && field(b,r,2,0);
}

static bool width(const struct spv_bus *b, unsigned bits)
{
    return field(b,CODEC+16,3u<<20,0) && field(b,CODEC+16,0x3f00,0x800) &&
           field(b,CODEC+16,64,bits==16 ? 64u : 0u);
}

/* Four updates per pass. LAST reports the end of the list. */
static bool path(const struct spv_bus *b, unsigned group, bool *last)
{
    static const struct { uint8_t offset; uint32_t clear, set; } ops[]={
        {0x14,0,4},{0x14,2,0},{0x14,1,0},
        {0x18,1,0},{0x18,4,0},{0x18,2,0},
        {0x80,0,1},{0x80,0x70,0x60},{0x80,12,12},{0x80,256,0},
        {0x80,0x7000,0},{0x80,0xc00,0},
        {0x84,128,0},{0x84,0,3},{0x84,4,0},{0x84,0x30,0},
        {0x88,0,1},{0x88,0,2},{0x88,0xf0,0x50},{0x88,256,0},
        {0x88,0,512},{0x88,0xf000,0},{0x8c,0,1},
        {0x94,3u<<24,0},{0x94,3u<<26,0},{0x94,0,256},
        {0x94,0xc00,0x800},{0x94,0x4000,0},{0x94,0,65536},
        {0x94,0,1},{0x90,0,1}
    };
    const unsigned count=sizeof ops/sizeof *ops;
    *last=4*group+4>=count;
    for (unsigned i=4*group;i<4*group+4 && i<count;i++)
        if (!field(b,CODEC+ops[i].offset,ops[i].clear,ops[i].set)) return false;
    return true;
}

static bool gain(const struct spv_bus *b, unsigned attenuation)
{
    uint32_t adc,pga;
    unsigned steps=16-attenuation+5; /* 1.5 dB steps, zero stored offset */
    return b->read(b->ctx,CODEC+0x80,WORD,&adc) &&
           b->read(b->ctx,CODEC+0x88,WORD,&pga) &&
           b->write(b->ctx,CODEC+0x80,WORD,(adc&~0xf0u)|((2+steps/4)<<4)) &&
           b->write(b->ctx,CODEC+0x88,WORD,(pga&~0xf0u)|((3+steps%4)<<4));
}

bool adc_codec_stop(struct adc_codec *c)
{
    if (c->state!=CODEC_PENDING && c->state!=CODEC_RUNNING)
        return c->state==CODEC_STOPPED;
    const struct spv_bus *b=c->bus;
    /* Continue independent disable requests after an earlier failure.
     * Shared bias remains owned by the board. No DMA retirement implied. */
    c->state=CODEC_UNCERTAIN;
    bool ok=field(b,CODEC+0x14,1,0);
    if (!field(b,CODEC+0x80,1,0)) ok=false;
    if (!field(b,CODEC+0x88,1,0)) ok=false;
    if (!field(b,CODEC+0x94,1,0)) ok=false;
    if (!b->fence(b->ctx)) ok=false;
    if (ok) c->state=CODEC_STOPPED;
    return ok;
}

static bool failed(struct adc_codec *c)
{
    if (adc_codec_stop(c)) c->state=CODEC_FAULT;
    return false;
}

bool adc_codec_begin(struct adc_codec *c, struct adc_load *l, uint32_t epoch,
                     bool permitted, bool exclusive, unsigned attenuation)
{
    if (!c || !l || c->state!=CODEC_IDLE || l->state!=RX_LOADED ||
        !epoch || epoch!=l->epoch || !permitted || exclusive==l->shared ||
        (l->shared && !adc_nominal(l->rate)) || attenuation>16)
        return false;
    const struct spv_bus *b=l->bus;
    l->state=RX_CONSUMED;
    *c=(struct adc_codec){.bus=b,.epoch=epoch,.attenuation=attenuation,.rate=l->rate,
                          .bits=l->bits,.state=CODEC_UNCERTAIN};
    /* No codec cleanup writes before the shared-clock sequence succeeds. */
    if (!clocks(b,l->shared)) return false;
    c->state=CODEC_PENDING;
    return true;
}

/* The same writes in the same order, a few per pass. All of them at once
 * took over 200 us on the DAC and lost playback packets. */
bool adc_codec_advance(struct adc_codec *c)
{
    if (c->state!=CODEC_PENDING || c->ready) return false;
    const struct spv_bus *b=c->bus;
    enum { WIDTH=4, PATH };
    bool ok, last=false;
    if (c->step<WIDTH) ok=channel(b,c->step);
    else if (c->step==WIDTH) ok=width(b,c->bits);
    else {
        ok=path(b,c->step-PATH,&last);
        if (ok && last) {
            ok=gain(b,c->attenuation) && b->fence(b->ctx);
            c->ready=ok;
        }
    }
    ++c->step;
    return ok || failed(c);
}

bool adc_codec_enable(struct adc_codec *c, uint32_t epoch, bool permitted)
{
    if (c->state!=CODEC_PENDING || !c->ready) return false;
    if (!permitted || epoch!=c->epoch) {
        (void)adc_codec_stop(c);
        return false;
    }
    const struct spv_bus *b=c->bus;
    if (!field(b,CODEC+0x14,0,1) || !b->fence(b->ctx)) return failed(c);
    c->state=CODEC_RUNNING;
    return true;
}
