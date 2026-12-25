// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/space.h"
#include <stddef.h>
#include <string.h>

/* Project listening choices. Dry preserves the integer bypass. */
#define FIELD(lo,hi,f,x,y,c,b,angle,depth,d,e,r,t,trim) \
    {1,lo,hi,f,x,y,c,b,angle,depth,d,e,r,t,trim,{3,3,2,1},{0},{0},{0}}
const struct timbre_scene timbre_presets[SCENE_PRESETS]={
    {0},
    FIELD(100,110,24,10,2,14,12,30,15,100,12, 4, 28,0),
    FIELD(100,120,20, 9,2,16,14,30,45, 95,32,22, 65,0),
    FIELD(100,165,16, 3,0,14,18, 0, 0,100, 0, 0, 45,0),
    FIELD(100,126,16,12,3,12,14,30,90, 85,36,37,120,0),
    FIELD(100,102,20,16,4,18,12,15,40,100,17, 7, 35,0),
    FIELD(100,190,11, 4,0,14,20,75,30, 95,25,17, 80,0),
    FIELD(100,175,16, 6,1,15,17,75,72, 90,39,30,105,0)
};
#undef FIELD

bool timbre_scene_valid(const struct timbre_scene *s)
{
    if (!s) return false;
    if (!s->enabled) {
        const unsigned char *bytes=(const unsigned char *)s;
        for (unsigned i=0;i<sizeof *s;++i) if (bytes[i]) return false;
        return true;
    }
    for (unsigned i=0;i<sizeof s->reserved;++i) if (s->reserved[i]) return false;
    for (unsigned i=0;i<4;++i) if (s->quality[i]>3) return false;
    for (unsigned i=0;i<3;++i)
        if (s->correction[i]<-24 || s->correction[i]>24 ||
            s->target[i]<-24 || s->target[i]>24) return false;
    return s->enabled==1 && s->width_low<=200 && s->width_high<=200 &&
        s->width_freq && s->feed_freq && s->feed_low<=50 && s->feed_high<=50 &&
        s->bass<=50 && (!s->angle || s->angle==15 || s->angle==30 || s->angle==75) &&
        s->depth<=100 && s->direct<=100 && s->early<=100 && s->late<=100 &&
        s->decay_10ms>=10 && s->decay_10ms<=200 && s->trim_quarter_db<=96;
}

/* Bounded setup exponential, x in [-2.77,2.77]. */
static float amp(float db)
{
    float x=db*0.115129255f/16, y=1;
    for (int i=6;i>0;--i) y=1+x*y/(float)i;
    for (int i=0;i<4;++i) y*=y;
    return y;
}

static float pole(float hz, float fs)
{
    float k=6.2831853f*hz;
    return k/(fs+k);
}

/* Histories remain unreadable until overwritten. Reset time is independent
 * of delay sizes, including inside a mute or underrun. */
/* Scene coefficients change at configuration boundaries. Reserve ILM
 * for the per-frame mixer and the real-time USB / DMA loop. */
#ifdef __riscv
__attribute__((noinline, section(".text.scene_setup")))
#endif
static void prepare(struct space_path *p, struct timbre_scene s, unsigned rate)
{
    memset(p,0,offsetof(struct space_path,h));
    p->scene=s;
    if (!s.enabled) return;
    float fs=(float)rate;
    p->quality=s.quality[rate<=48000 ? 0 : rate<=96000 ? 1 : rate<=192000 ? 2 : 3];
    p->stride=1;
    unsigned ceiling=p->quality==3 ? 24000u : 12000u;
    while (rate/p->stride>ceiling) p->stride*=2;
    p->reciprocal=1.0f/(float)p->stride;
    p->smooth_alpha=1.45f/((float)p->stride+.6f);
    float room_rate=fs/(float)p->stride;
    p->w[0]=s.width_low*.01f;
    p->w[1]=s.width_high*.01f;
    p->feed[0]=1-s.feed_low*.02f;
    p->feed[1]=1-s.feed_high*.02f;
    p->a_width=pole(s.width_freq*50.0f,fs);
    p->a_feed=pole(s.feed_freq*50.0f,fs);
    p->a_bass=pole(s.bass*10.0f,fs);
    float depth=s.depth*.01f;
    float distant=s.angle==15 ? .00015f : s.angle==30 ? .00030f : .00061f;
    float samples=distant*fs;
    p->delay=(unsigned)samples;
    p->ear_fraction=samples-(float)p->delay;
    p->ear_mix=s.angle ? (s.angle==15 ? .37f : s.angle==30 ? .29f : .18f)+depth*.06f : 0;
    p->a_ear=pole((s.angle==75 ? 1250 : 2200)/(1+depth),fs);
    p->direct=s.direct*.01f*(1-.16f*depth);
    p->early=s.early*.01f*(.65f+.35f*depth);
    p->late=s.late*.01f*(.5f+.5f*depth);
    p->trim=amp(-.25f*s.trim_quarter_db);
    p->cutoff[0]=pole(220,fs);
    p->cutoff[1]=pole(4000,fs);
    for (unsigned i=0;i<3;++i)
        p->tone[i]=amp(.5f*(float)(s.correction[i]+s.target[i]));
    /* A uniform width with no other processing is a stateless matrix.
     * Keep this decision local to the path so crossfades can mix either
     * implementation with the general renderer. */
    p->width_only=s.width_low==s.width_high && !s.feed_low && !s.feed_high &&
        !s.bass && !s.angle && !s.early && !s.late && p->direct==1 && p->trim==1 &&
        p->tone[0]==1 && p->tone[1]==1 && p->tone[2]==1;
    /* Above 96 kHz a scene costs more time than there is. Play dry, as the
     * measured effects do. */
    if (rate>96000 && !p->width_only) p->scene.enabled=false;
    p->taps[0]=(unsigned)(room_rate*(.003f+.002f*depth));
    p->taps[1]=(unsigned)(room_rate*(.0067f+.003f*depth));
    p->taps[2]=(unsigned)(room_rate*(.0111f+.004f*depth));
    const unsigned micros[4]={17110,21370,26710,31730};
    for (unsigned i=0;i<4;++i) {
        p->length[i]=(unsigned)(room_rate*(float)micros[i]*.000001f)|1u;
        p->feedback[i]=amp(-6000.0f*(float)p->length[i]/(room_rate*s.decay_10ms));
    }
}

