// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/runtime.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "runtime line %d: %s\n", \
    __LINE__, #expr); exit(EXIT_FAILURE); } } while (0)
static struct timbre_runtime r;
static struct timbre_audio a;
static const struct timbre_profile flat = {0};
static const struct timbre_board board = {
    true, true, false, true, true, "fixture", "Melody", NULL
};
static const uint32_t rates[] = {32000,44100,48000,88200,96000,176400,192000,352800,384000};
static void discovery(void)
{
    CHECK(!timbre_connect(&r, TIMBRE_PENDING, &board, UAC1));
    CHECK(!timbre_connect(&r, TIMBRE_USB_RECOVERY, &board, UAC2));
    struct timbre_board b = board;
    b.qualified = false;
    CHECK(!timbre_connect(&r, TIMBRE_NORMAL, &b, UAC1));
    for (unsigned mode = UAC1; mode <= UAC2; ++mode) {
        b = board;
        if (mode == UAC2)
            b.serial = "abc";
        CHECK(timbre_connect(&r, TIMBRE_NORMAL, &b, (enum timbre_mode)mode));
        CHECK(r.identity.vid == 0x2972 && r.identity.pid == (mode == UAC1 ? 0x127 : 0x126));
        CHECK(r.identity.serial == b.serial);
    }
}

static void profiles(void)
{
    struct timbre_profile p = { .eq = true, .count = 1, .bands = {{ 1000, 1, 6, TIMBRE_PEAK }} };
    CHECK(!timbre_commit(&r.bank, 0, 0, &p));
    CHECK(!timbre_commit(&r.bank, 4, 0, &p));
    for (unsigned i = 1; i <= 3; ++i) {
        CHECK(timbre_commit(&r.bank, i, 0, &p));
        CHECK(!timbre_commit(&r.bank, i, 0, &flat));
    }
    struct timbre_bank saved = r.bank;
    p.bands[0].hz = NAN;
    CHECK(!timbre_commit(&r.bank, 1, 1, &p));
    p.bands[0].hz = 20000;
    p.bands[0].q = 0;
    CHECK(!timbre_commit(&r.bank, 2, 1, &p));
    p.bands[0].q = 20;
    p.count = 11;
    CHECK(!timbre_commit(&r.bank, 3, 1, &p));
    CHECK(!memcmp(&saved, &r.bank, sizeof saved));
    p.count = 1;
    CHECK(timbre_audio_open(&a, 32000, 24, &p) && a.eq_bypassed && !a.count);
    CHECK(!timbre_audio_open(&a, 44099, 24, &p));
    CHECK(!timbre_audio_open(&a, 44100, 20, &p));
}

static void pack(uint8_t *dst, int32_t value)
{
    for (unsigned i = 0; i < 4; ++i)
        dst[i] = (uint8_t)((uint32_t)value >> (8*i));
}

static struct timbre_frame sample(int32_t l, int32_t right)
{
    uint8_t bytes[8];
    pack(bytes, l);
    pack(bytes+4, right);
    CHECK(timbre_enqueue(&a, bytes, 8));
    return timbre_render(&a);
}

