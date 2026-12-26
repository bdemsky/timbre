// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/controls.h"
#include "timbre/stream.h"
#include "timbre/service.h"
#include <stdio.h>
#include <fenv.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr,"stream line %d: %s\n", \
    __LINE__, #x); exit(EXIT_FAILURE); } } while (0)

static struct timbre_pipe pipe_state;
static struct timbre_runtime runtime;
static struct timbre_board board = {
    .qualified = true, .coax_verified = true, .product = "test", .manufacturer = "test"
};
static struct timbre_format format = { 48000, 16, 1000, 196, 96, COAX, 1 };
static struct timbre_frame block[128];
static uint8_t data[1024];

static uint32_t open_pipe(void)
{
    return timbre_pipe_open(&pipe_state, &runtime, &format, NULL, NULL);
}

static void check_silence(void)
{
    for (unsigned i = 0; i < 48; ++i)
        CHECK(!block[i].left && !block[i].right);
}

static void trim_accuracy(void)
{
    struct timbre_editor e={0};
    timbre_editor_defaults(&e);
    unsigned samples=0;
    double peak_error=0;
    uint32_t random=123;
    for (unsigned trim=0; trim<=120; ++trim) {
        for (unsigned balance=0; balance<=24; ++balance) {
            e.listen[0].trim_tenths=(uint8_t)trim;
            e.balance=(uint8_t)balance;
            const unsigned losses[]={trim+(balance<12 ? 5*(12-balance) : 0),
                                     trim+(balance>12 ? 5*(balance-12) : 0)};
            for (unsigned pass=0; pass<2; ++pass) {
                struct timbre_frame raw[48], out[48];
                struct timbre_peaks peaks={.valid=true};
                for (unsigned i=0;i<48;++i) {
                    random=random*1664525u+1013904223u;
                    raw[i].left=(int32_t)random;
                    random=random*1664525u+1013904223u;
                    raw[i].right=(int32_t)random;
                }
                if (!pass) {
                    raw[0]=(struct timbre_frame){INT32_MIN,INT32_MAX};
                    raw[1]=(struct timbre_frame){INT32_MAX,INT32_MIN};
                    raw[2]=(struct timbre_frame){1,-1};
                }
                for (unsigned i=0;i<48;++i) {
                    uint32_t l=(uint32_t)llabs(raw[i].left), r=(uint32_t)llabs(raw[i].right);
                    if (peaks.left<l) peaks.left=l;
                    if (peaks.right<r) peaks.right=r;
                }
                memcpy(out,raw,sizeof raw);
                e.peaks[0]=e.peaks[1]=0;
                timbre_post(&e,out,48,true,&peaks);
                for (unsigned ch=0;ch<2;++ch) {
                    double scale=pow(10.0,-(double)losses[ch]/200);
                    uint32_t high=0;
                    for (unsigned i=0;i<48;++i) {
                        int32_t x=ch ? raw[i].right : raw[i].left;
                        int32_t y=ch ? out[i].right : out[i].left;
                        double err=fabs(y-x*scale);
                        CHECK(err<=1.25 && (!losses[ch] ? x==y : llabs(y)<=llabs(x)));
                        if (peak_error<err) peak_error=err;
                        if (llabs(y)>high) high=(uint32_t)llabs(y);
                        ++samples;
                    }
                    CHECK(e.peaks[ch]==high);
                }
            }
        }
    }
    /* A pending slot edit retains the outgoing trim through its fade.
     * The measured renderer owns balance internally and must bypass it here. */
    const struct timbre_frame source={INT32_MAX,INT32_MIN};
    struct timbre_frame before=source, after=source;
    e.balance=6;
    e.listen[0].trim_tenths=35;
    timbre_post(&e,&before,1,true,NULL);
    e.refresh=true;
    e.selected=2;
    e.balance=24;
    timbre_post(&e,&after,1,true,NULL);
    CHECK(after.left==before.left && after.right==before.right);
    e.refresh=false;
    after=source;
    timbre_post(&e,&after,1,true,NULL);
    CHECK(after.left==source.left && after.right!=before.right);
    e.bank[1].mode=1;
    after=source;
    timbre_post(&e,&after,1,true,NULL);
    CHECK(after.left==source.left && after.right==source.right);
    e.bank[1].mode=0;
    e.balance=6;
    e.selected=1;
    timbre_post(&e,&after,1,true,NULL);
    CHECK(after.left==before.left && after.right==before.right);
    printf("PASS: %u trim and balance samples, peak error %.6f LSB\n",samples,peak_error);
}

static void post_peaks(void)
{
    /* The cached peaks describe pre-editor PCM. Edits that change a
     * channel must take their readings from the processed samples. */
    for (unsigned mode=0; mode<4; ++mode) {
        struct timbre_editor e={0};
        timbre_editor_defaults(&e);
        e.peaks[0]=123;
        e.peaks[1]=234;
        if (mode==1) e.listen[0].trim_tenths=37;
        if (mode==2) e.balance=18;
        if (mode==3) { e.refresh=true; e.applied_left=20; }
        struct timbre_editor ref=e;
        struct timbre_frame x[]={{-1234,4567},{INT32_MIN,97},{0,-63021}};
        struct timbre_frame y[3];
        memcpy(y,x,sizeof x);
        struct timbre_peaks meter={UINT32_C(2147483648),63021,true,false,0};
        timbre_post(&e,x,3,true,&meter);
        timbre_post(&ref,y,3,true,NULL);
        CHECK(!memcmp(x,y,sizeof x) && e.frames==3);
        CHECK(e.peaks[0]==ref.peaks[0] && e.peaks[1]==ref.peaks[1]);
    }
}

/* Differential check against the per-frame path across wrap, signed
 * extremes, volume ramps, mute, unity and arbitrary intermediate gains. */
