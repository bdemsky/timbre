// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/audio.h"
#include <math.h>
#include <float.h>
#include <string.h>
/* Filters that decay after the music stops would end in subnormal numbers,
 * which take the FPU much longer. An offset of alternating sign keeps every
 * filter above them, also those that remove a constant. It is far below one
 * step of 24-bit PCM at any preamp and vanishes in the rounding. The channels
 * differ, so that neither their sum nor their difference is zero. */
static const float ALIVE[2][2]={{0x1p-52f,0x1p-53f},{-0x1p-52f,-0x1p-53f}};

/* Bounded setup math for the single-precision target. The callers restrict
 * x to [-6.35, 0.45]. Reduce 10^x to 2^n exp(r), |r| <= ln(2)/2.
 * Splitting log2(10) keeps the fractional part accurate at low volumes. */
static float power10(float x)
{
    int n = (int)(x * 3.321928095f + (x < 0 ? -0.5f : 0.5f));
    float r = ((x * 3.3125f - (float)n) + x * 0.00942809489f) * 0.693147181f;
    float sum = 1;
    for (int i = 8; i > 0; --i)
        sum = 1 + sum * r / (float)i;
    if (n < 0)
        return sum / (float)(1u << (unsigned)-n);
    return sum * (float)(1u << (unsigned)n);
}

/* tan(pi*f/rate) on (0, pi/2). Reflect about pi/4 before evaluating
 * sin and cos by their Taylor recurrences. Subtract in Hz near Nyquist. */
static float warp(float hz, float rate)
{
    bool reflect = hz > rate * 0.25f;
    float x = (reflect ? rate * 0.5f - hz : hz) * (3.141592654f / rate);
    float sine = x, cosine = 1;
    for (unsigned i = 12; i >= 2; i -= 2) {
        sine = x - x*x*sine / (float)(i*(i+1));
        cosine = 1 - x*x*cosine / (float)(i*(i-1));
    }
    return reflect ? cosine/sine : sine/cosine;
}

static bool range(float x, float low, float high)
{
    return x >= low && x <= high;
}

bool timbre_profile_valid(const struct timbre_profile *p)
{
    if (!p || !timbre_scene_valid(&p->scene) || p->count > TIMBRE_BANDS || p->genre > TIMBRE_GENRES || !range(p->preamp_db, -60, 0) ||
        !range(p->crossfeed, 0, 0.5f))
        return false;
    for (unsigned i = 0; i < p->count; ++i) {
        struct timbre_band b = p->bands[i];
        if ((unsigned)b.shape>TIMBRE_HIGH_SHELF || !range(b.hz, 20, 20000) || !range(b.q, 0.1f, 20) || !range(b.db, -18, 18))
            return false;
    }
    return true;
}

bool timbre_commit(struct timbre_bank *bank, unsigned slot, uint32_t revision,
                   const struct timbre_profile *p)
{
    if (!bank || slot < 1 || slot > TIMBRE_SLOTS || !timbre_profile_valid(p) ||
        revision == UINT32_MAX || bank->user[slot-1].revision != revision)
        return false;
    bank->user[slot-1] = (struct timbre_slot){ *p, revision + 1 };
    return true;
}

static bool supported(uint32_t hz)
{
    switch (hz) {
    case 32000: case 44100: case 48000: case 88200: case 96000:
    case 176400: case 192000: case 352800: case 384000: return true;
    default: return false;
    }
}

static void replace_eq(struct timbre_audio *,const struct timbre_profile *);
static void aim(struct timbre_audio *,unsigned);
static bool same_correction(const struct timbre_audio *a,const struct timbre_profile *p)
{
    return a->correction.enabled==p->eq && a->correction.genre==p->genre &&
        (!p->eq || (a->correction.count==p->count &&
                    !memcmp(a->correction.bands,p->bands,p->count*sizeof *p->bands)));
}
static void remember_correction(struct timbre_audio *a,const struct timbre_profile *p)
{
    a->correction.enabled=p->eq;
    a->correction.genre=p->genre;
    a->correction.count=p->count;
    memcpy(a->correction.bands,p->bands,p->count*sizeof *p->bands);
}

bool timbre_audio_open(struct timbre_audio *a, uint32_t rate, unsigned bits,
                       const struct timbre_profile *p)
{
    if (!a || !supported(rate) || (bits != 16 && bits != 24 && bits != 32) || !timbre_profile_valid(p))
        return false;
    /* Queue and delay samples are unreachable until refilled. */
    memset(a,0,offsetof(struct timbre_audio,space));
    memset(a->filters,0,sizeof *a - offsetof(struct timbre_audio,filters));
    if (!space_open(&a->space,&p->scene,rate)) return false;
    a->rate = rate;
    a->bytes = bits / 8;
    a->muted = true;
    a->attenuation = TIMBRE_START_LOSS;
    while (!timbre_eq_prepare(a,p)) {}
    replace_eq(a,p);
    return true;
}