static void pcm(void)
{
    struct timbre_profile guard={.eq=true,.preamp_db=-12,.count=1,
                                  .bands={{18000,1,0,TIMBRE_PEAK}}};
    for (unsigned i=0;i<3;++i) {
        unsigned hz=i ? 32000u : 48000u;
        if (i==2) guard.bands[0].hz=16000;
        CHECK(timbre_audio_open(&a,hz,32,&guard) && timbre_volume(&a,0,false));
        CHECK(a.eq_bypassed==(i!=0));
        CHECK(timbre_connect(&r,TIMBRE_NORMAL,&board,UAC2));
        CHECK(timbre_commit(&r.bank,1,0,&guard));
        CHECK(timbre_start(&r,COAX,1,hz,32,1000,NULL,NULL));
        struct timbre_diagnostics d=timbre_diagnostics(&r);
        CHECK(!d.boost && d.eq_bypassed==(i!=0));
        timbre_disconnect(&r);
        struct timbre_frame out={0};
        for (unsigned j=0;j<=hz/200;++j) out=sample(100000000,-100000000);
        CHECK(abs(out.left-100000000)<128 && abs(out.right+100000000)<128);
    }
    uint8_t packet[TIMBRE_QUEUE*8] = {0};
    for (unsigned bits = 16; bits <= 32; bits += 8) {
        unsigned n = bits/8;
        CHECK(timbre_audio_open(&a, 48000, bits, &flat));
        CHECK(timbre_volume(&a, 0, false));
        CHECK(!timbre_enqueue(&a, packet, 2*n-1) && !a.used);
        CHECK(timbre_enqueue(&a, packet, TIMBRE_QUEUE*2*n));
        CHECK(!timbre_enqueue(&a, packet, 2*n) && a.used == TIMBRE_QUEUE);
        for (unsigned i = 0; i < TIMBRE_QUEUE; ++i)
            (void)timbre_render(&a);
        CHECK(a.gain == 1);
        uint8_t edge[8] = {0};
        edge[n-1] = 0x80;
        memset(edge+n, 0xff, n);
        edge[2*n-1] = 0x7f;
        CHECK(timbre_enqueue(&a, edge, 2*n));
        struct timbre_frame f = timbre_render(&a);
        CHECK(f.left == INT32_MIN && f.right == INT32_MAX - ((1 << (32-bits))-1));
        CHECK(!timbre_render(&a).right && a.underruns == 1);
        CHECK(a.overruns == 1 && a.malformed == 1);
    }
    CHECK(!timbre_volume(&a, 256, false));
    CHECK(timbre_volume(&a, 0, false));
    int32_t last = 0;
    for (unsigned i = 0; i < 240; ++i) {
        int32_t value = sample(1000000, 0).left;
        CHECK(value > last);
        last = value;
    }
    CHECK(last == 1000000);
    CHECK(sample(123456789, -123456789).left == 123456789);
    CHECK(timbre_volume(&a, 12, false));
    for (unsigned i = 0; i < 240; ++i)
        last = sample(1000000, 0).left;
    CHECK(abs(last - 501187) <= 1);
    CHECK(timbre_volume(&a, 255, false));
    for (unsigned i = 0; i < 240; ++i)
        last = sample(1000000, 0).left;
    CHECK(last == 0);
}

/* Compare both halves of retargeted ramps with a double-precision
 * Hermite basis. Alternate full sweeps and interrupted segments to
 * expose tangent discontinuities, especially at the midpoint. */
static void gain_reference(void)
{
    double worst=0, velocity=0;
    unsigned samples=0;
    for (unsigned k=0;k<sizeof rates/sizeof *rates;++k) {
        unsigned n=rates[k]/200;
        CHECK(timbre_audio_open(&a,rates[k],32,&flat));
        for (unsigned j=0;j<256;++j) {
            double start=a.gain, incoming=a.gain_slope;
            unsigned loss=(j*73u)%256u;
            CHECK(timbre_volume(&a,loss,false));
            double end=a.target, delta=end-start;
            double tangent=incoming*n;
            if (tangent*delta<=0) tangent=0;
            else if (fabs(tangent)>3*fabs(delta)) tangent=3*delta;
            CHECK(a.ramp==n && fabs((double)a.gain_slope*n-tangent)<1e-6);
            unsigned length=j%3==0 ? n : (j*197u)%n+1;
            for (unsigned i=1;i<=length;++i) {
                double t=(double)i/n, s=1-t;
                double expected=start*s*s*(1+2*t)+end*t*t*(1+2*s)+tangent*t*s*s;
                double slope=s*(6*t*delta+tangent*(1-3*t));
                double prior=a.gain;
                timbre_gain_step(&a);
                CHECK(a.gain>=fmin(prior,end) && a.gain<=fmax(prior,end));
                worst=fmax(worst,fabs(a.gain-expected));
                velocity=fmax(velocity,fabs((double)a.gain_slope*n-slope));
                ++samples;
            }
            if (length==n) CHECK(a.gain==end && a.gain_slope==0 && !a.ramp);
        }
    }
    CHECK(worst<5e-7 && velocity<2e-6);
    printf("PASS: %u gain samples, peak error %.9g, normalized slope error %.9g\n",
           samples,worst,velocity);
}