static void fast_serial(void)
{
    static struct timbre_runtime scalar;
    const unsigned rates[] = {44100,48000,88200,96000,176400,192000,352800,384000};
    const unsigned losses[] = {0,1,53,80,254};
    uint32_t seed = 1;
    for (unsigned r=0; r<sizeof rates/sizeof *rates; ++r) for (unsigned bits=16; bits<=32; bits+=8) {
        for (unsigned g=0; g<6; ++g) {
            struct timbre_audio *a=&runtime.audio;
            CHECK(timbre_audio_open(a,rates[r],bits,&(struct timbre_profile){0}));
            runtime.route=ISOLATED_SERIAL;
            runtime.state=STREAMING;
            struct timbre_pipe pipe={.epoch=1,.runtime=&runtime,.max_packet=392,.prefill=12,.primed=true};
            unsigned loss=g==5 ? 80 : losses[g];
            CHECK(timbre_volume(a,loss,g==5));
            a->head=TIMBRE_QUEUE-17;
            scalar=runtime;
            for (unsigned pass=0;pass<45;++pass) {
                for (unsigned j=0;j<48;++j) {
                    seed=seed*1664525u+1013904223u;
                    struct timbre_frame f={j || pass%3 ? (int32_t)seed : INT32_MAX,
                                           j || pass%4 ? (int32_t)~seed/2 : INT32_MIN};
                    unsigned k=(a->head+j)%TIMBRE_QUEUE;
                    a->queue[k]=scalar.audio.queue[k]=f;
                }
                a->used=scalar.audio.used=48;
                bool fixed = !a->ramp && a->gain>0 && a->gain<1;
                struct timbre_peaks meter={.valid=true};
                bool settled=!a->ramp && a->gain>0;
                CHECK(timbre_interval(&pipe,1,block,48,loss,g==5,&meter));
                CHECK(settled==meter.valid);
                if (meter.valid) {
                    uint32_t l=0,r=0;
                    for (unsigned j=0;j<48;++j) {
                        uint32_t x=(uint32_t)llabs(block[j].left);
                        uint32_t y=(uint32_t)llabs(block[j].right);
                        if (x>l) l=x;
                        if (y>r) r=y;
                    }
                    CHECK(l==meter.left && r==meter.right);
                }
                for (unsigned j=0;j<48;++j) {
                    struct timbre_frame input=scalar.audio.queue[scalar.audio.head];
                    struct timbre_frame expected=timbre_render(&scalar.audio);
                    if (fixed) {
                        CHECK(fabs((double)input.left*a->gain-block[j].left)<=1);
                        CHECK(fabs((double)input.right*a->gain-block[j].right)<=1);
                        continue;
                    }
                    CHECK(block[j].left==expected.left && block[j].right==expected.right);
                }
                CHECK(a->head==scalar.audio.head && !a->used &&
                      a->space.peak==scalar.audio.space.peak && a->gain==scalar.audio.gain);
            }
        }
    }
    memset(&runtime,0,sizeof runtime);
}

/* A flat EQ can still reserve headroom. Preserve both binary32 rounding
 * steps (preamp, then host volume), including at the signed PCM limits. */
static void flat_spans(void)
{
    static struct timbre_audio ref;
    const unsigned rates[]={44100,48000,88200,96000,176400,192000,352800,384000};
    const float losses[]={-0.1f,-9,-60};
    uint32_t seed=42;
    unsigned checked=0;
    for (unsigned r=0;r<8;++r) for (unsigned p=0;p<3;++p) {
        struct timbre_profile eq={.eq=true,.preamp_db=losses[p],.count=1,
                                  .bands={{1000,1,0,TIMBRE_PEAK}}};
        struct timbre_audio *a=&runtime.audio;
        CHECK(timbre_audio_open(a,rates[r],32,&eq) && !a->count && a->preamp<1);
        runtime.state=STREAMING;
        runtime.route=ISOLATED_SERIAL;
        struct timbre_pipe pipe={.epoch=1,.runtime=&runtime,.max_packet=392,.prefill=12,.primed=true};
        a->head=TIMBRE_QUEUE-1;
        ref=*a;
        for (unsigned pass=0;pass<480;++pass) {
            unsigned n=1+pass%48;
            unsigned loss=pass<160?37:0;
            bool mute=pass>=260 && pass<360;
            CHECK(timbre_volume(&ref,loss,mute));
            for (unsigned j=0;j<n;++j) {
                seed=1664525u*seed+1013904223u;
                unsigned k=(a->head+j)%TIMBRE_QUEUE;
                a->queue[k]=ref.queue[k]=(struct timbre_frame){
                    j?(int32_t)seed:INT32_MIN,j?(int32_t)~seed:INT32_MAX};
            }
            a->used=ref.used=n;
            struct timbre_peaks meter;
            CHECK(timbre_interval(&pipe,1,block,n,loss,mute,&meter));
            if (pass==150 || pass==255 || pass==470) CHECK(meter.valid);
            for (unsigned j=0;j<n;++j) {
                struct timbre_frame f=timbre_render(&ref);
                CHECK(f.left==block[j].left && f.right==block[j].right);
            }
            if (meter.valid) {
                uint32_t peak[2]={0};
                for (unsigned j=0;j<n;++j) {
                    uint32_t x=(uint32_t)llabs(block[j].left), y=(uint32_t)llabs(block[j].right);
                    if (peak[0]<x) peak[0]=x;
                    if (peak[1]<y) peak[1]=y;
                }
                CHECK(meter.left==peak[0] && meter.right==peak[1]);
            }
            CHECK(!a->used && a->head==ref.head && !a->fault && a->gain==ref.gain);
            CHECK(a->ramp==ref.ramp && a->space.peak==ref.space.peak && !a->clipped);
        }
        /* Sweep all volume steps without a ramp. Exercise asymmetric
         * extrema, arbitrary queue splits, optional meters and a peak
         * inherited from the previous interval. */
        for (unsigned loss=0;loss<=254;++loss) {
            unsigned n=1+loss%48;
            CHECK(timbre_volume(a,loss,false));
            while (a->ramp) timbre_gain_step(a);
            a->head=TIMBRE_QUEUE-1-loss%n;
            a->used=n;
            a->space.peak=loss%3 ? 0 : .5f;
            for (unsigned i=0;i<n;++i) {
                seed=1664525u*seed+1013904223u;
                int32_t l=(int32_t)seed;
                seed=1664525u*seed+1013904223u;
                int32_t r=(int32_t)seed;
                if (loss%4==0) l=INT32_MIN;
                if (loss%4==1) r=INT32_MAX;
                a->queue[(a->head+i)%TIMBRE_QUEUE]=(struct timbre_frame){l,r};
            }
            ref=*a;
            struct timbre_peaks meter={0};
            CHECK(timbre_interval(&pipe,1,block,n,loss,false,loss%5 ? &meter : NULL));
            uint32_t left=0,right=0;
            for (unsigned i=0;i<n;++i) {
                struct timbre_frame f=timbre_render(&ref);
                CHECK(f.left==block[i].left && f.right==block[i].right);
                uint32_t x=(uint32_t)llabs(f.left),y=(uint32_t)llabs(f.right);
                if (x>left) left=x;
                if (y>right) right=y;
                ++checked;
            }
            if (loss%5) CHECK(meter.valid && meter.left==left && meter.right==right);
            CHECK(a->space.peak==ref.space.peak && a->head==ref.head && !a->used && !a->clipped);
        }
    }
    printf("PASS: %u steady preamp frames across all attenuation steps\n",checked);
    memset(&runtime,0,sizeof runtime);
}

