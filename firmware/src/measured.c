// SPDX-License-Identifier: GPL-3.0-only
#include "timbre/measured.h"
#include "timbre/kemar.h"
#include "timbre/lab_data.h"
#include <string.h>
#include <stddef.h>

/* Stream setup and edits stay in program flash. */
#ifdef __riscv
#define SETUP __attribute__((noinline, section(".text.session_setup")))
#else
#define SETUP
#endif

bool measured_valid(struct measured_choice c)
{
    return c.version == KEMAR_VERSION && c.mode <= M_VIRTUAL &&
           (c.mode < M_LAB1 || c.strength == 100) && c.strength <= 100 && c.strength % 20 == 0 &&
           ((c.mode <= M_DRY) == (c.strength == 0)) &&
           (!(c.mode >= M_15 && c.mode <= M_75) || c.strength == 100) && c.trim <= 120 &&
           c.direct <= 100 && c.early <= 100 && c.late <= 100;
}
static float loss(unsigned n)
{
    float factor = .988553095f, g = 1;
    while (n) {
        if (n & 1)
            g *= factor;
        factor *= factor;
        n >>= 1;
    }
    return g;
}
SETUP static float pivot(unsigned hz, unsigned rate)
{
    float x = 3.14159265f * (float)hz / (float)rate;
    float t = x * (1 + x * x * (.33333333f + x * x * .13333333f));
    return (t - 1) / (t + 1);
}
static uint8_t route(unsigned rate, uint8_t mode, bool speakers)
{
    if (mode == M_VIRTUAL)
        /* Width and crossfeed remain where the speakers cannot run. */
        return speakers && (rate == 44100 || rate == 48000) ? mode : rate <= 192000 ? M_CLASSIC : M_OFF;
    if (mode == M_CLASSIC || mode == M_SPLIT)
        return rate <= 192000 ? mode : M_OFF;
    if (mode >= M_NATURAL && mode < M_LAB1)
        return rate <= 192000 ? mode : M_OFF;
    if (rate != 44100 && rate != 48000 && rate != 88200 && rate != 96000)
        return M_OFF;
    return speakers ? mode : M_DRY;
}
SETUP void measured_open(struct measured *m, unsigned rate, struct measured_choice c, bool speakers,
                   unsigned balance)
{
    memset(m, 0, offsetof(struct measured, delay));
    if (!measured_valid(c) || rate < 32000 || rate > 384000 || balance > 24)
        return;
    m->width = 100;
    m->choice = m->applied = c;
    m->rate = rate;
    m->balance = (uint8_t)balance;
    m->level = m->level_target = loss(c.trim);
    m->pan[0] = loss(balance < 12 ? 5 * (12 - balance) : 0);
    m->pan[1] = loss(balance > 12 ? 5 * (balance - 12) : 0);
    m->gain = m->headroom = 1;
    m->mode = m->next = route(rate, c.mode, speakers);
    m->hz = rate == 96000 || rate == 88200 ? rate / 2 : rate;
    m->latency = m->mode && (m->mode < M_NATURAL || (m->mode >= M_LAB1 && m->mode <= M_LAB24))
                     ? (m->hz == rate ? 28u : 78u)
                     : 0;
    /* Live edits can switch either reflection set in without a reopen.
     * Lag tables survive measured_clear, just like the fixed rate. */
    if (m->latency)
        for (unsigned angle = 0; angle < 2; ++angle)
            for (unsigned i = 0; i < 16; ++i)
                m->delay.wall_lag[angle][i] =
                    (uint16_t)((reflections[angle][i].delay * m->hz + 24000) / 48000 + 28);
    m->step = 100.f / (float)m->hz;
    float fs = (float)rate;
    m->release_k = 12.f / fs;
    m->width_step = 125.f / fs;
    m->power_k = 25.f / (float)m->hz;
    m->bass_k = 1320.f / (float)m->hz;
    m->split_k[0] = 1885.f / (fs + 1885.f);
    m->split_k[1] = 18850.f / (fs + 18850.f);
    m->feed_k[0] = 4398.f / (fs + 4398.f);
    m->feed_k[1] = 4084.f / (fs + 4084.f);
    m->blend = 1;
    m->pivot[0] = pivot(1650, rate);
    m->pivot[1] = pivot(c.mode == M_NATURAL ? 2145 : c.mode == M_WIDE ? 2475 : 4000, rate);
    const unsigned lengths[] = {307, 389, 461, 557};
    for (unsigned i = 0; i < 4; ++i)
        m->length[i] = (uint16_t)((lengths[i] * m->hz + 24000) / 48000);
}
void measured_clear(struct measured *m)
{
    /* Live edits keep the same sample rate and latency family.
     * Finish a pending edit without redesigning filters on a mute or
     * starvation boundary. A new rate or family requires measured_open. */
    m->mode = m->next;
    m->level = m->level_target;
    m->applied = m->choice;
    m->changing = false;
    memset((unsigned char *)m + offsetof(struct measured, frames), 0,
           offsetof(struct measured, delay) - offsetof(struct measured, frames));
    m->blend = m->gain = 1;
    for (unsigned i = 0; i < 6; ++i)
        m->personal[i].s1 = m->personal[i].s2 = 0;
}
SETUP bool measured_changeable(const struct measured *m, struct measured_choice c)
{
    return measured_valid(c) && c.mode < M_LAB24 && m->choice.mode != M_LAB24 && c.mode &&
           (c.mode < M_NATURAL || c.mode >= M_LAB1) && m->latency;
}
SETUP bool measured_change(struct measured *m, struct measured_choice c, bool speakers)
{
    if (!measured_changeable(m, c))
        return false;
    if (c.trim != m->choice.trim) {
        /* Use native frames even for the half-rate room renderer.
         * Retarget from the last audible level, including on reversal. */
        m->level_target = loss(c.trim);
        uint16_t duration = (uint16_t)(m->rate / 100);
        m->level_left = m->level == m->level_target ? 0 : duration;
        m->level_delta = (m->level_target - m->level) / (float)duration;
        if (!m->level_left)
            m->applied.trim = c.trim;
    }
    m->choice = c;
    m->next = route(m->rate, c.mode, speakers);
    /* An edit can supersede an earlier request midway through either
     * ramp. Returning to the applied settings just reverses the fade. */
    m->changing = m->mode != m->next || c.strength != m->applied.strength ||
                  c.direct != m->applied.direct || c.early != m->applied.early ||
                  c.late != m->applied.late;
    return true;
}
static float follow(float *z, float x, float k)
{
    *z += k * (x - *z);
    return *z;
}
static float tap(const struct measured *m, unsigned ch, unsigned n)
{
    if (m->age < n)
        return 0;
    /* A live tap is at most one revolution behind the write head. */
    return m->delay.wall[ch][(m->wp < n ? m->wp + 928 : m->wp) - n];
}
/* The same read with the cursors held by the caller. */
#ifdef __riscv
__attribute__((always_inline))
#endif
static inline float echo(const float *wall, unsigned wp, unsigned age, unsigned n)
{
    return age < n ? 0 : wall[(wp < n ? wp + 928 : wp) - n];
}
/* A whole block, so that lags, gains and cursors stay in registers. The
 * caller holds the mode and strengths steady for the block. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O2"), noinline))
#endif
static void room(struct measured *m, const float in[][2], float out[][2], unsigned n,
                 float strength)
{
    const unsigned mode = m->mode;
    const bool lab = mode >= M_LAB1, deep = mode == M_DEEP;
    const bool front = deep || mode == M_FRONT;
    const bool wide = mode == M_3D || mode == M_XL || mode == M_PANORAMA || front;
    const bool small = m->hz == 44100;
    const unsigned wall[2] = {small ? 229u : 249u, small ? 325u : 354u};
    const unsigned across = small ? 22u : 24u, back = small ? 836u : 910u;
    const unsigned near = small ? 394u : 426u, far = small ? 637u : 690u;
    const unsigned angle = (mode >= M_LAB1 + 8 && mode < M_LAB1 + 12) || mode == M_LAB1 + 21;
    const float decay = deep ? .91f : .82f;
    /* The LAB taps already hold measured levels. */
    const float early = (lab ? 1 : mode == M_STUDIO ? .065f : .155f) * strength * .01f *
                        m->applied.early;
    const float late = (lab ? .15f : mode == M_STUDIO ? .018f : .075f) * strength * .01f *
                       m->applied.late;
    float *const w0 = m->delay.wall[0], *const w1 = m->delay.wall[1];
    unsigned wp = m->wp, age = m->age;
    const float (*const end)[2] = in + n;
    do {
        float y[4], sum = 0, *cell[4], *line = m->delay.tail;
        for (unsigned i = 0; i < 4; ++i) {
            unsigned length = m->length[i];
            cell[i] = line + m->tp[i];
            y[i] = follow(&m->damp[i], age < length ? 0 : *cell[i], .52f);
            sum += y[i];
            line += length;
        }
        for (unsigned i = 0; i < 2; ++i) {
            float x = (*in)[i];
            float high = x - follow(&m->hp[i], x, .030f);
            (i ? w1 : w0)[wp] = follow(&m->lp[i], high, .64f);
        }
        /* One input-relative time origin. Send the band-limited speaker feeds. */
        float e[2];
        if (lab) {
            e[0] = e[1] = 0;
            for (unsigned i = 0; i < 16; ++i) {
                const struct wall_return *w = &reflections[angle][i];
                e[w->ear] += w->gain * echo(w->source ? w1 : w0, wp, age, m->delay.wall_lag[angle][i]);
            }
        } else {
            for (unsigned i = 0; i < 2; ++i) {
                const float *same = i ? w1 : w0, *other = i ? w0 : w1;
                e[i] = echo(same, wp, age, wall[i]) -
                       .62f * echo(other, wp, age, wall[1 - i] + across) +
                       .37f * echo(other, wp, age, back);
                if (front)
                    e[i] += .71f * echo(same, wp, age, near) - .49f * echo(other, wp, age, far);
            }
        }
        const float half_sum = .5f * sum;
        for (unsigned i = 0; i < 4; ++i) {
            float drive = (i < 2 ? .46f : -.46f) * e[i & 1];
            *cell[i] = drive + decay * (y[i] - half_sum);
            unsigned next = m->tp[i] + 1u;
            m->tp[i] = (uint16_t)(next == m->length[i] ? 0 : next);
        }
        float lateral = 0, ring = 0;
        if (wide) {
            lateral = .62f * (e[0] - e[1]);
            if (mode == M_XL) {
                unsigned a = small ? 459u : 499u, b = small ? 789u : 859u;
                /* About 13 and 15 dB below the widened side at any strength. */
                ring = .0001f * m->applied.strength * m->applied.early *
                       (.45f * (echo(w0, wp, age, a) - echo(w1, wp, age, a)) -
                        .33f * (echo(w0, wp, age, b) - echo(w1, wp, age, b)));
            }
        }
        (*out)[0] = early * (e[0] + lateral) + ring + late * (y[0] - y[2]);
        (*out)[1] = early * (e[1] - lateral) - ring + late * (y[1] - y[3]);
        ++out;
        if (++wp == 928)
            wp = 0;
        if (age < 928)
            ++age;
    } while (++in != end);
    m->wp = wp;
    m->age = age;
}
/* The freestanding browser preview has no scalar FMA or math library. */
#ifdef __riscv
__attribute__((always_inline))
#endif
static inline float tap_mac(float a, float b, float c)
{
#ifdef __wasm__
    return a * b + c;
#else
    return __builtin_fmaf(a, b, c);
#endif
}

