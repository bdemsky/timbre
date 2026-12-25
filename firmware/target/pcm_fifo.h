// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_PCM_FIFO_H
#define TIMBRE_PCM_FIFO_H

#include "timbre/audio.h"

static inline struct timbre_frame stereo16(uint32_t pair)
{
    return (struct timbre_frame){(int32_t)(pair<<16),(int32_t)(pair & 0xffff0000u)};
}

/* Three aligned FIFO reads cover two packed frames. The output slots
 * can be disjoint when this pair crosses the queue boundary. */
#if defined(__riscv) && defined(__GNUC__)
__attribute__((always_inline))
#endif
static inline void stereo24_pair(struct timbre_frame *first, struct timbre_frame *second,
                                 uint32_t (*word)(void))
{
    uint32_t x=word();
    uint32_t y=word();
    uint32_t z=word();
    *first=(struct timbre_frame){(int32_t)(x<<8),
        (int32_t)(((x>>16)&0xff00u)|(y<<16))};
    *second=(struct timbre_frame){(int32_t)(((y>>8)&0xffff00u)|(z<<24)),
        (int32_t)(z&0xffffff00u)};
}

/* The caller owns EP7 and has reserved an unpublished packet in the
 * software queue. Keep USB word boundaries even if two packed stereo
 * frames straddle the end of that queue. PCM words are left justified. */
static inline void spv_unpack_fifo(struct timbre_frame *queue, unsigned tail,
                                   unsigned frames, unsigned bytes,
                                   uint32_t (*word)(void), uint16_t (*half)(void))
{
    if (bytes==4) {
        /* Each frame is two successive reads of the same FIFO. Keep the
         * pointer inside one queue span and consume the wrap in this call.
         * Separate full expressions fix L/R order even for volatile MMIO. */
        while (frames) {
            unsigned run=TIMBRE_QUEUE-tail;
            if (run>frames) run=frames;
            struct timbre_frame *dst=queue+tail, *end=dst+run;
            struct timbre_frame *bulk=dst+(run & ~3u);
            while (dst!=bulk) {
                int32_t l0=(int32_t)word();
                int32_t r0=(int32_t)word();
                int32_t l1=(int32_t)word();
                int32_t r1=(int32_t)word();
                dst[0]=(struct timbre_frame){l0,r0};
                dst[1]=(struct timbre_frame){l1,r1};
                int32_t l2=(int32_t)word();
                int32_t r2=(int32_t)word();
                int32_t l3=(int32_t)word();
                int32_t r3=(int32_t)word();
                dst[2]=(struct timbre_frame){l2,r2};
                dst[3]=(struct timbre_frame){l3,r3};
                dst+=4;
            }
            while (dst!=end) {
                dst->left=(int32_t)word();
                dst->right=(int32_t)word();
                ++dst;
            }
            frames-=run;
            tail=0;
        }
        return;
    }
    if (bytes==2) {
        while (frames) {
            unsigned run=TIMBRE_QUEUE-tail;
            if (run>frames) run=frames;
            struct timbre_frame *dst=queue+tail, *end=dst+run;
            struct timbre_frame *bulk=dst+(run & ~3u);
            while (dst!=bulk) {
                dst[0]=stereo16(word());
                dst[1]=stereo16(word());
                dst[2]=stereo16(word());
                dst[3]=stereo16(word());
                dst+=4;
            }
            while (dst!=end)
                *dst++=stereo16(word());
            frames-=run;
            tail=0;
        }
        return;
    }
    while (frames>=2) {
        unsigned run=TIMBRE_QUEUE-tail;
        if (run>frames) run=frames;
        run &= ~1u;
        if (!run) {
            stereo24_pair(queue+tail,queue,word);
            tail=1;
            frames-=2;
            continue;
        }
        struct timbre_frame *dst=queue+tail, *end=dst+run;
        do {
            stereo24_pair(dst,dst+1,word);
            dst+=2;
        } while (dst!=end);
        tail=(tail+run)%TIMBRE_QUEUE;
        frames-=run;
    }
    if (frames) {
        uint32_t x=word();
        uint32_t y=half();
        queue[tail]=(struct timbre_frame){(int32_t)(x<<8),
            (int32_t)(((x>>16)&0xff00u)|(y<<16))};
    }
}
#endif
