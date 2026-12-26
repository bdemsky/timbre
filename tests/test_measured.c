// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/measured.h"
#include "timbre/audio.h"
#include "timbre/space.h"
#include "timbre/kemar.h"
#include "timbre/lab_data.h"
#include <math.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#define CHECK(v)                                                                                   \
    do {                                                                                           \
        if (!(v)) {                                                                                \
            fprintf(stderr, "measured line %d\n", __LINE__);                                       \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)
static struct measured m;
static struct measured_choice preset(unsigned mode)
{
    return (struct measured_choice){1, (uint8_t)mode, mode <= M_DRY ? 0 : 100, 0, 100, 100, 100};
}
/* Independent shift-register oracle. No circular addressing, duplication or
 * phase counter reset. Go past the native-rate frame rollover at 7268. */
static float shift_dot(float *history, unsigned n, const float *weights, float sample)
{
    memmove(history + 1, history, (n - 1) * sizeof(float));
    history[0] = sample;
    float sum = 0;
    for (unsigned k = 0; k < n; ++k)
        sum += history[k] * weights[k];
    return sum;
}

static void check_history(unsigned rate)
{
    float fir[2][96] = {{0}}, up[2][23] = {{0}}, down[2][23] = {{0}};
    float native[2][79] = {{0}}, dry[2][29] = {{0}};
    bool high = rate > 48000;
    unsigned row = rate == 48000 || rate == 96000;
    uint32_t seed = 123;
    memset(&m, 0xff, sizeof m);
    measured_open(&m, rate, preset(M_30), true, 12);
    for (unsigned angle = 0; angle < 2; ++angle)
        for (unsigned i = 0; i < 16; ++i) {
            unsigned lag = (reflections[angle][i].delay * m.hz + 24000) / 48000 + 28;
            CHECK(lag <= 928 && m.delay.wall_lag[angle][i] == lag);
        }
    for (unsigned j = 0; j < 8193; ++j) {
        float input[2], y[2] = {0};
        for (unsigned i = 0; i < 2; ++i) {
            seed = seed * 1664525u + 1013904223u;
            input[i] = (float)(int32_t)seed * 0x1p-38f;
            memmove(native[i]+1, native[i], 78 * sizeof(float));
            native[i][0] = input[i];
            float x = high ? shift_dot(down[i], 23, half, input[i]) : input[i];
            if (!high || !(j & 1)) {
                memmove(dry[i]+1, dry[i], 28 * sizeof(float));
                dry[i][0] = x;
            }
        }
        if (!high || !(j & 1)) {
            float a = dry[0][0], b = dry[1][0];
            float mid = shift_dot(fir[0], 96, bank[row][2], .5f*(a+b));
            float side = shift_dot(fir[1], 96, bank[row][3], .5f*(a-b));
            y[0] = mid + side;
            y[1] = mid - side;
            if (high && j >= 56) {
                y[0] -= dry[0][28];
                y[1] -= dry[1][28];
            }
        }
        if (high)
            for (unsigned i = 0; i < 2; ++i)
                y[i] = native[i][78] + 2*shift_dot(up[i], 23, half, y[i]);
        measured_frame(&m, input, input+1);
        /* Clang can contract the oracle and streaming loops differently. */
        CHECK(fabsf(input[0]-y[0]) < 3e-8f && fabsf(input[1]-y[1]) < 3e-8f);
    }
}
static void run(unsigned rate, unsigned mode)
{
    memset(&m, 0xff, sizeof m);
    measured_open(&m, rate, preset(mode), true, 12);
    m.feed = 3;
    m.depth = 100;
    m.room = 100;
    for (unsigned i = 0; i < rate / 4; ++i) {
        float l = 1, r = -1;
        measured_frame(&m, &l, &r);
        CHECK(isfinite(l) && isfinite(r) && fabsf(l) <= .981f && fabsf(r) <= .981f);
    }
    unsigned attacks = m.attacks;
    measured_clear(&m);
    CHECK(m.attacks == attacks && m.gain == 1 && m.blend == 1);
    CHECK(m.feed == 3 && m.depth == 100 && m.room == 100);
    static struct measured fresh;
    measured_open(&fresh, rate, preset(mode), true, 12);
    fresh.feed = 3;
    fresh.depth = fresh.room = 100;
    for (unsigned i = 0; i < 2500; ++i) {
        float l = 0, r = 0;
        measured_frame(&m, &l, &r);
        CHECK(l == 0 && r == 0);
    }
    measured_clear(&m);
    for (unsigned i = 0; i < 2048; ++i) {
        float l = i % 29 == 0 ? .75f : 0, r = i % 43 == 0 ? -.5f : 0;
        float x = l, y = r;
        measured_frame(&m, &l, &r);
        measured_frame(&fresh, &x, &y);
        CHECK(l == x && r == y);
    }
}
/* Changing only the virtual room must be indistinguishable from a
 * renderer-only edit, even with long-lived bass history in both ears. */
static void shared_correction(unsigned rate)
{
    static struct timbre_audio a,control;
    struct timbre_profile eq={.eq=true,.count=10,.preamp_db=-8};
    for (unsigned i=0;i<10;++i)
        eq.bands[i]=(struct timbre_band){(float)(20u<<i),i ? 1 : 18,i%2 ? -4 : 2,
                                         i==8 ? TIMBRE_LOW_SHELF : i==9 ? TIMBRE_HIGH_SHELF : TIMBRE_PEAK};
    CHECK(timbre_audio_open(&a,rate,32,&eq));
    a.space.measured=true;
    measured_open(&a.space.path[0].binaural,rate,preset(M_DRY),true,12);
    a.gain=a.target=.5f;
    a.muted=false;
    a.head=TIMBRE_QUEUE-2;
    control=a;
    const unsigned modes[]={M_DRY,M_30,M_3D,M_DRY};
    uint32_t seed=91;
    for (unsigned mode=0;mode<4;++mode) {
        if (mode) {
            CHECK(measured_change(&a.space.path[0].binaural,preset(modes[mode]),true));
            CHECK(measured_change(&control.space.path[0].binaural,preset(modes[mode]),true));
            CHECK(a.correction_valid && timbre_eq_fade(&a,&eq) && !a.fade_left);
            CHECK(a.correction_valid && !a.previous_count);
            CHECK(!memcmp(a.filters,control.filters,sizeof a.filters));
        }
        for (unsigned pass=0;pass<48;++pass) {
            for (unsigned i=0;i<48;++i) {
                seed=1664525u*seed+1013904223u;
                unsigned k=(a.head+i)%TIMBRE_QUEUE;
                a.queue[k]=control.queue[k]=(struct timbre_frame){(int32_t)seed/4,(int32_t)~seed/3};
            }
            a.used=control.used=48;
            struct timbre_frame actual[48],expected[48];
            CHECK(timbre_eq_span(&a,actual,48,NULL));
            CHECK(timbre_eq_span(&control,expected,48,NULL));
            CHECK(!memcmp(actual,expected,sizeof actual));
        }
        CHECK(a.filters[0].s2[0]!=0 && a.filters[0].s2[1]!=0);
    }
    for (unsigned edit=0;edit<6;++edit) {
        struct timbre_profile changed=eq;
        switch (edit) {
        case 0: changed.bands[9].db+=1; break;
        case 1: changed.bands[0].q-=1; break;
        case 2: changed.bands[4].hz+=1; break;
        case 3: changed.bands[8].shape=TIMBRE_HIGH_SHELF; break;
        case 4: changed.count--; break;
        default: changed.genre=2; break;
        }
        a=control;
        CHECK(timbre_eq_fade(&a,&changed) && a.fade_left==rate/50);
        CHECK(a.correction_valid);
        CHECK(!memcmp(a.outgoing,control.filters,sizeof a.outgoing));
        timbre_flush(&a);
        CHECK(!a.fade_left && a.correction_valid);
        CHECK(timbre_eq_fade(&a,&changed) && !a.fade_left && a.correction_valid);
        CHECK(timbre_eq_fade(&a,&eq) && a.fade_left==rate/50);
    }
}
static void eq_transition(unsigned rate)
{
    static struct timbre_audio a;
    struct timbre_profile p = {.eq = true};
    CHECK(timbre_audio_open(&a, rate, 16, &p));
    a.space.measured = true;
    measured_open(&a.space.path[0].binaural, rate, preset(M_DRY), true, 12);
    /* A constant input. The shelf lowers it, the rest of the EQ does not. */
    CHECK(timbre_volume(&a, TIMBRE_MOST_BOOST, false));
    while (a.ramp) timbre_gain_step(&a);
    p.count = 1;
    p.bands[0] = (struct timbre_band){400, .7f, -6, TIMBRE_LOW_SHELF};
    CHECK(timbre_eq_fade(&a, &p) && !timbre_eq_fade(&a, &p));
    int32_t previous = INT32_MAX;
    for (unsigned i = 0; i < rate / 5; ++i) {
        const uint8_t x[] = {0, 32, 0, 32};
        CHECK(timbre_enqueue(&a, x, sizeof x));
        struct timbre_frame frame = timbre_render(&a);
        if (i >= a.space.path[0].binaural.latency) {
            CHECK(frame.left == frame.right && frame.left > 0);
            CHECK(previous == INT32_MAX || abs(frame.left - previous) < 200000);
            previous = frame.left;
        }
    }
    double want = 0x20000000 * pow(10, -.3) * a.preamp * a.gain;
    CHECK(!a.fade_left && fabs(previous / want - 1) < .001);
    CHECK(timbre_eq_fade(&a, &p));
    timbre_flush(&a);
    CHECK(!a.fade_left);
}
/* The block path must blend like the scalar path, from any span length,
 * also when the fade ends or the sound is muted inside a span. */
static void eq_transition_span(unsigned rate)
{
    static struct timbre_audio a, ref, control;
    struct timbre_profile p = {.eq = true, .count = 10, .preamp_db = -8};
    for (unsigned i = 0; i < 10; ++i)
        p.bands[i] = (struct timbre_band){(float)(25u << i), 1, i % 2 ? -4 : 3,
                                          i == 0 ? TIMBRE_LOW_SHELF : i == 5 ? TIMBRE_HIGH_SHELF : TIMBRE_PEAK};
    p.bands[9].hz = 15000;
    CHECK(timbre_audio_open(&a, rate, 32, &p));
    a.space.measured = true;
    measured_open(&a.space.path[0].binaural, rate, preset(M_3D), true, 12);
    a.gain = a.target = .5f;
    a.attenuation = 12;
    a.muted = false;
    a.head = TIMBRE_QUEUE - 5;
    uint32_t seed = 7;
    ref = a;
    unsigned blended = 0;
    for (unsigned change = 0; change < 12; ++change) {
        p.genre = (uint8_t)((change + 1) % (TIMBRE_GENRES + 1));
        if (change == 5) p.count = 3;
        if (change == 8) p.count = 10;
        CHECK(timbre_eq_fade(&a, &p) && timbre_eq_fade(&ref, &p));
        CHECK(a.fade_left == ref.fade_left && a.fade_left == rate / 50);
        unsigned pass = 0;
        while (a.fade_left || pass < 60) {
            unsigned n = 1 + (7 * pass++ + change) % TIMBRE_EQ_SPAN;
            blended += a.fade_left != 0;
            for (unsigned i = 0; i < n; ++i) {
                seed = 1664525u * seed + 1013904223u;
                a.queue[(a.head + i) % TIMBRE_QUEUE] = ref.queue[(ref.head + i) % TIMBRE_QUEUE] =
                    (struct timbre_frame){(int32_t)seed / 8, (int32_t)~seed / 9};
            }
            a.used = ref.used = n;
            struct timbre_frame out[TIMBRE_EQ_SPAN];
            CHECK(timbre_eq_span(&a, out, n, NULL));
            for (unsigned i = 0; i < n; ++i) {
                struct timbre_frame want = timbre_render(&ref);
                CHECK(llabs((long long)out[i].left - want.left) < 500 &&
                      llabs((long long)out[i].right - want.right) < 500);
            }
            CHECK(a.fade_left == ref.fade_left && a.head == ref.head && !a.fault && !a.clipped);
        }
    }
    CHECK(blended > 200);
    /* Designing the next EQ leaves the one that plays alone. */
    p.bands[4].db = 2;
    control = a;
    unsigned steps = 1;
    while (!timbre_eq_prepare(&a, &p)) {
        CHECK(timbre_eq_preparing(&a) && a.count == control.count && a.preamp == control.preamp);
        CHECK(!memcmp(a.filters, control.filters, sizeof a.filters) && ++steps < 30);
    }
    CHECK(steps == 2 + 2 * (p.count + (p.genre ? TIMBRE_GENRE_BANDS : 0)) && !timbre_eq_preparing(&a));
    CHECK(timbre_eq_fade(&a, &(struct timbre_profile){.eq = true}) && a.fade_left);
    timbre_flush(&a);
    CHECK(!a.fade_left);
}
/* Two destinations with different levels must have identical outgoing
 * audio until the old spatial signal has faded to the delayed dry path. */
static void level_transition(unsigned rate)
{
    static struct measured other;
    struct measured_choice old = preset(M_ROOM);
    measured_open(&m, rate, old, true, 12);
    for (unsigned i = 0; i < 5000; ++i) {
        float l = .125f, r = -.0625f;
        measured_frame(&m, &l, &r);
    }
    /* A level-only request must not rewrite the currently audible mix.
     * Reversing it before the midpoint must keep the old room alive. */
    struct measured_choice edit = old;
    edit.direct = 0;
    CHECK(measured_change(&m, edit, true) && m.changing);
    for (unsigned i = 0; i < rate / 250; ++i) {
        float l = .125f, r = -.0625f;
        measured_frame(&m, &l, &r);
        CHECK(m.applied.direct == 100 && m.blend > 0);
    }
    CHECK(m.blend < 1 && measured_change(&m, old, true) && !m.changing);
    for (unsigned i = 0; i < rate / 100; ++i) {
        float l = .125f, r = -.0625f;
        measured_frame(&m, &l, &r);
    }
    CHECK(m.blend == 1 && m.age >= 900);
    other = m;
    struct measured_choice next = preset(M_3D);
    CHECK(measured_change(&other, next, true));
    next.direct = next.early = next.late = 0;
    next.strength = 20;
    CHECK(measured_change(&m, next, true));
    unsigned differences = 0;
    for (unsigned i = 0; i < rate / 30; ++i) {
        float l = .125f, r = -.0625f, x = l, y = r;
        measured_frame(&m, &l, &r);
        measured_frame(&other, &x, &y);
        if (m.mode == M_ROOM)
            CHECK(l == x && r == y);
        else if (l != x || r != y)
            ++differences;
    }
    CHECK(differences && m.mode == M_3D && m.blend == 1);
    CHECK(!m.changing && !memcmp(&m.applied, &next, sizeof next));
    for (unsigned field = 0; field < 4; ++field) {
        if (!field) next.direct = 82;
        if (field == 1) next.early = 41;
        if (field == 2) next.late = 53;
        if (field == 3) next.strength = 60;
        CHECK(measured_change(&m, next, true) && m.changing);
        for (unsigned i = 0; i < rate / 40; ++i) {
            float l = .125f, r = -.0625f;
            measured_frame(&m, &l, &r);
            CHECK(m.age >= 900 && isfinite(l) && isfinite(r));
        }
        CHECK(!m.changing && m.blend == 1 && !memcmp(&m.applied, &next, sizeof next));
        CHECK(measured_change(&m, next, true) && !m.changing);
    }
    CHECK(measured_change(&m, old, true) && m.changing);
    measured_clear(&m);
    CHECK(!m.changing && m.blend == 1 && !memcmp(&m.applied, &old, sizeof old));
}
static void trim_transition(unsigned rate)
{
    static struct measured reference;
    unsigned span = rate / 100;
    struct measured_choice room = preset(M_ROOM), next = preset(M_3D);
    room.trim = 120;
    measured_open(&m, rate, room, true, 12);
    float quiet = m.level;
    reference = m;
    next.trim = room.trim;
    CHECK(measured_change(&reference, next, true));
    next.trim = 0;
    CHECK(measured_change(&m, next, true));
    for (unsigned i = 0; i < 2*span+5; ++i) {
        float l = .125f, r = -.0625f, x = l, y = r, before = m.level;
        bool outgoing = m.changing;
        measured_frame(&m, &l, &r);
        measured_frame(&reference, &x, &y);
        if (outgoing)
            CHECK(m.level == quiet && l == x && r == y);
        CHECK(m.level >= before && m.level <= 1 && m.level - before < 1.01f/(float)span);
    }
    CHECK(m.level == 1 && !measured_transitioning(&m));
    for (unsigned edit = 0; edit < 3; ++edit) {
        next.trim = edit == 1 ? 119 : 120;
        CHECK(measured_change(&m, next, true));
        for (unsigned i = 0; i < span; ++i) {
            float l = .125f, r = 0, before = m.level;
            CHECK(measured_change(&m, next, true) && measured_transitioning(&m));
            measured_frame(&m, &l, &r);
            CHECK(m.blend == 1 && !m.changing && isfinite(l) && isfinite(r));
            CHECK(edit == 1 ? m.level > before : m.level < before);
        }
        CHECK(!measured_transitioning(&m) && m.applied.trim == next.trim);
    }
    CHECK(m.level == quiet);
    next.trim = 0;
    CHECK(measured_change(&m, next, true));
    for (unsigned i = 0; i < span/2; ++i) {
        float l = .125f, r = 0;
        measured_frame(&m, &l, &r);
    }
    float halfway = m.level;
    CHECK(halfway > quiet && halfway < 1);
    CHECK(!measured_change(&m, preset(M_NATURAL), true));
    CHECK(measured_change(&m, room, true) && m.level == halfway);
    float l = .125f, r = 0;
    measured_frame(&m, &l, &r);
    CHECK(m.changing && m.level < halfway && m.level > quiet);
    measured_clear(&m);
    CHECK(m.level == quiet && !measured_transitioning(&m) && m.mode == M_ROOM);
}
static void personal_trial(void)
{
    uint8_t tuning[24] = {232, 3, 10, 60};
    measured_open(&m, 48000, preset(M_LAB24), true, 12);
    CHECK(personal_prepare(&m, tuning));
    CHECK(m.headroom > .50f && m.headroom < .502f);
    float left = 0, right = 0;
    for (unsigned i = 0; i < 4800; ++i) {
        float x = .03f * sinf((float)i * .130899694f), y = x;
        measured_frame(&m, &x, &y);
        if (i > 2400) {
            left += x * x;
            right += y * y;
        }
    }
    CHECK(left / right > 3.95f && left / right < 4.01f);
    measured_clear(&m);
    CHECK(m.headroom > .50f && m.headroom < .502f && m.personal[0].s1 == 0);
    tuning[2] = 0;
    CHECK(!personal_prepare(&m, tuning));
}
/* RMS of the difference signal for noise in antiphase, room optional. */
static double side(unsigned mode, unsigned rooms)
{
    struct measured_choice c = preset(mode);
    c.early = c.late = (uint8_t)rooms;
    measured_open(&m, 48000, c, true, 12);
    CHECK(m.mode == mode);
    uint32_t seed = 77;
    double sum = 0;
    for (unsigned i = 0; i < 24000; ++i) {
        seed = seed * 1664525u + 1013904223u;
        float l = (float)(int32_t)seed * 0x1p-36f, r = -l;
        measured_frame(&m, &l, &r);
        if (i > 4000) sum += (l - r) * (l - r);
    }
    return sqrt(sum);
}
static void mode_rules(void)
{
    /* Front narrows by 53% and then widens like Panorama. */
    double front = side(M_FRONT, 0) / side(M_15, 0);
    CHECK(fabs(front - .47 * 1.95) < .01);
    /* Panorama 3D keeps its room on the widest recordings. */
    CHECK(side(M_3D, 100) > 1.01 * side(M_3D, 0));
    /* Width and crossfeed outlive the speakers of a Virtual profile. */
    measured_open(&m, 96000, preset(M_VIRTUAL), true, 12);
    CHECK(m.mode == M_CLASSIC);
    measured_open(&m, 48000, preset(M_VIRTUAL), false, 12);
    CHECK(m.mode == M_CLASSIC);
    measured_open(&m, 384000, preset(M_VIRTUAL), true, 12);
    CHECK(m.mode == M_OFF);
    puts("PASS: Front width, Panorama 3D room and Virtual fallback");
}
/* What XL adds to Panorama for an antiphase impulse or tone. */
static double widest(unsigned strength, unsigned from, unsigned to, unsigned hz)
{
    static struct measured pan;
    struct measured_choice c = preset(M_XL);
    double sum = 0;
    c.strength = (uint8_t)strength;
    c.late = 0;
    measured_open(&m, 48000, c, true, 12);
    c = preset(M_PANORAMA);
    c.late = 0;
    measured_open(&pan, 48000, c, true, 12);
    for (unsigned i = 0; i < to; ++i) {
        float l = i ? 0 : .0625f;
        if (hz)
            l = .0625f * sinf((float)i * 6.2831853f * (float)hz / 48000);
        float r = -l, x = l, y = r;
        measured_frame(&m, &l, &r);
        measured_frame(&pan, &x, &y);
        double z = 8 * ((l - r) - (x - y));
        if (i >= from)
            sum += z * z;
    }
    return sum;
}
static void xl_rules(void)
{
    /* The echoes arrive 499 and 859 frames after the input. */
    double first = widest(100, 499, 800, 0), second = widest(100, 859, 1100, 0);
    CHECK(first > .2 && first < .8 && second > .1 && second < first);
    CHECK(fabs(widest(20, 499, 800, 0) / first - .04) < .002);
    CHECK(fabs(widest(20, 859, 1100, 0) / second - .04) < .002);
    /* The added side is as large as the whole Panorama side, times strength. */
    double tone = widest(100, 4800, 9600, 2000), low = widest(100, 4800, 9600, 60);
    CHECK(low < .1 * tone);
    printf("PASS: XL echoes %.1f and %.1f dB, tracking strength\n", 10 * log10(first), 10 * log10(second));
}
/* A hard-panned impulse. Room minus direct leaves the walls and tail. */
static void room_balance(unsigned rate, unsigned lab)
{
    static struct measured direct;
    double e[2][2] = {{0}}, tail = 0;
    measured_open(&m, rate, preset(M_LAB1 - 1 + lab), true, 12);
    for (unsigned source = 0; source < 2; ++source) {
        measured_clear(&m);
        measured_open(&direct, rate, preset(M_LAB1 + (lab - 1) % 4), true, 12);
        for (unsigned i = 0; i < rate / 4; ++i) {
            float l = !i && !source ? .125f : 0, r = !i && source ? .125f : 0, x = l, y = r;
            measured_frame(&m, &l, &r);
            measured_frame(&direct, &x, &y);
            double a = 8 * (l - x), b = 8 * (r - y);
            if (i < 928) {
                e[source][0] += a * a;
                e[source][1] += b * b;
            } else
                tail += a * a + b * b;
        }
        /* In a real room both ears hear the walls about equally. */
        double ratio = 10 * log10(e[source][!source] / e[source][source]);
        CHECK(fabs(ratio) < 4);
        for (unsigned ear = 0; ear < 2; ++ear)
            CHECK(e[source][ear] > .015 && e[source][ear] < .06);
    }
    CHECK(tail > .0008 && tail < .02);
}
/* A block must match the same frames taken one at a time, bit for bit,
 * through level, strength and mode changes, silence and limiting. */
static void block_matches_frames(unsigned rate, unsigned mode)
{
    static struct measured one;
    unsigned seed = rate + mode, edit = 0;
    measured_open(&m, rate, preset(mode), true, 10);
    measured_open(&one, rate, preset(mode), true, 10);
    for (unsigned done = 0; done < 9000;) {
        float a[48][2], b[48][2];
        seed = seed * 1664525u + 1013904223u;
        unsigned n = 1 + (seed >> 16) % 48;
        float level = done > 5000 && done < 6000 ? 0 : done > 7500 ? 1.6f : .4f;
        for (unsigned i = 0; i < n; ++i)
            for (unsigned ch = 0; ch < 2; ++ch) {
                seed = seed * 1664525u + 1013904223u;
                a[i][ch] = b[i][ch] = level * ((float)(seed >> 8) * 0x1p-23f - 1);
            }
        measured_span(&m, a, n);
        for (unsigned i = 0; i < n; ++i)
            measured_frame(&one, &b[i][0], &b[i][1]);
        CHECK(!memcmp(a, b, n * sizeof *a));
        CHECK(!memcmp(&m, &one, offsetof(struct measured, delay)));
        CHECK(isfinite(a[n - 1][0]) && isfinite(a[n - 1][1]));
        done += n;
        if (done / 2000 > edit) {
            ++edit;
            struct measured_choice next = preset(M_15 + (mode + 3 * edit) % 10);
            next.trim = (uint8_t)(20 * edit);
            next.early = (uint8_t)(20 * edit);
            CHECK(measured_change(&m, next, true) == measured_change(&one, next, true));
        }
    }
}
int main(int argc, char **argv)
{
    if (argc == 4) {
        unsigned rate = (unsigned)atoi(argv[1]), mode = (unsigned)atoi(argv[2]),
                 chunk = (unsigned)atoi(argv[3]);
        CHECK(chunk && chunk <= 127 && mode <= M_VIRTUAL && rate >= 32000 && rate <= 384000);
        measured_open(&m, rate, preset(mode), true, 12);
        float buf[127][2];
        size_t n;
        while ((n = fread(buf, sizeof buf[0], chunk, stdin))) {
            for (unsigned i = 0; i < n; ++i)
                measured_frame(&m, buf[i], buf[i] + 1);
            CHECK(fwrite(buf, sizeof buf[0], n, stdout) == n);
        }
        return ferror(stdin) != 0;
    }
    /* A redesigned half-band filter must revisit the sparse kernel. */
    double omitted = 0;
    for (unsigned i = 1; i < RESAMPLE_TAPS; i += 2)
        if (i != 11)
            omitted += fabs(half[i]);
    CHECK(omitted < 1e-16);
    mode_rules();
    xl_rules();
    for (unsigned lab = 5; lab <= 12; ++lab) {
        room_balance(44100, lab);
        room_balance(48000, lab);
    }
    puts("PASS: LAB room level and ear balance");
    personal_trial();
    CHECK(sizeof m <= sizeof(struct space_history));
    const unsigned rates[] = {44100, 48000, 88200, 96000, 192000, 384000};
    for (unsigned i = 0; i < 6; ++i)
        for (unsigned mode = M_OFF; mode <= M_VIRTUAL; ++mode)
            block_matches_frames(rates[i], mode);
    for (unsigned i = 0; i < 6; ++i)
        for (unsigned mode = M_DRY; mode <= M_VIRTUAL; ++mode)
            run(rates[i], mode);
    for (unsigned i = 0; i < 4; ++i) {
        check_history(rates[i]);
        shared_correction(rates[i]);
        eq_transition(rates[i]);
        eq_transition_span(rates[i]);
        level_transition(rates[i]);
        trim_transition(rates[i]);
        measured_open(&m, rates[i], preset(M_3D), false, 12);
        CHECK(m.mode == M_DRY);
        for (unsigned j = 0; j < 350; ++j) {
            float l = j == 0 ? .125f : 0, r = 0;
            measured_frame(&m, &l, &r);
            CHECK(l == (j == (i < 2 ? 28u : 78u) ? .125f : 0) && r == 0);
        }
        measured_open(&m, rates[i], preset(M_30), true, 12);
        for (unsigned j = 0; j < 12000; ++j) {
            if (j % 111 == 0 && j < 8000)
                CHECK(measured_change(&m, preset(j % 2 ? M_75 : M_15), true));
            if (j == 8000)
                CHECK(measured_change(&m, preset(M_DRY), true));
            float l = .1f, r = -.05f;
            measured_frame(&m, &l, &r);
            CHECK(isfinite(l) && isfinite(r));
        }
        CHECK(m.mode == M_DRY && m.blend == 1);
    }
    measured_open(&m, 48000, preset(M_XL), true, 12);
    for (unsigned j = 0; j < 60000; ++j) {
        float l = j < 2048 ? (j % 2 ? 1.f : -1.f) : 0, r = -l;
        measured_frame(&m, &l, &r);
    }
    CHECK(m.attacks && m.gain > .999f);
    /* Each slow rise over the limit is one event. */
    measured_open(&m, 48000, preset(M_DRY), true, 0);
    for (unsigned j = 0; j < 96000; ++j) {
        float l = j % 48000 < 100 ? .9f + .004f * (float)(j % 48000) : 0, r = l;
        measured_frame(&m, &l, &r);
    }
    CHECK(m.attacks == 2 && m.gain > .999f);
    printf("PASS: measured reset, rates, limiter recovery and angle reversals, %zu bytes shared\n",
           sizeof m);
}