static void spatial_spans(void)
{
    static struct timbre_audio ref;
    const unsigned rates[]={44100,48000,88200,96000,176400,192000,352800,384000};
    struct timbre_profile eq={.eq=true,.count=10,.preamp_db=-9,.spatial=true,.crossfeed=.08f};
    for (unsigned i=0;i<10;i++)
        eq.bands[i]=(struct timbre_band){(float)(30u<<i),1,i%2?-3:3,TIMBRE_PEAK};
    uint32_t seed=13;
    double worst=0;
    for (unsigned r=0;r<8;++r) for (unsigned test=0;test<18;++test) {
        unsigned mode=test%9;
        eq.eq=test<9;
        eq.crossfeed=mode==5 ? 0 : .08f;
        struct timbre_audio *a=&runtime.audio;
        eq.scene=(struct timbre_scene){0};
        if (mode<3) {
            eq.scene=timbre_presets[3];
            eq.scene.width_high=eq.scene.width_low=(uint8_t)(100*mode);
        }
        if (mode==5) eq.scene=timbre_presets[2];
        CHECK(timbre_audio_open(a,rates[r],32,&eq));
        if (mode==3 || mode==4 || mode>=7) {
            uint8_t renderer=mode==3?M_30:mode==4?M_SPLIT:mode==7?M_3D:M_LAB24;
            struct measured_choice c={KEMAR_VERSION,renderer,100,33,90,10,5};
            a->space.measured=true;
            struct measured *m=&a->space.path[0].binaural;
            measured_open(m,rates[r],c,true,8);
            CHECK((m->mode!=0)==(rates[r]<=(mode==4?192000:96000)));
        }
        runtime.state=STREAMING;
        runtime.route=ISOLATED_SERIAL;
        struct timbre_pipe pipe={.epoch=1,.runtime=&runtime,.max_packet=392,.prefill=12,.primed=true};
        a->head=TIMBRE_QUEUE-3;
        ref=*a;
        bool metered=false;
        for (unsigned pass=0;pass<180;++pass) {
            unsigned n=pass%2?48:12;
            bool mute=pass>=75 && pass<145;
            CHECK(timbre_volume(&ref,37,mute));
            for (unsigned j=0;j<n;++j) {
                seed=1664525u*seed+1013904223u;
                unsigned k=(a->head+j)%TIMBRE_QUEUE;
                a->queue[k]=ref.queue[k]=(struct timbre_frame){(int32_t)seed/4,(int32_t)(seed<<8)/4};
            }
            a->used=ref.used=n;
            struct timbre_peaks meter;
            CHECK(timbre_interval(&pipe,1,block,n,37,mute,&meter));
            metered|=meter.valid;
            if (meter.valid) {
                uint32_t left=0,right=0;
                for (unsigned j=0;j<n;++j) {
                    uint32_t l=(uint32_t)llabs(block[j].left), h=(uint32_t)llabs(block[j].right);
                    if (l>left) left=l;
                    if (h>right) right=h;
                }
                CHECK(meter.left==left && meter.right==right);
            }
            for (unsigned j=0;j<n;++j) {
                struct timbre_frame f=timbre_render(&ref);
                double err=fmax(fabs((double)f.left-block[j].left),
                                fabs((double)f.right-block[j].right))*0x1p-31;
                /* Scenes stop above 96 kHz. The dry path rounds once instead of twice. */
                bool dry=!eq.eq && !a->space.measured && a->crossfeed==0 && !a->space.path[0].scene.enabled;
                if (dry) CHECK(llabs((long long)f.left-block[j].left)<=256 && llabs((long long)f.right-block[j].right)<=256);
                else if (!eq.eq) CHECK(f.left==block[j].left && f.right==block[j].right);
                if (err>worst) worst=err;
            }
            CHECK(!a->used && a->head==ref.head && a->gain==ref.gain && a->ramp==ref.ramp);
            if (!eq.eq) CHECK(a->space.peak==ref.space.peak && a->clipped==ref.clipped);
        }
        if (!eq.eq) CHECK(!memcmp(&a->space,&ref.space,sizeof ref.space));
        CHECK(metered && !ref.fault && !a->fault && a->space.peak>0);
    }
    printf("Spatial ten-band block vs scalar peak error %.9g FS\n",worst);
    CHECK(worst<0.00001);
    memset(&runtime,0,sizeof runtime);
}