bool timbre_eq_fade(struct timbre_audio *a,const struct timbre_profile *p)
{
    if (!a || !a->space.measured || a->fade_left || !timbre_profile_valid(p) ||
        (a->rate!=44100 && a->rate!=48000 && a->rate!=88200 && a->rate!=96000))
        return false;
    while (!timbre_eq_prepare(a,p)) {}
    /* Same rate throughout a live edit. A cache hit avoids all filter
     * design and leaves both channels' history in place. */
    if (a->correction_valid) {
        a->crossfeed=p->spatial ? p->crossfeed : 0;
        return true;
    }
    /* Renderer changes often keep the same headphone correction. Compare
     * the actual cascade after bypass and zero-gain removal. The six
     * coefficients precede the state, and twice_g derives from a and b.
     * A matching cascade must keep its integrators, including bass tails. */
    if (a->count==a->plan.count && a->preamp==a->plan.preamp) {
        unsigned i=0;
        while (i<a->count && !memcmp(a->filters+i,a->outgoing+i,
                                     offsetof(struct timbre_filter,s1))) ++i;
        if (i==a->count) {
            a->crossfeed=p->spatial ? p->crossfeed : 0;
            a->eq_bypassed=a->plan.bypassed;
            a->plan.step=0;
            a->correction_valid=true;
            return true;
        }
    }
    a->previous_count=(uint16_t)a->count;
    a->previous_preamp=a->preamp;
    replace_eq(a,p);
    a->fade_left=a->rate/50;
    /* The gain moves along the same curve as the filters. */
    float before=a->target;
    aim(a,a->fade_left);
    a->fade_ratio=before>0 && a->target>0 ? before/a->target : 1;
    return true;
}

#ifdef __riscv
#define SETUP __attribute__((noinline, section(".text.session_setup")))
#else
#define SETUP
#endif
/* Original Timbre tunings. */
static const struct timbre_band GENRES[TIMBRE_GENRES][TIMBRE_GENRE_BANDS] = {
    {{578, 0.44f, -1.86f, TIMBRE_PEAK}, {4266, 0.6f, -1.16f, TIMBRE_PEAK}, {36, 0.88f, -2.06f, TIMBRE_PEAK}},
    {{927, 0.69f, -0.55f, TIMBRE_LOW_SHELF}, {6809, 0.82f, -0.8f, TIMBRE_PEAK}, {289, 0.47f, -1.7f, TIMBRE_PEAK}},
    {{36, 0.88f, -1.66f, TIMBRE_PEAK}, {441, 0.45f, -2.64f, TIMBRE_PEAK}, {7229, 0.3f, -1.57f, TIMBRE_HIGH_SHELF}},
    {{478, 0.3f, -4.07f, TIMBRE_PEAK}, {3198, 0.52f, -1.07f, TIMBRE_PEAK}, {13720, 1.2f, -0.46f, TIMBRE_HIGH_SHELF}},
    {{9799, 1.2f, -0.8f, TIMBRE_LOW_SHELF}, {285, 0.6f, -1.58f, TIMBRE_PEAK}, {2493, 0.64f, -1.85f, TIMBRE_HIGH_SHELF}},
    {{390, 0.38f, -1.45f, TIMBRE_LOW_SHELF}, {3687, 0.42f, -1.64f, TIMBRE_PEAK}, {25, 0.79f, -1.76f, TIMBRE_HIGH_SHELF}},
    {{9707, 1.2f, -1.55f, TIMBRE_LOW_SHELF}, {532, 0.33f, -3.7f, TIMBRE_PEAK}, {9562, 0.49f, -4.24f, TIMBRE_HIGH_SHELF}}
};

/* Where the effect of an EQ on loudness is measured, and how much each point
 * counts: the weighting of ITU-R BS.1770 for the average spectrum of music,
 * 4.5 dB less per octave. */
enum { LEVEL_POINTS = 40, LEVEL_ALL = TIMBRE_LEVELS };
_Static_assert(LEVEL_ALL == TIMBRE_FILTERS + LEVEL_POINTS + 2, "level points");
static const struct { float hz, weight; } LEVELS[LEVEL_POINTS] = {
    {20, 0.00597f}, {23.88f, 0.00932f}, {28.5f, 0.01381f}, {34.03f, 0.01934f},
    {40.62f, 0.02545f}, {48.49f, 0.03147f}, {57.89f, 0.03669f}, {69.1f, 0.04057f},
    {82.49f, 0.04289f}, {98.48f, 0.04372f}, {117.6f, 0.04332f}, {140.3f, 0.04199f},
    {167.5f, 0.04006f}, {200, 0.03777f}, {238.8f, 0.03531f}, {285, 0.03282f},
    {340.3f, 0.03040f}, {406.2f, 0.02810f}, {484.9f, 0.02598f}, {578.9f, 0.02411f},
    {691, 0.02257f}, {824.9f, 0.02150f}, {984.8f, 0.02108f}, {1176, 0.02151f},
    {1403, 0.02280f}, {1675, 0.02448f}, {2000, 0.02575f}, {2388, 0.02600f},
    {2850, 0.02526f}, {3403, 0.02389f}, {4062, 0.02224f}, {4849, 0.02052f},
    {5789, 0.01886f}, {6910, 0.01730f}, {8249, 0.01585f}, {9848, 0.01451f},
    {1.176e+04f, 0.01328f}, {1.403e+04f, 0.01216f}, {1.675e+04f, 0.01113f}, {2e+04, 0.01018f}
};

/* Trapezoidal state-variable peak filter. Mix bandpass into dry.
 * At center the bandpass gain is 1/k, so the peak gain is A squared. */
