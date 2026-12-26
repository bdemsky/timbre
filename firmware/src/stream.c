// SPDX-License-Identifier: GPL-3.0-only
#include "pcm_scale.h"
#include "timbre/stream.h"
#include "timbre/dop.h"
#include <string.h>

static bool current(const struct timbre_pipe *p, uint32_t epoch)
{
    return p && p->runtime && p->runtime->state == STREAMING && p->epoch == epoch;
}

void timbre_pipe_close(struct timbre_pipe *p)
{
    if (p->runtime)
        timbre_stop(p->runtime);
    p->runtime = NULL;
    p->primed = false;
}

static uint32_t timbre_pipe_open_common(struct timbre_pipe *p, struct timbre_runtime *r,
                          const struct timbre_format *f,
                          const struct timbre_dac_bus *bus,
                          const struct timbre_dac_revision approved[2],
                          const struct timbre_ready *ready)
{
    if (!p || !r || !f || p->runtime || p->epoch == UINT32_MAX ||
        (f->ticks != 1000 && f->ticks != 8000) ||
        (f->bits != 16 && f->bits != 24 && f->bits != 32) ||
        !f->prefill || f->prefill > TIMBRE_QUEUE)
        return 0;
    /* One transaction per service interval. Reserve space for one extra
     * stereo frame and ensure the priming threshold cannot deadlock. */
    unsigned capacity = f->max_packet / (2*(f->bits/8));
    unsigned nominal = f->rate / f->ticks + (f->rate % f->ticks != 0);
    if (f->max_packet > (f->ticks == 1000 ? 1023u : 1024u) ||
        capacity < nominal + 1 || f->prefill - 1 + capacity > TIMBRE_QUEUE)
        return 0;
    if (ready ? !timbre_start_prepared(r,f->route,f->slot,f->rate,f->bits,f->ticks,ready)
              : !timbre_start(r,f->route,f->slot,f->rate,f->bits,f->ticks,bus,approved))
        return 0;
    p->runtime = r;
    p->max_packet = f->max_packet;
    p->prefill = f->prefill;
    p->primed = false;
    p->dop = f->bits > 16 && p->dop_rate == f->rate;
    p->dop_lost = 0;
    p->dop_bad = 0;
    return ++p->epoch;
}

uint32_t timbre_pipe_open(struct timbre_pipe *p, struct timbre_runtime *r,
                          const struct timbre_format *f,
                          const struct timbre_dac_bus *bus,
                          const struct timbre_dac_revision approved[2])
{
    return timbre_pipe_open_common(p,r,f,bus,approved,NULL);
}

uint32_t timbre_pipe_open_prepared(struct timbre_pipe *p, struct timbre_runtime *r,
                          const struct timbre_format *f,
                          const struct timbre_ready *ready)
{
    if (!ready) return 0;
    return timbre_pipe_open_common(p,r,f,NULL,NULL,ready);
}

bool timbre_receive(struct timbre_pipe *p, uint32_t epoch,
                    const uint8_t *packet, size_t length)
{
    if (!current(p, epoch))
        return false;
    if (length > p->max_packet) {
        ++p->runtime->audio.malformed;
        return false;
    }
    return timbre_play(p->runtime, packet, length);
}

/* A converter playing PCM must never receive one-bit audio as samples.
 * Hold a whole interval across a potential boundary. After confirmation
 * discard input until the converters have restarted for DSD.
 * Previously published PCM remains DMA-owned. */
static bool dop_inhibit(struct timbre_pipe *p,unsigned frames)
{
    struct timbre_audio *a=&p->runtime->audio;
    if (p->dop) {
        a->used=0;
        return true;
    }
    if (a->bytes<3 || (a->rate!=176400 && a->rate!=352800) || !a->used)
        return false;
    unsigned n=frames<a->used ? frames : a->used;
    bool found;
    if (dop_prefix(a,n,&found)==n) return false;
    if (found) {
        timbre_flush(a);
        p->primed=false;
        p->dop=true;
        p->dop_rate=a->rate;
        p->dop_lost=0;
    }
    return true;
}

/* The converters decode DSD. Pass the payload bit exact behind markers that
 * never break, and send the idle pattern where the host has nothing to play.
 * Sixteen frames of anything but silence without a marker mean that the host
 * went back to PCM, which stays inaudible until the converters follow. */
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static void dop_play(struct timbre_pipe *p,struct timbre_frame *out,unsigned frames,
                     unsigned loss,bool mute)
{
    struct timbre_audio *a=&p->runtime->audio;
    unsigned wanted=p->primed ? frames : 2*frames>p->prefill ? 2*frames : p->prefill;
    if (a->used<wanted) {
        if (p->primed) ++a->underruns;
        p->primed=false;
    } else p->primed=true;
    if (a->gain>0 || a->target>0) {
        /* No PCM gain is in use. Coming back starts from silence. */
        unsigned head=a->head, used=a->used;
        timbre_flush(a);
        a->head=head;
        a->used=used;
    }
    /* For status only, the converters apply both. */
    a->attenuation=loss;
    a->muted=mute;
    uint32_t marker=p->dop_marker==5 ? 0x05000000u : 0xfa000000u;
    while (frames--) {
        uint32_t left=0x696900u, right=0x696900u;
        if (p->primed) {
            const struct timbre_frame *f=a->queue+a->head;
            if (p->dop && dop_marker(f)) {
                left=(uint32_t)f->left&0xffff00u;
                right=(uint32_t)f->right&0xffff00u;
                p->dop_lost=0;
            } else if (p->dop) {
                ++p->dop_bad;
                if ((f->left|f->right) && ++p->dop_lost==DOP_CONFIRM) {
                    p->dop=false;
                    p->dop_rate=0;
                }
            }
            a->head=(a->head+1)%TIMBRE_QUEUE;
            --a->used;
        }
        *out++=(struct timbre_frame){(int32_t)(marker|left),(int32_t)(marker|right)};
        marker^=0xff000000u;
    }
    p->dop_marker=(uint8_t)(marker>>24);
}

