// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/audio_link.h"
#include <string.h>
/* Foreground work with slack at 44.1 and 48 kHz. Keep it out of the
 * instruction RAM reserved for packets and filters. */
#ifdef __riscv
#define LINK_CODE __attribute__((noinline,section(".text.session_setup")))
#else
#define LINK_CODE
#endif
/* Bits last 4 ms, 17 kHz for 0 and 18 kHz for 1. Frame: 32-bit marker,
 * length byte, then payload and CRC-16. Every nibble is an extended Hamming
 * (8,4) word. The words after the length are interleaved. */
static const uint32_t marker=0x1acffc1d;
static const int16_t quarter_sine[65]={0,804,1608,2410,3212,4011,4808,5602,6393,7179,7962,8739,
    9512,10278,11039,11793,12539,13279,14010,14732,15446,16151,16846,17530,18204,18868,19519,
    20159,20787,21403,22005,22594,23170,23731,24279,24811,25329,25832,26319,26790,27245,27683,
    28105,28510,28898,29268,29621,29956,30273,30571,30852,31113,31356,31580,31785,31971,32137,
    32285,32412,32521,32609,32678,32728,32757,32767};
LINK_CODE
int32_t link_sine(uint32_t phase)
{
    unsigned i=phase>>24, j=i&63;
    int32_t v=quarter_sine[i&64 ? 64-j : j];
    return i&128 ? -v : v;
}
/* cos and sin of one sample at 16, 17 and 18 kHz, at 48 and 44.1 kHz. */
static const float turn[2][3][2]={
    {{-0.5f,0.866025404f},{-0.608761429f,0.79335334f},{-0.707106781f,0.707106781f}},
    {{-0.650936469f,0.759132211f},{-0.752133298f,0.659011003f},{-0.838088105f,0.545534901f}}};
LINK_CODE
bool link_open(struct link *l, unsigned rate)
{
    unsigned stride=1;
    while (rate>48000 && stride<8 && !(rate&1)) { rate/=2; stride*=2; }
    if (rate!=44100 && rate!=48000) return false;
    memset(l,0,sizeof *l);
    l->stride=(uint8_t)stride;
    l->step[0]=(uint32_t)((17000ull<<32)/rate);
    l->step[1]=(uint32_t)((18000ull<<32)/rate);
    l->tick_step=(uint32_t)((1000ull<<32)/rate);
    l->slow=rate==44100;
    l->window=(uint16_t)(rate/250);
    l->nap_length=(uint16_t)(rate/25);
    l->awake_length=(uint16_t)(rate*2/5);
    return true;
}
static uint8_t word(unsigned n)
{
    unsigned a=n>>3&1, b=n>>2&1, c=n>>1&1, d=n&1;
    return (uint8_t)(n<<4 | (a^b^c)<<3 | (a^b^d)<<2 | (a^c^d)<<1 | (b^c^d));
}
LINK_CODE
static unsigned nibble(const int8_t *soft, unsigned stride)
{
    int32_t best=INT32_MIN;
    unsigned found=0;
    for (unsigned n=0;n<16;n++) {
        int32_t score=0;
        for (unsigned i=0;i<8;i++) score+=word(n)&(128u>>i) ? soft[i*stride] : -soft[i*stride];
        if (score>best) { best=score; found=n; }
    }
    return found;
}
LINK_CODE
uint16_t link_crc(const uint8_t *p, unsigned n, uint8_t first)
{
    uint16_t c=0xffff;
    for (unsigned i=0;i<=n;i++) {
        c^=(uint16_t)((i ? p[i-1] : first)<<8);
        for (unsigned k=0;k<8;k++) c=(uint16_t)(c&0x8000 ? c<<1^0x1021 : c<<1);
    }
    return c;
}
static float size(float i, float q)
{
    if (i<0) i=-i;
    if (q<0) q=-q;
    return (i>q ? i+q*.375f : q+i*.375f)*(1.f/32);
}
static unsigned decode(struct link *);
/* A quarter symbol ended. Every quarter is a candidate symbol boundary. */
LINK_CODE
static unsigned quarter(struct link *l)
{
    float t[4]={0};
    for (unsigned k=0;k<2;k++) {
        /* The filter's state relative to its last sample. Turn it back to
         * the common phase, so that four quarters add up to a symbol. */
        const float *w=turn[l->slow][k+1], *f=l->tone[k];
        float re=f[0]-w[0]*f[1], im=w[1]*f[1];
        uint32_t last=l->phase[k]-l->step[k];
        float c=(float)link_sine(last+0x40000000u)*(1.f/32768), d=(float)link_sine(last)*(1.f/32768);
        l->quarter[l->count&3][2*k]=re*c+im*d;
        l->quarter[l->count&3][2*k+1]=im*c-re*d;
    }
    memset(l->tone,0,sizeof l->tone);
    for (unsigned q=0;q<4;q++) for (unsigned k=0;k<4;k++) t[k]+=l->quarter[q][k];
    float zero=size(t[0],t[1]), one=size(t[2],t[3]);
    int32_t soft=(int32_t)((one-zero)*100/(one+zero+1));
    l->ring[l->count%LINK_RING]=(int8_t)soft;
    uint32_t now=l->count++;
    if (now<LINK_RING) return 0;
    if (l->state==4) return decode(l);
    if (l->state==0 || l->state==1) {
        int32_t score=0;
        unsigned match=0;
        for (unsigned i=0;i<32;i++) {
            int32_t v=l->ring[(now-4*(31-i))%LINK_RING];
            if (!(marker&(0x80000000u>>i))) v=-v;
            match+=v>0;
            score+=v;
        }
        if (match>=28 && score>=1000 && (!l->state || score>l->best)) {
            l->state=1; l->best=score; l->start=now+4; l->wait=0;
        } else if (l->state && ++l->wait==3) {
            l->state=2; l->bits=0; ++l->synced;
        }
        return 0;
    }
    if ((int32_t)(now-l->start)<0 || (now-l->start)&3) return 0;
    l->soft[l->bits++]=(int8_t)soft;
    if (l->state==2) {
        if (l->bits<16) return 0;
        l->length=(uint8_t)(nibble(l->soft,1)<<4 | nibble(l->soft+8,1));
        l->bits=0;
        l->state=l->length && l->length<=LINK_MAX ? 3 : 0;
        if (!l->state) ++l->rejected;
        return 0;
    }
    if (l->bits==16u*(l->length+2u)) {
        l->state=4;
        l->wait=0;
    }
    return 0;
}
/* One code word per millisecond. All at once would outlast a USB slot. */
LINK_CODE
static unsigned decode(struct link *l)
{
    unsigned words=2u*(l->length+2u), i=l->wait++;
    unsigned v=nibble(l->soft+i,words);
    if (i&1) l->data[i/2]|=(uint8_t)v;
    else l->data[i/2]=(uint8_t)(v<<4);
    if (l->wait<words) return 0;
    l->state=0;
    if (link_crc(l->data,l->length,l->length)==(l->data[l->length]<<8 | l->data[l->length+1])) return l->length;
    ++l->rejected;
    return 0;
}
static void quarter_length(struct link *l)
{
    l->left=(uint16_t)((UINT32_MAX-l->tick)/l->tick_step+1);
    l->tick+=l->left*l->tick_step;
    for (unsigned k=0;k<2;k++) l->phase[k]+=l->left*l->step[k];
}
static void wake(struct link *l)
{
    memset(l->phase,0,sizeof l->phase);
    memset(l->tone,0,sizeof l->tone);
    memset(l->quarter,0,sizeof l->quarter);
    l->tick=l->count=0;
    l->z1=l->z2=0;
    l->state=0;
    l->awake=l->awake_length;
    ++l->wakes;
    quarter_length(l);
}
/* Resonators for neighbouring tones, one multiplication per tone and sample.
 * A second difference removes most music energy below the tones. */