SETUP static void design_band(struct timbre_audio *a,struct timbre_band band,float g)
{
    if (band.db == 0)
        return;
    float A = power10(band.db / 40);
    float k = 1 / (band.q * A);
    float dry=1, low_mix=0, mix=k*(A*A-1);
    if (band.shape!=TIMBRE_PEAK) {
        /* Move the poles by sqrt(A) and interpolate the desired
         * high-frequency, band and DC numerator coefficients. */
        bool high=band.shape==TIMBRE_HIGH_SHELF;
        float root=power10(band.db/80);
        g=high ? g*root : g/root;
        k=1/band.q;
        dry=high ? A*A : 1;
        mix=k*(A-dry);
        low_mix=(high ? 1 : A*A)-dry;
    }
    float d = 1 + g*(g+k);
    if (band.shape==TIMBRE_PEAK && a->plan.leading_peaks==a->plan.count)
        ++a->plan.leading_peaks;
    struct timbre_filter *f = &a->outgoing[a->plan.count++];
    *f = (struct timbre_filter){
        .a = (float)(1/d), .b = (float)(g/d), .c = (float)(g*g/d),
        .mix=mix, .dry=dry, .low_mix=low_mix
    };
    /* Cache the block integrator coefficient at profile design time.
     * Use the rounded coefficients, just as the span kernels did. */
    f->twice_g = (2*f->b)/f->a;

    /* What this filter does to the power at each point. */
    const float damped=dry*k+mix;
    for (unsigned i=0; i<LEVEL_ALL; ++i) {
        float w;
        if (i<TIMBRE_FILTERS) {
            w=a->level.center[i];
        } else if (i<TIMBRE_FILTERS+LEVEL_POINTS) {
            /* tan(x) within 4% up to 0.45 of the rate */
            float x=LEVELS[i-TIMBRE_FILTERS].hz*(3.141592654f/(float)a->rate), xx=x*x;
            if (xx>2) xx=2;
            w=x*(15-xx)/(15-6*xx);
        } else {
            w=i==LEVEL_ALL-1 ? 0 : 1000; /* the lowest bass, and close to half the rate */
        }
        float x=w/g, y=1-x*x, re=dry*y+low_mix, im=damped*x;
        a->level.power[i]*=(re*re+im*im)/(y*y+k*k*x*x);
    }
}

/* Choose the preamp and the boost so that music sounds as loud as without
 * the EQ. The preamp leaves room for the highest peak. The boost gives the
 * rest back by taking it off the volume loss, so the output cannot exceed
 * full scale: near full volume the boost runs out instead. */
SETUP static void match_level(struct timbre_audio *a)
{
    float loud=0, weight=0, peak=0, step=1;
    for (unsigned i=0; i<LEVEL_ALL; ++i)
        if (a->level.power[i]>peak) peak=a->level.power[i];
    for (unsigned i=0; i<LEVEL_POINTS && 2*LEVELS[i].hz<(float)a->rate; ++i) {
        loud+=LEVELS[i].weight*a->level.power[TIMBRE_FILTERS+i];
        weight+=LEVELS[i].weight;
    }
    loud/=weight;
    peak*=1.584893f; /* An EQ can raise the peaks of music 2 dB further. */
    unsigned boost=0;
    while (loud*step<peak && boost<TIMBRE_MOST_BOOST) {
        step*=1.122018f; /* half a dB */
        ++boost;
    }
    if (loud*step>peak) peak=loud*step;
    a->plan.boost=(uint8_t)boost;
    /* Square root by Newton's method, from above. The target has no libm. */
    float root=(1+peak)/2, next=root;
    do {
        root=next;
        next=(root+peak/root)/2;
    } while (next<root);
    a->plan.preamp=1/root;
}

/* The bands to design: the user's first, then the preset. */
static const struct timbre_band *planned(const struct timbre_audio *a,const struct timbre_profile *p,unsigned i)
{
    unsigned own=p->eq && !a->plan.bypassed ? p->count : 0;
    return i<own ? &p->bands[i] : &GENRES[p->genre-1][i-own];
}

bool timbre_eq_prepare(struct timbre_audio *a,const struct timbre_profile *p)
{
    bool same=same_correction(a,p);
    if (same && (a->correction_valid || (a->plan.step && a->plan.ready))) return true;
    if (!same || !a->plan.step) {
        remember_correction(a,p);
        a->correction_valid=false;
        a->plan.step=1;
        a->plan.count=a->plan.leading_peaks=a->plan.boost=0;
        a->plan.ready=a->plan.bypassed=false;
        a->plan.preamp=1;
        unsigned own=0, used=0;
        if (p->eq) {
            own=p->count;
            for (unsigned i=0; i<p->count; ++i) {
                if (2*p->bands[i].hz>=(float)a->rate) a->plan.bypassed=true;
                if (p->bands[i].db!=0) ++used;
            }
        }
        if (a->plan.bypassed) own=used=0;
        /* Above 192 kHz there is time for ten filters. The user's come first. */
        bool preset=p->genre && (a->rate<=192000 || used+TIMBRE_GENRE_BANDS<=TIMBRE_BANDS);
        a->plan.bands=(uint8_t)(own+(preset ? TIMBRE_GENRE_BANDS : 0));
        for (unsigned i=0; i<LEVEL_ALL; ++i) a->level.power[i]=1;
        for (unsigned i=0; i<TIMBRE_FILTERS; ++i) a->level.center[i]=0;
        return false;
    }
    unsigned step=a->plan.step-1u, bands=a->plan.bands;
    ++a->plan.step;
    if (step<bands) {
        a->level.center[step]=warp(planned(a,p,step)->hz,(float)a->rate);
        return false;
    }
    step-=bands;
    if (step<bands) {
        design_band(a,*planned(a,p,step),a->level.center[step]);
        return false;
    }
    if (a->plan.count) match_level(a);
    a->plan.ready=true;
    return true;
}