bool timbre_fill(struct timbre_pipe *p, uint32_t epoch,
                 struct timbre_frame *dest, size_t frames)
{
    if (!dest || !frames || frames > TIMBRE_QUEUE)
        return false;
    memset(dest, 0, frames * sizeof *dest);
    if (!current(p, epoch))
        return false;
    struct timbre_runtime *r = p->runtime;
    if (dop_inhibit(p,(unsigned)frames)) return false;
    if (!p->primed && r->audio.used < p->prefill)
        return false;
    p->primed = true;
    for (size_t i = 0; i < frames; ++i) {
        bool empty = !r->audio.used;
        struct timbre_output out = timbre_next(r);
        if (empty || r->state != STREAMING) {
            p->primed = false;
            if (r->state != STREAMING)
                memset(dest, 0, frames * sizeof *dest);
            return false;
        }
        dest[i] = r->route != DUAL_MONO ? out.digital :
                  (struct timbre_frame){ out.dac[0], out.dac[1] };
    }
    return true;
}

struct extrema { int32_t min_l, max_l, min_r, max_r; };

static inline void observe(struct extrema *e, struct timbre_frame f)
{
    if (f.left<e->min_l) e->min_l=f.left;
    if (f.left>e->max_l) e->max_l=f.left;
    if (f.right<e->min_r) e->min_r=f.right;
    if (f.right>e->max_r) e->max_r=f.right;
}