static void gain_motion(void)
{
    const int32_t level=1<<28;
    double step=0, reversal=0;
    for (unsigned k=0;k<sizeof rates/sizeof *rates;++k) {
        unsigned n=rates[k]/200;
        CHECK(timbre_audio_open(&a,rates[k],32,&flat));
        CHECK(timbre_volume(&a,0,false));
        for (unsigned j=1;j<=n;++j) {
            float previous=a.gain;
            struct timbre_frame f=sample(level,-level);
            double u=(double)j/n;
            CHECK(f.left==-f.right && a.gain>=previous && a.gain<=1);
            CHECK(fabs(a.gain-u*u*(3-2*u))<0.00001);
            if (j==1 || j==n)
                CHECK(a.gain-previous < 4.0/(n*n));
            if (rates[k]==48000 && j==1) step=a.gain;
        }
        CHECK(a.gain==1 && !a.ramp && a.gain_slope==0);
        /* A half-dB drag at 1 ms intervals, then a direction reversal.
         * Compare the initial change of slope to the linear restart. */
        float prior=0;
        for (unsigned j=1;j<=40;++j) {
            CHECK(timbre_volume(&a,j,false));
            if (j>1) CHECK(a.gain_slope==prior);
            for (unsigned t=0;t<n/5;++t) {
                float previous=a.gain;
                (void)sample(level,-level);
                CHECK(previous>=a.gain && a.gain>=a.target);
            }
            prior=a.gain_slope;
        }
        CHECK(prior<0 && timbre_volume(&a,0,false) && a.gain_slope==0);
        float before=a.gain;
        (void)sample(level,-level);
        CHECK(a.gain>=before && a.gain-before<(1-before)/(float)n);
        if (rates[k]==48000) reversal=a.gain-before;
        /* Retarget every frame, including sharp jumps and mute changes. */
        for (unsigned j=0;j<4096;++j) {
            float previous=a.gain;
            CHECK(timbre_volume(&a,(j*113)%256,j%37==0));
            (void)sample(level,-level);
            CHECK(a.gain>=fminf(previous,a.target) && a.gain<=fmaxf(previous,a.target));
        }
        CHECK(timbre_volume(&a,0,false));
        for (unsigned j=0;j<n;++j) (void)sample(level,-level);
        CHECK(a.gain==1);
        for (unsigned j=0;j<n;++j) {
            CHECK(timbre_volume(&a,j%255,true));
            (void)sample(level,-level);
            CHECK(a.ramp==n-1-j);
        }
        CHECK(a.gain==0 && a.gain_slope==0 && !a.clipped);
        CHECK(timbre_volume(&a,0,false));
        for (unsigned j=0;j<n/2;++j) (void)sample(level,-level);
        CHECK(a.gain_slope>0);
        CHECK(!timbre_render(&a).left && a.gain_slope==0 && a.gain==0);
        CHECK(a.ramp==n);
        (void)sample(level,-level);
        CHECK(a.gain>0 && a.gain<4.0/(n*n));
        timbre_flush(&a);
        CHECK(a.gain_slope==0 && !a.ramp && a.gain==0 && a.target==0);
    }
    printf("PASS: nine monotone gain ramps, first 48 kHz step %.9g, reversal %.9g\n",
           step,reversal);
}

static void coefficient_reference(void)
{
    CHECK(timbre_audio_open(&a,48000,32,&flat));
    for (unsigned v = 0; v <= 254; ++v) {
        CHECK(timbre_volume(&a,v,false));
        CHECK(fabs(a.target / pow(10, -(double)v/40) - 1) < 0.000005);
    }
    for (unsigned i = 0; i < 9; ++i) {
        const float rate = (float)rates[i];
        for (unsigned j = 0; j <= 1000; ++j) {
            float upper = fminf(20000, nextafterf(rate/2, 0));
            float hz = 20 + (upper-20)*((float)j/1000);
            float db = j % 2 ? 18 : -18;
            float q = j % 3 ? 20 : 0.1f;
            struct timbre_profile p = { .eq=true, .count=1, .preamp_db=-(float)j*0.06f,
                                        .bands={{hz,q,db,TIMBRE_PEAK}} };
            CHECK(timbre_audio_open(&a, rates[i], 32, &p) && a.count == 1);
            double g = tan(3.141592653589793 * hz / rate);
            double A = pow(10, db/40.0);
            double k = 1/(q*A);
            double d = 1+g*(g+k);
            struct timbre_filter f = a.filters[0];
            CHECK(fabs(f.a-1/d) < 1e-6 && fabs(f.b-g/d) < 1e-6);
            CHECK(fabs(f.c-g*g/d) < 1e-6 && fabs(f.mix/(k*(A*A-1))-1) < 1e-5);
            CHECK(a.preamp<=1 && a.boost<=TIMBRE_MOST_BOOST);
            for (unsigned shape=1;shape<=2;++shape) {
                p.bands[0].shape=(enum timbre_shape)shape;
                CHECK(timbre_audio_open(&a,rates[i],32,&p) && a.count==1);
                double gs=shape==1 ? g/sqrt(A) : g*sqrt(A);
                double ds=1+gs*(gs+1.0/q);
                f=a.filters[0];
                CHECK(fabs(f.a-1/ds)<1e-6 && fabs(f.b-gs/ds)<1e-6);
                CHECK(fabs(f.c-gs*gs/ds)<1e-6);
                CHECK(fabs(f.dry-(shape==1 ? 1 : A*A))<1e-5);
                CHECK(fabs(f.dry+f.low_mix-(shape==1 ? A*A : 1))<1e-5);
                CHECK(fabs(f.mix*q+f.dry-A)<1e-5);
            }
            p.bands[0].shape=(enum timbre_shape)3;
            CHECK(!timbre_audio_open(&a,rates[i],32,&p));
        }
    }
}

