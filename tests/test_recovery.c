// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/recovery.h"
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>

enum { NONE, UP, DOWN, BOTH };
static unsigned long checks;

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "line %d failed: %s\n", __LINE__, #expr); \
    exit(EXIT_FAILURE); } } while (0)

static void expect(timbre_recovery *s, uint32_t t, bool valid, unsigned keys,
                   timbre_decision wanted)
{
    timbre_decision got = timbre_recovery_tick(s, t, valid, (keys & UP) != 0,
                                              (keys & DOWN) != 0);
    ++checks;
    if (got != wanted) {
        fprintf(stderr, "check %lu at %" PRIu32 " ms valid=%d keys=%u got=%d wanted=%d\n",
                checks, t, valid, keys, (int)got, (int)wanted);
        exit(EXIT_FAILURE);
    }
}

static void held_pending(timbre_recovery *s, unsigned first, unsigned last)
{
    for (unsigned t = first; t <= last; ++t)
        expect(s, t, true, BOTH, TIMBRE_PENDING);
}

static void steady_inputs(void)
{
    for (unsigned keys = NONE; keys <= BOTH; ++keys) {
        for (unsigned valid = 0; valid <= 1; ++valid) {
            timbre_recovery s;
            timbre_recovery_init(&s);
            for (unsigned t = 0; t <= 1600; ++t) {
                bool qualified = valid && keys == BOTH && t >= 750;
                expect(&s, t, valid != 0, keys, qualified ? TIMBRE_USB_RECOVERY :
                       (t >= 1500 ? TIMBRE_NORMAL : TIMBRE_PENDING));
            }
        }
    }
}

/* For uniform sampling the expected result follows directly from the first
 * sample and period. Shorten the final interval to hit the mandatory tick. */
static void sweep(void)
{
    for (unsigned first = 450; first <= 1500; ++first) {
        for (unsigned period = 1; period <= 26; ++period) {
            timbre_recovery s;
            timbre_recovery_init(&s);
            expect(&s, 449, true, BOTH, TIMBRE_PENDING);
            for (unsigned t = first; ; t += period) {
                if (t > 1500)
                    t = 1500;
                bool qualified = period <= 25 && t >= first + 300;
                expect(&s, t, true, BOTH, qualified ? TIMBRE_USB_RECOVERY :
                       (t == 1500 ? TIMBRE_NORMAL : TIMBRE_PENDING));
                if (t == 1500)
                    break;
            }
        }
    }
}

static void interruptions(void)
{
    timbre_recovery s;
    for (unsigned keys = NONE; keys <= BOTH; ++keys) {
        timbre_recovery_init(&s);
        held_pending(&s, 450, 749);
        /* Either release or an invalid bank reporting both pressed. */
        expect(&s, 750, keys != BOTH, keys, TIMBRE_PENDING);
        held_pending(&s, 751, 1050);
        expect(&s, 1051, true, BOTH, TIMBRE_USB_RECOVERY);
    }

    timbre_recovery_init(&s);
    for (unsigned t = 0; t < 470; ++t)
        expect(&s, t, true, NONE, TIMBRE_PENDING);
    held_pending(&s, 470, 479);
    expect(&s, 480, true, UP, TIMBRE_PENDING);
    expect(&s, 481, true, BOTH, TIMBRE_PENDING);
    expect(&s, 482, true, DOWN, TIMBRE_PENDING);
    held_pending(&s, 483, 782);
    expect(&s, 783, true, BOTH, TIMBRE_USB_RECOVERY);

    timbre_recovery_init(&s);
    held_pending(&s, 450, 724);
    for (unsigned i = 0; i < 500; ++i)
        expect(&s, 750, true, BOTH, TIMBRE_PENDING); /* 26 ms gap then duplicates */
    held_pending(&s, 751, 1049);
    expect(&s, 1050, true, BOTH, TIMBRE_USB_RECOVERY);
}

static void deadline_and_cycles(void)
{
    timbre_recovery a, b;
    timbre_recovery_init(&a);
    timbre_recovery_init(&b);
    held_pending(&a, 1200, 1499);
    expect(&b, 1500, false, NONE, TIMBRE_NORMAL); /* silent source */
    expect(&a, 1500, false, BOTH, TIMBRE_NORMAL);
    expect(&a, 1500, true, BOTH, TIMBRE_NORMAL);
    timbre_recovery_init(&a);
    held_pending(&a, 1200, 1499);
    expect(&a, 1501, true, BOTH, TIMBRE_NORMAL); /* missed tick */
    timbre_recovery_init(&a);
    held_pending(&a, 450, 749);
    timbre_recovery_init(&a); /* power loss mid-hold */
    held_pending(&a, 750, 1049);
    expect(&a, 1050, true, BOTH, TIMBRE_USB_RECOVERY);
    expect(&a, UINT32_MAX, false, NONE, TIMBRE_USB_RECOVERY);
    expect(&b, UINT32_MAX, true, BOTH, TIMBRE_NORMAL);
    timbre_recovery_init(&a);
    expect(&a, UINT32_MAX, true, BOTH, TIMBRE_NORMAL);
}

/* Synthetic caller. A stalled app would consume control permanently.
 * Count entries instead of hanging the test process. */
struct host { unsigned app_entries, requests, installed; };

static void dispatch(struct host *h, timbre_decision result, bool identity_ok)
{
    if (result == TIMBRE_NORMAL) {
        ++h->app_entries;
        return;
    }
    if (result == TIMBRE_USB_RECOVERY) {
        ++h->requests;
        if (identity_ok)
            ++h->installed; /* mock eligibility only */
    }
}

static void boot_order(void)
{
    for (unsigned mode = 0; mode < 3; ++mode) {
        timbre_recovery s;
        timbre_recovery_init(&s);
        struct host h = {0};
        bool held = mode != 0;
        for (unsigned t = 0; t <= 1500; t += 25) {
            timbre_decision d = timbre_recovery_tick(&s, t, true, held, held);
            dispatch(&h, d, mode == 2);
            if (h.app_entries || h.requests)
                break;
        }
        CHECK(h.app_entries == (mode == 0));
        CHECK(h.requests == held);
        CHECK(h.installed == (mode == 2));
    }
}

int main(void)
{
    steady_inputs();
    sweep();
    interruptions();
    deadline_and_cycles();
    boot_order();
    printf("PASS: %lu sample checks and 3 boot dispatch scenarios\n", checks);
    return 0;
}
