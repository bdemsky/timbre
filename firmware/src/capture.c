// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/usb.h"

/* A single serialized owner transfers fresh, post-PGA signed 24-bit samples
 * into a caller-owned USB packet. No retained sample queue. The hardware
 * binding must retire its FIFO and ADC buffers before each arm. */
static bool permitted(const struct usb_device *u)
{
    const struct mic_source *m=&u->mic;
    return m->available && !m->exhausted && m->requested &&
        m->sense.valid && m->sense.detected && (!m->sense.checking || m->blip) &&
        !u->hid_only && u->runtime && u->runtime->board.mic_bound &&
        u->runtime->route!=COAX && (u->runtime->state==IDLE || u->runtime->state==STREAMING);
}

void usb_capture_stop(struct usb_device *u)
{
    struct mic_source *m=&u->mic;
    if (m->armed && u->runtime) timbre_mic_enable(u->runtime,false);
    m->armed=m->busy=false;
    m->fraction=m->ticket=0;
    m->skew=0;
    m->owed=0;
    if (m->epoch==UINT32_MAX) m->exhausted=true;
    else ++m->epoch;
}

void usb_capture_request(struct usb_device *u, bool enable)
{
    if (u->mic.requested==enable) return;
    usb_capture_stop(u);
    u->mic.requested=enable;
}

/* A change asked for by the controller page. Only revocation is
 * unconditional. Gain cannot grant permission or arm the source. Reject an
 * overlapping EP0 transaction, since STATUS could restore its old record.
 * A refusal over USB cannot be undone by sound, which any app can play. */
bool usb_capture_change(struct usb_device *u, bool gain, unsigned value, enum mic_refusal from)
{
    struct mic_source *m=&u->mic;
    if (value>(gain ? 16u : 1u)) return false;
    if ((gain || value) && (m->epoch==UINT32_MAX || m->exhausted ||
        !m->available || !m->sense.valid || !m->sense.detected ||
        m->sense.checking || !u->runtime || u->runtime->route==COAX)) return false;
    if (gain) {
        if (u->stage!=IDLE_EP) return false;
        if (u->live.record.attenuation!=value) {
            usb_capture_stop(u);
            u->live.record.attenuation=(uint8_t)value;
        }
        return true;
    }
    if (from==MIC_OFF_SOUND && m->declined==MIC_OFF_USB) return !value;
    m->declined=value ? 0 : (uint8_t)from;
    usb_capture_request(u,value!=0);
    return true;
}

/* Renew an automatic grant only from a fresh, unambiguous headset
 * reading. Every renewal starts another epoch, so no earlier packet or
 * ADC lease can continue. Never overrides an explicit refusal. */
void usb_capture_restore(struct usb_device *u)
{
    const struct mic_source *m=&u->mic;
    if (m->automatic && !m->declined && !m->requested && m->available && !m->exhausted &&
        m->sense.valid && m->sense.detected && !m->sense.checking)
        usb_capture_request(u,true);
}

/* High-speed playback attached without a microphone, although this
 * hardware could offer one. A fault in an offered microphone differs. */
bool usb_headset_waiting(const struct usb_device *u)
{
    return u->mic.automatic && u->connected && !u->hid_only && u->caps.mode==UAC2 &&
           u->caps.high_speed && u->descriptors.config[4]!=4;
}

bool usb_headset_attach(struct usb_device *u, const struct usb_caps *caps,
                        bool requested, bool valid, uint32_t raw)
{
    if (!usb_attach(u,caps)) return false;
    struct mic_source *m=&u->mic;
    headset_boot(&m->sense,valid,raw);
    m->requested=requested;
    m->available=true;
    if (!permitted(u)) {
        /* As after unplugging a headset: silence, or an answer to a page.
         * The next headset starts the microphone. */
        if (m->offer!=MIC_OFFERED) {
            m->available=false;
            return true;
        }
        m->requested=false;
    }
    if (!usb_duplex_describe(caps,&u->descriptors)) {
        usb_reset(u,true);
        return false;
    }
    return true;
}

bool usb_headset_sample(struct usb_device *u, uint32_t ms, bool valid, uint32_t raw)
{
    bool prior=permitted(u);
    bool stable=u->mic.available && u->mic.sense.valid &&
                u->mic.sense.detected && !u->mic.sense.checking;
    bool changed=headset_sample(&u->mic.sense,ms,valid,raw,
                                u->service.editor && u->service.editor->coax);
    /* A button release must not interrupt an automatic recording. It is
     * not tied to one headset, so a short overshoot carries no consent. */
    u->mic.blip=u->mic.automatic && u->mic.sense.checking && u->mic.sense.detected &&
                (u->mic.requested || u->mic.blip) && !headset_gone(&u->mic.sense,ms);
    /* A confirmed unplug invalidates this USB personality until a fresh
     * attachment. A transient invalid reading still retires the old epoch.
     * An automatic microphone keeps its interface and sends silence, so
     * the next headset works without reconnecting USB. */
    if (changed && !u->mic.automatic) u->mic.available=false;
    /* A transient disconnect may be a different microphone by the next
     * observation. Never carry consent across the ambiguous interval. */
    bool uncertain=!valid || (u->mic.sense.checking && !u->mic.blip);
    if (u->mic.requested && (changed || uncertain))
        usb_capture_request(u,false);
    else if (changed || (stable && uncertain) || ((prior || u->mic.armed) && !permitted(u)))
        usb_capture_stop(u); /* Invalidate a pending grant even when still off. */
    return changed;
}