/* Swap the plan with the filters that play. */
static void replace_eq(struct timbre_audio *a,const struct timbre_profile *p)
{
    for (unsigned i=0; i<TIMBRE_FILTERS; ++i) {
        struct timbre_filter old=a->filters[i];
        a->filters[i]=a->outgoing[i];
        a->outgoing[i]=old;
    }
    a->count=a->plan.count;
    a->leading_peaks=a->plan.leading_peaks;
    a->eq_bypassed=a->plan.bypassed;
    a->preamp=a->plan.preamp;
    a->boost=a->plan.boost;
    a->crossfeed=p->spatial ? p->crossfeed : 0;
    a->plan.step=0;
    a->correction_valid=true;
}

/* Build the Hermite curve once per change. Evaluate from the nearer
 * endpoint to avoid subtracting near-unity values near digital silence.
 * The second half counts backwards from the target with zero end slope. */
static void gain_curve(struct timbre_audio *a, unsigned n)
{
    float inv = 1 / (float)n;
    float secant = (a->target - a->gain) * inv;
    float slope = a->gain_slope;
    if (slope * secant <= 0) slope = 0;
    else if (secant > 0 ? slope > 3 * secant : slope < 3 * secant)
        slope = 3 * secant;
    a->ramp = a->envelope.length = n;
    a->envelope.base = a->gain;
    a->gain_slope = a->envelope.linear = slope;
    a->envelope.quadratic = (3 * secant - 2 * slope) * inv;
    a->envelope.reverse = (slope - 3 * secant) * inv;
    a->envelope.cubic = (slope - 2 * secant) * inv * inv;
}

/* Ramp to the gain that volume, mute and the boost ask for. */
static void aim(struct timbre_audio *a, unsigned frames)
{
    unsigned loss = a->attenuation > a->boost ? a->attenuation - a->boost : 0;
    float target = a->muted ? 0 : power10(-(float)loss / 40);
    if (target == a->target)
        return; /* Repeating a request cannot postpone mute. */
    a->target = target;
    gain_curve(a, frames);
}

bool timbre_volume(struct timbre_audio *a, unsigned attenuation, bool mute)
{
    if (!a || a->rate < 200 || attenuation > 255)
        return false;
    a->attenuation = attenuation;
    a->muted = mute || attenuation == 255;
    aim(a, a->rate / 200);
    return true;
}

static inline int32_t signed_pcm(uint32_t word)
{
    /* int32_t is exactly 32 bits, two's complement without padding. */
    int32_t sample;
    memcpy(&sample, &word, sizeof sample);
    return sample;
}

static int32_t unpack(const uint8_t *p, unsigned bytes)
{
    uint32_t word = 0;
    for (unsigned i = 0; i < bytes; ++i)
        word |= (uint32_t)p[i] << (8*i);
    return signed_pcm(word << (8*(4-bytes)));
}

bool timbre_enqueue(struct timbre_audio *a, const uint8_t *p, size_t n)
{
    if (!a || !a->rate || a->fault)
        return false;
    unsigned stride = 2*a->bytes;
    if (a->bytes < 2 || a->bytes > 4 || (!p && n) || n % stride) {
        ++a->malformed;
        return false;
    }
    size_t frames = n / stride;
    if (frames > TIMBRE_QUEUE - a->used) {
        ++a->overruns;
        return false;
    }
    if (!n)
        return true;
    unsigned tail = (a->head + a->used) % TIMBRE_QUEUE;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    /* USB stereo S32 already has the queue representation. Commit
     * only after both spans have been copied, including at wrap. */
    _Static_assert(sizeof(struct timbre_frame) == 8, "packed stereo");
    if (stride == 8) {
        size_t first = (TIMBRE_QUEUE - tail) * 8;
        if (first > n) first = n;
        memcpy(a->queue + tail, p, first);
        if (first < n) memcpy(a->queue, p + first, n - first);
        n = 0;
    }
#if defined(__GNUC__) || defined(__clang__)
    /* The target USB payload is word aligned. Use memcpy to keep byte
     * storage alias-safe while allowing a single load per aligned word. */
    else if (!((uintptr_t)p & 3u)) {
        p = __builtin_assume_aligned(p, 4);
        if (stride == 4) {
            do {
                uint32_t w;
                memcpy(&w, p, sizeof w);
                a->queue[tail] = (struct timbre_frame){
                    signed_pcm(w << 16), signed_pcm(w & 0xffff0000u)};
                tail = (tail + 1) % TIMBRE_QUEUE;
                p += 4;
                n -= 4;
            } while (n);
        } else {
            /* Two packed 24-bit stereo frames occupy exactly three words.
             * Mask off the previous sample before sign interpretation.
             * Handle the six-byte tail without reading past the packet. */
            while (n >= 12) {
                uint32_t x, y, z;
                memcpy(&x, p, 4);
                memcpy(&y, p+4, 4);
                memcpy(&z, p+8, 4);
                a->queue[tail] = (struct timbre_frame){
                    signed_pcm(x << 8), signed_pcm(((x >> 16) & 0xff00u) | (y << 16))};
                tail = (tail + 1) % TIMBRE_QUEUE;
                a->queue[tail] = (struct timbre_frame){
                    signed_pcm(((y >> 8) & 0xffff00u) | (z << 24)), signed_pcm(z & 0xffffff00u)};
                tail = (tail + 1) % TIMBRE_QUEUE;
                p += 12;
                n -= 12;
            }
            if (n) {
                uint32_t x;
                uint16_t y;
                memcpy(&x, p, 4);
                memcpy(&y, p+4, 2);
                a->queue[tail] = (struct timbre_frame){
                    signed_pcm(x << 8), signed_pcm(((x >> 16) & 0xff00u) | ((uint32_t)y << 16))};
                n = 0;
            }
        }
    }
#endif
#endif
    /* Unaligned packets and portable fallback on other hosts. */
    for (size_t i = 0; i < n; i += stride) {
        a->queue[tail] = (struct timbre_frame){ unpack(p+i, a->bytes),
                                               unpack(p+i+a->bytes, a->bytes) };
        tail = (tail + 1) % TIMBRE_QUEUE;
    }
    a->used += (unsigned)frames;
    return true;
}

