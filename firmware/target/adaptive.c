// SPDX-License-Identifier: GPL-3.0-only
#include "adaptive.h"
#include "adaptive_table.h"
#include <limits.h>

#ifdef __riscv
#define ROW_CODE __attribute__((noinline,section(".text.session_setup")))
#else
#define ROW_CODE
#endif

enum { PERIOD=1000000, MAX_PPM=1000 };

/* One copy serves both channels, since fast memory is nearly full. */
static __attribute__((noinline)) int32_t sample(struct adaptive_pcm *s, float x)
{
    if (x>=0x1p31f || x< -0x1p31f) {
        if (s->clipped<UINT_MAX) ++s->clipped;
        return x<0 ? INT32_MIN : INT32_MAX;
    }
    return (int32_t)x;
}

/* Coefficients of the two table rows in use, first value and slope, in
 * history order. The phase moves by at most 0.001 per frame, so a row lasts
 * many frames. Reading both rows from flash for every tap took longer than
 * the millisecond available. Zero marks an empty cache. */
static struct { unsigned key; float base[ADAPTIVE_TAPS], slope[ADAPTIVE_TAPS]; } row;

/* Rare enough to run from flash, which keeps fast memory for steady audio. */
ROW_CODE
static void load_row(unsigned i, bool reverse)
{
    for (unsigned j=0;j<ADAPTIVE_TAPS;++j) {
        unsigned k=reverse ? ADAPTIVE_TAPS-1-j : j;
        row.base[k]=taps[i][j];
        row.slope[k]=taps[i+1][j]-taps[i][j];
    }
    row.key=2*i+reverse+1;
}

struct stereo { float left, right; };
/* Two independent sums hide the latency of each multiply-add. -Os leaves
 * each load beside its use, which stalls, so ask for scheduling here. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((noinline, optimize("Os","schedule-insns","schedule-insns2")))
#endif
static struct stereo convolve(const struct adaptive_frame *p, float t)
{
    float l=0, r=0, l1=0, r1=0;
    const float *b=row.base, *d=row.slope, *end=b+ADAPTIVE_TAPS;
    do {
        float h0=__builtin_fmaf(t,d[0],b[0]), h1=__builtin_fmaf(t,d[1],b[1]);
        l=__builtin_fmaf(h0,p[0].left,l);
        l1=__builtin_fmaf(h1,p[1].left,l1);
        r=__builtin_fmaf(h0,p[0].right,r);
        r1=__builtin_fmaf(h1,p[1].right,r1);
        b+=2;
        d+=2;
        p+=2;
    } while (b!=end);
    return (struct stereo){l+l1,r+r1};
}

static struct timbre_frame interpolate(struct adaptive_pcm *s)
{
    const struct adaptive_frame *p=s->history+s->oldest;
    float l, r;
    if (!s->phase) {
        /* Exact unity-rate path retains all 24 significant bits. */
        l=p[ADAPTIVE_TAPS/2-1].left;
        r=p[ADAPTIVE_TAPS/2-1].right;
    } else {
        /* Complementary phases have mirrored coefficients. */
        bool reverse=s->phase>PERIOD/2;
        unsigned index=(reverse ? PERIOD-s->phase : s->phase)*ADAPTIVE_PHASES;
        unsigned i=index/PERIOD;
        if (i==ADAPTIVE_PHASES/2) --i;
        if (row.key!=2*i+reverse+1) load_row(i,reverse);
        float t=(float)(index-i*PERIOD)*(1.0f/(float)PERIOD);
        struct stereo sum=convolve(p,t);
        l=sum.left;
        r=sum.right;
    }
    return (struct timbre_frame){sample(s,l),sample(s,r)};
}

bool adaptive_packet(struct adaptive_pcm *s, struct timbre_pipe *pipe, unsigned n)
{
    if (!s || s->oldest>=ADAPTIVE_TAPS || s->phase>=(PERIOD+MAX_PPM) ||
        s->ppm_q12 < -MAX_PPM*4096 || s->ppm_q12 > MAX_PPM*4096 ||
        !pipe || !pipe->runtime || !n || n>ADAPTIVE_PACKET ||
        pipe->runtime->ticks_per_second!=1000) return false;
    struct timbre_audio *a=&pipe->runtime->audio;
    if (a->used<n || a->used>=TIMBRE_QUEUE || !a->rate || a->rate>96000) return false;
    unsigned queued=a->used-n;
    /* Sample before accepting the next millisecond. At nominal rate
     * a three-packet prefill leaves two milliseconds here. Smooth the
     * fill error over ~128 packets to reject packet-size modulation.
     * Positive correction consumes input faster when the queue grows. */
    if (pipe->primed) {
        int error=(int)(1000u*queued)-(int)(2*a->rate);
        int target=error*1000/(int)a->rate;
        if (target>MAX_PPM) target=MAX_PPM;
        if (target< -MAX_PPM) target= -MAX_PPM;
        s->ppm_q12+=(target*4096-s->ppm_q12)/128;
    }
    unsigned step=(unsigned)(PERIOD+s->ppm_q12/4096);
    unsigned tail=(a->head+queued)%TIMBRE_QUEUE;
    /* At 1000 ppm and at most 100 inputs, the output can lead by at
     * most one frame. Fetch that frame before an insertion overwrites it. */
    struct timbre_frame next=a->queue[tail];
    unsigned made=0;
    for (unsigned i=0;i<n;++i) {
        s->history[s->oldest]=s->history[s->oldest+ADAPTIVE_TAPS]=
            (struct adaptive_frame){(float)next.left,(float)next.right};
        if (i+1<n) next=a->queue[(tail+i+1)%TIMBRE_QUEUE];
        if (++s->oldest==ADAPTIVE_TAPS) s->oldest=0;
        /* At most two outputs per input and n+1 per packet. Both
         * channels use the same sample instant across packet boundaries. */
        while (s->phase<PERIOD) {
            a->queue[(tail+made)%TIMBRE_QUEUE]=interpolate(s);
            ++made;
            s->phase+=step;
        }
        s->phase-=PERIOD;
    }
    a->used=queued+made;
    return true;
}
