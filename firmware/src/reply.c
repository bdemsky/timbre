// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/reply.h"
#include "timbre/audio_link.h"
#include <string.h>
#ifdef __riscv
#define REPLY_CODE __attribute__((noinline,section(".text.session_setup")))
#else
#define REPLY_CODE
#endif
static void put(uint8_t *p, uint32_t x)
{
    for (unsigned i=0;i<4;i++) p[i]=(uint8_t)(x>>(8*i));
}
/* One frame: marker, nonce, part, data, CRC-16. The settings checksum grows
 * with the parts of the first pass, which spreads its cost. */
REPLY_CODE
static void prepare(struct reply *r)
{
    unsigned at=r->part*REPLY_PART;
    if (!r->passes)
        for (unsigned i=at;i<at+REPLY_PART && i<SETTINGS_BYTES-8;i++) {
            r->sum^=r->record[i];
            for (unsigned k=0;k<8;k++) r->sum=(r->sum>>1)^(r->sum&1 ? 0xedb88320u : 0);
        }
    if (at+REPLY_PART==REPLY_BYTES) {
        put(r->record+SETTINGS_BYTES-8,~r->sum);
        memcpy(r->record+SETTINGS_BYTES-4,"DONE",4);
    }
    static const uint8_t marker[4]={0x1a,0xcf,0xfc,0x1d};
    memcpy(r->frame,marker,4);
    r->frame[4]=r->nonce;
    r->frame[5]=r->part;
    memcpy(r->frame+6,r->record+at,REPLY_PART);
    uint16_t c=0xffff;
    for (unsigned i=4;i<REPLY_FRAME-2;i++) {
        c^=(uint16_t)(r->frame[i]<<8);
        for (unsigned k=0;k<8;k++) c=(uint16_t)(c&0x8000 ? c<<1^0x1021 : c<<1);
    }
    r->frame[REPLY_FRAME-2]=(uint8_t)(c>>8);
    r->frame[REPLY_FRAME-1]=(uint8_t)c;
    r->bit=0;
}
REPLY_CODE
void reply_start(struct reply *r, uint8_t nonce, uint32_t epoch)
{
    r->nonce=nonce;
    r->epoch=epoch;
    r->phase=r->clock=0;
    r->sum=UINT32_MAX;
    r->part=r->passes=0;
    prepare(r);
    r->active=true;
}
/* 0.5 ms per bit, two cycles of 4 kHz for 0 and three of 6 kHz for 1. */
REPLY_CODE
bool reply_fill(struct reply *r, uint32_t epoch, unsigned rate, int32_t *mono24, unsigned frames)
{
    if (!r->active) return false;
    if (epoch!=r->epoch || (rate!=44100 && rate!=48000)) {
        r->active=false;
        return false;
    }
    uint32_t step[2], tick;
    if (rate==48000) { step[0]=357913941u; step[1]=536870912u; tick=178956971u; }
    else { step[0]=389566194u; step[1]=584349291u; tick=194783097u; }
    for (unsigned i=0;i<frames;i++) {
        if (!r->active) { mono24[i]=0; continue; }
        unsigned one=r->frame[r->bit>>3]>>(7-(r->bit&7))&1;
        mono24[i]=link_sine(r->phase)*64; /* a quarter of full scale */
        r->phase+=step[one];
        uint32_t before=r->clock;
        r->clock+=tick;
        if (r->clock>=before || ++r->bit<8*REPLY_FRAME) continue;
        if (++r->part==REPLY_BYTES/REPLY_PART) {
            r->part=0;
            if (++r->passes==REPLY_PASSES) { r->active=false; continue; }
        }
        prepare(r);
    }
    return true;
}
