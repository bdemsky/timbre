// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/runtime.h"
#include <stdio.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do {if (!(x)) {fprintf(stderr,"space %d %s\n",__LINE__,#x);exit(1);}} while (0)
static struct timbre_space model;
static struct timbre_audio audio;
static const unsigned rates[]={32000,44100,48000,88200,96000,176400,192000,352800,384000};

static void limits(void)
{
    struct timbre_scene s=timbre_presets[7];
    CHECK(!space_open(NULL,&s,48000) && !space_open(&model,&s,384001));
    CHECK(!space_open(&model,&s,31999) && !space_open(&model,NULL,48000));
    for (unsigned n=0;n<SCENE_BYTES;++n) {
        struct timbre_scene z={0};
        ((unsigned char *)&z)[n]=255;
        CHECK(!timbre_scene_valid(&z));
    }
#define BAD(field,value) do {struct timbre_scene b=s;b.field=value;CHECK(!timbre_scene_valid(&b));} while (0)
    BAD(width_low,201); BAD(width_high,201); BAD(width_freq,0); BAD(feed_freq,0);
    BAD(feed_low,51); BAD(feed_high,51); BAD(bass,51); BAD(angle,45); BAD(depth,101);
    BAD(direct,101); BAD(early,101); BAD(late,101); BAD(trim_quarter_db,97);
    BAD(decay_10ms,9); BAD(decay_10ms,201); BAD(quality[3],4); BAD(reserved[4],1);
    BAD(target[1],25); BAD(correction[2],-25);
#undef BAD
    for (unsigned k=0;k<9;++k) {
        unsigned fs=rates[k];
        for (unsigned q=0;q<=3;++q) {
            memset(&model,0xff,sizeof model);
            memset(s.quality,(int)q,sizeof s.quality);
            s.depth=100;
            s.decay_10ms=q==2 ? 10 : 200;
            s.early=s.late=100;
            s.correction[0]=s.target[0]=24;
            s.target[2]=-24;
            CHECK(space_open(&model,&s,fs));
            struct space_path *p=&model.path[0];
            CHECK(p->quality==q && p->delay+1<EAR_TAPS && p->taps[2]<WALL_TAPS);
            CHECK(space_ops(p,true)>=space_ops(p,false));
            for (unsigned j=0;j<4;++j)
                CHECK(p->length[j]<=ROOM_TAPS && p->feedback[j]>0 && p->feedback[j]<1);
            for (unsigned i=0;i<fs/2;++i) {
                float l=i==0 ? 1 : 0, r=i==1 ? -.5f : 0;
                space_frame(&model,&l,&r);
                CHECK(isfinite(l) && isfinite(r));
            }
            space_clear(&model);
            for (unsigned i=0;i<fs/10;++i) {
                float l=0,r=0;
                space_frame(&model,&l,&r);
                CHECK(l==0 && r==0);
            }
        }
    }
}

static void switches(void)
{
    for (unsigned i=0;i<SCENE_PRESETS;++i)
        for (unsigned j=0;j<SCENE_PRESETS;++j) {
            CHECK(space_open(&model,timbre_presets+i,48000));
            struct timbre_space *other=&audio.space;
            CHECK(space_open(other,timbre_presets+j,48000));
            CHECK(space_change(&model,timbre_presets+j));
            CHECK(!space_change(&model,timbre_presets+i));
            float last=0;
            for (unsigned k=0;k<model.fade;++k) {
                float a=.1f,b=.08f,x=a,y=b;
                space_frame(other,&x,&y);
                space_frame(&model,&a,&b);
                if (k) CHECK(fabsf(last-a)<.015f);
                last=a;
                if (k+1==model.fade) CHECK(fabsf(a-x)<1e-6f && fabsf(b-y)<1e-6f);
            }
            CHECK(model.active==1 && !model.remaining && model.switches==1);
            CHECK(space_change(&model,timbre_presets+i));
            space_clear(&model);
            CHECK(model.active==0 && !model.remaining);
        }
}

