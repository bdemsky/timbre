// SPDX-License-Identifier: GPL-3.0-only
#include "usb_bus.h"
#include "cold.h"
#define SESSION_COUNTER
bool spv_cycle_begin(struct spv_cycle_clock *c, uint32_t (*read)(void))
{
    if (!c || !read)
        return false;
    *c = (struct spv_cycle_clock){.last = read()};
    for (unsigned i = 0; i < 65536; i++) {
        uint32_t now = read();
        if (now == c->last)
            continue;
        c->last = now;
        c->read = read;
        return true;
    }
    return false;
}
enum { TIMER_POLLS = 65536, DISCONNECT_US = 800, DISCONNECT_LIMIT_US = 1600 };
/* Single writer. Subtract at counter width before extending the delta. */
static inline __attribute__((always_inline)) bool accumulate(struct spv_cycle_clock *c,
                                                            uint32_t now, uint64_t *ticks)
{
    c->elapsed += (uint32_t)(now - c->last);
    c->last = now;
    *ticks = c->elapsed;
    return true;
}
/* Keep indirect callbacks and the bounded machine timer retry outside
 * the native polling path so the latter needs no register saves. */
#ifdef SESSION_COUNTER
static __attribute__((noinline)) bool alternate_time(const struct spv_bus *b, uint64_t *ticks)
#else
bool spv_time(const struct spv_bus *b, uint64_t *ticks)
#endif
{
    if (b->cycle_clock) {
        struct spv_cycle_clock *c = b->cycle_clock;
        if (!c->read)
            return false;
        return accumulate(c, c->read(), ticks);
    }
    uint32_t hi, lo, again;
    for (unsigned i = 0; i < 3; ++i) {
        if (!b->read(b->ctx, MTIME + 4, WORD, &hi) || !b->read(b->ctx, MTIME, WORD, &lo) ||
            !b->read(b->ctx, MTIME + 4, WORD, &again))
            return false;
        if (hi == again) {
            *ticks = ((uint64_t)hi << 32) | lo;
            return true;
        }
    }
    return false;
}

#ifdef SESSION_COUNTER
bool spv_time(const struct spv_bus *b, uint64_t *ticks)
{
    if (b->native_reads) {
        struct spv_cycle_clock *c = b->cycle_clock;
        /* A lost counter on the polling board must not fall through
         * to the unqualified MTIME address. */
        if (!c)
            return false;
        if (c->read == spv_machine_cycles) {
#ifdef __riscv
            return accumulate(c, load_stamp(), ticks);
#else
            return accumulate(c, spv_machine_cycles(), ticks);
#endif
        }
    }
    return alternate_time(b, ticks);
}
#endif

SPV_SETUP
bool spv_disconnected(const struct spv_bus *b)
{
    uint64_t start, now, elapsed = 0;
    if (!spv_time(b, &start))
        return false;
    for (unsigned i = 0; i < TIMER_POLLS; ++i) {
        if (!spv_time(b, &now) || now - start < elapsed)
            return false;
        elapsed = now - start;
        if (elapsed >= (uint64_t)DISCONNECT_US * b->ticks_per_us)
            return elapsed <= (uint64_t)DISCONNECT_LIMIT_US * b->ticks_per_us;
    }
    return false;
}