bool usb_capture_eligible(const struct usb_device *u)
{
    return permitted(u) && usb_active(u,MIC_IN);
}

bool usb_capture_arm(struct usb_device *u, uint32_t epoch, struct mic_format applied)
{
    const struct mic_format *r=&u->live.record;
    if (u->mic.armed || epoch!=u->mic.epoch || !usb_capture_eligible(u) ||
        r->alt!=applied.alt || r->rate!=applied.rate ||
        r->attenuation!=applied.attenuation || !timbre_mic_enable(u->runtime,true))
        return false;
    u->mic.armed=true;
    return true;
}

unsigned usb_capture_due(const struct usb_device *u)
{
    if (!u->mic.armed || !permitted(u) || !u->runtime->mic || !usb_active(u,MIC_IN))
        return 0;
    return (u->mic.fraction+u->live.record.rate)/(u->caps.high_speed ? 8000u : 1000u);
}

unsigned usb_capture_owed(const struct usb_device *u)
{
    return !u->caps.high_speed ? 0 : u->mic.owed<MIC_FRAMES/2 ? u->mic.owed : MIC_FRAMES/2;
}

void usb_capture_missed(struct usb_device *u, unsigned intervals)
{
    struct mic_source *m=&u->mic;
    if (intervals>32) intervals=32;
    unsigned ticks=u->caps.high_speed ? 8000u : 1000u;
    unsigned total=m->fraction+intervals*u->live.record.rate;
    m->fraction=total%ticks;
    total=total/ticks+m->owed;
    m->owed=(uint8_t)(total<192 ? total : 192);
}

void usb_capture_pack(const int32_t *mono24, size_t frames, unsigned width, uint8_t *out)
{
    for (size_t i=0; i<frames; ++i) {
        uint32_t sample=(uint32_t)mono24[i];
        if (width==3) *out++=(uint8_t)sample;
        *out++=(uint8_t)(sample>>8);
        *out++=(uint8_t)(sample>>16);
    }
}

size_t usb_capture_packet(struct usb_device *u, uint32_t epoch, const int32_t *mono24,
                          size_t frames, uint8_t *out, size_t capacity, uint32_t *ticket)
{
    struct mic_source *m=&u->mic;
    if (epoch!=m->epoch || !m->armed) return 0;
    unsigned due=usb_capture_due(u);
    unsigned width=u->live.record.alt+1u;
    unsigned ticks=u->caps.high_speed ? 8000u : 1000u;
    if (!due || m->busy || m->ticket==UINT32_MAX || !mono24 || !out || !ticket ||
        !frames || frames>(u->caps.high_speed ? (unsigned)MIC_FRAMES : 49u) || frames>capacity/width) {
        if (m->busy && m->overruns!=UINT32_MAX) ++m->overruns;
        usb_capture_stop(u);
        return 0;
    }
    /* An asynchronous ADC may deliver one more or fewer samples at an
     * interval boundary. Bound accumulated error by one sample plus
     * oscillator drift. Cap the assumed drift at the Session 500 ppm.
     * Scale by 1000 to retain the fractional allowance for 44.1 kHz. */
    unsigned ppm=u->caps.ppm<500 ? u->caps.ppm : 500;
    int32_t allowance=(int32_t)((u->live.record.rate*ppm+999)/1000);
    unsigned repay=frames>due && frames-due<=usb_capture_owed(u) ? (unsigned)frames-due : 0;
    int32_t delta=((int32_t)((frames-repay)*ticks)-(int32_t)u->live.record.rate)*1000;
    int32_t error=m->skew+delta;
    error=error>allowance ? error-allowance : error < -allowance ? error+allowance : 0;
    int32_t bound=(int32_t)ticks*1000;
    if (delta>=bound+allowance || delta<=-bound-allowance || error>=bound || error<=-bound) {
        usb_capture_stop(u);
        return 0;
    }
    for (size_t i=0; i<frames; ++i)
        if (mono24[i]<-8388608 || mono24[i]>8388607) {
            usb_capture_stop(u);
            return 0;
        }
    usb_capture_pack(mono24,frames,width,out);
    m->skew=error;
    m->owed=(uint8_t)(m->owed-repay);
    m->fraction=(m->fraction+u->live.record.rate)%ticks;
    *ticket=++m->ticket;
    m->busy=true;
    return frames*width;
}

bool usb_capture_done(struct usb_device *u, uint32_t epoch, uint32_t ticket)
{
    if (!u->mic.busy || epoch!=u->mic.epoch || ticket!=u->mic.ticket) return false;
    u->mic.busy=false;
    return true;
}