/* A one-frame span runs only the prologue and epilogue of stereo_pair.
 * Compare every packed pipeline length with that independent recurrence,
 * retaining integrator history through successive queue wraps. */
static void paired_equivalence(void)
{
    static struct timbre_audio ref;
    struct timbre_audio *a=&runtime.audio;
    struct timbre_profile eq={.eq=true,.count=10,.preamp_db=-9};
    const unsigned rates[]={44100,48000,88200,96000,176400,192000,352800,384000};
    uint32_t seed=19;
    for (unsigned i=0;i<10;++i)
        eq.bands[i]=(struct timbre_band){(float)(20u<<i),i==0?20:1,i%2?-3:3,TIMBRE_PEAK};
    for (unsigned r=0;r<8;++r) {
        CHECK(timbre_audio_open(a,rates[r],32,&eq) && a->count==10);
        CHECK(a->leading_peaks==10);
        a->head=TIMBRE_QUEUE-5;
        a->gain=a->target=0.375f;
        a->muted=false;
        a->ramp=0;
        ref=*a;
        ref.leading_peaks=0; /* Independent per-pair dispatch. */
        for (unsigned n=1;n<=TIMBRE_EQ_SPAN;++n) {
            for (unsigned j=0;j<n;++j) {
                unsigned k=(a->head+j)%TIMBRE_QUEUE;
                seed=1664525u*seed+1013904223u;
                int32_t left=(int32_t)seed;
                seed=1664525u*seed+1013904223u;
                a->queue[k]=ref.queue[k]=(struct timbre_frame){left,(int32_t)seed};
            }
            a->used=ref.used=n;
            CHECK(timbre_eq_span(a,block,n,NULL));
            for (unsigned j=0;j<n;++j) {
                struct timbre_frame one;
                CHECK(timbre_eq_span(&ref,&one,1,NULL));
                CHECK(one.left==block[j].left && one.right==block[j].right);
            }
            CHECK(a->head==ref.head && !a->used && !ref.used && a->space.peak==ref.space.peak);
            CHECK(!memcmp(a->filters,ref.filters,sizeof a->filters));
        }
    }
    puts("PASS: 9408 ten-band frames and exact paired filter state across all rates and lengths");
}

/* An inactive shelf must not split a peak run. Compare the prefix
 * dispatch against the checked mixed path at every shelf position. */
static void peak_prefix(void)
{
    static struct timbre_audio ref;
    struct timbre_audio *a=&runtime.audio;
    struct timbre_profile eq={.eq=true,.count=10,.preamp_db=-9};
    for (unsigned cut=0;cut<10;++cut) for (unsigned skip=0;skip<2;++skip) {
        for (unsigned i=0;i<10;++i)
            eq.bands[i]=(struct timbre_band){(float)(20u<<i),1,i==cut && skip?0:i%2?-3:3,
                i==cut?(cut%2?TIMBRE_LOW_SHELF:TIMBRE_HIGH_SHELF):TIMBRE_PEAK};
        CHECK(timbre_audio_open(a,384000,32,&eq));
        CHECK(a->leading_peaks==(skip?9:cut) && a->count==10-skip);
        a->gain=a->target=0.375f;
        a->muted=false;
        a->ramp=0;
        a->used=TIMBRE_EQ_SPAN;
        for (unsigned j=0;j<a->used;++j)
            a->queue[j]=(struct timbre_frame){(int32_t)(j*43178291u),(int32_t)(j*197353321u)};
        ref=*a;
        ref.leading_peaks=0;
        struct timbre_frame expected[TIMBRE_EQ_SPAN];
        CHECK(timbre_eq_span(a,block,TIMBRE_EQ_SPAN,NULL));
        CHECK(timbre_eq_span(&ref,expected,TIMBRE_EQ_SPAN,NULL));
        CHECK(!memcmp(expected,block,sizeof expected));
        CHECK(!memcmp(a->filters,ref.filters,sizeof a->filters));
    }
}