bool space_open(struct timbre_space *m, const struct timbre_scene *s, uint32_t rate)
{
    if (!m || rate<32000 || rate>384000 || !timbre_scene_valid(s)) return false;
    m->measured=false;
    m->active=m->remaining=m->switches=0;
    m->peak=0;
    m->rate=rate;
    m->fade=rate/25;
    prepare(&m->path[0],*s,rate);
    return true;
}

bool space_change(struct timbre_space *m, const struct timbre_scene *s)
{
    if (!m || !m->rate || m->measured || m->remaining || !timbre_scene_valid(s)) return false;
    prepare(&m->path[1-m->active],*s,m->rate);
    m->remaining=m->fade;
    ++m->switches;
    return true;
}

void space_clear(struct timbre_space *m)
{
    if (m->measured) { measured_clear(&m->path[0].binaural); return; }
    if (m->remaining) m->active=1-m->active;
    m->remaining=0;
    prepare(&m->path[m->active],m->path[m->active].scene,m->rate);
}

static float follow(float *z, float x, float a)
{
    *z+=a*(x-*z);
    return *z;
}

/* Both channels through one pole each. The two chains do not depend on
 * each other, so stepping them together hides the latency of each step. */
static inline void follow_pair(float *zl, float *zr, float *l, float *r, float a)
{
    float zl0=*zl, zr0=*zr;
    float dl=*l-zl0, dr=*r-zr0;
    dl*=a;
    dr*=a;
    *zl=*l=zl0+dl;
    *zr=*r=zr0+dr;
}

static float ear(struct space_path *p, unsigned ch, float x)
{
    unsigned i=p->frames&(EAR_TAPS-1);
    p->h.ear[ch][i]=follow(&p->ear_lp[ch],x,p->a_ear);
    unsigned j=(i-p->delay)&(EAR_TAPS-1);
    float a=p->frames>=p->delay ? p->h.ear[ch][j] : 0;
    float b=p->frames>p->delay ? p->h.ear[ch][(j-1)&(EAR_TAPS-1)] : 0;
    return a+(b-a)*p->ear_fraction;
}

static float reflection(struct space_path *p, unsigned ch, unsigned tap)
{
    unsigned n=p->taps[tap];
    return p->ticks<n ? 0 : p->h.wall[ch][(p->ticks-n)%WALL_TAPS];
}

static void ambience(struct space_path *p, float l, float r)
{
    /* Four cascaded lowpasses before decimation. */
    for (unsigned k=0;k<4;++k)
        follow_pair(&p->smooth[0][k],&p->smooth[1][k],&l,&r,p->smooth_alpha);
    p->wet[0]+=p->step[0];
    p->wet[1]+=p->step[1];
    if (++p->phase!=p->stride) return;
    p->phase=0;
    const float in[2]={l,r};
    float out[2]={0};
    if (p->early>0) {
        for (unsigned ch=0;ch<2;++ch) {
            p->h.wall[ch][p->ticks%WALL_TAPS]=in[ch];
            out[ch]=p->early*(.52f*reflection(p,1-ch,0)+.31f*reflection(p,ch,1)
                             -.17f*reflection(p,1-ch,2));
        }
    }
    if (p->quality>=2 && p->late>0) {
        /* Orthogonal Householder scattering. Every delay line attenuates
         * by 60 dB per requested decay interval, independent of its length. */
        float y[4], sum=0;
        for (unsigned i=0;i<4;++i) {
            y[i]=p->ticks<p->length[i] ? 0 : p->h.room[i][p->pos[i]];
            sum+=y[i];
        }
        for (unsigned i=0;i<4;++i) {
            float drive=i<2 ? in[i] : (i==2 ? in[0]+in[1] : in[0]-in[1])*.70710678f;
            p->h.room[i][p->pos[i]]=.5f*drive+p->feedback[i]*(y[i]-.5f*sum);
            if (++p->pos[i]==p->length[i]) p->pos[i]=0;
        }
        out[0]+=p->late*(y[0]+y[2]-y[3]);
        out[1]+=p->late*(y[1]+y[2]+y[3]);
    }
    for (unsigned ch=0;ch<2;++ch)
        p->step[ch]=(out[ch]-p->wet[ch])*p->reciprocal;
    /* Keep ring alignment and the initialized-history test over long runs. */
    if (++p->ticks==WALL_TAPS*8) p->ticks-=WALL_TAPS;
}