static void clear_state(struct timbre_audio *a)
{
    a->fade_left=0;
    space_clear(&a->space);
    for (unsigned i = 0; i < a->count; ++i)
        for (unsigned ch = 0; ch < 2; ++ch)
            a->filters[i].s1[ch] = a->filters[i].s2[ch] = 0;
}

void timbre_flush(struct timbre_audio *a)
{
    a->head = a->used = a->ramp = 0;
    a->gain = a->target = a->gain_slope = 0;
    a->muted = true;
    clear_state(a);
}

static float cascade(struct timbre_filter *filters,unsigned count,float x,unsigned ch)
{
    for(unsigned i=0;i<count;++i){
        struct timbre_filter *f=&filters[i];
        float delta = x - f->s2[ch];
        float band = f->a*f->s1[ch] + f->b*delta;
        float low = f->s2[ch] + f->b*f->s1[ch] + f->c*delta;
        f->s1[ch] = 2*band - f->s1[ch];
        f->s2[ch] = 2*low - f->s2[ch];
        x = f->dry*x + f->mix*band + f->low_mix*low;
    }
    return x;
}

/* Share of the old EQ. The gain after it moves at the same time. This weight
 * makes both together a plain crossfade, without a bump in loudness. */
static inline float fade_share(const struct timbre_audio *a,float t)
{
    t*=t*(3-2*t);
    return a->fade_ratio*t/(1+(a->fade_ratio-1)*t);
}

static float process(struct timbre_audio *a,float x,unsigned ch)
{
    float y=cascade(a->filters,a->count,x*a->preamp,ch);
    if(a->fade_left){
        float old=cascade(a->outgoing,a->previous_count,x*a->previous_preamp,ch);
        float t=(float)a->fade_left/(float)(a->rate/50);
        y+=(old-y)*fade_share(a,t);
    }
    return y;
}

static int32_t quantize(struct timbre_audio *a, float x)
{
    if (x >= 1) { ++a->clipped; return INT32_MAX; }
    if (x < -1) { ++a->clipped; return INT32_MIN; }
    return (int32_t)(x * 2147483648.0f);
}

#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("fp-contract=fast")))
#endif
void timbre_gain_step(struct timbre_audio *a)
{
    if (a->ramp) {
        if (--a->ramp) {
            unsigned elapsed = a->envelope.length - a->ramp;
            float next;
            if (elapsed <= a->ramp) {
                float t = (float)elapsed;
                float b = a->envelope.linear, c = a->envelope.quadratic;
                float dt = a->envelope.cubic * t;
                next = a->envelope.base + t * (b + t * (c + dt));
                a->gain_slope = b + t * (2*c + 3*dt);
            } else {
                float t = (float)a->ramp;
                float c = a->envelope.reverse, dt = a->envelope.cubic * t;
                next = a->target + t * t * (c - dt);
                a->gain_slope = t * (3*dt - 2*c);
            }
            if (a->target > a->gain) {
                if (next > a->target) next = a->target;
                if (next > a->gain) a->gain = next;
            } else {
                if (next < a->target) next = a->target;
                if (next < a->gain) a->gain = next;
            }
        } else {
            a->gain_slope = 0;
            a->gain = a->target;
            if (a->gain == 0)
                clear_state(a);
        }
    }
}

static inline void stereo_scene(struct timbre_audio *a, float *l, float *r)
{
    float mix = a->space.measured ? 0 : (*r-*l)*a->crossfeed;
    *l+=mix;
    *r-=mix;
    space_frame(&a->space,l,r);
}

struct timbre_frame timbre_render(struct timbre_audio *a)
{
    const struct timbre_frame zero = {0};
    if (!a->rate || a->fault)
        return zero;
    if (!a->used) {
        ++a->underruns;
        if (a->gain != 0) {
            clear_state(a);
            a->gain = a->gain_slope = 0;
            gain_curve(a, a->rate / 200);
        }
        return zero;
    }
    struct timbre_frame frame = a->queue[a->head];
    a->head = (a->head + 1) % TIMBRE_QUEUE;
    --a->used;
    if (a->ramp)
        timbre_gain_step(a);
    if (a->gain == 0)
        return zero;
    if (!a->space.measured && !a->space.remaining && !a->space.path[a->space.active].scene.enabled &&
        !a->count && a->preamp == 1 && a->crossfeed == 0 && a->gain == 1) {
        /* Observe peak without round-tripping the dry integer output. */
        float left=(float)frame.left*0x1p-31f, right=(float)frame.right*0x1p-31f;
        space_frame(&a->space,&left,&right);
        return frame;
    }
    const float *alive=ALIVE[~a->head&1]; /* the head already moved */
    float l = process(a, (float)frame.left * 0x1p-31f + alive[0], 0);
    float r = process(a, (float)frame.right * 0x1p-31f + alive[1], 1);
    if(a->fade_left)--a->fade_left;
    stereo_scene(a,&l,&r);
    l*=a->gain; r*=a->gain;
    if (!isfinite(l) || !isfinite(r)) {
        a->fault = true;
        timbre_flush(a);
        return zero;
    }
    return (struct timbre_frame){ quantize(a, l), quantize(a, r) };
}

