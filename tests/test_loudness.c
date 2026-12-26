// SPDX-License-Identifier: GPL-3.0-only
/* An EQ must not change how loud music is, and must not clip. */
#include "timbre/audio.h"
#include <math.h>
#include <stdio.h>
#include <string.h>
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL line %d: %s\n",__LINE__,#x); return 1; } } while (0)

static struct timbre_audio a;
static unsigned seed;
static double noise(void)
{
    seed=seed*1664525u+1013904223u;
    return (int32_t)seed/2147483648.;
}

/* Weighting of BS.1770 at 48 kHz */
struct weight { double x1,x2,y1,y2,u1,u2,v1,v2; };
static double weigh(struct weight *w,double x)
{
    double y=1.53512485958697*x-2.69169618940638*w->x1+1.19839281085285*w->x2+1.69065929318241*w->y1-.73248077421585*w->y2;
    w->x2=w->x1; w->x1=x; w->y2=w->y1; w->y1=y;
    double v=y-2*w->u1+w->u2+1.99004745483398*w->v1-.99007225036621*w->v2;
    w->u2=w->u1; w->u1=y; w->v2=w->v1; w->v1=v;
    return v;
}

/* Loudness in dB of noise with the spectrum of music. Pushed hard into a
 * limiter if loud. */
static double play(const struct timbre_profile *p,unsigned loss,bool loud)
{
    struct weight w={0};
    double b[3]={0}, tilt=0, sum=0;
    unsigned count=0;
    seed=7;
    if (!timbre_audio_open(&a,48000,32,p) || !timbre_volume(&a,loss,false)) return NAN;
    for (unsigned t=0;t<48000*8;++t) {
        double n=noise();
        b[0]=.997*b[0]+n*.099; b[1]=.963*b[1]+n*.297; b[2]=.57*b[2]+n*1.053;
        double pink=b[0]+b[1]+b[2]+n*.185;
        tilt+=.06*(pink-tilt);
        double x=loud ? pink*.6 : (.4*pink+tilt)*.04;
        x=x>.9999 ? .9999 : x<-.9999 ? -.9999 : x;
        int32_t v=(int32_t)(x*2147483647.);
        a.queue[(a.head+a.used)%TIMBRE_QUEUE]=(struct timbre_frame){v,v};
        ++a.used;
        double y=weigh(&w,timbre_render(&a).left/2147483648.);
        if (t>48000) { sum+=y*y; ++count; }
    }
    return 10*log10(sum/count);
}

static struct timbre_profile example(unsigned i)
{
    static const struct timbre_band headphone[10]={{105,.7f,7.6f,1},{98,.31f,-3.5f,0},{8089,.53f,4.7f,0},
        {5567,3.92f,-6.6f,0},{1206,2.46f,-2,0},{10000,.7f,-3.8f,2},{2218,3.75f,1.1f,0},{3206,3.51f,-1.2f,0},
        {4367,6,1.3f,0},{115,1.26f,.1f,0}};
    struct timbre_profile p={0};
    if (i<8) {
        p.genre=(uint8_t)i;
    } else if (i<16) {
        p=(struct timbre_profile){.eq=true,.count=10,.genre=(uint8_t)(i-8)};
        memcpy(p.bands,headphone,sizeof headphone);
    } else if (i==16) { /* much bass */
        p=(struct timbre_profile){.eq=true,.count=1,.bands={{120,.7f,12,TIMBRE_LOW_SHELF}}};
    } else if (i==17) { /* much treble */
        p=(struct timbre_profile){.eq=true,.count=1,.bands={{4000,.7f,9,TIMBRE_HIGH_SHELF}}};
    } else if (i==18) { /* only cuts */
        p=(struct timbre_profile){.eq=true,.count=2,.bands={{1000,.3f,-9,0},{8000,.7f,-6,2}}};
    } else { /* a narrow peak between the fixed points */
        p=(struct timbre_profile){.eq=true,.count=1,.bands={{1733,20,18,0}}};
    }
    p.preamp_db=-(float)(i%5); /* must not matter */
    return p;
}