static void eq_spans(void)
{
    static struct timbre_audio ref;
    struct timbre_profile eq={.eq=true,.count=10,.preamp_db=-9};
    for (unsigned i=0;i<10;i++)
        eq.bands[i]=(struct timbre_band){(float)(20u<<i), i==0?20:1, i%2?-3:3,
                                        i==9?TIMBRE_HIGH_SHELF:i==1?TIMBRE_LOW_SHELF:TIMBRE_PEAK};
    const unsigned rates[]={44100,48000,88200,96000,176400,192000,352800,384000};
    uint32_t seed=7;
    double worst=0;
    for (unsigned r=0;r<8;++r) {
        struct timbre_audio *a=&runtime.audio;
        CHECK(timbre_audio_open(a,rates[r],32,&eq) && a->count==10);
        runtime.state=STREAMING;
        runtime.route=ISOLATED_SERIAL;
        struct timbre_pipe pipe={.epoch=1,.runtime=&runtime,.max_packet=392,.prefill=12,.primed=true};
        a->head=TIMBRE_QUEUE-1;
        ref=*a;
        for (unsigned pass=0;pass<2400;++pass) {
            unsigned n=6*(1+pass%8);
            unsigned loss=pass<700?37:0;
            bool mute=pass>=1500 && pass<1700;
            CHECK(timbre_volume(&ref,loss,mute));
            for (unsigned j=0;j<n;++j) {
                seed=1664525u*seed+1013904223u;
                unsigned k=(a->head+j)%TIMBRE_QUEUE;
                a->queue[k]=ref.queue[k]=(struct timbre_frame){
                    j? (int32_t)seed/2: INT32_MIN,pass%3? (int32_t)~seed/2:0};
            }
            a->used=ref.used=n;
            struct timbre_peaks meter;
            CHECK(timbre_interval(&pipe,1,block,n,loss,mute,&meter));
            if (pass==600 || pass==1400) CHECK(meter.valid);
            if (meter.valid) {
                uint32_t left=0, right=0;
                for (unsigned k=0;k<n;++k) {
                    uint32_t x=(uint32_t)llabs(block[k].left);
                    uint32_t y=(uint32_t)llabs(block[k].right);
                    if (x>left) left=x;
                    if (y>right) right=y;
                }
                CHECK(meter.left==left && meter.right==right);
            }
            for (unsigned j=0;j<n;++j) {
                struct timbre_frame f=timbre_render(&ref);
                double l=fabs((double)f.left-block[j].left)*0x1p-31;
                double right=fabs((double)f.right-block[j].right)*0x1p-31;
                if (l>worst) worst=l;
                if (right>worst) worst=right;
            }
            CHECK(!a->used && a->head==ref.head && !a->fault && a->gain==ref.gain);
            CHECK(a->ramp==ref.ramp);
            if (mute && !a->ramp) {
                for (unsigned k=0;k<a->count;++k)
                    for (unsigned ch=0;ch<2;++ch)
                        CHECK(a->filters[k].s1[ch]==0 && a->filters[k].s2[ch]==0);
                if (pass==1699)
                    for (unsigned k=0;k<n;++k) CHECK(!block[k].left && !block[k].right);
            }
        }
        CHECK(!timbre_eq_span(a,block,49,NULL));
        /* Force exact endpoints and saturation through the span converter. */
        a->count=1;
        a->filters[0]=(struct timbre_filter){.a=1,.dry=1};
        a->gain=a->target=a->preamp=1;
        a->ramp=0;
        /* Every possible split of a short EQ span at queue end. Use
         * exactly representable inputs and an identity section. */
        for (unsigned n=1;n<=TIMBRE_EQ_SPAN;++n) {
            for (unsigned first=1;first<=n;++first) {
                a->head=TIMBRE_QUEUE-first;
                a->used=n;
                for (unsigned k=0;k<n;++k)
                    a->queue[(a->head+k)%TIMBRE_QUEUE]=(struct timbre_frame){
                        100+(int32_t)k,-217-(int32_t)k};
                CHECK(timbre_eq_span(a,block,n,NULL));
                CHECK(!a->used && a->head==n-first);
                for (unsigned k=0;k<n;++k)
                    CHECK(block[k].left==100+(int32_t)k && block[k].right==-217-(int32_t)k);
            }
        }
        a->used=2; a->head=0;
        a->queue[0]=(struct timbre_frame){INT32_MAX,INT32_MIN};
        a->queue[1]=(struct timbre_frame){123,-456};
        unsigned clips=a->clipped;
        struct timbre_peaks clipped={.valid=true};
        CHECK(timbre_eq_span(a,block,2,&clipped) && !clipped.valid && a->clipped==clips+1);
        CHECK(block[0].left==INT32_MAX && block[0].right==INT32_MIN);
        CHECK(block[1].left==123 && block[1].right==-456);
        CHECK(a->space.peak>=1);
        a->count=10;
        a->filters[2].mix=NAN;
        a->used=12;
        CHECK(!timbre_interval(&pipe,1,block,12,0,false,NULL));
        CHECK(a->fault && runtime.state==AUDIO_ERROR && !pipe.primed);
        for (unsigned i=0;i<12;++i) CHECK(!block[i].left && !block[i].right);
    }
    printf("Ten-band block vs scalar peak error %.9g FS\n",worst);
    CHECK(worst < 0.00001);
    memset(&runtime,0,sizeof runtime);
}

static void mute_boundary(void)
{
    const unsigned rates[]={44100,48000,88200,96000,176400,192000,352800,384000};
    for (unsigned r=0;r<8;++r) for (unsigned mode=0;mode<3;++mode)
    for (unsigned end=1;end<=48;++end) {
        struct timbre_profile eq={.eq=true,.count=1,.bands={{1000,1,mode ? -3 : 0,TIMBRE_PEAK}}};
        struct timbre_audio *a=&runtime.audio;
        CHECK(timbre_audio_open(a,rates[r],32,&eq));
        runtime.state=STREAMING;
        runtime.route=ISOLATED_SERIAL;
        struct timbre_pipe pipe={.epoch=1,.runtime=&runtime,.max_packet=392,.prefill=12,.primed=true};
        struct timbre_editor editor={0};
        timbre_editor_defaults(&editor);
        editor.balance=5;
        editor.listen[0].trim_tenths=75;
        struct timbre_editor ref=editor;
        CHECK(timbre_volume(a,20,false));
        while (a->ramp) timbre_gain_step(a);
        CHECK(timbre_volume(a,20,true));
        while (a->ramp>end) timbre_gain_step(a);
        a->used=48;
        for (unsigned i=0;i<48;++i)
            a->queue[i]=(struct timbre_frame){INT32_MAX,INT32_MIN};
        struct timbre_peaks meter={.mute_prefix=49};
        CHECK(timbre_interval(&pipe,1,block,48,20,true,&meter));
        CHECK(a->gain==0 && meter.mute_prefix==end-1);
        struct timbre_frame expected[48];
        memcpy(expected,block,sizeof expected);
        for (unsigned i=0;i<48;++i) {
            timbre_post(&ref,expected+i,1,i+1<end,NULL);
            if (i+1>=end) CHECK(!expected[i].left && !expected[i].right);
        }
        timbre_post_interval(&editor,block,48,pipe.primed && a->gain!=0,&meter);
        CHECK(!memcmp(expected,block,sizeof expected));
        CHECK(editor.frames==end-1);
        CHECK(!memcmp(editor.peaks,ref.peaks,sizeof ref.peaks));
        CHECK(timbre_interval(&pipe,1,block,48,20,true,&meter));
        CHECK(!meter.mute_prefix && !pipe.primed);
    }
    memset(&runtime,0,sizeof runtime);
    puts("PASS: 1152 final mute intervals, trim and silence");
}