/* Average power. The floor is far below any music, and keeps silence out of
 * the subnormal range, which is slow. See ALIVE in audio.c. */
#define POWER_FLOOR 1e-20f
/* Linked program dynamics, independent of playback gain or headphone SPL. */
/* Out of line, or its constants are reloaded from flash on every frame
 * of the modes that never use them. */
#ifdef __riscv
__attribute__((noinline))
#endif
static void dynamics(struct measured *m, unsigned lab, float *mid, float *side)
{
    float *z = m->dynamics;
    float k = m->power_k;
    float a = follow(z, tap_mac(*mid, *mid, POWER_FLOOR), k),
          b = follow(z + 1, tap_mac(*side, *side, POWER_FLOOR), k);
    float quiet = .0025f / (.0025f + a + b);
    if (lab == 16 || lab == 20 || (lab >= 21 && lab <= 23))
        *side *= 1 + .45f * (a - b) / (a + b + 1e-10f);
    if (lab == 15 || lab == 19 || lab == 22) {
        float scale = 1 - .32f * quiet;
        *mid *= scale;
        *side *= scale;
    }
    if (lab == 13 || lab == 17 || lab == 21) {
        float low = follow(z + 2, *mid, .022f);
        float high = *mid - follow(z + 3, *mid, .47f);
        *mid += quiet * (.42f * low + .17f * high);
        *side += quiet * .17f * (*side - follow(z + 4, *side, .47f));
    }
    if (lab == 14 || lab == 18 || lab == 23) {
        float low = follow(z + 2, *mid, .014f);
        float rect = low < 0 ? -low : low;
        *mid += .21f * (rect - follow(z + 3, rect, .004f));
    }
}
/* Descending writes make the newest-to-oldest window contiguous. Index
 * N-1 always lies in the first copy. Only initialized taps are consumed. */