int main(void)
{
    const struct timbre_profile flat={0};
    double plain=play(&flat,60,false), worst=0;
    for (unsigned i=0;i<20;++i) {
        struct timbre_profile p=example(i);
        double change=play(&p,60,false)-plain;
        printf("  %2u: %+.2f dB, top %.1f dB, preamp %.2f dB\n",i,change,a.boost/2.,20*log10(a.preamp));
        if (fabs(change)>worst) worst=fabs(change);
        CHECK(a.preamp<=1 && a.boost<=TIMBRE_MOST_BOOST && (a.count || (!a.boost && a.preamp==1)));
        /* Full volume, music that already touches full scale all the time */
        play(&p,0,true);
        CHECK(a.clipped<10);
    }
    CHECK(worst<1.0);
    printf("PASS: loudness within %.2f dB for 20 equalizers, almost none clipped at full volume\n",worst);

    /* A steady tone at any peak fits, at every rate. */
    const unsigned rates[]={32000,44100,48000,88200,96000,176400,192000,352800,384000};
    double highest=0;
    for (unsigned r=0;r<9;++r) for (unsigned i=0;i<20;++i) {
        struct timbre_profile p=example(i);
        CHECK(timbre_audio_open(&a,rates[r],32,&p));
        if (!a.count) { CHECK(a.preamp==1 && !a.boost); continue; }
        for (unsigned j=0;j<4000;++j) {
            double hz=10*pow(rates[r]*.0499,j/3999.), gain=a.preamp;
            for (unsigned k=0;k<a.count;++k) {
                const struct timbre_filter *f=&a.filters[k];
                double g=(double)f->b/f->a, damp=(1/(double)f->a-1)/g-g, x=tan(3.14159265358979*hz/rates[r])/g, y=1-x*x;
                gain*=hypot(f->dry*y+f->low_mix,(f->dry*damp+f->mix)*x)/hypot(y,damp*x);
            }
            if (gain>highest) highest=gain;
        }
    }
    CHECK(20*log10(highest)<-1.5);
    printf("PASS: steady tones stay %.2f dB below full scale at nine rates\n",-20*log10(highest));

    /* The boost never exceeds the volume loss, and other volumes match. */
    struct timbre_profile p=example(8);
    double top=play(&p,0,false), limit=play(&p,a.boost,false), below=play(&p,a.boost+6u,false);
    CHECK(fabs(top-limit)<.01 && fabs(limit-below-3)<.01 && a.gain<=1);

    /* Switching while music plays: no jump in level on the way, not even
     * to an EQ with a large boost. */
    double jump=0;
    for (unsigned i=1;i<20;++i) for (unsigned back=0;back<2;++back) {
        struct timbre_profile other=example(i);
        const struct timbre_profile *from=back ? &other : &flat, *to=back ? &flat : &other;
        CHECK(timbre_audio_open(&a,48000,32,from) && timbre_volume(&a,60,false));
        double low=9, high=0, first=0, last=0;
        for (unsigned t=0;t<14400;++t) {
            double phase=2*3.14159265358979*600*t/48000;
            a.queue[(a.head+a.used)%TIMBRE_QUEUE]=(struct timbre_frame){(int32_t)(5e8*sin(phase)),(int32_t)(5e8*cos(phase))};
            ++a.used;
            if (t==4800) {
                a.space.measured=true; /* the condition for a live change */
                CHECK(timbre_eq_fade(&a,to) && a.fade_left==960 && a.ramp==960);
                a.space.measured=false;
            }
            struct timbre_frame f=timbre_render(&a);
            double level=hypot(f.left,f.right)/5e8;
            if (t==4799) first=level;
            if (t>=4800) { low=fmin(low,level); high=fmax(high,level); last=level; }
        }
        jump=fmax(jump,fmax(20*log10(high/fmax(first,last)),20*log10(fmin(first,last)/low)));
    }
    CHECK(jump<1);
    printf("PASS: live changes overshoot by at most %.2f dB\n",jump);
    return 0;
}