static void dsp(void)
{
    struct timbre_profile p = { .eq = true, .count = 1, .bands = {{ 1000, 1, 6, TIMBRE_PEAK }} };
    for (unsigned i = 0; i < 9; ++i) {
        for (int db = -12; db <= 12; db += 6) {
            p.bands[0].db = (float)db;
            CHECK(timbre_audio_open(&a, rates[i], 32, &p));
            CHECK(timbre_volume(&a, 0, false));
            double in = 0, out = 0;
            for (unsigned j = 0; j < rates[i]/10; ++j) {
                int32_t x = (int32_t)(1e8*sin(6283.185307179586*j/rates[i]));
                struct timbre_frame f = sample(x, 0);
                CHECK(!f.right && !a.fault);
                if (j >= rates[i]/20) {
                    in += (double)x*x;
                    out += (double)f.left*f.left;
                }
            }
            CHECK(fabs(10*log10(out/in)-20*log10(a.preamp)-db) < 0.01);
        }
    }
    p = (struct timbre_profile){ .spatial=true, .crossfeed=0.25f };
    CHECK(timbre_audio_open(&a, 48000, 32, &p));
    CHECK(timbre_volume(&a, 0, false));
    for (unsigned i = 0; i < 240; ++i)
        (void)sample(0,0);
    struct timbre_frame f = sample(4000,0);
    CHECK(f.left == 3000 && f.right == 1000);
    p = (struct timbre_profile){ .eq=true, .count=10 };
    for (unsigned j = 0; j < 10; ++j)
        p.bands[j] = (struct timbre_band){20,20,18,TIMBRE_PEAK};
    CHECK(timbre_audio_open(&a, 384000, 32, &p));
    CHECK(timbre_volume(&a, 0, false));
    a.preamp = 1; /* Overload it on purpose. The DAC leaves enough room. */
    for (unsigned i = 0; i < 384000; ++i)
        (void)sample((int32_t)(1e9*sin(125.66370614359*i/384000)),0);
    CHECK(a.clipped && !a.fault);
    a.filters[0].a = NAN;
    CHECK(!sample(1,2).left && a.fault && a.muted);
    CHECK(timbre_audio_open(&a, 48000, 32, &flat));
    CHECK(timbre_volume(&a, 0, false));
    a.crossfeed = NAN;
    CHECK(!sample(1,2).left && a.fault && a.muted);
}

static void lifecycle(void)
{
    uint8_t bytes[8] = {0};
    CHECK(!timbre_connect(NULL,TIMBRE_NORMAL,&board,UAC2));
    CHECK(timbre_connect(&r, TIMBRE_NORMAL, &board, UAC2));
    CHECK(!timbre_start(&r,COAX,0,48000,16,1000,NULL,NULL));
    CHECK(!timbre_start(&r,COAX,1,48000,8,1000,NULL,NULL));
    CHECK(!timbre_play(&r, bytes, 8));
    for (unsigned i = 0; i < 9; ++i)
        for (unsigned ticks = 1000; ticks <= 8000; ticks *= 8) {
            CHECK(timbre_start(&r, COAX, 1, rates[i], 32, ticks, NULL,NULL));
            unsigned frames = 0;
            for (unsigned j = 0; j < ticks; ++j)
                frames += timbre_tick_frames(&r);
            CHECK(frames == rates[i]);
            uint8_t fb[4] = {0};
            CHECK(!timbre_feedback(&r, 10, 0, fb));
            CHECK(!timbre_feedback(&r, UINT32_MAX, 1, fb));
            for (unsigned n = rates[i]-1; n <= rates[i]+1; ++n) {
                size_t width = timbre_feedback(&r, n, ticks, fb);
                CHECK(width == (ticks == 1000 ? 3u : 4u));
                uint32_t code = 0;
                for (size_t k = 0; k < width; ++k)
                    code |= (uint32_t)fb[k] << (8*k);
                double ideal = (double)n / ticks * (ticks == 1000 ? 16384 : 65536);
                CHECK(fabs(ideal-code) <= 0.5);
            }
            timbre_stop(&r);
        }
    CHECK(timbre_mic_enable(&r, true));
    CHECK(!timbre_start(&r, COAX, 1, 44100, 32, 1000, NULL,NULL));
    CHECK(timbre_mic_enable(&r,false));
    CHECK(timbre_start(&r, COAX, 1, 44100, 32, 1000, NULL,NULL));
    CHECK(!timbre_mic_enable(&r,true));
    CHECK(timbre_commit(&r.bank, 1, 0, &flat) && r.active_revision == 0);
    struct timbre_diagnostics d = timbre_diagnostics(&r);
    CHECK(d.stored_revision == 1 && !d.active_revision && d.muted);
    CHECK(timbre_volume(&r.audio, 0, false));
    pack(bytes, 123456789);
    for (unsigned i = 0; i < 300; ++i) {
        CHECK(timbre_play(&r, bytes, 8));
        struct timbre_output out = timbre_next(&r);
        CHECK(!out.dac[0] && !out.dac[1]);
        if (i == 299)
            CHECK(out.digital.left == 123456789);
    }
    CHECK(timbre_play(&r, bytes, 8));
    timbre_suspend(&r,true);
    CHECK(!timbre_next(&r).digital.left && !r.audio.used);
    timbre_suspend(&r,false);
    CHECK(r.state == IDLE && !timbre_tick_frames(&r));
    CHECK(timbre_start(&r, COAX, 1, 48000, 16, 1000, NULL,NULL));
    CHECK(r.audio.muted && r.active_revision == 1);
    r.audio.fault=true;
    CHECK(!timbre_next(&r).digital.left && r.state==AUDIO_ERROR && !r.mic);
    timbre_disconnect(&r);
    CHECK(r.state == OFFLINE && !timbre_next(&r).digital.left);
}