#ifdef __riscv
__attribute__((always_inline))
#endif
static inline const float *push_history(float *h, unsigned length, unsigned pos, float x)
{
    unsigned slot = length - 1 - pos;
    h[slot] = x;
    if (pos)
        h[slot + length] = x;
    return h + slot;
}
struct sides { float u, v; };
/* Two sums over the same window, eight taps per pass, each in ascending
 * tap order. Its own function so that every pointer and both sums keep a
 * register. The short tail runs only while the history fills. */
#if defined(__riscv) && defined(__GNUC__) && !defined(__clang__)
__attribute__((optimize("O2"), noinline))
#endif
static struct sides fir_pair(const float (*taps)[2], const float *sum, const float *delta,
                             unsigned count)
{
    float u = 0, v = 0;
    const float (*end)[2] = taps + (count & ~7u);
    if (taps != end)
        do {
#if defined(__riscv) && defined(__GNUC__)
#pragma GCC unroll 8
#endif
            for (unsigned i = 0; i < 8; ++i) {
                u = tap_mac(taps[i][0], sum[i], u);
                v = tap_mac(taps[i][1], delta[i], v);
            }
            taps += 8;
            sum += 8;
            delta += 8;
        } while (taps != end);
    for (count &= 7; count; --count) {
        u = tap_mac((*taps)[0], *sum++, u);
        v = tap_mac((*taps++)[1], *delta++, v);
    }
    return (struct sides){u, v};
}
/* The rows in use, side by side in RAM. The banks are in flash and a frame
 * reads all 192 values. The contents depend only on the two rows, so one
 * copy serves every renderer. */
