// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/boot.h"
#include <stdio.h>
#include <stdlib.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "boot line %d: %s\n", \
    __LINE__, #x); exit(EXIT_FAILURE); } } while (0)

struct fixture {
    uint32_t next, gap;
    unsigned samples, restores, writes, resets;
    bool silence, bad_input, bad_clock, bad_restore, rejected;
    struct timbre_reading reading;
};

static bool prepare(void *ctx)
{
    struct fixture *f = ctx;
    return !f->bad_input;
}

static bool observe(void *ctx, uint32_t end, uint32_t *ms, struct timbre_reading *s)
{
    struct fixture *f = ctx;
    CHECK(end == 1500 && !f->restores && ++f->samples <= 1501);
    *ms = f->next;
    f->next += f->gap;
    if (!f->silence)
        *s = f->reading;
    return !f->bad_clock;
}

static bool restore(void *ctx)
{
    struct fixture *f = ctx;
    ++f->restores;
    return !f->bad_restore;
}

static bool request(void *ctx)
{
    struct fixture *f = ctx;
    CHECK(f->restores == 1);
    ++f->writes;
    return !f->rejected;
}

static void reset(void *ctx)
{
    struct fixture *f = ctx;
    CHECK(f->writes == 1);
    ++f->resets;
}

static unsigned runs;
static void run(struct fixture f, enum timbre_boot_result expected)
{
    struct timbre_early_port port = { &f, prepare, observe, restore, request, reset, 8, 34, true };
    CHECK(timbre_boot(&port) == expected);
    CHECK(f.restores == 1);
    CHECK(f.writes == (unsigned)(expected == BOOT_RESET_RETURNED || expected == BOOT_REQUEST_FAILURE));
    CHECK(f.resets == (unsigned)(expected == BOOT_RESET_RETURNED));
    ++runs;
}

static void timing(void)
{
    struct timbre_timing c={UINT32_MAX-5u,24000,2,4,true};
    struct timbre_reading r={1,1,true,true,true,true};
    for (unsigned ms=0;ms<=1500;++ms) {
        uint32_t high=c.origin+ms*c.cycles_per_ms;
        CHECK(timbre_check_sample(&c,ms,high-(ms ? 4u : 0u),high,&r) && r.coherent);
        CHECK(timbre_check_sample(&c,ms,high,high+2,&r));
        CHECK(!timbre_check_sample(&c,ms,high,high+3,&r));
        if (ms) CHECK(!timbre_check_sample(&c,ms,c.origin,c.origin,&r));
    }
    CHECK(!timbre_check_sample(NULL,0,0,0,&r));
    CHECK(!timbre_check_sample(&c,0,0,0,NULL));
    c.max_skew=c.cycles_per_ms;
    CHECK(!timbre_check_sample(&c,0,c.origin,c.origin,&r));
    c.max_skew=4;
    uint32_t end=c.origin+1500u*c.cycles_per_ms;
    CHECK(timbre_check_sample(&c,1500,end-5,end,&r) && !r.coherent);
    r.coherent=true;
    CHECK(timbre_check_sample(&c,1500,end+1,end,&r) && !r.coherent);
    CHECK(!timbre_check_sample(&c,1501,end,end,&r));
    c.origin_known=false;
    CHECK(!timbre_check_sample(&c,0,c.origin,c.origin,&r));
    c.origin_known=true;
    c.cycles_per_ms=UINT32_MAX;
    CHECK(!timbre_check_sample(&c,0,c.origin,c.origin,&r));
    c.cycles_per_ms=4;
    CHECK(!timbre_check_sample(&c,0,c.origin,c.origin,&r));
    c.cycles_per_ms=0;
    CHECK(!timbre_check_sample(&c,0,c.origin,c.origin,&r));
}

int main(void)
{
    timing();
    const struct fixture good = { .gap = 25, .reading = {1,1,true,true,true,true} };
    CHECK(timbre_boot(NULL) == BOOT_PORT_INVALID);
    struct fixture f=good;
    const struct timbre_early_port valid={&f,prepare,observe,restore,request,reset,8,34,true};
#define INVALID(field,value) do { struct timbre_early_port port=valid; port.field=value; \
    CHECK(timbre_boot(&port)==BOOT_PORT_INVALID && !f.samples && !f.writes); } while (0)
    INVALID(prepare_inputs,NULL);
    INVALID(observe,NULL);
    INVALID(restore_inputs,NULL);
    INVALID(request_and_verify,NULL);
    INVALID(reset,NULL);
    INVALID(up_pad,64);
    INVALID(down_pad,64);
    INVALID(up_pad,34);
#undef INVALID
    f.bad_input=f.bad_restore=true;
    run(f,BOOT_RESTORE_FAILURE);
    run(good, BOOT_RESET_RETURNED);
#define CASE(field, value, result) do { struct fixture test = good; test.field = value; \
    run(test, result); } while (0)
    CASE(next, 1200, BOOT_RESET_RETURNED);
    CASE(next, 1500, BOOT_NORMAL);
    CASE(next, 1501, BOOT_CLOCK_FAILURE);
    CASE(gap, 0, BOOT_CLOCK_FAILURE);
    CASE(gap, 26, BOOT_CLOCK_FAILURE);
    CASE(bad_clock, true, BOOT_CLOCK_FAILURE);
    CASE(bad_input, true, BOOT_INPUT_FAILURE);
    CASE(bad_restore, true, BOOT_RESET_RETURNED);
    CASE(rejected, true, BOOT_REQUEST_FAILURE);
    CASE(silence, true, BOOT_NORMAL);
    CASE(reading.low_ok, false, BOOT_NORMAL);
    CASE(reading.high_ok, false, BOOT_NORMAL);
    CASE(reading.coherent, false, BOOT_NORMAL);
    CASE(reading.fresh, false, BOOT_NORMAL);
    CASE(reading.low, 257, BOOT_NORMAL);
    CASE(reading.high, 5, BOOT_NORMAL);
    struct fixture silent = { .gap = 1 };
    run(silent, BOOT_NORMAL);
    silent.bad_restore = true;
    run(silent, BOOT_RESTORE_FAILURE);
    printf("PASS: %u early port cases plus missing port\n", runs);
    return 0;
}