static void dop_tests(void)
{
    for (unsigned hz=176400;hz<=352800;hz*=2)
    for (unsigned width=3;width<=4;++width)
    for (unsigned split=2;split<16;++split) {
        struct timbre_format f={hz,width*8,8000,392,6,ISOLATED_SERIAL,1};
        struct timbre_pipe p={0};
        CHECK(timbre_connect(&runtime,TIMBRE_NORMAL,&board,UAC2));
        uint32_t id=timbre_pipe_open(&p,&runtime,&f,NULL,NULL);
        CHECK(id);
        struct timbre_audio *a=&runtime.audio;
        p.primed=true;
        a->head=TIMBRE_QUEUE-4;
        unsigned stride=2*width;
        memset(data,0,sizeof data);
        for (unsigned i=0;i<16;++i)
            for (unsigned ch=0;ch<2;++ch) {
                uint8_t *end=data+(i+1)*stride-ch*width;
                end[-1]=((i+split)&1) ? 5 : 250;
                end[-2]=(uint8_t)(i+ch+1);
            }
        CHECK(timbre_receive(&p,id,data,split*stride));
        memset(block,1,sizeof block);
        CHECK(timbre_interval(&p,id,block,48,0,false,NULL));
        check_silence();
        CHECK(!p.dop && a->used==split && a->head==TIMBRE_QUEUE-4);
        CHECK(timbre_receive(&p,id,data+split*stride,(16-split)*stride));
        memset(block,1,sizeof block);
        if (split&1) CHECK(!timbre_fill(&p,id,block,48));
        else CHECK(timbre_interval(&p,id,block,48,0,true,NULL));
        check_silence();
        CHECK(p.dop && !p.primed && !a->used && !a->underruns);
        memset(data,1,sizeof data);
        for (unsigned i=0;i<40;++i) {
            CHECK(timbre_receive(&p,id,data,48*stride));
            CHECK(timbre_interval(&p,id,block,48,0,false,NULL));
            check_silence();
            CHECK(!a->used && !a->overruns && p.dop);
        }
        timbre_pipe_close(&p);
        /* The next track at this rate starts as DSD, any other rate as PCM. */
        CHECK(timbre_pipe_open(&p,&runtime,&f,NULL,NULL)==id+1 && p.dop && p.dop_rate==hz);
        p.dop=false;
        /* A false start waits for disambiguation and consumes no samples. */
        p.primed=true;
        a->used=6;
        memset(a->queue,0,sizeof a->queue);
        a->queue[4]=(struct timbre_frame){(int32_t)0xfa123400,(int32_t)0xfa678900};
        a->queue[5]=(struct timbre_frame){0x05123400,0x05678900};
        struct timbre_editor editor={0};
        timbre_editor_defaults(&editor);
        struct timbre_peaks meter;
        CHECK(timbre_interval(&p,id+1,block,6,0,false,&meter));
        CHECK(meter.dop_quiet);
        timbre_post_interval(&editor,block,6,true,&meter);
        CHECK(!editor.frames);
        for (unsigned i=0;i<6;++i) CHECK(!block[i].left && !block[i].right);
        CHECK(a->used==6 && !a->head && !p.dop);
        a->used=7;
        CHECK(timbre_interval(&p,id+1,block,6,0,false,&meter));
        CHECK(!meter.dop_quiet);
        CHECK(a->used==1 && a->head==6 && !p.dop);
        /* One such sample at the end of the queue is music. */
        a->head=0;
        a->used=6;
        a->queue[4]=(struct timbre_frame){0};
        CHECK(timbre_interval(&p,id+1,block,6,0,false,&meter));
        CHECK(!meter.dop_quiet && !a->used && !p.dop);
        timbre_pipe_close(&p);
    }
    puts("PASS: DoP64/128 stereo guard, every split, queue wrap, false prefix and PCM reopen");
}