static const float (*resident(const float *common, const float *diff))[2]
{
    static struct {
        float taps[MEASURED_TAPS][2];
        const float *common, *diff;
    } row;
    if (row.common != common || row.diff != diff) {
        for (unsigned i = 0; i < MEASURED_TAPS; ++i) {
            row.taps[i][0] = common[i];
            row.taps[i][1] = diff[i];
        }
        row.common = common;
        row.diff = diff;
    }
    return (const float (*)[2])row.taps;
}
/* At most BASE_SPAN frames. A caller with a mode, blend or level change
 * in progress passes one at a time, so nothing below moves inside a block. */
enum { BASE_SPAN = 8 };
static void base_span(struct measured *m, float frame[][2], unsigned n)
{
    if (m->changing) {
        m->blend -= m->step;
        if (m->blend <= 0) {
            m->applied = m->choice;
            m->changing = false;
            m->blend = 0;
            /* A level edit preserves the current room's decay. */
            if (m->mode != m->next) {
                m->mode = m->next;
                m->age = 0;
                memset(m->damp, 0, sizeof m->damp);
                memset(m->hp, 0, sizeof m->hp);
                memset(m->lp, 0, sizeof m->lp);
                m->bass = 0;
                memset(m->dynamics, 0, sizeof m->dynamics);
            }
        }
    } else if (m->blend < 1) {
        m->blend += m->step;
        if (m->blend > 1)
            m->blend = 1;
    }
    const unsigned mode = m->mode;
    const unsigned lab = mode >= M_LAB1 ? mode - M_LAB1 + 1 : 0;
    const unsigned row = mode == M_FRONT || mode == M_15 ? 0 : mode == M_75 || mode == M_3D ? 4 : 2;
    const float (*filters)[96] = bank[m->hz == 48000];
    const float *common = filters[mode == M_3D ? 6 : row], *diff = filters[row + 1];
    if (lab && lab <= 12 && (lab - 1) % 4) {
        const float (*model)[96] = subjects[m->hz == 48000][(lab - 1) % 4 - 1];
        common = model[0];
        diff = model[1];
    }
    const float (*taps)[2] = resident(common, diff);
    const float amount = .01f * m->applied.strength;
    const bool speakers = (mode >= M_STUDIO && !lab) || (lab >= 5 && lab <= 12) ||
                          (lab >= 17 && lab <= 20) || lab == 22 || lab == 23;
    const bool wider = mode == M_PANORAMA || mode == M_3D || mode == M_DEEP || mode == M_FRONT;
    const float blend = m->blend, dry = 1 - blend, direct = .01f * m->applied.direct;
    float wet[BASE_SPAN][2];
    if (speakers)
        room(m, (const float (*)[2])frame, wet, n, mode == M_XL ? 1 : amount);
    else
        memset(wet, 0, n * sizeof *wet);
    unsigned raw = m->raw_pos, pos = m->pos, valid = m->valid;
    for (unsigned i = 0; i < n; ++i) {
        float l = frame[i][0], r = frame[i][1];
        float mid = (l + r) * .5f, side = (l - r) * .5f;
        m->raw[0][raw] = l;
        m->raw[1][raw] = r;
        if (++raw == 29)
            raw = 0;
        if (lab >= 13)
            dynamics(m, lab, &mid, &side);
        const float *sum = push_history(m->delay.fir[0], MEASURED_TAPS, pos, mid);
        const float *delta = push_history(m->delay.fir[1], MEASURED_TAPS, pos, side);
        if (valid < MEASURED_TAPS)
            ++valid;
        float dl = valid > 28 ? m->raw[0][raw] : 0, dr = valid > 28 ? m->raw[1][raw] : 0;
        if (++pos == MEASURED_TAPS)
            pos = 0;
        float p = follow(m->power, tap_mac(mid, mid, POWER_FLOOR), m->power_k);
        float q = follow(m->power + 1, tap_mac(side, side, POWER_FLOOR), m->power_k);
        if (mode == M_DRY) {
            frame[i][0] = dl;
            frame[i][1] = dr;
            continue;
        }
        struct sides out = fir_pair(taps, sum, delta, valid);
        float u = out.u, v = out.v;
        if (mode == M_FRONT)
            v *= 1 - .53f * amount;
        if (wider)
            /* Only the widening eases on wide recordings, never the room. */
            v *= 1 + .95f * (mode == M_3D ? amount * p / (p + q + 1e-14f) : amount);
        if (mode == M_XL)
            /* Twice the Panorama side above 210 Hz at full strength. */
            v = 1.95f * (v + amount * (v - follow(&m->bass, v, m->bass_k)));
        frame[i][0] = dry * dl + blend * (direct * (u + v) + wet[i][0]);
        frame[i][1] = dry * dr + blend * (direct * (u - v) + wet[i][1]);
    }
    m->raw_pos = raw;
    m->pos = (uint16_t)pos;
    m->valid = (uint16_t)valid;
}
/* The 23-point windowed half-band sinc has zeros at every odd
 * index except 11. Keep the remaining products in ascending tap order.
 * The base FIR advances exactly once per even input. Its cursor also
 * indexes the 12-sample interpolator, independent of native rollover. */
