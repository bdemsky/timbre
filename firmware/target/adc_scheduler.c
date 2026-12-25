// SPDX-License-Identifier: GPL-3.0-only
#include "adc_scheduler.h"
#include <string.h>
#include "platform.h"
#include "first.h"
#include "ring.h"

/* A parked DMA reader is still live. Require both a quiet revolution
 * and the normal converter teardown witnesses before admitting a new
 * microphone. Never request a serial reset or a family switch here. */
static bool parked(const struct spv_pair *p,const struct spv_ring *r)
{
    if (p->phase!=STOPPED || p->pending || p->active || p->released || p->high_pads ||
        p->stop.cause!=0xff || p->stop.overflow || !spv_silence_confirmed(r)) return false;
    if (p->shutdown==SHUT_COMPLETE) return p->rail_step==2 || (!p->hp && !p->supplies);
    return p->shutdown==SHUT_INCOMPLETE && p->rail_step==2 && p->stop.terminal==SERIAL_PARKED;
}

enum adc_clock_owner adc_clocks(const struct spv_target *t)
{
    const struct application *a=&t->usb.app;
    const struct spv_pair *p=t->pair;
    const struct spv_ring *r=t->ring;
    const struct adc_scheduler *s=t->binding.microphone;
    if (!r || t->download || t->exit_failed ||
        a->draining || a->health.reason || (p && p->fault)) return ADC_BLOCKED;
    bool recording=s && s->phase==ADC_CAPTURE && a->usb.mic.armed && a->runtime.mic;
    bool idle=!a->usb.live.alt && !a->epoch && !a->owned && a->runtime.state==IDLE;
    bool playing=a->epoch && usb_active(&a->usb,PLAY_OUT);
    bool draining=p && p->shutdown==SHUT_RUNNING && !p->released &&
                  p->stop.cause==0xff && !p->stop.overflow;
    /* A playback family change resets only the serial ports, DMA2 and the
     * converters. An authorized recording keeps its own domain and divider
     * from the parked reader until the pair restarts. */
    if (p && recording && playing && !p->released) {
        bool stale=r->digital.dma==DMA_ACTIVE && !r->disable_requested &&
                   r->timing.rate!=a->usb.live.rate && (draining || parked(p,r));
        if (t->switching || stale ||
            (t->reclocked && r->digital.dma==DMA_FREE && p->phase==STOPPED)) return ADC_SWITCH;
    }
    if (t->switching || t->exit_step) return ADC_BLOCKED;
    if (!a->usb.live.alt && !a->epoch && !a->owned && r->digital.dma==DMA_FREE &&
        (!p || p->phase==PAIR_OFF || (p->phase==STOPPED && t->reclocked))) return ADC_EXCLUSIVE;
    /* Playback has its own validated PCM plan. The RX divider follows
     * the microphone clock entity, never the playback family. */
    /* An idle reader runs at the last stream's rate. The host may have
     * selected another for the next one, which must not block recording. */
    uint32_t playback=idle ? r->timing.rate : a->usb.live.rate;
    if (!p || !playback || !adc_nominal(a->usb.live.record.rate) || r->disable_requested ||
        (p->phase!=PAIR_OFF && p->pcm.hz!=playback)) return ADC_BLOCKED;
    bool reader=r->digital.dma==DMA_ACTIVE && r->timing.rate==playback;
    if (reader && idle) {
        if (parked(p,r)) return ADC_PARKED;
        /* Only an existing stream may span a normal output stop.
         * The first pump sees the USB commit before the pair reacts. */
        bool stopping=p->shutdown==SHUT_NONE && p->phase>=ARMED && p->phase<=PLAYING &&
                      p->generation!=UINT32_MAX && p->generation+1==a->usb.generation;
        if (recording && (stopping || draining)) return ADC_DRAIN;
        return ADC_BLOCKED;
    }
    if (!playing || a->runtime.state!=STREAMING ||
        a->runtime.audio.rate!=playback)
        return ADC_BLOCKED;
    /* A host can reopen the output before the mute and rail delays end.
     * The pair must still park and validate silence before restart. */
    if (reader && recording && draining) return ADC_RETURN;
    if (reader && recording && parked(p,r)) return ADC_RESTART;
    if (p->shutdown!=SHUT_NONE || (p->phase!=PAIR_OFF && p->generation!=a->usb.generation))
        return ADC_BLOCKED;
    /* Muted playback can already own valid clocks. Recording must not
     * require the user to unmute or alter the converter state. */
    if (reader && ((p->phase==PLAYING && p->released) ||
                   (!p->released && (p->phase==ARMED || p->phase==UNMUTE ||
                                     p->phase==RELEASE_WAIT)))) return ADC_PLAYBACK;
    /* While converters start, only an already running, authorized ADC
     * may keep its lease. Do not start table DMA or analog setup here. */
    if (!recording || p->released || p->cancelling || p->phase>=ARMED) return ADC_BLOCKED;
    if (reader && p->restart && p->phase<INTERFACE_SETUP && p->phase!=PLL_SELECT)
        return p->phase<IDENTIFY ? ADC_RESTART : ADC_JOIN_PLL;
    /* In the music sequence PLL_SELECT follows ROUTE with DMA active. */
    if (reader && p->phase>=PLL_SELECT) return ADC_JOIN_DMA;
    if (r->digital.dma==DMA_FREE && p->phase<INTERFACE_SETUP)
        return p->phase<IDENTIFY ? ADC_JOIN_RESET : ADC_JOIN_PLL;
    return ADC_BLOCKED;
}

