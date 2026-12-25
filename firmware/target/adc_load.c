// SPDX-License-Identifier: GPL-3.0-only
#include "adc_load.h"
#include "usb_port.h"
#include "registers.h"
#include <string.h>

/* Poll only, no IRQ or codec activation. */
enum { RX_RATE=0x20170100, RX_CTL=0x20170110, RX_INPUT=0x20170120,
       CH6=0x20020600, DONE6=64, STOP6=0x400000, START6=STOP6|DONE6,
       SETTLE_MS=20, TIMEOUT_MS=100 };

static bool get(const struct spv_bus *b, uint32_t reg, uint32_t *out)
{
    return b->read(b->ctx,reg,WORD,out);
}
static bool put(const struct spv_bus *b, uint32_t reg, uint32_t v)
{
    return b->write(b->ctx,reg,WORD,v);
}
static bool domain(const struct spv_bus *b, uint32_t bit)
{
    uint32_t v;
    return get(b,RESET,&v) && put(b,RESET,v|bit) &&
           get(b,GATE,&v) && put(b,GATE,v|bit);
}
static bool pending_clear(const struct spv_bus *b)
{
    uint32_t v;
    return get(b,DMA_PENDING,&v) && !(v&DONE6);
}

/* Shared mode may release only the receive domain. Fail on a changing
 * observation rather than writing stale gate bits over playback. */
static bool receive_bit(const struct spv_bus *b,uint32_t reg)
{
    uint32_t a,c;
    const uint32_t bit=1u<<24, required=(1u<<27)|(1u<<22)|1u;
    return get(b,reg,&a) && get(b,reg,&c) && a==c && a!=UINT32_MAX &&
           (a&required)==required && ((a&bit) || put(b,reg,a|bit));
}

bool adc_load_begin(struct adc_load *l, const struct spv_bus *b, uint8_t *mem, size_t size,
                    uint32_t addr, uint32_t epoch, uint32_t now, unsigned rate, unsigned bits)
{
    if (!l || l->state!=RX_EMPTY || !b || !b->read || !b->write || !b->fence ||
        !mem || size<ADC_STAGE_BYTES || ((uintptr_t)mem&15) || (addr&15) ||
        addr<0x100000 || addr>0x140000-ADC_STAGE_BYTES || !epoch ||
        !adc_nominal(rate) || (bits!=16 && bits!=24))
        return false;
#ifdef __riscv
    if ((uintptr_t)mem!=addr) return false;
#endif
    *l=(struct adc_load){.bus=b,.workspace=mem,.address=addr,.epoch=epoch,
                         .since=now,.rate=rate,.bits=bits,.state=RX_SETTLE};
    return true;
}

static bool prepare(const struct adc_load *l)
{
    const struct spv_bus *b=l->bus;
    uint32_t v;
    return (l->shared ? receive_bit(b,RESET) && receive_bit(b,GATE) : domain(b,1u<<24)) &&
        put(b,RX_RATE,adc_nominal(l->rate)) &&
        put(b,RX_RATE+4,0) && put(b,RX_RATE+8,0x180) && put(b,RX_RATE+12,0x380) &&
        put(b,RX_CTL,0) && put(b,RX_CTL,0x10d) &&
        get(b,RX_CTL,&v) && put(b,RX_CTL,v|0x40000) &&
        get(b,RX_CTL,&v) && put(b,RX_CTL,v|(l->bits==16 ? 0x4000000 : 0xe000000)) &&
        (l->shared || domain(b,1)) && pending_clear(b) &&
        put(b,CH6,l->address) && put(b,CH6+4,3) &&
        put(b,CH6+8,RX_INPUT) && put(b,CH6+12,3) &&
        put(b,CH6+20,0xcdd7cde) && put(b,CH6+16,ADC_STAGE_BYTES-1) &&
        b->fence(b->ctx) && pending_clear(b);
}

static enum adc_load_state quarantine(struct adc_load *l)
{
    const struct spv_bus *b=l->bus;
    l->state=RX_QUARANTINE;
    (void)put(b,DMA_ENABLE,STOP6);
    (void)b->fence(b->ctx);
    return l->state;
}

enum adc_load_state adc_load_step(struct adc_load *l, uint32_t epoch,
                                  bool permitted, uint32_t now,
                                  const volatile uint8_t *slot, size_t length)
{
    const struct spv_bus *b=l->bus;
    uint32_t v;
    if (l->state!=RX_SETTLE && l->state!=RX_STAGED && l->state!=RX_LOADING)
        return l->state;
    if (!permitted || epoch!=l->epoch) {
        if (l->state==RX_LOADING) {
            /* Cancellation may coincide with completion. Retire only the
             * outstanding channel, never start or enable another transfer. */
            if (!get(b,DMA_PENDING,&v) || !(v&DONE6)) return quarantine(l);
            if (!put(b,DMA_PENDING,DONE6) || !b->fence(b->ctx) || !pending_clear(b))
                return quarantine(l);
            memset(l->workspace,0,ADC_STAGE_BYTES);
        }
        if (l->state==RX_STAGED || l->check.offset) memset(l->workspace,0,ADC_STAGE_BYTES);
        return l->state=RX_CANCELLED;
    }
    if (l->state==RX_SETTLE) {
        if (now-l->since<SETTLE_MS) return l->state;
        enum adc_progress progress=adc_stage_slice(&l->check,slot,length,l->workspace);
        if (progress==ADC_MORE) return l->state;
        if (progress==ADC_INVALID) {
            memset(l->workspace,0,ADC_STAGE_BYTES);
            return l->state=RX_FAILED;
        }
        /* Recheck epoch and permission in a fresh pass before DMA. */
        return l->state=RX_STAGED;
    }
    if (l->state==RX_STAGED) {
        if (!prepare(l)) {
            memset(l->workspace,0,ADC_STAGE_BYTES);
            return l->state=RX_FAILED;
        }
        l->since=now;
        l->state=RX_LOADING;
        if (!put(b,DMA_ENABLE,START6) || !b->fence(b->ctx)) return quarantine(l);
        return l->state;
    }
    if (now-l->since>=TIMEOUT_MS || !get(b,DMA_PENDING,&v)) return quarantine(l);
    if (!(v&DONE6)) return l->state;
    if (!put(b,DMA_PENDING,DONE6) || !b->fence(b->ctx) || !pending_clear(b) ||
        !get(b,RX_CTL,&v) || !put(b,RX_CTL,v&~4u) || !b->fence(b->ctx))
        return quarantine(l);
    /* The owner must still validate current permission before codec setup. */
    return l->state=RX_LOADED;
}