static inline void resonate(struct link *l, float (*f)[2], const float (*w)[2], unsigned tones,
                            const int32_t *x, unsigned gap, unsigned n)
{
    int32_t z1=l->z1, z2=l->z2;
    float a[3], b[3], c[3];
    for (unsigned k=0;k<tones;k++) { a[k]=f[k][0]; b[k]=f[k][1]; c[k]=2*w[k][0]; }
    do {
        int32_t v=(x[0]>>9)+(x[1]>>9);
        float y=(float)(v-2*z1+z2);
        z2=z1;
        z1=v;
        x+=gap;
        for (unsigned k=0;k<tones;k++) {
            float s=c[k]*a[k]-b[k]+y;
            b[k]=a[k];
            a[k]=s;
        }
    } while (--n);
    for (unsigned k=0;k<tones;k++) { f[k][0]=a[k]; f[k][1]=b[k]; }
    l->z1=z1;
    l->z2=z2;
}
/* The leading tone is 17 kHz. Music there is spread over the neighbouring
 * bins too. Several windows in a row must agree before the decoder runs. */
static void probed(struct link *l)
{
    float level[3];
    for (unsigned k=0;k<3;k++) {
        const float *w=turn[l->slow][k], *f=l->heard[k];
        level[k]=size(f[0]-w[0]*f[1],w[1]*f[1]);
    }
    memset(l->heard,0,sizeof l->heard);
    l->seen=2;
    if (level[1]>8 && level[1]>level[0]+level[2]) {
        if (++l->hits==4) { l->hits=0; l->seen=0; l->nap=0; wake(l); }
        return;
    }
    l->hits=0;
    l->seen=0;
    l->z1=l->z2=0;
    l->nap=l->nap_length;
}
LINK_CODE
unsigned link_feed(struct link *l, const int32_t *stereo, unsigned frames)
{
    unsigned found=0, step=l->stride, first=l->offset;
    /* Visit these positions now and carry the remainder to the next call. */
    if (first>=frames) { l->offset=(uint8_t)(first-frames); return 0; }
    unsigned visits=(frames-first+step-1)/step;
    l->offset=(uint8_t)(first+visits*step-frames);
    const int32_t *x=stereo+2*first;
    const float (*w)[2]=turn[l->slow];
    for (unsigned n;visits;visits-=n,x+=2*step*n) {
        n=visits;
        if (l->nap) {
            if (n>l->nap) n=l->nap;
            l->nap=(uint16_t)(l->nap-n);
        } else if (!l->awake) {
            if (l->seen<2) {
                n=1;
                ++l->seen;
                l->z2=l->z1;
                l->z1=(x[0]>>9)+(x[1]>>9);
                continue;
            }
            if (n>l->window+2u-l->seen) n=l->window+2u-l->seen;
            resonate(l,l->heard,w,3,x,2*step,n);
            l->seen=(uint16_t)(l->seen+n);
            if (l->seen==l->window+2u) probed(l);
        } else {
            unsigned done=0;
            if (n>l->left) n=l->left;
            if (l->state<2 && n>l->awake) n=l->awake;
            resonate(l,l->tone,w+1,2,x,2*step,n);
            l->left=(uint16_t)(l->left-n);
            if (!l->left) {
                done=quarter(l);
                quarter_length(l);
            }
            /* Stay awake only while a frame is arriving. */
            if (l->state<2) {
                l->awake=(uint16_t)(l->awake>n ? l->awake-n : 0);
                if (!l->awake) l->nap=l->nap_length;
            }
            if (done) { found=done; l->awake=0; l->nap=l->nap_length; }
        }
    }
    return found;
}