_Static_assert(MEASURED_TAPS % UP_PHASE == 0 && 2 * UP_PHASE - 1 == RESAMPLE_TAPS,
               "interpolator and base history must stay in phase");
static void twice(struct measured *m, float *l, float *r)
{
    float x[2] = {*l, *r}, even[1][2] = {{0}}, *z = even[0];
    unsigned n = m->frames % 79, p = m->frames % RESAMPLE_TAPS;
    unsigned valid = m->frames < RESAMPLE_TAPS - 1 ? m->frames + 1 : RESAMPLE_TAPS;
    const float *down[2];
    for (unsigned i = 0; i < 2; ++i) {
        m->delay.native[i][n] = x[i];
        down[i] = push_history(m->delay.down[i], RESAMPLE_TAPS, p, x[i]);
    }
    if (!(m->frames & 1)) {
        for (unsigned i = 0; i < valid; i += (i == 10 || i == 11) ? 1u : 2u) {
            z[0] = tap_mac(half[i], down[0][i], z[0]);
            z[1] = tap_mac(half[i], down[1][i], z[1]);
        }
        unsigned slot = m->pos % UP_PHASE;
        base_span(m, even, 1);
        if (m->valid > 28) {
            z[0] -= m->raw[0][m->raw_pos];
            z[1] -= m->raw[1][m->raw_pos];
        }
        const float *left = push_history(m->delay.up[0], UP_PHASE, slot, z[0]);
        const float *right = push_history(m->delay.up[1], UP_PHASE, slot, z[1]);
        x[0] = x[1] = 0;
        for (unsigned i = 0; 2 * i < valid; ++i) {
            x[0] = tap_mac(half[2 * i], left[i], x[0]);
            x[1] = tap_mac(half[2 * i], right[i], x[1]);
        }
    } else {
        /* At native lag 11 the source was five base frames ago. */
        unsigned slot = (m->pos + UP_PHASE - 1u) % UP_PHASE;
        for (unsigned i = 0; i < 2; ++i)
            x[i] = valid > 11 ? half[11] * m->delay.up[i][UP_PHASE - 1 - slot + 5] : 0;
    }
    for (unsigned i = 0; i < 2; ++i)
        x[i] = (m->frames >= 78 ? m->delay.native[i][(n + 1) % 79] : 0) + 2 * x[i];
    *l = x[0];
    *r = x[1];
    if (++m->frames == 79 * RESAMPLE_TAPS * 4)
        m->frames = 79 * RESAMPLE_TAPS * 2;
}
static float ap(float x, float c, float *z)
{
    float y = c * x + *z;
    *z = x - c * y;
    return y;
}
/* Mutually exclusive modes. The wall and tail stores belong
 * to this path until reset. No allocation, history clearing or recursion. */
