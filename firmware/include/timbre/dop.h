// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_DOP_H
#define TIMBRE_DOP_H
#include "timbre/audio.h"

/* CS43131 DS1155F2 Fig. 4-28. Queue entries are left justified.
 * This policy recognizes stereo DoP64/128 with zero low padding. */
enum { DOP_CONFIRM = 16 };

__attribute__((always_inline))
static inline uint8_t dop_marker(const struct timbre_frame *f)
{
    uint32_t l=(uint32_t)f->left, r=(uint32_t)f->right;
    uint8_t m=(uint8_t)(l>>24);
    return ((m==5 || m==250) && (r>>24)==m && !((l|r)&255)) ? m : 0;
}

/* The full scan runs only for a possible start, rare in music. */
#ifdef __riscv
__attribute__((noinline, section(".text.session_setup")))
#endif
static unsigned dop_scan(const struct timbre_audio *a,unsigned n,bool *found)
{
    unsigned run=0;
    uint8_t last=0;
    for (unsigned i=0;i<a->used && i<n+DOP_CONFIRM-1;++i) {
        uint8_t m=dop_marker(a->queue+(a->head+i)%TIMBRE_QUEUE);
        run=!m ? 0 : last && (last^m)==255 ? run+1 : 1;
        last=m;
        if (run==DOP_CONFIRM) {
            *found=true;
            return i+1-run;
        }
        if (i+1-run>=n) return n;
    }
    return run<2 ? n : a->used-run;
}

/* Return the safe PCM prefix, capped at n <= used. Look beyond the
 * requested interval only to decide a candidate that began inside it.
 * Retain the longest viable suffix, including on a repeated marker. */
static inline unsigned dop_prefix(const struct timbre_audio *a,unsigned n,bool *found)
{
    *found=false;
    /* Every complete 16-frame run intersects this lattice. A run
     * continuing past n (including an unresolved suffix) must include
     * n-1. Most PCM thus needs only three left-byte checks per 48 frames.
     * A stereo marker at an interior probe needs at least one adjacent
     * complement to be part of a run. A lone final marker is ordinary PCM
     * near -27 dB far more often than the start of DoP. */
    for (unsigned end=n;end;) {
        unsigned index=(a->head+end-1)%TIMBRE_QUEUE;
        unsigned m=(uint32_t)a->queue[index].left>>24;
        if ((m==5 || m==250) && (uint32_t)a->queue[index].right>>24==m) {
            /* Left bytes alone suffice to rule out adjacent complements.
             * The full scan still verifies both channels and padding. */
            unsigned other=m^255;
            if ((end>1 && (uint32_t)a->queue[(index+TIMBRE_QUEUE-1)%TIMBRE_QUEUE].left>>24==other) ||
                (end<a->used && (uint32_t)a->queue[(index+1)%TIMBRE_QUEUE].left>>24==other))
                break;
        }
        if (end<=DOP_CONFIRM) return n;
        end-=DOP_CONFIRM;
    }
    return dop_scan(a,n,found);
}
#endif