/* Adjacent peak filters consume the same stereo frame in cascade
 * order. Keep the intermediate in registers instead of round-tripping
 * through the sample array. Each stage has independent integrators. */
static inline bool peak_band(const struct timbre_filter *f)
{
    return f->dry==1 && f->low_mix==0;
}

#if defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline float peak_sample(float x, float a, float b, float twice_g,
                                float mix, float *s1, float *s2)
{
    float band=__builtin_fmaf(a,*s1,b*(x-*s2));
    *s2=__builtin_fmaf(twice_g,band,*s2);
    *s1=__builtin_fmaf(2,band,-*s1);
    return __builtin_fmaf(mix,band,x);
}

/* These four values are independent. Make the RV32 scheduler finish
 * the group before consuming any lane. The empty register constraint
 * emits no instructions and imposes no memory or hardware fence. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
#define PEAK_GROUP(a,b,c,d) __asm__ ("" : "+f"(a), "+f"(b), "+f"(c), "+f"(d))
#else
#define PEAK_GROUP(a,b,c,d) ((void)0)
#endif

/* The paired kernel needs more than instruction scheduling. With -Os
 * GCC 14 serialized the left and right channels inside this loop. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O2"),noinline))
#endif
static void stereo_pair(struct timbre_filter *restrict f, float samples[restrict][2],
                        unsigned n, unsigned pairs)
{
    do {
        struct timbre_filter *g=f+1;
        float l1=f->s1[0], l2=f->s2[0], r1=f->s1[1], r2=f->s2[1];
        float l3=g->s1[0], l4=g->s2[0], r3=g->s1[1], r4=g->s2[1];
        const float first=f->twice_g, second=g->twice_g;
        /* Pipeline adjacent sections one frame apart. Stage two uses the
         * preceding stereo pair while stage one starts the next frame.
         * These four recurrences are independent inside the loop. */
        float l=peak_sample(samples[0][0],f->a,f->b,first,f->mix,&l1,&l2);
        float r=peak_sample(samples[0][1],f->a,f->b,first,f->mix,&r1,&r2);
        float (*frame)[2]=samples;
        for (; frame!=samples+n-1; ++frame) {
            float x=frame[1][0], y=frame[1][1];
            float dl=l-l4, dr=r-r4, dx=x-l2, dy=y-r2;
            PEAK_GROUP(dl,dr,dx,dy);
            float bl=__builtin_fmaf(g->a,l3,g->b*dl);
            float br=__builtin_fmaf(g->a,r3,g->b*dr);
            float bx=__builtin_fmaf(f->a,l1,f->b*dx);
            float by=__builtin_fmaf(f->a,r1,f->b*dy);
            PEAK_GROUP(bl,br,bx,by);
            l3=__builtin_fmaf(2,bl,-l3);
            r3=__builtin_fmaf(2,br,-r3);
            l1=__builtin_fmaf(2,bx,-l1);
            r1=__builtin_fmaf(2,by,-r1);
            (*frame)[0]=__builtin_fmaf(g->mix,bl,l);
            (*frame)[1]=__builtin_fmaf(g->mix,br,r);
            l=__builtin_fmaf(f->mix,bx,x);
            r=__builtin_fmaf(f->mix,by,y);
            l4=__builtin_fmaf(second,bl,l4);
            r4=__builtin_fmaf(second,br,r4);
            l2=__builtin_fmaf(first,bx,l2);
            r2=__builtin_fmaf(first,by,r2);
        }
        (*frame)[0]=peak_sample(l,g->a,g->b,second,g->mix,&l3,&l4);
        (*frame)[1]=peak_sample(r,g->a,g->b,second,g->mix,&r3,&r4);
        f->s1[0]=l1; f->s2[0]=l2; f->s1[1]=r1; f->s2[1]=r2;
        g->s1[0]=l3; g->s2[0]=l4; g->s1[1]=r3; g->s2[1]=r4;
        f+=2;
    } while (--pairs);
}

#undef PEAK_GROUP

/* Keep a separate single-band recurrence for odd peaks and shelves.
 * Interleave L/R explicitly under -Os to avoid serial dependency chains. */