static void conventional(struct measured *m, float *l, float *r)
{
    float a = (*l + *r) * .5f, b = (*l - *r) * .5f;
    float rate = (float)m->rate;
    float w = (float)m->width * .01f;
    b *= w;
    if (w > 1) {
        a /= w;
        b /= w;
    }
    if (m->mode == M_SPLIT) {
        float x = b - follow(m->dynamics, b, m->split_k[0]);
        float y = b - follow(m->dynamics + 1, b, m->split_k[1]);
        b = (b + .08f * x + .12f * y) / 1.2f;
        a /= 1.2f;
    }
    if (m->mode != M_VIRTUAL) {
        if (m->feed && m->feed <= 3) {
            const float gain[] = {0, .595662f, .501187f, .334965f};
            float low = follow(&m->bass, b, m->feed_k[m->feed == 3]);
            float g = gain[m->feed];
            b -= 2 * g / (1 + g) * low;
        }
        *l = a + b;
        *r = a - b;
        return;
    }
    float input[2] = {a + b, a - b}, out[2];
    unsigned delay = (m->rate * 3 + 5000) / 10000;
    float depth = .01f * m->depth, wet = .01f * m->room;
    for (unsigned i = 0; i < 2; ++i)
        m->delay.wall[i][m->wp] = input[i];
    for (unsigned i = 0; i < 2; ++i) {
        float shadow = follow(m->lp + i, tap(m, 1 - i, delay), 9425.f / (rate + 9425.f));
        out[i] = (input[i] + .52f * depth * shadow) / (1 + .52f * depth);
        unsigned near = (m->rate * (i ? 61u : 43u) + 5000) / 10000;
        out[i] +=
            wet * (.16f * tap(m, i, near) - .09f * tap(m, 1 - i, (m->rate * 152 + 5000) / 10000));
    }
    if (m->room >= 60) {
        const unsigned length[] = {131, 149, 167, 181, 211, 223, 263, 293};
        unsigned base = 0;
        float y[8], sum = 0;
        for (unsigned i = 0; i < 8; ++i) {
            unsigned j = m->hall_pos[i];
            float v = m->age >= length[i] ? m->delay.tail[base + j] : 0;
            y[i] = follow(m->hall + i, v, .41f);
            sum += y[i];
            base += length[i];
        }
        base = 0;
        for (unsigned i = 0; i < 8; ++i) {
            float drive = (i & 2 ? -.2f : .2f) * input[i & 1];
            m->delay.tail[base + m->hall_pos[i]] = drive + .91f * (y[i] - .25f * sum);
            out[i & 1] += wet * (i & 2 ? -.07f : .07f) * y[i];
            if (++m->hall_pos[i] == length[i])
                m->hall_pos[i] = 0;
            base += length[i];
        }
    }
    m->wp = (m->wp + 1) % 928;
    if (m->age < 928)
        ++m->age;
    *l = out[0];
    *r = out[1];
}