bool timbre_interval(struct timbre_pipe *p, uint32_t epoch, struct timbre_frame *out,
                     unsigned frames, unsigned loss, bool mute, struct timbre_peaks *meter)
{
    if (meter) {
        meter->valid=false;
        meter->mute_prefix=0;
        meter->dop_quiet=false;
    }
    if (!out || !frames || frames>TIMBRE_QUEUE/2 || loss>254 ||
        !current(p,epoch) || p->runtime->audio.fault) return false;
    struct timbre_audio *a=&p->runtime->audio;
    if (p->dop_ready) {
        if (meter) meter->dop_quiet=true;
        dop_play(p,out,frames,loss,mute);
        return true;
    }
    if (dop_inhibit(p,frames)) {
        if (meter) meter->dop_quiet=true;
        memset(out,0,frames*sizeof *out);
        return true;
    }
    unsigned threshold=2*frames>p->prefill ? 2*frames : p->prefill;
    if (a->used<(p->primed ? frames : threshold)) {
        if (p->primed) {
            ++a->underruns;
            /* Reset DSP history and ramp without discarding queued PCM. */
            unsigned head=a->head, used=a->used;
            timbre_flush(a);
            a->head=head;
            a->used=used;
            p->primed=false;
        }
        memset(out,0,frames*sizeof *out);
        return true;
    }
    if ((a->muted!=mute || a->attenuation!=loss) && !timbre_volume(a,loss,mute))
        return false;
    /* The last gain step is silent. Preserve the earlier samples for
     * post-processing even though the final gain will be zero. */
    if (meter && mute && a->ramp && a->ramp<=frames && a->gain>0)
        meter->mute_prefix=(uint16_t)(a->ramp-1);
    bool direct=p->runtime->route==ISOLATED_SERIAL;
    if (direct && mute && !a->ramp && a->gain==0) {
        /* A completed mute already cleared the filter history. */
        a->head=(a->head+frames)%TIMBRE_QUEUE;
        a->used-=frames;
        memset(out,0,frames*sizeof *out);
        p->primed=true;
        return true;
    }
    bool spatial=a->space.measured || a->crossfeed!=0 || a->space.path[a->space.active].scene.enabled;
    /* A flat profile can still reserve headroom. Keep its two rounding
     * steps but skip EQ scratch entirely when both scales are steady. */
    bool steady=direct && !a->space.remaining;
    bool plain=steady && !a->fade_left && !a->count && !spatial &&
               a->gain>=0 && a->gain<=1 && a->target>=0 && a->target<=1;
    bool headroom=a->preamp!=1;
    bool simple=plain && (!headroom || (!a->ramp && frames<=TIMBRE_EQ_SPAN &&
                a->preamp>0 && a->preamp<1 && a->gain>0 && a->target>0));
    if (steady && !simple && frames<=TIMBRE_EQ_SPAN && (a->count || headroom || spatial)) {
        /* The last gain step clears the filters before its sample.
         * Process the audible prefix as a block and consume the muted
         * suffix without reintroducing history into a cleared filter. */
        unsigned audible=frames;
        if (mute && a->ramp && a->ramp<=frames) audible=a->ramp-1;
        if (!audible || timbre_eq_span(a,out,audible,meter)) {
            if (audible<frames) {
                unsigned quiet=frames-audible;
                timbre_gain_step(a);
                a->head=(a->head+quiet)%TIMBRE_QUEUE;
                a->used-=quiet;
                memset(out+audible,0,quiet*sizeof *out);
            }
            p->primed=true;
            return true;
        }
        if (a->fault) {
            timbre_stop(p->runtime);
            p->runtime->state=AUDIO_ERROR;
            p->runtime->mic=false;
            p->primed=false;
        }
        return false;
    }
    /* Plain serial playback needs neither a routing decision nor filter
     * dispatch per frame. Share the original ramp and leave EQ and
     * scene transitions to the scalar renderer. Keep unity samples exact, including INT32_MAX.
     * A binary32 gain strictly below one maps even rounded +2^31 in range. */
    if (simple) {
        float gain = a->gain;
        /* Absolute value and conversion to binary32 preserve ordering.
         * Convert the peak just once per span, including |INT32_MIN|. */
        uint32_t peak = 0;
        unsigned head = a->head;
        /* A constant positive gain and symmetric rounding preserve the
         * order of magnitudes. Scale the two maxima once instead of
         * rescanning the output for the editor. Split at queue wrap. */
        if (!a->ramp && gain>0) {
            uint32_t q = headroom || gain==1 ? 0 : (uint32_t)(gain*0x1p32f);
            struct extrema extrema={0};
            unsigned remaining=frames;
            do {
                unsigned n=TIMBRE_QUEUE-head;
                if (n>remaining) n=remaining;
                const struct timbre_frame *src=a->queue+head;
                const struct timbre_frame *end=src+n;
                head=(head+n)%TIMBRE_QUEUE;
                remaining-=n;
                if (headroom) {
                    /* A preamp strictly below unity maps even rounded
                     * +2^31 inside int32. The omitted normalization is an
                     * exact exponent shift at all supported gains. */
                    const float preamp=a->preamp;
                    do {
                        struct timbre_frame f=*src++;
                        observe(&extrema,f);
                        float x=(float)f.left*preamp, y=(float)f.right*preamp;
                        *out++=(struct timbre_frame){(int32_t)(x*gain),(int32_t)(y*gain)};
                    } while (src!=end);
                } else if (gain==1) {
                    do {
                        struct timbre_frame f=*src++;
                        observe(&extrema,f);
                        *out++=f;
                    } while (src!=end);
                } else {
                    do {
                        struct timbre_frame f=*src++;
                        observe(&extrema,f);
                        *out++=(struct timbre_frame){pcm_signed_scale(f.left,q),pcm_signed_scale(f.right,q)};
                    } while (src!=end);
                }
            } while (remaining);
            uint32_t left=0u-(uint32_t)extrema.min_l, right=0u-(uint32_t)extrema.min_r;
            if ((uint32_t)extrema.max_l>left) left=(uint32_t)extrema.max_l;
            if ((uint32_t)extrema.max_r>right) right=(uint32_t)extrema.max_r;
            peak=left>right ? left : right;
            if (headroom && meter) {
                meter->left=(uint32_t)(((float)left*a->preamp)*gain);
                meter->right=(uint32_t)(((float)right*a->preamp)*gain);
                meter->valid=true;
            } else if (meter) {
                meter->left=gain==1 ? left : (uint32_t)pcm_magnitude(left,q);
                meter->right=gain==1 ? right : (uint32_t)pcm_magnitude(right,q);
                meter->valid=true;
            }
        } else for (unsigned i=0; i<frames; ++i) {
            struct timbre_frame f = a->queue[head];
            head = (head+1) % TIMBRE_QUEUE;
            if (a->ramp) {
                timbre_gain_step(a);
                gain = a->gain;
            }
            if (gain != 0) {
                uint32_t x = (uint32_t)f.left, y = (uint32_t)f.right;
                if (f.left < 0) x = 0u-x;
                if (f.right < 0) y = 0u-y;
                if (x>peak) peak=x;
                if (y>peak) peak=y;
            }
            if (gain != 1) {
                f.left = (int32_t)((float)f.left*gain);
                f.right = (int32_t)((float)f.right*gain);
            }
            out[i] = f;
        }
        float sample_peak = (float)peak*0x1p-31f;
        if (headroom) sample_peak*=a->preamp;
        if (sample_peak > a->space.peak) a->space.peak = sample_peak;
        a->head = head;
        a->used -= frames;
        p->primed = true;
        return true;
    }
    return timbre_fill(p,epoch,out,frames);
}