static void stereo_band(struct timbre_filter *f, float samples[][2], unsigned n)
{
    float l1=f->s1[0], l2=f->s2[0], r1=f->s1[1], r2=f->s2[1];
    const float a=f->a, b=f->b, c=f->c;
    const float dry=f->dry, mix=f->mix, low=f->low_mix;
    if (dry==1 && low==0) {
        /* For peaks the low-pass output is unused. Its state update
         * simplifies to s2 += 2*g*band since b=g*a and c=g*b.
         * Keep the integrator state compatible with scalar transitions. */
        const float twice_g=f->twice_g;
        float (*frame)[2]=samples;
        do {
            float l=(*frame)[0], r=(*frame)[1];
            float bl=__builtin_fmaf(a,l1,b*(l-l2));
            float br=__builtin_fmaf(a,r1,b*(r-r2));
            l2=__builtin_fmaf(twice_g,bl,l2);
            r2=__builtin_fmaf(twice_g,br,r2);
            l1=__builtin_fmaf(2,bl,-l1);
            r1=__builtin_fmaf(2,br,-r1);
            (*frame)[0]=__builtin_fmaf(mix,bl,l);
            (*frame)[1]=__builtin_fmaf(mix,br,r);
        } while (++frame != samples+n);
    } else for (unsigned i=0; i<n; ++i) {
        float l=samples[i][0], r=samples[i][1];
        float dl=l-l2, dr=r-r2;
        float bl=__builtin_fmaf(a,l1,b*dl), br=__builtin_fmaf(a,r1,b*dr);
        float ll=__builtin_fmaf(c,dl,__builtin_fmaf(b,l1,l2));
        float lr=__builtin_fmaf(c,dr,__builtin_fmaf(b,r1,r2));
        /* Doubling a bounded integrator is exact in binary32. Explicit
         * contraction keeps RV32 from emitting add/sub pairs at -Os. */
        l1=__builtin_fmaf(2,bl,-l1); r1=__builtin_fmaf(2,br,-r1);
        l2=__builtin_fmaf(2,ll,-l2); r2=__builtin_fmaf(2,lr,-r2);
        samples[i][0]=__builtin_fmaf(low,ll,__builtin_fmaf(mix,bl,dry*l));
        samples[i][1]=__builtin_fmaf(low,lr,__builtin_fmaf(mix,br,dry*r));
    }
    f->s1[0]=l1; f->s2[0]=l2;
    f->s1[1]=r1; f->s2[1]=r2;
}

static void cascade_span(struct timbre_filter *filters, unsigned count, unsigned leading,
                         float samples[][2], unsigned n)
{
    /* Run the known peak prefix under one register save/restore.
     * A partial or replaced profile still takes the checked mixed path. */
    unsigned pairs=leading<=count ? leading/2 : 0;
    if (pairs) stereo_pair(filters,samples,n,pairs);
    for (unsigned k=2*pairs; k<count; ++k) {
        struct timbre_filter *f=filters+k;
        if (k+1<count && peak_band(f) && peak_band(f+1)) {
            stereo_pair(f,samples,n,1);
            ++k;
        } else stereo_band(f,samples,n);
    }
}

/* Both equalizers run while one fades into the other. The samples already
 * carry the new preamp. Only this path needs a second buffer. */
#if defined(__GNUC__)
__attribute__((noinline))
#endif
static void fade_span(struct timbre_audio *a, float samples[][2], unsigned n)
{
    float old[TIMBRE_EQ_SPAN][2];
    const float scale=a->previous_preamp/a->preamp, step=1/(float)(a->rate/50);
    for (unsigned i=0; i<n; ++i) {
        old[i][0]=samples[i][0]*scale;
        old[i][1]=samples[i][1]*scale;
    }
    cascade_span(a->outgoing,a->previous_count,0,old,n);
    cascade_span(a->filters,a->count,a->leading_peaks,samples,n);
    for (unsigned i=0; i<n && a->fade_left; ++i) {
        float t=fade_share(a,(float)a->fade_left--*step);
        samples[i][0]+=(old[i][0]-samples[i][0])*t;
        samples[i][1]+=(old[i][1]-samples[i][1])*t;
    }
}

/* Magnitudes of IEEE binary32 values sort as unsigned integers. This
 * also detects invalid outputs before converting either channel to PCM,
 * without saving and restoring the floating-point flags per sample. */
static inline uint32_t magnitude(float x)
{
    _Static_assert(sizeof x == sizeof(uint32_t) && FLT_RADIX==2 &&
                   FLT_MANT_DIG==24 && FLT_MAX_EXP==128, "binary32 required");
    uint32_t u;
    memcpy(&u,&x,sizeof u);
    return u & UINT32_C(0x7fffffff);
}