/* Play the host: each key press moves its volume by one step. */
static unsigned press_all(struct timbre_editor *e, unsigned *host, unsigned step, unsigned want)
{
    unsigned presses = 0;
    for (uint32_t ms = 1; ms < 20000; ms += 10) {
        unsigned key = timbre_range_key(e, *host, true, ms);
        if (!key) continue;
        ++presses;
        unsigned moved = key == MEDIA_DOWN ? *host + step : *host > step ? *host - step : 0;
        if (step) *host = moved;
        CHECK(timbre_loss(e, *host) == want);
    }
    CHECK(!e->range_held && timbre_loss(e, *host) == want);
    return presses;
}
static void output_range(void)
{
    static const unsigned steps[] = {1, 2, 3, 5, 8, 13, 0};
    for (unsigned host = 0; host <= 200; ++host) for (unsigned k = 0; k < sizeof steps / sizeof *steps; ++k) {
        struct timbre_editor e = {0};
        unsigned slider = host, step = steps[k];
        timbre_range(&e, slider);
        CHECK(!e.range_trim && timbre_loss(&e, slider) == slider);
        /* High is 6 dB louder, so the level drops as much. */
        e.high_range = true;
        timbre_range(&e, slider);
        CHECK(timbre_loss(&e, slider) == host + 12);
        timbre_range(&e, slider);
        CHECK(timbre_loss(&e, slider) == host + 12);
        unsigned n = press_all(&e, &slider, step, host + 12);
        CHECK(step ? n && n <= 12 : n == 1);
        if (step) {
            unsigned off = slider > host + 12 ? slider - host - 12 : host + 12 - slider;
            CHECK(off <= step / 2 + 1);
        }
        /* From here the slider never moves the level the wrong way, never
         * leaps, and reaches everything High offers. */
        struct timbre_editor up = e;
        unsigned last = timbre_loss(&up, slider);
        for (unsigned at = slider; at--;) {
            unsigned now = timbre_loss(&up, at);
            CHECK(now <= last && last - now <= 13);
            last = now;
        }
        if (slider) CHECK(last == 0);
        up = e; last = timbre_loss(&up, slider);
        for (unsigned at = slider; at < 254;) {
            unsigned now = timbre_loss(&up, ++at);
            CHECK(now >= last && now - last <= 13);
            last = now;
        }
        /* Back to Low at the same level, as far as Low goes. */
        unsigned level = timbre_loss(&e, slider), want = level > 12 ? level - 12 : 0;
        e.high_range = false;
        timbre_range(&e, slider);
        CHECK(timbre_loss(&e, slider) == want);
        press_all(&e, &slider, step, want);
    }
    /* No presses while muted or paused. The listener's own move ends it. */
    struct timbre_editor e = {.high_range = true};
    timbre_range(&e, 40);
    for (uint32_t ms = 1; ms < 5000; ms += 10) CHECK(!timbre_range_key(&e, 40, false, ms));
    CHECK(e.range_held && timbre_loss(&e, 60) == 72 && !e.range_held);
    e = (struct timbre_editor){.high_range = true};
    timbre_range(&e, 40);
    uint32_t ms = 1;
    while (timbre_range_key(&e, 40, true, ms) != MEDIA_DOWN) ms += 10;
    CHECK(timbre_loss(&e, 110) == 122 && !e.range_held);
    /* Switched at the very top: lower the slider once to make room. */
    e = (struct timbre_editor){.high_range = true};
    timbre_range(&e, 0);
    CHECK(timbre_loss(&e, 0) == 12 && timbre_loss(&e, 12) == 24 && timbre_loss(&e, 0) == 0);
    puts("PASS: output range keeps the level and follows the host volume");
}
/* Subnormal numbers slow the target's FPU enough to lose USB packets. The
 * decay after the music stops must not reach them in any filter or scene. */
static void silent_tails(void)
{
    unsigned bad=0;
    struct timbre_audio *a=&runtime.audio;
    struct timbre_profile eq={.eq=true,.count=10,.preamp_db=-12};
    for (unsigned i=0;i<10;++i)
        eq.bands[i]=(struct timbre_band){(float)(20u<<i),i==0?.7f:1.4f,i%2?-5:5,
            i==0 ? TIMBRE_LOW_SHELF : i==9 ? TIMBRE_HIGH_SHELF : TIMBRE_PEAK};
    for (unsigned r=0;r<3;++r) for (unsigned mode=0;mode<=(r==2 ? 0 : SCENE_PRESETS+M_VIRTUAL);++mode) {
        const unsigned hz=r==2 ? 384000 : r ? 96000 : 48000;
        CHECK(timbre_audio_open(a,hz,32,&eq));
        a->gain=a->target=.25f;
        a->muted=false;
        a->ramp=0;
        if (mode<SCENE_PRESETS) CHECK(space_open(&a->space,timbre_presets+mode,hz));
        else if (mode>SCENE_PRESETS) {
            struct measured_choice c={1,(uint8_t)(mode-SCENE_PRESETS),100,0,100,100,100};
            if (c.mode==M_DRY) c.strength=0;
            CHECK(measured_valid(c));
            measured_open(&a->space.path[0].binaural,hz,c,false,0);
            a->space.measured=true;
        }
        unsigned slow=0;
        for (unsigned n=0;n<4*hz;n+=6) {
            for (unsigned j=0;j<6;++j) {
                int32_t v=n<hz/8 ? (int32_t)((n+j)*2654435761u)/4 : 0;
                a->queue[(a->head+j)%TIMBRE_QUEUE]=(struct timbre_frame){v,v/3};
            }
            a->used=6;
            feclearexcept(FE_ALL_EXCEPT);
            CHECK(timbre_eq_span(a,block,6,NULL));
            if (n>=hz/8 && fetestexcept(FE_UNDERFLOW)) ++slow;
        }
        for (unsigned j=0;j<6;++j) CHECK(!block[j].left && !block[j].right);
        if (slow) { fprintf(stderr,"mode %u rate %u: %u slow blocks\n",mode,hz,slow); ++bad; }
    }
    CHECK(!bad);
    printf("PASS: no subnormal numbers after the music stops, in any scene or room\n");
}
/* A preset adds three filters after the user's bands and only cuts. Its
 * shape follows ten-band tunings within 0.75 dB, apart from the level. */
