// SPDX-License-Identifier: GPL-3.0-only
#ifndef TIMBRE_STACK_MARK_H
#define TIMBRE_STACK_MARK_H
#include <stdint.h>
#include <stdbool.h>

/* Private interval from normal.S and timbre.ld. The top 256 bytes of SRAM
 * belong to the ROM handoff and are never sampled or written here. */
enum { MARK_BASE=0x13f000, MARK_SIZE=3840, MARK_GUARD=16 };

static inline uint32_t mark_word(unsigned i)
{
    return 0x93ce5a71u ^ (i * 0x9e3779b9u);
}

static inline bool mark_seed(volatile uint32_t *base, unsigned free_bytes)
{
    if (free_bytes < MARK_GUARD || free_bytes > MARK_SIZE || free_bytes % 16)
        return false;
    for (unsigned i=0; i<free_bytes/4; ++i)
        base[i]=mark_word(i);
    return true;
}

static inline bool mark_count(const volatile uint32_t *base, unsigned limit, unsigned *untouched)
{
    if (limit < MARK_GUARD || limit > MARK_SIZE || limit % 16)
        return false;
    unsigned i=0;
    while (i < limit/4 && base[i]==mark_word(i))
        ++i;
    if (i < MARK_GUARD/4)
        return false;
    *untouched=i*4-MARK_GUARD;
    return true;
}
#endif