static void tone(struct space_path *p, float *l, float *r)
{
    float g0=p->tone[0], g1=p->tone[1], g2=p->tone[2];
    if (g0==1 && g1==1 && g2==1) return;
    float xl=*l, xr=*r, lowl=xl, lowr=xr, midl=xl, midr=xr;
    follow_pair(&p->tone_lp[0][0],&p->tone_lp[1][0],&lowl,&lowr,p->cutoff[0]);
    follow_pair(&p->tone_lp[0][1],&p->tone_lp[1][1],&midl,&midr,p->cutoff[1]);
    float al=lowl*g0, ar=lowr*g0, bl=(midl-lowl)*g1, br=(midr-lowr)*g1;
    float cl=(xl-midl)*g2, cr=(xr-midr)*g2;
    *l=al+bl+cl;
    *r=ar+br+cr;
}

static void render(struct space_path *p, float *l, float *r)
{
    float mid=(*l+*r)*.5f, side=(*l-*r)*.5f;
    if (p->width_only) {
        if (p->w[0]==1) return;
        float wide=side*p->w[0];
        *l=mid+wide;
        *r=mid-wide;
        return;
    }
    float low=follow(&p->width_lp,side,p->a_width);
    float wide=low*p->w[0]+(side-low)*p->w[1];
    low=follow(&p->feed_lp,wide,p->a_feed);
    wide=low*p->feed[0]+(wide-low)*p->feed[1];
    if (p->scene.bass) wide-=follow(&p->bass_lp,wide-side,p->a_bass);
    float a=mid+wide,b=mid-wide;
    if (p->quality && p->ear_mix>0) {
        float left=ear(p,0,a),right=ear(p,1,b);
        a+=p->ear_mix*(right-a);
        b+=p->ear_mix*(left-b);
        if (++p->frames==EAR_TAPS*2) p->frames-=EAR_TAPS;
    }
    if (p->quality && (p->early>0 || (p->quality>=2 && p->late>0)))
        ambience(p,a,b);
    a=a*p->direct+p->wet[0];
    b=b*p->direct+p->wet[1];
    tone(p,&a,&b);
    *l=p->trim*a;
    *r=p->trim*b;
}

/* One path per block. The measured renderer owns its own crossfeed.
 * No transition may start while the audio task owns this span. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O2")))
#endif
void space_span(struct timbre_space *m, float samples[][2], unsigned n, float crossfeed)
{
    if (!n) return;
    float (*end)[2]=samples+n;
    if (m->measured) {
        measured_span(&m->path[0].binaural,samples,n);
        return;
    }
    if (crossfeed!=0) {
        float (*frame)[2]=samples;
        do {
            float mix=((*frame)[1]-(*frame)[0])*crossfeed;
            (*frame)[0]+=mix;
            (*frame)[1]-=mix;
        } while (++frame!=end);
    }
    struct space_path *p=&m->path[m->active];
    if (p->scene.enabled) {
        do {
            render(p,&(*samples)[0],&(*samples)[1]);
        } while (++samples!=end);
    }
}

void space_frame(struct timbre_space *m, float *l, float *r)
{
    float a=*l,b=*r;
    if (m->measured) measured_frame(&m->path[0].binaural,l,r);
    else if (m->path[m->active].scene.enabled) render(&m->path[m->active],l,r);
    if (m->remaining) {
        struct space_path *next=&m->path[1-m->active];
        if (next->scene.enabled) render(next,&a,&b);
        float t=(float)(m->fade-m->remaining)/(float)(m->fade-1);
        float blend=t*t*(3-2*t);
        *l+=blend*(a-*l);
        *r+=blend*(b-*r);
        if (!--m->remaining) m->active=1-m->active;
    }
    float x=*l<0 ? -*l : *l, y=*r<0 ? -*r : *r;
    if (x>m->peak) m->peak=x;
    if (y>m->peak) m->peak=y;
}

/* Scalar floating-point arithmetic budget, excluding branches and memory.
 * Per-frame estimate or conservative coincident room-tick estimate. */
unsigned space_ops(const struct space_path *p, bool worst)
{
    if (!p->scene.enabled) return 0;
    unsigned ops=52u+(p->scene.bass ? 4u : 0u);
    if (p->quality && p->ear_mix>0) ops+=20;
    if (p->quality && (p->early>0 || (p->quality>=2 && p->late>0))) {
        unsigned tick=6u+(p->early>0 ? 12u : 0u)+(p->quality>=2 && p->late>0 ? 36u : 0u);
        ops+=28u+(worst ? tick : (tick+p->stride-1)/p->stride);
    }
    return ops;
}