/* GCC at -Os serializes PCM conversion through one FP register. Let
 * the scheduler overlap the two channels while keeping size-oriented
 * inlining, the clipping checks and the original arithmetic rules. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("Os","schedule-insns","schedule-insns2")))
#endif
bool timbre_eq_span(struct timbre_audio *a, struct timbre_frame *out, unsigned n,
                    struct timbre_peaks *meter)
{
    if (meter) meter->valid=false;
    if (!a || !out || !n || n>TIMBRE_EQ_SPAN || n>a->used || a->fault ||
        (!a->count && a->preamp==1 && !a->space.measured && a->crossfeed==0 &&
         !a->space.path[a->space.active].scene.enabled) || a->count>TIMBRE_FILTERS ||
        (a->target<=0 && a->ramp<=n) || a->space.remaining)
        return false;
    float samples[TIMBRE_EQ_SPAN][2];
    unsigned head=a->head;
    /* PCM normalization is a binary exponent shift. For the supported
     * preamps it is exact, so fold it into the scale once per block. */
    const float input_scale=a->preamp*0x1p-31f;
    /* Split once at queue wrap. Keep both PCM loads contiguous and
     * move queue-index arithmetic out of the conversion loop. */
    float (*dst)[2]=samples;
    const float *sign=ALIVE[head&1];
    float alive[2]={sign[0],sign[1]};
    unsigned remaining=n;
    do {
        unsigned run=TIMBRE_QUEUE-head;
        if (run>remaining) run=remaining;
        const struct timbre_frame *src=a->queue+head, *end=src+run;
        do {
            (*dst)[0]=__builtin_fmaf((float)src->left,input_scale,alive[0]);
            (*dst)[1]=__builtin_fmaf((float)src->right,input_scale,alive[1]);
            alive[0]=-alive[0];
            alive[1]=-alive[1];
            ++dst;
        } while (++src!=end);
        head=(head+run)%TIMBRE_QUEUE;
        remaining-=run;
    } while (remaining);
    if (a->fade_left) fade_span(a,samples,n);
    else cascade_span(a->filters,a->count,a->leading_peaks,samples,n);
    /* The scene consumes the EQ output in time order and has no feedback
     * into the cascade. Even a rate-bypassed measured mode owns its
     * trim, balance and limiter. Preserve those before the host ramp. */
    if (a->crossfeed!=0 || a->space.measured || a->space.path[a->space.active].scene.enabled)
        space_span(&a->space,samples,n,a->crossfeed);
    a->head=head;
    a->used-=n;
    uint32_t peak=magnitude(a->space.peak);
    /* Gain at most unity and samples strictly within full scale prove
     * the scaled products fit int32_t. Folding the exact 2^31 factor
     * avoids spilling both products to inspect their bits on every frame.
     * Keep the checked path for boosts, clips and nonfinite values. */
    float output_scale=a->gain*0x1p31f;
    bool attenuating=magnitude(a->gain)<=0x3f800000u;
    /* Positive binary32 magnitudes fit signed 32-bit maxima. A steady
     * span can meter the extrema with the same scale and truncation as
     * its output. Fall through at the first unsafe pair without replaying
     * filter state or counting clipping twice. */
    unsigned i=0;
    if (!a->ramp && attenuating) {
        int32_t left=0, right=0;
        for (; i<n; ++i) {
            float l=samples[i][0], r=samples[i][1];
            int32_t x=(int32_t)magnitude(l), y=(int32_t)magnitude(r);
            if (x>=0x3f800000 || y>=0x3f800000)
                break;
            if (x>left) left=x;
            if (y>right) right=y;
            out[i]=(struct timbre_frame){(int32_t)(l*output_scale),(int32_t)(r*output_scale)};
        }
        if ((uint32_t)left>peak) peak=(uint32_t)left;
        if ((uint32_t)right>peak) peak=(uint32_t)right;
        if (i==n && meter) {
            float l,r;
            memcpy(&l,&left,sizeof l);
            memcpy(&r,&right,sizeof r);
            meter->left=(uint32_t)(l*output_scale);
            meter->right=(uint32_t)(r*output_scale);
            meter->valid=true;
        }
    }
    for (; i<n; ++i) {
        if (a->ramp) {
            timbre_gain_step(a);
            output_scale=a->gain*0x1p31f;
            attenuating=magnitude(a->gain)<=0x3f800000u;
        }
        float l=samples[i][0], r=samples[i][1];
        uint32_t x=magnitude(l), y=magnitude(r);
        if (x>peak) peak=x;
        if (y>peak) peak=y;
        if (attenuating && x<0x3f800000u && y<0x3f800000u) {
            out[i]=(struct timbre_frame){(int32_t)(l*output_scale),(int32_t)(r*output_scale)};
            continue;
        }
        l*=a->gain; r*=a->gain;
        if (magnitude(l)>=0x7f800000u || magnitude(r)>=0x7f800000u) {
            a->fault=true;
            memset(out,0,n*sizeof *out);
            return false;
        } else {
            out[i]=(struct timbre_frame){quantize(a,l),quantize(a,r)};
        }
    }
    memcpy(&a->space.peak,&peak,sizeof peak);
    return true;
}

/* Three left then three right peaking bands. Each entry is a little-endian
 * frequency, tenths of Q and signed tenths of dB. Zero disables a band. */
bool personal_valid(const uint8_t tuning[24])
{
    if (!tuning) return false;
    for (unsigned i=0;i<24;i+=4) {
        unsigned hz=tuning[i]+256u*tuning[i+1], q=tuning[i+2], g=tuning[i+3];
        if (!(hz|q|g)) continue;
        if (hz<20 || hz>20000 || !q || q>200 || (g>120 && g<136)) return false;
    }
    return true;
}

bool personal_prepare(struct measured *m,const uint8_t tuning[24])
{
    if (!m || m->choice.mode!=M_LAB24 || m->rate<44100 || !personal_valid(tuning)) return false;
    unsigned boost[2]={0};
    for (unsigned i=0;i<6;++i) {
        const uint8_t *b=tuning+4*i;
        m->personal[i]=(struct personal_eq){0};
        if (!b[3]) continue;
        int gain=b[3]<128 ? b[3] : (int)b[3]-256;
        if (gain>0) boost[i/3]+=(unsigned)gain;
        float A=power10((float)gain/400);
        float g=warp((float)(b[0]+256u*b[1]),(float)m->rate);
        float k=10/((float)b[2]*A);
        float d=1+g*(g+k);
        m->personal[i]=(struct personal_eq){.a=1/d,.b=g/d,.c=g*g/d,.mix=k*(A*A-1)};
    }
    m->headroom=power10(-(float)(boost[0]>boost[1]?boost[0]:boost[1])/200);
    return true;
}