static void preset_filters(void)
{
    static const uint16_t hz[10]={32,64,125,250,500,1000,2000,4000,8000,16000};
    static const uint8_t cuts[TIMBRE_GENRES][10]={
        {5,2,1,2,4,3,2,3,2,1}, {3,2,3,5,4,2,1,2,3,2}, {4,2,1,4,5,3,1,2,2,4}, {1,1,3,6,7,6,4,3,1,2},
        {2,1,2,4,3,1,2,4,5,4}, {3,3,3,2,2,2,3,4,3,2}, {1,1,2,5,7,5,3,2,4,5}};
    static struct timbre_audio a, b;
    static const uint32_t rates[]={32000,44100,48000,88200,96000,176400,192000,352800,384000};
    for (unsigned id=1; id<=TIMBRE_GENRES; ++id) {
        struct timbre_profile want={.eq=true,.count=10}, preset={.genre=(uint8_t)id}, own={.eq=true,.preamp_db=-6};
        for (unsigned i=0;i<10;++i) want.bands[i]=(struct timbre_band){hz[i],1.3f,-.5f*cuts[id-1][i],TIMBRE_PEAK};
        double error[40], mean=0;
        CHECK(timbre_audio_open(&a,48000,16,&want) && timbre_audio_open(&b,48000,16,&preset) && b.count==3 && b.preamp==1);
        for (unsigned i=0;i<40;++i) {
            double w=tan(3.14159265358979*25*pow(700,i/39.)/48000), db[2];
            for (unsigned k=0;k<2;++k) {
                const struct timbre_audio *v=k ? &b : &a;
                db[k]=0;
                for (unsigned j=0;j<v->count;++j) {
                    const struct timbre_filter *f=&v->filters[j];
                    double g=(double)f->c/(double)f->b, q=(1/(double)f->a-1)/g-g, x=w/g;
                    double re=1-x*x, im=q*x;
                    db[k]+=20*log10(hypot((double)f->dry*re+(double)f->low_mix,(double)f->dry*im+(double)f->mix*x)/hypot(re,im));
                }
            }
            CHECK(db[1]<=1e-4);
            mean+=(error[i]=db[1]-db[0])/40;
        }
        for (unsigned i=0;i<40;++i) CHECK(fabs(error[i]-mean)<.75);
        for (unsigned r=0;r<sizeof rates/sizeof *rates;++r)
            for (own.count=0;own.count<=TIMBRE_BANDS;++own.count) {
                if (own.count) own.bands[own.count-1]=(struct timbre_band){100.f*(float)own.count,1,3,own.count%3 ? TIMBRE_PEAK : TIMBRE_LOW_SHELF};
                bool room=rates[r]<=192000 || own.count<=7;
                own.genre=0;
                CHECK(timbre_audio_open(&a,rates[r],32,&own));
                own.genre=(uint8_t)id;
                CHECK(timbre_audio_open(&b,rates[r],32,&own) && a.count==own.count && b.count==own.count+(room ? 3 : 0));
                CHECK(a.preamp==b.preamp && !memcmp(a.filters,b.filters,own.count*sizeof *a.filters));
            }
    }
    struct timbre_profile bad={.genre=TIMBRE_GENRES+1};
    CHECK(!timbre_audio_open(&a,48000,16,&bad));
}

int main(void)
{
    preset_filters();
    silent_tails();
    output_range();
    dop_tests();
    mute_boundary();
    flat_spans();
    paired_equivalence();
    peak_prefix();
    eq_spans();
    spatial_spans();
    post_peaks();
    trim_accuracy();
    fast_serial();
    CHECK(timbre_connect(&runtime, TIMBRE_NORMAL, &board, UAC2));
    format.max_packet = 192;
    CHECK(!open_pipe());
    format.max_packet = 196;
    format.prefill = TIMBRE_QUEUE;
    CHECK(!open_pipe());
    format.prefill = 96;
    uint32_t id = open_pipe();
    CHECK(id && !open_pipe());
    CHECK(timbre_volume(&runtime.audio, 0, false));
    memset(data, 1, sizeof data);
    memset(block, 1, sizeof block);
    CHECK(!timbre_receive(&pipe_state, id, data, 200));
    CHECK(!timbre_receive(&pipe_state, id, data, 191));
    CHECK(timbre_receive(&pipe_state, id, data, 192));
    CHECK(!timbre_fill(&pipe_state, id, block, 48));
    check_silence();
    CHECK(runtime.audio.used == 48);
    for (unsigned i = 0; i < 5000; ++i) {
        CHECK(timbre_receive(&pipe_state, id, data, 192));
        CHECK(timbre_fill(&pipe_state, id, block, 48));
        CHECK(runtime.audio.used == 48);
        if (i >= 5)
            CHECK(block[0].left == 0x01010000 && block[47].right == 0x01010000);
    }
    CHECK(!timbre_fill(&pipe_state, id, block, 64));
    CHECK(block[47].left && !block[48].left && !block[63].right);
    CHECK(runtime.audio.underruns == 1 && !pipe_state.primed);
    CHECK(timbre_receive(&pipe_state, id, data, 192));
    CHECK(!timbre_fill(&pipe_state, id, block, 48));
    check_silence();
    timbre_pipe_close(&pipe_state);
    format = (struct timbre_format){384000, 32, 1000, 1023, 96, COAX, 1};
    CHECK(!open_pipe());
    format.ticks = 8000;
    format.max_packet = 392;
    uint32_t next = open_pipe();
    CHECK(next && next != id && runtime.audio.muted && !runtime.audio.used);
    CHECK(!timbre_receive(&pipe_state, id, data, 384));
    CHECK(timbre_receive(&pipe_state, next, data, 384));
    CHECK(!timbre_fill(&pipe_state, id, block, 48));
    check_silence();
    CHECK(runtime.audio.used == 48);
    timbre_suspend(&runtime, true);
    CHECK(!timbre_receive(&pipe_state, next, data, 384));
    timbre_pipe_close(&pipe_state);
    timbre_suspend(&runtime, false);
    pipe_state.epoch = UINT32_MAX;
    CHECK(!open_pipe());
    puts("PASS: 5000 service intervals, underrun and stale transfers");
    return 0;
}