/* Recheck after processor PLL reselection and reader activation. No
 * divider writes, new grant or packet reset at a playback transition. */
static bool join_playback(struct adc_scheduler *s,const struct spv_bus *b,
                          enum adc_clock_owner owner,const struct usb_device *u)
{
    uint32_t generation=u->generation;
    bool alternate=(s->lease==ADC_PLAYBACK && owner==ADC_DRAIN) ||
                   (s->lease==ADC_PARKED && (owner==ADC_RESTART || owner==ADC_SWITCH)) ||
                   (s->lease==ADC_DRAIN && owner==ADC_SWITCH) ||
                   (s->lease==ADC_DRAIN && owner==ADC_RETURN);
    if (s->load.shared && (!generation || generation!=s->playback_generation+(unsigned)alternate))
        return false;
    if (owner==s->lease) return s->load.shared;
    bool next=alternate || (s->lease==ADC_DRAIN && owner==ADC_PARKED) ||
              (s->lease==ADC_RETURN && owner==ADC_RESTART) ||
              (s->lease==ADC_RESTART && owner==ADC_JOIN_PLL) ||
              (s->lease==ADC_SWITCH && owner==ADC_JOIN_RESET) ||
              (s->lease==ADC_EXCLUSIVE && (owner==ADC_JOIN_RESET || owner==ADC_SWITCH)) ||
              (s->lease==ADC_JOIN_RESET && owner==ADC_JOIN_PLL) ||
              (s->lease==ADC_JOIN_PLL && owner==ADC_JOIN_DMA) ||
              (s->lease==ADC_JOIN_DMA && owner==ADC_PLAYBACK);
    if (!next || !adc_clock_matches(b)) return false;
    s->lease=owner;
    s->playback_generation=generation;
    s->playback_rate=u->live.rate;
    s->load.shared=true;
    return true;
}

bool adc_storage_valid(const struct adc_scheduler *s)
{
    if (!s || !s->memory || !s->slot || ((uintptr_t)s->memory&15) ||
        ((uintptr_t)s->slot&15) || (s->address&15) ||
        s->address<0x102000 || s->address>0x13ef80-sizeof *s->memory) return false;
#ifdef __riscv
    if ((uintptr_t)s->memory!=s->address || (uintptr_t)s->slot<0x48002000 ||
        (uintptr_t)s->slot>0x48036000-ADC_STAGE_BYTES) return false;
#endif
    return true;
}