static void personal(struct measured *m, float frame[][2], unsigned n)
{
    for (unsigned k = 0; k < n; ++k)
        for (unsigned ch = 0; ch < 2; ++ch) {
            float *v = &frame[k][ch];
            *v *= m->headroom;
            for (unsigned i = ch * 3; i < ch * 3 + 3; ++i) {
                struct personal_eq *f = m->personal + i;
                if (f->mix == 0)
                    continue;
                float delta = *v - f->s2;
                float bp = f->a * f->s1 + f->b * delta;
                float low = f->s2 + f->b * f->s1 + f->c * delta;
                f->s1 = 2 * bp - f->s1;
                f->s2 = 2 * low - f->s2;
                *v += bp * f->mix;
            }
        }
}
static void measured_some(struct measured *m, float frame[][2], unsigned n)
{
    /* Attenuate immediately. A louder destination must wait until the
     * outgoing renderer has faded to delayed dry. Count down to an
     * exact endpoint without accumulating per-sample rounding error. */
    if (m->level_left && (!m->changing || m->level_delta < 0)) {
        --m->level_left;
        m->level = m->level_target - m->level_delta * (float)m->level_left;
        if (!m->level_left)
            m->applied.trim = m->choice.trim;
    }
    const float left = m->level * m->pan[0], right = m->level * m->pan[1];
    for (unsigned i = 0; i < n; ++i) {
        frame[i][0] *= left;
        frame[i][1] *= right;
    }
    float *l = &frame[0][0], *r = &frame[0][1];
    if (m->mode >= M_CLASSIC)
        conventional(m, l, r);
    else if (m->mode >= M_NATURAL && m->mode < M_LAB1) {
        float a = (*l + *r) * .5f, b = (*l - *r) * .5f;
        float c = ap(a, m->pivot[0], m->allpass), s = ap(b, m->pivot[0], m->allpass + 1);
        float d = ap(b, m->pivot[1], m->allpass + 2);
        float target = .01f * m->applied.strength;
        m->amount += m->width_step;
        if (m->amount > target)
            m->amount = target;
        s += 2 * m->amount * (d - s);
        *l = c + s;
        *r = c - s;
    } else if (m->latency == 78)
        twice(m, l, r);
    else if (m->latency)
        base_span(m, frame, n);
    if (m->mode == M_LAB24)
        personal(m, frame, n);
    float gain = m->gain;
    for (unsigned i = 0; i < n; ++i) {
        float x = frame[i][0], y = frame[i][1];
        float a = x < 0 ? -x : x, b = y < 0 ? -y : y, peak = a > b ? a : b;
        float cap = peak > .98f ? .98f / peak : 1;
        if (cap < gain) {
            /* Once per event, not once per sample of the rising edge. */
            if (gain > .999f && cap <= .999f)
                ++m->attacks;
            gain = cap;
        } else
            follow(&gain, cap, m->release_k);
        frame[i][0] = x * gain;
        frame[i][1] = y * gain;
    }
    m->gain = gain;
}

void measured_span(struct measured *m, float frame[][2], unsigned n)
{
    if (!m->rate) {
        memset(frame, 0, n * sizeof *frame);
        return;
    }
    while (n) {
        /* Only the base-rate speakers run as a block, and only when no
         * change is in progress. */
        unsigned run = m->latency == 28 && !measured_transitioning(m) ? BASE_SPAN : 1;
        if (run > n)
            run = n;
        measured_some(m, frame, run);
        frame += run;
        n -= run;
    }
}

void measured_frame(struct measured *m, float *l, float *r)
{
    float frame[1][2] = {{*l, *r}};
    measured_span(m, frame, 1);
    *l = frame[0][0];
    *r = frame[0][1];
}