static void signal_checks(void)
{
    struct timbre_scene s=timbre_presets[3];
    s.bass=s.feed_low=s.feed_high=0;
    for (unsigned w=0;w<=200;++w) {
        s.width_high=s.width_low=(uint8_t)w;
        CHECK(space_open(&model,&s,48000));
        CHECK(model.path[0].width_only);
        float a=.75f,b=-.25f;
        space_frame(&model,&a,&b);
        CHECK(fabsf(a+b-.5f)<1e-6f && fabsf(a-b-(float)w*.01f)<1e-6f);
    }
    /* A single additional effect must keep its full processing path. */
    for (unsigned i=0;i<10;++i) {
        struct timbre_scene t=s;
        switch(i) {
        case 0: t.width_low=90; break;
        case 1: t.bass=1; break;
        case 2: t.feed_high=1; break;
        case 3: t.angle=30; break;
        case 4: t.early=1; break;
        case 5: t.late=1; break;
        case 6: t.direct=99; break;
        case 7: t.trim_quarter_db=1; break;
        case 8: t.target[2]=1; break;
        default: t.correction[0]=-1; break;
        }
        CHECK(space_open(&model,&t,384000) && !model.path[0].width_only);
        CHECK(!model.path[0].scene.enabled);
        float l=.25f, q=-.5f;
        space_frame(&model,&l,&q);
        CHECK(l==.25f && q==-.5f);
        space_clear(&model);
        CHECK(!model.path[0].scene.enabled);
        CHECK(space_open(&model,&t,96000) && model.path[0].scene.enabled);
    }
    struct timbre_profile p={.scene=s};
    CHECK(timbre_audio_open(&audio,48000,32,&p));
    CHECK(timbre_volume(&audio,0,false));
    const uint8_t frame[]={0,0,0,96,0,0,0,160};
    for (unsigned i=0;i<1000;++i) {
        CHECK(timbre_enqueue(&audio,frame,8));
        struct timbre_frame out=timbre_render(&audio);
        if (i>240) CHECK(out.left==INT32_MAX && out.right==INT32_MIN);
    }
    CHECK(audio.clipped && audio.space.peak>1.49f);
    audio.space.path[0].w[0]=NAN;
    CHECK(timbre_enqueue(&audio,frame,8));
    CHECK(!timbre_render(&audio).left && audio.muted && audio.fault);
}

/* Level-matched copies of the built-in scenes, as the page and the command
 * line tool store them. */
static bool timbre_listening(unsigned preset, bool match, struct timbre_scene *out)
{
    /* Reference passage RMS at 48 kHz, rounded to 0.25 dB attenuation
     * towards -32 dBFS. Fixed trims avoid program-dependent gain pumping. */
    static const uint8_t trims[SCENE_PRESETS]={12,5,2,12,1,4,3,1};
    if (preset>=SCENE_PRESETS || !out) return false;
    *out=timbre_presets[preset];
    if (match) {
        if (!preset)
            *out=(struct timbre_scene){.enabled=1,.width_low=100,.width_high=100,
                .width_freq=20,.feed_freq=20,.direct=100,.decay_10ms=10};
        out->trim_quarter_db=trims[preset];
    }
    return true;
}

int main(int argc, char **argv)
{
    if (argc==2 && !strcmp(argv[1],"matched")) {
        for (unsigned i=0;i<SCENE_PRESETS;++i) {
            struct timbre_scene s;
            CHECK(timbre_listening(i,true,&s) && timbre_scene_valid(&s));
            CHECK(fwrite(&s,SCENE_BYTES,1,stdout)==1);
        }
        return 0;
    }
    if (argc==2 && !strcmp(argv[1],"presets"))
        return fwrite(timbre_presets,SCENE_BYTES,SCENE_PRESETS,stdout)==SCENE_PRESETS ? 0 : 1;
    if (argc==2 && !strcmp(argv[1],"budget")) {
        for (unsigned i=0;i<SCENE_PRESETS;++i)
            for (unsigned k=0;k<9;++k) {
                CHECK(space_open(&model,timbre_presets+i,rates[k]));
                struct space_path *p=&model.path[0];
                printf("%u,%u,%u,%u,%u,%zu\n",i,rates[k],p->quality,space_ops(p,false),
                       space_ops(p,true),sizeof model);
            }
        return 0;
    }
    struct timbre_scene s;
    CHECK(!timbre_listening(8,true,&s));
    CHECK(timbre_listening(0,true,&s) && s.trim_quarter_db==12);
    CHECK(timbre_listening(0,false,&s) && !s.enabled);
    limits();
    switches();
    signal_checks();
    printf("PASS: %zu-byte spatial state, 64 transitions, 201 widths, 36 rate/quality pairs\n",sizeof model);
    return 0;
}