static void end(struct adc_scheduler *s,struct spv_usb *d,bool fault)
{
    if (s->phase==ADC_HOLD || s->phase==ADC_WAIT) return;
    /* The EP0 and suspend paths retire their own predecessor. If this
     * owner cancels setup first, retire the startup FIFO here. */
    if (s->phase!=ADC_CAPTURE && s->load.epoch==d->app.usb.mic.epoch &&
        d->state==USB_ONLINE && !d->app.usb.suspended &&
        !spv_mic_revoke(d)) fault=true;
    if (s->stream.state!=MIC_IDLE && !adc_stream_close(&s->stream)) fault=true;
    if ((s->codec.state==CODEC_PENDING || s->codec.state==CODEC_RUNNING) &&
        !adc_codec_stop(&s->codec)) fault=true;
    if (s->phase==ADC_LOAD) {
        enum adc_load_state state=adc_load_step(&s->load,0,false,0,NULL,0);
        if (state==RX_QUARANTINE || state==RX_FAILED) fault=true;
    }
    if (d->mic_quarantined) fault=true;
    if (fault) {
        s->failure=d->mic_quarantined ? ADC_EP1_LOST :
                   s->stream.fault ? s->stream.fault : (uint8_t)(s->phase+1);
        usb_capture_request(&d->app.usb,false);
        d->app.usb.mic.available=false;
    }
    s->stream.primed=false; /* silence may resume */
    s->paused=false;
    s->phase=fault ? ADC_HOLD : ADC_WAIT;
    ++s->stops;
}

void adc_cancel(struct adc_scheduler *s,struct spv_usb *d)
{
    if (!s) return;
    if (s->watching) {
        /* Suspend and reset cannot count toward removal debounce. */
        s->watching=false;
        struct headset *h=&d->app.usb.mic.sense;
        (void)headset_sample(h,0,false,0,false);
    }
    end(s,d,false);
    usb_capture_request(&d->app.usb,false);
}

/* Observe only the already configured ADC2 source.
 * No spinning for conversion or new bias writes. The platform decides
 * about reattachment.
 * Poll and freshness limits are our policy, not a measured cadence. */
static bool observe(struct adc_scheduler *s,struct spv_usb *d,const struct spv_bus *b,
                    uint32_t ms)
{
    enum { STATUS=0x2101004c, RESULT=0x21010050, POLL_MS=10, MAX_AGE_MS=50 };
    struct mic_source *m=&d->app.usb.mic;
    bool first=!s->watching, changed;
    bool stale=!first && m->sense.valid && ms-s->sample_ms>=MAX_AGE_MS;
    if ((!m->available && !usb_headset_waiting(&d->app.usb)) || (!first && !stale && ms-s->poll_ms<POLL_MS)) return true;
    s->watching=true;
    s->poll_ms=ms;
    /* A long service gap breaks continuity even if a completion is now
     * pending. Discard that observation and require another conversion. */
    uint32_t status, raw=0;
    bool valid=b->read(b->ctx,STATUS,WORD,&status) && status!=UINT32_MAX;
    if (valid && !(status&1)) {
        if (!first && !stale) return true;
        valid=false;
    }
    if (valid)
        valid=b->write(b->ctx,STATUS,WORD,1) && b->read(b->ctx,RESULT,WORD,&raw) &&
              raw!=UINT32_MAX && !stale;
    if (valid) s->sample_ms=ms;
    return spv_mic_sense(d,ms,valid,valid ? raw : 0,&changed);
}