static void buttons(void)
{
    struct timbre_keys k = { .candidate=KEY_CHORD };
    CHECK(timbre_button(&k, 0,true,true,false) == KEY_NONE);
    CHECK(timbre_button(&k, 50,true,true,false) == KEY_NONE);
    CHECK(timbre_button(&k, 51,true,false,false) == KEY_NONE);
    CHECK(timbre_button(&k, 71,true,false,false) == KEY_NONE);
    CHECK(timbre_button(&k, 72,true,false,true) == KEY_NONE);
    CHECK(timbre_button(&k, 91,true,false,true) == KEY_NONE);
    CHECK(timbre_button(&k, 92,true,false,true) == KEY_DOWN);
    CHECK(timbre_button(&k, 100,true,false,true) == KEY_NONE);
    CHECK(timbre_button(&k, 110,false,false,false) == KEY_NONE);
    CHECK(timbre_button(&k, 140,true,true,true) == KEY_NONE);
    CHECK(timbre_button(&k, UINT32_MAX-10,true,false,false) == KEY_NONE);
    CHECK(timbre_button(&k, 10,true,false,false) == KEY_NONE);
    CHECK(timbre_button(&k, 20,true,true,false) == KEY_NONE);
    CHECK(timbre_button(&k, 40,true,true,false) == KEY_UP);
}

static void report_crc_reference(void)
{
    uint8_t payload[59], result[4];
    uint32_t seed = 75;
    for (unsigned n=0; n<2048; ++n) {
        uint32_t crc=UINT32_MAX;
        for (unsigned i=0; i<sizeof payload; ++i) {
            seed=seed*1664525u+1013904223u;
            payload[i]=(uint8_t)(seed>>24);
            crc ^= payload[i];
            for (unsigned bit=0; bit<8; ++bit)
                crc=(crc>>1)^((crc&1) ? UINT32_C(0xedb88320) : 0u);
        }
        timbre_report_crc(payload,result);
        for (unsigned i=0;i<4;++i)
            CHECK(result[i]==(uint8_t)(~crc>>(8*i)));
    }
}

int main(void)
{
    uint32_t seed=1;
    for (unsigned j=0;j<200000;++j) {
        seed=1664525u*seed+1013904223u;
        uint32_t ticks=seed>>(j%32);
        seed=1664525u*seed+1013904223u;
        uint32_t samples=seed>>((j/32)%32);
        for (unsigned fs=0;fs<2;++fs) {
            uint64_t exact=ticks ? (((uint64_t)samples<<(fs?14:16))+ticks/2)/ticks : 0;
            if (exact>(fs ? 0xffffffu : UINT32_MAX)) exact=0;
            CHECK(timbre_feedback_code(samples,ticks,fs!=0)==exact);
        }
    }
    report_crc_reference();
    discovery();
    profiles();
    pcm();
    gain_motion();
    gain_reference();
    coefficient_reference();
    dsp();
    lifecycle();
    buttons();
    printf("PASS: discovery, profiles, PCM, DSP, routing and keys (%zu-byte host runtime)\n",
           sizeof r);
    return 0;
}