static void step(struct adc_scheduler *s,struct spv_usb *d,const struct spv_bus *b,
                 uint32_t ms,uint32_t us,enum adc_clock_owner owner)
{
    if (!s || s->phase==ADC_HOLD) return;
    struct usb_device *u=&d->app.usb;
    if (d->mic_quarantined && s->phase==ADC_WAIT) {
        /* EP1 was lost while idle. Report it instead of waiting forever. */
        s->failure=ADC_EP1_LOST;
        s->phase=ADC_HOLD;
        return;
    }
    if (d->state!=USB_ONLINE || d->io_fault || d->app.health.reason ||
        u->suspended || !u->live.configuration) {
        adc_cancel(s,d);
        return;
    }
    if (!observe(s,d,b,ms)) {
        end(s,d,true);
        return;
    }
    if (s->phase==ADC_WAIT) usb_capture_restore(u);
    uint32_t epoch=u->mic.epoch;
    /* A tone command ends the epoch outside USB control. Its packets go too. */
    if (s->phase==ADC_CAPTURE && s->stream.epoch!=epoch && !spv_mic_prime(d)) {
        end(s,d,true);
        return;
    }
    bool exclusive=owner==ADC_EXCLUSIVE;
    bool shared=owner==ADC_PLAYBACK && u->live.alt;
    if (owner==ADC_PARKED) shared=true;
    /* With no output stream, a rate selection is only a request, yet it
     * advances the USB generation. This owner was just derived again from
     * the idle reader, so follow both. Playback changes match them below. */
    if (s->load.shared && !u->live.alt && s->lease==owner &&
        (owner==ADC_PARKED || owner==ADC_DRAIN)) {
        s->playback_rate=u->live.rate;
        s->playback_generation=u->generation;
    }
    if (s->phase!=ADC_WAIT && s->load.shared && s->playback_rate!=u->live.rate)
        shared=false;
    else if (s->phase==ADC_CAPTURE && !exclusive && owner!=ADC_BLOCKED &&
             epoch==s->load.epoch && usb_capture_eligible(u))
        shared=join_playback(s,b,owner,u);
    else if (s->phase!=ADC_WAIT && s->load.shared && s->playback_generation!=u->generation)
        shared=false;
    /* Zeros until the first ADC packet of this epoch. The host's reads
     * set the pace, so a late poll causes no burst. This clock and fractional accumulator are
     * independent of ADC DMA and actual capture stats. */
    if (!usb_active(u,MIC_IN) || u->mic.ticket || s->stream.primed) s->silencing=false;
    else if (!s->silencing || s->silence_epoch!=epoch) {
        s->silencing=true;
        s->silence_epoch=epoch;
        s->silence_fraction=0;
        s->silence_due=us;
    } else if (us-s->silence_due<0x80000000u) {
        if (!spv_mic_silence(d,epoch,&s->silence_fraction)) {
            s->stream.fault=8;
            if (s->phase==ADC_WAIT) s->phase=ADC_LOAD;
            end(s,d,true);
            return;
        }
        /* The host reads once per microframe at an unknown phase. Look
         * again soon, since only an empty FIFO takes another packet.
         * Waiting a whole interval after an occupied one left up to
         * half of the reads empty, and macOS restarted the input. */
        s->silence_due=us+25;
    }
    if ((!shared && (!exclusive || u->live.alt)) || !usb_capture_eligible(u) ||
        (s->phase!=ADC_WAIT && (epoch!=s->load.epoch || s->load.shared!=shared ||
                                s->load.rate!=u->live.record.rate))) {
        bool playback=u->live.alt!=0 || (s->phase!=ADC_WAIT && s->load.shared);
        if (playback && s->stream.state==MIC_FILLING && epoch==s->stream.epoch) {
            /* Playback SET_INTERFACE does not retire the recording epoch.
             * Withdraw EP1 before checking the final DMA completion. */
            if (!spv_mic_revoke(d)) {
                end(s,d,true);
                return;
            }
            epoch=u->mic.epoch;
        }
        if (s->stream.state==MIC_FILLING && epoch!=s->stream.epoch && (exclusive || playback)) {
            if (!adc_stream_discard(&s->stream,us)) {
                end(s,d,true);
                return;
            }
            /* Recording alone, or on clocks already checked next to
             * playback, may wait for the read. It fails after its time
             * limit. Other ownership at playback start must quarantine. */
            if (s->stream.state==MIC_FILLING && ((exclusive && !playback) || s->load.shared)) return;
        }
        end(s,d,false);
        return;
    }
    switch (s->phase) {
    case ADC_WAIT:
        s->packets=s->late=s->peak_cycles=0;
        s->stream=(struct adc_stream){0};
        if (!adc_storage_valid(s) || (shared && !adc_clock_matches(b))) {
            s->failure=1;
            s->phase=ADC_HOLD;
            u->mic.available=false;
            usb_capture_request(u,false);
            return;
        }
        s->load=(struct adc_load){0};
        s->codec=(struct adc_codec){0};
        s->phase=ADC_LOAD;
        s->next=us+20000;
        if (!adc_load_begin(&s->load,b,s->memory->table,ADC_STAGE_BYTES,s->address,
                            epoch,ms,u->live.record.rate,8u*(1u+u->live.record.alt)))
            end(s,d,true);
        else {
            s->load.shared=shared;
            s->lease=owner;
            s->playback_generation=u->generation;
            s->playback_rate=u->live.rate;
        }
        break;
    case ADC_LOAD: {
        /* A boot reading or a sample predating the host's request may
         * never be the sole basis for starting microphone DMA. */
        if (s->load.state==RX_SETTLE &&
            (us-s->next>=0x80000000u || s->sample_ms-s->load.since-1u>=0x80000000u))
            return;
        enum adc_load_state state=adc_load_step(&s->load,epoch,true,ms,s->slot,ADC_STAGE_BYTES);
        if (state==RX_LOADED) s->phase=ADC_CONFIGURE;
        else if (state!=RX_SETTLE && state!=RX_STAGED && state!=RX_LOADING) end(s,d,true);
        break;
    }
    case ADC_CONFIGURE:
        if (s->codec.state==CODEC_IDLE ?
            !adc_codec_begin(&s->codec,&s->load,epoch,true,exclusive,u->live.record.attenuation) :
            !adc_codec_advance(&s->codec))
            end(s,d,true);
        else if (s->codec.ready) s->phase=ADC_ENABLE;
        break;
    case ADC_ENABLE:
        if ((shared && !adc_clock_matches(b)) || !adc_codec_enable(&s->codec,epoch,true) ||
            !adc_stream_open(&s->stream,d,&s->codec,s->memory->slots,
                             s->address+offsetof(struct adc_storage,slots))) {
            end(s,d,true);
            return;
        }
        s->phase=ADC_CAPTURE;
        s->next=us;
        break;
    case ADC_CAPTURE:
        if (s->stream.state==MIC_FILLING || s->stream.state==MIC_FULL) {
            if (!adc_stream_poll(&s->stream,us)) {
                end(s,d,true);
                return;
            }
            if (s->stream.state!=MIC_READY) return;
            /* The first read outlasted its slot. Count the host's
             * retirement limit from this packet, not from ADC startup. */
            if (!s->packets++) s->next=us;
        }
        /* The host sets the pace. Start the next read in the same pass
         * whenever the endpoint has room, up to two packets ahead. `next`
         * estimates when the host has taken everything sent so far. */
        {
            int32_t late=(int32_t)(us-s->next);
            /* A host may stop reading before it selects alternate zero, or
             * pause and resume. That is no fault. Keep the packets, then
             * start again, since the receiver has overflowed meanwhile. */
            if (late>=4000) {
                s->paused=true;
                s->next=us;
            }
            if (u->mic.busy) return;
            if (s->paused) {
                end(s,d,false);
                return;
            }
            if (late>=125) {
                /* The receiver buffers far more than this. Send what the
                 * host missed at once. macOS reads close behind the newest
                 * sample and otherwise records stale memory. */
                unsigned missed=(unsigned)late/125u;
                ++s->late;
                usb_capture_missed(u,missed);
                s->next+=125u*missed;
            }
            if (!adc_stream_request(&s->stream,us)) end(s,d,true);
            else if ((int32_t)(s->next-us)>125) s->next=us+250;
            else s->next+=125;
        }
        break;
    case ADC_HOLD: break;
    }
}

void adc_service(struct adc_scheduler *s,struct spv_usb *d,const struct spv_bus *b,
                 uint32_t ms,uint32_t us,enum adc_clock_owner owner)
{
    bool active=s && s->phase==ADC_CAPTURE;
    uint32_t start=active ? load_stamp() : 0;
    step(s,d,b,ms,us,owner);
    if (active) {
        uint32_t elapsed=load_stamp()-start;
        if (elapsed>s->peak_cycles) s->peak_cycles=elapsed;
    }
}
